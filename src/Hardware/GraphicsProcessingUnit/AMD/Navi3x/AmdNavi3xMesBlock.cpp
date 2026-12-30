/*
 * TheoryCraftOS - a minimal UEFI x86_64 operating system.
 * Copyright (C) 2026 Christopher Schaefer
 *
 * This program is free software: you can redistribute it and/or modify
 * it under the terms of the GNU Affero General Public License as published
 * by the Free Software Foundation, either version 3 of the License, or
 * (at your option) any later version.
 *
 * This program is distributed in the hope that it will be useful,
 * but WITHOUT ANY WARRANTY; without even the implied warranty of
 * MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
 * GNU Affero General Public License for more details.
 *
 * You should have received a copy of the GNU Affero General Public License
 * along with this program.  If not, see <https://www.gnu.org/licenses/>.
 */

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMesBlock.hpp"

namespace hardware::amd_navi3x {

namespace {

using amd_core::RingType;

constexpr uint64_t page_up(uint64_t bytes) { return (bytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1); }
constexpr uint32_t kMesPipe = 0;
constexpr uint32_t kMesKiqPipe = 1;
// The aggregated doorbells take the page's slots first, first + 2, ..., first + 8 (10.2).
constexpr uint32_t kAggregatedSpanSlots = 9;

static_assert(kComputeEopBytes % kComputeEopAlign == 0 && kGpuPageBytes % kComputeEopAlign == 0, "the EOP buffer stays 256-byte aligned");

uint64_t mes_ring_bytes() {
  const Optional<uint32_t> words = amd_core::ring_size_words(kMaxDwordsPerSubmission, amd_core::ring_defaults(RingType::kMes).hw_submissions);
  return words.has_value() ? uint64_t{*words} * 4 : 0;
}

// The version word as CP_MES_GP3_LO holds it (7.5 step 6), from its decoded fields.
uint32_t version_word_of(const amd_core::MesVersion& v) {
  return (uint32_t{v.scheduler} & 0xFFF) | (uint32_t{v.api} & 0xFFF) << 12 | uint32_t{v.feature_level} << 24;
}

}  // namespace

const char* mes_block_status_name(MesBlockStatus status) {
  switch (status) {
    case MesBlockStatus::kOk: return "ok";
    case MesBlockStatus::kBadConfig: return "bad configuration";
    case MesBlockStatus::kNotReady: return "not ready";
    case MesBlockStatus::kNoGc: return "GC block not running";
    case MesBlockStatus::kMemory: return "MES memory";
    case MesBlockStatus::kNoWriteback: return "no write-back slot";
    case MesBlockStatus::kNoObject: return "out of memory";
    case MesBlockStatus::kEnable: return "MES pipe enable failed";
    case MesBlockStatus::kMqd: return "MES MQD build failed";
    case MesBlockStatus::kMap: return "MES queue map failed";
    case MesBlockStatus::kResources: return "MES resources refused";
    case MesBlockStatus::kScheduler: return "MES scheduler start failed";
  }
  return "unknown";
}

AmdNavi3xMesBlock::AmdNavi3xMesBlock(AmdNavi3xGcBlock& gc_block, amd_core::AmdCoreMmio& mmio, AmdNavi3xMemory& memory,
                                     IIhWritebackSource& writeback, driver::ITimeSource& time, allocators::IAllocator& allocator,
                                     const MesBlockConfig& config)
    : gc_block_(gc_block), mmio_(mmio), memory_(memory), writeback_(writeback), time_(time), allocator_(allocator), config_(config) {}

AmdNavi3xMesBlock::~AmdNavi3xMesBlock() {
  hw_fini();
  sw_fini();
}

bool AmdNavi3xMesBlock::check_config() const {
  const MesBlockConfig& c = config_;
  if (!c.chip || !c.doorbells || c.gc_bases.empty()) [[unlikely]] return false;
  if (c.sdma_instances < 1 || c.sdma_instances > 2) [[unlikely]] return false;
  const Optional<amd_core::MesGeneration> generation = amd_core::mes_generation(c.gc);
  if (!generation.has_value() || *generation != amd_core::MesGeneration::kMes11) [[unlikely]] return false;
  // The aggregated doorbells must be slots of the doorbell BAR.
  const uint64_t end_bytes = (uint64_t{c.doorbell_page_slot} + kAggregatedSpanSlots) * 4;
  if (end_bytes > c.doorbells->length()) [[unlikely]] return false;
  if ((c.event_log_bytes & 3) != 0 || c.event_log_bytes > kMesEventLogMaxBytes) [[unlikely]] return false;
  return true;
}

bool AmdNavi3xMesBlock::plan_layout(Layout* out) const {
  Layout l;
  l.ring_bytes = mes_ring_bytes();
  if (l.ring_bytes == 0) [[unlikely]] return false;
  uint64_t at = page_up(l.ring_bytes);
  l.mqd = at;
  at += kMqdPageBytes;
  l.eop = at;
  at += page_up(kComputeEopBytes);
  l.context = at;
  at += amd_core::kMesContextBytes;
  l.query_fence = at;
  at += kMesPageBytes;
  l.resource = at;
  l.resource_bytes = kMesPageBytes + (config_.sriov ? uint64_t{amd_core::kMesInfoBytes} : 0);
  at += l.resource_bytes;
  l.event_log = at;
  at += page_up(config_.event_log_bytes);
  l.total = at;
  *out = l;
  return true;
}

bool AmdNavi3xMesBlock::view(uint64_t offset, uint64_t bytes, ArrayView<uint32_t>* out) const {
  ByteView v;
  return memory_buffer_.cpu.try_subview(offset, bytes, &v) && v.try_cast<uint32_t>(out);
}

ArrayView<uint32_t> AmdNavi3xMesBlock::ring_memory() const {
  ArrayView<uint32_t> words;
  if (!memory_buffer_.valid() || !view(layout_.ring, layout_.ring_bytes, &words)) return ArrayView<uint32_t>();
  return words;
}

ArrayView<uint32_t> AmdNavi3xMesBlock::mqd() const {
  ArrayView<uint32_t> words;
  if (!memory_buffer_.valid() || !view(layout_.mqd, kMqdPageBytes, &words)) return ArrayView<uint32_t>();
  return words;
}

bool AmdNavi3xMesBlock::sw_init() {
  if (sw_done_) return true;
  status_ = MesBlockStatus::kOk;
  memory_status_ = MemoryStatus::kOk;
  if (!check_config()) [[unlikely]] return fail(MesBlockStatus::kBadConfig);
  // The GC block's software init laid out the KIQ and the kernel queue topology the frame contents use.
  if (gc_block_.plan() == nullptr) [[unlikely]] return fail(MesBlockStatus::kNotReady);
  if (!memory_.ready()) [[unlikely]] {
    memory_status_ = MemoryStatus::kNotReady;
    return fail(MesBlockStatus::kMemory);
  }
  if (!plan_layout(&layout_)) [[unlikely]] return fail(MesBlockStatus::kBadConfig);
  memory_status_ = memory_.allocate(layout_.total, &memory_buffer_);
  if (memory_status_ != MemoryStatus::kOk) [[unlikely]] {
    // A buffer whose only failure was the TLB flush is still handed out: give it back.
    if (memory_buffer_.valid()) (void)memory_.release(memory_buffer_);
    memory_buffer_ = GttBuffer{};
    layout_ = Layout{};
    return fail(MesBlockStatus::kMemory);
  }
  event_log_ = MesEventLog{};
  if (config_.event_log_bytes != 0) {
    event_log_.gpu = memory_buffer_.gpu + layout_.event_log;
    event_log_.bytes = config_.event_log_bytes;
    // With the MES KIQ both pipes are enabled by the GC step (7.3 step 14.5), which programs the log.
    if (gc_block_.mes_kiq()) gc_block_.set_mes_event_log(&event_log_);
  }
  sw_done_ = true;
  return true;
}

bool AmdNavi3xMesBlock::build_objects() {
  amd_core::AmdCoreWriteback* wb = writeback_.ih_writeback();
  if (!wb) [[unlikely]] return fail(MesBlockStatus::kNoWriteback);
  ArrayView<uint32_t> words = ring_memory();
  if (words.empty()) [[unlikely]] return fail(MesBlockStatus::kMemory);
  amd_core::RingConfig c;
  c.type = RingType::kMes;
  c.wptr_64 = true;
  c.use_doorbell = true;
  c.doorbell_slot = doorbell::slot(doorbell::kMesScheduler);
  c.doorbell_64 = true;
  ring_ = UniquePointer<amd_core::AmdCoreRing>::make(allocator_, c, words, memory_buffer_.gpu + layout_.ring, *wb, mmio_, config_.doorbells);
  if (!ring_) [[unlikely]] return fail(MesBlockStatus::kNoObject);
  const amd_core::RingError e = ring_->init();
  if (e != amd_core::RingError::kNone) [[unlikely]] {
    return fail(e == amd_core::RingError::kBadConfig ? MesBlockStatus::kBadConfig : MesBlockStatus::kNoWriteback);
  }
  fences_ = UniquePointer<amd_core::AmdCoreFences>::make(allocator_, *wb, ring_->fence_slot(), amd_core::ring_defaults(RingType::kMes).hw_submissions,
                                                         time_);
  if (!fences_) [[unlikely]] return fail(MesBlockStatus::kNoObject);
  // The version word is read once the pipe runs (start()); the object is built with 0 and given the word then.
  amd_core::AmdCoreMes::Config mc;
  mc.generation = amd_core::MesGeneration::kMes11;
  mc.sriov = config_.sriov;
  mc.emulation = config_.emulation;
  mes_ = UniquePointer<amd_core::AmdCoreMes>::make(allocator_, *ring_, *fences_, mc);
  if (!mes_) [[unlikely]] return fail(MesBlockStatus::kNoObject);
  return true;
}

void AmdNavi3xMesBlock::destroy_objects() {
  // The MES object and the timeline go before the ring they use; the ring gives its write-back slots back.
  mes_ = UniquePointer<amd_core::AmdCoreMes>();
  fences_ = UniquePointer<amd_core::AmdCoreFences>();
  ring_ = UniquePointer<amd_core::AmdCoreRing>();
}

bool AmdNavi3xMesBlock::build_mqd() {
  // 7.5 step 3: a compute MQD with the MES-pipe differences, active at once.
  ComputeQueueSpec spec;
  spec.mqd_gpu = mqd_gpu();
  spec.ring_gpu = ring_->gpu_address();
  spec.ring_bytes = ring_->size_words() * 4;
  spec.eop_gpu = eop_gpu();
  spec.rptr_report_gpu = ring_->slot_address(ring_->rptr_slot());
  spec.wptr_poll_gpu = ring_->slot_address(ring_->wptr_slot());
  spec.doorbell_slot = ring_->config().doorbell_slot;
  spec.kernel_queue = true;
  spec.active = true;
  spec.mes_pipe_queue = true;
  mqd_error_ = build_compute_mqd(mqd(), spec);
  if (mqd_error_ != MqdError::None) [[unlikely]] return fail(MesBlockStatus::kMqd);
  return true;
}

bool AmdNavi3xMesBlock::start() {
  AmdNavi3xGc& gc = gc_block_.gc();
  amd_core::AmdCoreKiq* kiq = gc_block_.kiq();
  if (!gc_block_.running() || kiq == nullptr) [[unlikely]] return fail(MesBlockStatus::kNoGc);
  // A fresh scheduler context each start (10.2: a zeroed page).
  ByteView context;
  if (!memory_buffer_.cpu.try_subview(layout_.context, amd_core::kMesContextBytes, &context)) [[unlikely]] return fail(MesBlockStatus::kMemory);
  context.fill(0);
  if (!build_mqd()) [[unlikely]] return false;

  // 7.5 step 2: with the legacy KIQ the scheduler pipe has not been started yet.
  if (!gc_block_.mes_kiq()) {
    const MesPipeStart scheduler = gc_block_.host_kiq().scheduler;
    load_error_ = mes_enable(gc, time_, scheduler, nullptr, event_log_.bytes != 0 ? &event_log_ : nullptr);
    if (load_error_ != LoadError::None) [[unlikely]] {
      mes_disable(gc);
      return fail(MesBlockStatus::kEnable);
    }
    pipe_enabled_ = true;
  }
  // 7.5 step 3, the KIQ is up: MAP_QUEUES with ME 2, engine select 5.
  queue_status_ = map_mes_scheduler_queue_kiq(*kiq, mqd_gpu(), ring_->slot_address(ring_->wptr_slot()));
  if (queue_status_ != QueueStatus::kOk) [[unlikely]] {
    // The packet may have reached the KIQ: the queue is taken back before the pipe is halted.
    mapped_ = true;
    stop();
    return fail(MesBlockStatus::kMap);
  }
  mapped_ = true;

  // 7.5 step 6: the version word decides the frames of step 5 (10.2 version gates).
  version_word_ = version_word_of(read_mes_version(gc, kMesPipe));
  mes_->set_version_word(version_word_);
  // The MES KIQ pipe's word, for INFO FW_VERSION MES_KIQ (the same register with pipe 1 selected); 0 with the legacy KIQ.
  kiq_version_word_ = gc_block_.mes_kiq() ? version_word_of(read_mes_version(gc, kMesKiqPipe)) : 0;

  // 7.5 step 5.
  MesResourceInputs in;
  in.scheduler_version_word = version_word_;
  in.sdma_instances = config_.sdma_instances;
  in.mes_doorbell_first_slot = config_.doorbell_page_slot;
  in.scheduler_context_gpu = scheduler_context_gpu();
  in.query_status_fence_gpu = query_fence_gpu();
  in.gc_bases = config_.gc_bases;
  in.mmhub_bases = config_.mmhub_bases;
  in.osssys_bases = config_.osssys_bases;
  in.sriov = config_.sriov;
  in.event_log = event_log_.bytes != 0;
  in.event_log_gpu = event_log_.gpu;
  in.firmware_contexts = config_.firmware_contexts;
  in.limit_single_process = config_.limit_single_process;
  if (config_.kernel_queues_disabled) {
    in.kernel_vmids_gfxhub = kOnlyGartVmidMask;
    in.kernel_vmids_mmhub = kOnlyGartVmidMask;
  }
  queue_status_ = mes_hw_resources(*config_.chip, gc_block_.topology(), in, &resources_);
  if (queue_status_ != QueueStatus::kOk) [[unlikely]] {
    stop();
    return fail(MesBlockStatus::kResources);
  }
  MesSchedulerStart s;
  s.resource_page_gpu = resource_page_gpu();
  s.sriov_mes_info = config_.sriov;
  queue_status_ = start_mes_scheduler(*mes_, resources_, s, &scheduler_);
  if (queue_status_ != QueueStatus::kOk) [[unlikely]] {
    stop();
    return fail(MesBlockStatus::kScheduler);
  }
  ring_->set_ready(true);
  running_ = true;
  return true;
}

void AmdNavi3xMesBlock::stop() {
  if (ring_) ring_->set_ready(false);
  running_ = false;
  if (mapped_) {
    // A scheduler queue the KIQ cannot preempt is cleared by the GC teardown that follows (the pipes halted, the GC reset): the undo has
    // no failure to report.
    amd_core::AmdCoreKiq* kiq = gc_block_.kiq();
    if (kiq != nullptr && gc_block_.running()) (void)unmap_mes_scheduler_queue_kiq(*kiq);
    mapped_ = false;
  }
  if (pipe_enabled_) {
    // Legacy KIQ: this block started pipe 0, so it halts it. With the MES KIQ the GC block halts both pipes when it stops its KIQ.
    mes_disable(gc_block_.gc());
    pipe_enabled_ = false;
  }
}

bool AmdNavi3xMesBlock::hw_init() {
  if (!sw_done_) [[unlikely]] return fail(MesBlockStatus::kNotReady);
  if (hw_done_) return true;
  status_ = MesBlockStatus::kOk;
  scheduler_ = MesSchedulerState{};
  if (!gc_block_.running()) [[unlikely]] return fail(MesBlockStatus::kNoGc);
  if (!build_objects() || !start()) [[unlikely]] {
    destroy_objects();
    return false;
  }
  hw_done_ = true;
  return true;
}

bool AmdNavi3xMesBlock::suspend() {
  if (!hw_done_) [[unlikely]] return fail(MesBlockStatus::kNotReady);
  if (!running_ && !ring_) return true;
  stop();
  destroy_objects();
  return true;
}

bool AmdNavi3xMesBlock::resume() {
  if (!hw_done_) [[unlikely]] return fail(MesBlockStatus::kNotReady);
  if (running_) return true;
  status_ = MesBlockStatus::kOk;
  scheduler_ = MesSchedulerState{};
  // The pipe starts from its MQD again: a new ring (pointers at 0) and timeline.
  destroy_objects();
  if (!build_objects() || !start()) [[unlikely]] {
    destroy_objects();
    return false;
  }
  return true;
}

void AmdNavi3xMesBlock::hw_fini() {
  if (!hw_done_) return;
  stop();
  destroy_objects();
  hw_done_ = false;
}

void AmdNavi3xMesBlock::release_memory() {
  if (memory_buffer_.valid()) (void)memory_.release(memory_buffer_);
  memory_buffer_ = GttBuffer{};
  layout_ = Layout{};
  event_log_ = MesEventLog{};
}

void AmdNavi3xMesBlock::sw_fini() {
  if (hw_done_) hw_fini();
  if (!sw_done_ && !memory_buffer_.valid()) return;
  // The GC block's software fini follows (reverse list order): it must not keep a pointer to the log being released.
  if (event_log_.bytes != 0 && gc_block_.plan() != nullptr) gc_block_.set_mes_event_log(nullptr);
  release_memory();
  sw_done_ = false;
}

}  // namespace hardware::amd_navi3x
