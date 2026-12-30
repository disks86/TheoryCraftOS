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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGcBlock.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/FirmwarePspSmu/AmdFwHeader.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xMqdLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRegisters.hpp"

namespace hardware::amd_navi3x {

namespace {

using amd_core::RingType;

static_assert(mqd::compute::kDwords * 4 <= kMqdPageBytes && mqd::gfx::kDwords * 4 <= kMqdPageBytes, "an MQD must fit its page");
static_assert(kComputeEopBytes % kComputeEopAlign == 0 && kMqdPageBytes % kComputeEopAlign == 0, "EOP buffers stay 256-byte aligned");

constexpr uint64_t page_up(uint64_t bytes) { return (bytes + kGpuPageBytes - 1) & ~(kGpuPageBytes - 1); }

// 10.1 for one ring type, in bytes (0: refused).
uint64_t ring_bytes_for(RingType type) {
  const Optional<uint32_t> words = amd_core::ring_size_words(kMaxDwordsPerSubmission, amd_core::ring_defaults(type).hw_submissions);
  return words.has_value() ? uint64_t{*words} * 4 : 0;
}

amd_core::RingConfig ring_config(RingType type, uint32_t doorbell_index) {
  amd_core::RingConfig c;
  c.type = type;
  c.wptr_64 = true;                 // GC 11 gfx / compute (AmdgpuCore.md 10.1)
  c.use_doorbell = true;
  c.doorbell_slot = doorbell::slot(doorbell_index);
  c.doorbell_64 = true;
  return c;
}

// The RS64 start address of a header; the default of FirmwarePspSmu.md 8.3 when the header gives none.
uint64_t rs64_start(const amd_fw::GfxV2& header) {
  return header.start_address != 0 ? header.start_address : amd_fw::kRs64DefaultStartAddress;
}

}  // namespace

const char* gc_block_status_name(GcBlockStatus status) {
  switch (status) {
    case GcBlockStatus::kOk: return "ok";
    case GcBlockStatus::kBadConfig: return "bad configuration";
    case GcBlockStatus::kTopology: return "kernel queue topology refused";
    case GcBlockStatus::kMemory: return "queue memory";
    case GcBlockStatus::kNoWriteback: return "no write-back slot";
    case GcBlockStatus::kNoObject: return "out of memory";
    case GcBlockStatus::kInit: return "GC init failed";
    case GcBlockStatus::kNotReady: return "not ready";
  }
  return "unknown";
}

AmdNavi3xGcBlock::AmdNavi3xGcBlock(driver::IRegisterSpace& registers, amd_core::AmdCoreMmio& mmio, AmdNavi3xMemory& memory,
                                   AmdNavi3xGmcBlock& gmc, IIhWritebackSource& writeback, IHdpFlush& hdp, driver::ITimeSource& time,
                                   allocators::IAllocator& allocator, const GcBlockConfig& config)
    : registers_(registers), mmio_(mmio), memory_(memory), gmc_(gmc), writeback_(writeback), hdp_(hdp), time_(time), allocator_(allocator),
      config_(config), gc_(registers, config.chip ? config.chip->header : reg::GcHeader::Gc1100) {}

AmdNavi3xGcBlock::~AmdNavi3xGcBlock() {
  hw_fini();
  sw_fini();
}

bool AmdNavi3xGcBlock::check_config() const {
  const GcBlockConfig& c = config_;
  if (!c.chip || !c.firmware || !c.doorbells || !c.nbio) [[unlikely]] return false;
  if (c.load != amd_core::FirmwareLoadMethod::kPsp) [[unlikely]] return false;
  if (c.chip->header != gc_.header()) [[unlikely]] return false;   // the GC object was built for another register header
  return c.sdma_instances <= 2;
}

bool AmdNavi3xGcBlock::plan_layout(Layout* out) const {
  Layout l;
  l.kiq_ring_bytes = ring_bytes_for(RingType::kKiq);
  if (l.kiq_ring_bytes == 0) [[unlikely]] return false;
  uint64_t at = page_up(l.kiq_ring_bytes);
  for (uint32_t i = 0; i < ring_count_; ++i) {
    const RingType type = host_rings_[i].slot.type == amd_core::MesQueueType::kGfx ? RingType::kGfx : RingType::kCompute;
    l.ring_bytes[i] = ring_bytes_for(type);
    if (l.ring_bytes[i] == 0) [[unlikely]] return false;
    l.ring[i] = at;
    at += page_up(l.ring_bytes[i]);
  }
  l.kiq_mqd = at;
  at += kMqdPageBytes;
  for (uint32_t i = 0; i < ring_count_; ++i) {
    l.mqd[i] = at;
    at += kMqdPageBytes;
  }
  l.kiq_eop = at;
  at += kComputeEopBytes;
  for (uint32_t i = 0; i < ring_count_; ++i) {
    if (host_rings_[i].slot.type != amd_core::MesQueueType::kCompute) continue;
    l.eop[i] = at;
    at += kComputeEopBytes;
  }
  l.total = page_up(at);
  *out = l;
  return true;
}

bool AmdNavi3xGcBlock::map_queue_views() {
  // The MQD pages and the GPU addresses of every queue (sw_init); the rings themselves are built at hardware init.
  const Layout& l = layout_;
  GcHostKiq& k = host_config_.kiq;
  ByteView mqd;
  if (!queue_memory_.cpu.try_subview(l.kiq_mqd, kMqdPageBytes, &mqd) || !mqd.try_cast<uint32_t>(&k.mqd)) [[unlikely]] {
    return fail(GcBlockStatus::kMemory);
  }
  k.mqd_gpu = queue_memory_.gpu + l.kiq_mqd;
  k.eop_gpu = queue_memory_.gpu + l.kiq_eop;
  k.scheduler.start_address = config_.firmware->mes_scheduler.start_address;
  k.kiq_pipe.start_address = config_.firmware->mes_kiq.start_address;
  // The legacy KIQ: the last queue of the last ME 1 pipe, which the kernel compute rings (filled from queue 0) never take.
  k.legacy_pipe = config_.chip->compute_pipes > 0 ? config_.chip->compute_pipes - 1u : 0u;
  k.legacy_queue = config_.chip->compute_queues_per_pipe > 0 ? config_.chip->compute_queues_per_pipe - 1u : 0u;
  for (uint32_t i = 0; i < ring_count_; ++i) {
    GcHostRing& r = host_rings_[i];
    if (!queue_memory_.cpu.try_subview(l.mqd[i], kMqdPageBytes, &mqd) || !mqd.try_cast<uint32_t>(&r.mqd)) [[unlikely]] {
      return fail(GcBlockStatus::kMemory);
    }
    r.mqd_gpu = queue_memory_.gpu + l.mqd[i];
    r.eop_gpu = r.slot.type == amd_core::MesQueueType::kGfx ? 0 : queue_memory_.gpu + l.eop[i];
    r.tmz = false;   // kernel rings run unprotected (TMZ applies to user submissions)
  }
  return true;
}

bool AmdNavi3xGcBlock::ring_words(uint64_t offset, uint64_t bytes, ArrayView<uint32_t>* out) const {
  ByteView view;
  return queue_memory_.cpu.try_subview(offset, bytes, &view) && view.try_cast<uint32_t>(out);
}

ArrayView<uint32_t> AmdNavi3xGcBlock::kiq_ring_memory() const {
  ArrayView<uint32_t> words;
  if (!queue_memory_.valid() || !ring_words(layout_.kiq_ring, layout_.kiq_ring_bytes, &words)) return ArrayView<uint32_t>();
  return words;
}

ArrayView<uint32_t> AmdNavi3xGcBlock::ring_memory(uint32_t i) const {
  ArrayView<uint32_t> words;
  if (i >= ring_count_ || !queue_memory_.valid() || !ring_words(layout_.ring[i], layout_.ring_bytes[i], &words)) return ArrayView<uint32_t>();
  return words;
}

bool AmdNavi3xGcBlock::build_rings(amd_core::AmdCoreWriteback& wb) {
  const Layout& l = layout_;
  ArrayView<uint32_t> words;
  if (!ring_words(l.kiq_ring, l.kiq_ring_bytes, &words)) [[unlikely]] return fail(GcBlockStatus::kMemory);
  const uint32_t index = host_config_.mes_kiq ? doorbell::kMesKiq : doorbell::kKiq;
  kiq_ring_ = UniquePointer<amd_core::AmdCoreRing>::make(allocator_, ring_config(RingType::kKiq, index), words, queue_memory_.gpu + l.kiq_ring,
                                                         wb, mmio_, config_.doorbells);
  if (!kiq_ring_) [[unlikely]] return fail(GcBlockStatus::kNoObject);
  // The KIQ's fence timeline sits on the ring's fence slot, so the ring takes its slots first (AmdNavi3xGcHost checks it keeps them).
  amd_core::RingError e = kiq_ring_->init();
  if (e != amd_core::RingError::kNone) [[unlikely]] {
    return fail(e == amd_core::RingError::kBadConfig ? GcBlockStatus::kBadConfig : GcBlockStatus::kNoWriteback);
  }
  kiq_fences_ = UniquePointer<amd_core::AmdCoreFences>::make(allocator_, wb, kiq_ring_->fence_slot(),
                                                              amd_core::ring_defaults(RingType::kKiq).hw_submissions, time_);
  if (!kiq_fences_) [[unlikely]] return fail(GcBlockStatus::kNoObject);
  kiq_ = UniquePointer<amd_core::AmdCoreKiq>::make(allocator_, *kiq_ring_, *kiq_fences_, amd_core::CpGeneration::kGfx11, time_);
  if (!kiq_) [[unlikely]] return fail(GcBlockStatus::kNoObject);
  host_config_.kiq.ring = kiq_ring_.get();
  host_config_.kiq.kiq = kiq_.get();

  for (uint32_t i = 0; i < ring_count_; ++i) {
    GcHostRing& r = host_rings_[i];
    const bool gfx = r.slot.type == amd_core::MesQueueType::kGfx;
    if (!ring_words(l.ring[i], l.ring_bytes[i], &words)) [[unlikely]] return fail(GcBlockStatus::kMemory);
    rings_[i] = UniquePointer<amd_core::AmdCoreRing>::make(allocator_, ring_config(gfx ? RingType::kGfx : RingType::kCompute, r.slot.doorbell_index),
                                                           words, queue_memory_.gpu + l.ring[i], wb, mmio_, config_.doorbells);
    if (!rings_[i]) [[unlikely]] return fail(GcBlockStatus::kNoObject);
    // The slots are taken now, so that a full write-back page fails here and not inside the 7.3 list.
    e = rings_[i]->init();
    if (e != amd_core::RingError::kNone) [[unlikely]] {
      return fail(e == amd_core::RingError::kBadConfig ? GcBlockStatus::kBadConfig : GcBlockStatus::kNoWriteback);
    }
    r.ring = rings_[i].get();
  }
  return true;
}

void AmdNavi3xGcBlock::destroy_rings() {
  // The KIQ and its timeline go before the ring they watch; each ring gives its write-back slots back (before the platform releases the
  // write-back page, which AmdCore's teardown does between the hardware and the software fini).
  kiq_ = UniquePointer<amd_core::AmdCoreKiq>();
  kiq_fences_ = UniquePointer<amd_core::AmdCoreFences>();
  kiq_ring_ = UniquePointer<amd_core::AmdCoreRing>();
  host_config_.kiq.ring = nullptr;
  host_config_.kiq.kiq = nullptr;
  for (uint32_t i = 0; i < kMaxRings; ++i) {
    host_rings_[i].ring = nullptr;
    rings_[i] = UniquePointer<amd_core::AmdCoreRing>();
  }
}

bool AmdNavi3xGcBlock::write_clear_state() {
  ArrayView<uint32_t> words;
  if (!csb_.cpu.try_cast<uint32_t>(&words)) [[unlikely]] return fail(GcBlockStatus::kMemory);
  if (!build_clear_state(words)) [[unlikely]] return fail(GcBlockStatus::kMemory);
  return true;
}

bool AmdNavi3xGcBlock::build_clear_state_buffer() {
  // 11.2: the RLC's copy lives in VRAM; its MC address and byte length go to RLC_CSIB_* (7.4).
  const uint64_t bytes = uint64_t{clear_state_words()} * 4;
  memory_status_ = memory_.allocate_vram(bytes, kGpuPageBytes, &csb_);
  if (memory_status_ != MemoryStatus::kOk) [[unlikely]] {
    csb_ = VramBuffer{};
    return fail(GcBlockStatus::kMemory);
  }
  return write_clear_state();
}

void AmdNavi3xGcBlock::fill_step_inputs() {
  const GcBlockConfig& c = config_;
  const Gc11Firmware& fw = *c.firmware;
  GcStepInputs& in = inputs_;
  in = GcStepInputs{};
  in.chip = c.chip;
  in.gc = c.gc;
  in.load = c.load;
  in.cp = fw.cp;
  in.limits = c.limits;
  in.gfx_pipes = topology_.gfx_pipes != 0 ? topology_.gfx_pipes : 1;
  in.sriov = c.sriov;
  if (fw.cp == CpArchitecture::kRs64) {
    in.pfp_start = rs64_start(fw.pfp);
    in.me_start = rs64_start(fw.me);
    in.mec_start = rs64_start(fw.mec);
  }
  in.gfxhub = gfxhub_.get();
  in.hub_config = &gmc_.hub_config();
  in.hdp = &hdp_;
  in.nbio = c.nbio;
  in.rlc.load = c.load;
  in.rlc.csb_gpu = csb_.mc;
  in.rlc.csb_bytes = static_cast<uint32_t>(csb_.cpu.size());
  in.rlc.gfxoff = c.power_management;
  in.rlc.image = &fw.rlc;
  in.interrupts.gfx_pipes = static_cast<uint8_t>(in.gfx_pipes);
  in.interrupts.sdma_instances = c.sdma_instances;
  in.interrupts.legacy_kiq = !host_config_.mes_kiq;
  in.interrupts.kiq_pipe = static_cast<uint8_t>(host_config_.kiq.legacy_pipe);
}

bool AmdNavi3xGcBlock::sw_init() {
  if (sw_done_) return true;
  status_ = GcBlockStatus::kOk;
  memory_status_ = MemoryStatus::kOk;
  if (!check_config()) [[unlikely]] return fail(GcBlockStatus::kBadConfig);
  if (!memory_.ready()) [[unlikely]] {
    memory_status_ = MemoryStatus::kNotReady;
    return fail(GcBlockStatus::kMemory);
  }

  // 3 / 16.5: the kernel rings and their HQDs.
  QueueTopologyOptions options;
  options.rs64 = config_.firmware->cp == CpArchitecture::kRs64;
  options.tmz = config_.tmz;
  options.compute_rings = config_.kernel_queues_disabled ? 0 : config_.compute_rings;
  options.kernel_queues_disabled = config_.kernel_queues_disabled;
  const Optional<KernelQueueTopology> topology = kernel_queue_topology(*config_.chip, options);
  if (!topology.has_value()) [[unlikely]] return fail(GcBlockStatus::kTopology);
  topology_ = *topology;
  ring_count_ = 0;
  for (uint32_t i = 0; i < topology_.gfx_rings; ++i) host_rings_[ring_count_++].slot = topology_.gfx[i];
  for (uint32_t i = 0; i < topology_.compute_rings; ++i) host_rings_[ring_count_++].slot = topology_.compute[i];
  host_config_ = GcHostConfig{};
  host_config_.chip = config_.chip;
  host_config_.mes_kiq = config_.mes_kiq && config_.firmware->has_mes_kiq;
  host_config_.ring_test_timeout_us = config_.ring_test_timeout_us;
  host_config_.rs64 = config_.firmware->cp == CpArchitecture::kRs64;

  if (!plan_layout(&layout_)) [[unlikely]] {
    destroy();
    return fail(GcBlockStatus::kTopology);
  }
  memory_status_ = memory_.allocate(layout_.total, &queue_memory_);
  if (memory_status_ != MemoryStatus::kOk) [[unlikely]] {
    // A buffer whose only failure was the TLB flush is still handed out: give it back.
    if (queue_memory_.valid()) (void)memory_.release(queue_memory_);
    queue_memory_ = GttBuffer{};
    destroy();
    return fail(GcBlockStatus::kMemory);
  }
  gfxhub_ = UniquePointer<AmdNavi3xHub>::make(allocator_, registers_, gfxhub_table(gc_.header()), HubKind::kGfx,
                                              ArrayView<const uint32_t>(reg::kGcSegmentBase, 2));
  if (!gfxhub_) [[unlikely]] {
    destroy();
    return fail(GcBlockStatus::kNoObject);
  }
  if (!map_queue_views() || !build_clear_state_buffer()) [[unlikely]] {
    const GcBlockStatus why = status_;
    const MemoryStatus memory_why = memory_status_;
    destroy();
    status_ = why;
    memory_status_ = memory_why;
    return false;
  }
  host_config_.rings = ArrayView<const GcHostRing>(host_rings_, ring_count_);
  fill_step_inputs();

  host_ = UniquePointer<AmdNavi3xGcHost>::make(allocator_, gc_, time_, host_config_);
  if (host_) steps_ = UniquePointer<AmdNavi3xGcSteps>::make(allocator_, gc_, time_, inputs_, *host_);
  GcStepPlan plan;
  const bool planned = steps_ && plan_gc_init(steps_->options(config_.power_management, host_config_.mes_kiq, config_.firmware->has_imu), &plan);
  if (planned) init_ = UniquePointer<AmdNavi3xGcInit>::make(allocator_, plan, *steps_);
  if (!host_ || !steps_ || !planned || !init_) [[unlikely]] {
    destroy();
    return fail(planned || !steps_ ? GcBlockStatus::kNoObject : GcBlockStatus::kBadConfig);
  }
  sw_done_ = true;
  return true;
}

void AmdNavi3xGcBlock::leave_gart_flushes() {
  gmc_.set_gc_powered(false);
  gmc_.set_gfxhub(nullptr);
}

bool AmdNavi3xGcBlock::run_init(bool resume) {
  init_result_ = resume ? init_->resume() : init_->init();
  if (!init_result_.ok) [[unlikely]] return fail(GcBlockStatus::kInit);
  // 9.5: GART changes from now on are flushed on the GFXHUB too.
  gmc_.set_gfxhub(gfxhub_.get());
  gmc_.set_gc_powered(true);
  running_ = true;
  return true;
}

bool AmdNavi3xGcBlock::hw_init() {
  if (!sw_done_) [[unlikely]] return fail(GcBlockStatus::kNotReady);
  if (hw_done_) return true;
  status_ = GcBlockStatus::kOk;
  // The rings take their write-back slots now: the page exists once GMC's hardware init has run (IBringUpPlatform::after_gmc_hw_init).
  amd_core::AmdCoreWriteback* wb = writeback_.ih_writeback();
  if (!wb) [[unlikely]] return fail(GcBlockStatus::kNoWriteback);
  if (!build_rings(*wb) || !run_init(false)) [[unlikely]] {
    destroy_rings();
    return false;
  }
  hw_done_ = true;
  return true;
}

void AmdNavi3xGcBlock::set_clock_gating(bool enable) {
  if (!running_) return;
  power_status_ = set_gfx_clock_gating(gc_, time_, *config_.chip, enable, config_.sdma_instances);
}

void AmdNavi3xGcBlock::set_power_gating(bool enable) {
  if (!running_) return;
  // kNotApplicable on the discrete parts (no GFX PG flag): nothing is written.
  power_status_ = set_gfx_power_gating(gc_, time_, *config_.chip, enable);
}

bool AmdNavi3xGcBlock::suspend() {
  if (!hw_done_) [[unlikely]] return fail(GcBlockStatus::kNotReady);
  if (!running_) return true;
  leave_gart_flushes();
  running_ = false;
  if (!init_->suspend()) [[unlikely]] return fail(GcBlockStatus::kInit);
  return true;
}

bool AmdNavi3xGcBlock::resume() {
  if (!hw_done_) [[unlikely]] return fail(GcBlockStatus::kNotReady);
  if (running_) return true;
  status_ = GcBlockStatus::kOk;
  // VRAM may not have kept the clear-state buffer (15.4): it is written again before the RLC is pointed at it.
  if (!write_clear_state()) [[unlikely]] return false;
  return run_init(true);
}

void AmdNavi3xGcBlock::hw_fini() {
  if (!hw_done_) return;
  leave_gart_flushes();
  running_ = false;
  init_->fini();
  destroy_rings();
  hw_done_ = false;
}

void AmdNavi3xGcBlock::sw_fini() {
  if (hw_done_) hw_fini();
  if (!sw_done_ && !queue_memory_.valid() && !csb_.valid()) return;
  destroy();
}

void AmdNavi3xGcBlock::destroy() {
  init_ = UniquePointer<AmdNavi3xGcInit>();
  steps_ = UniquePointer<AmdNavi3xGcSteps>();
  host_ = UniquePointer<AmdNavi3xGcHost>();
  destroy_rings();
  for (GcHostRing& r : host_rings_) r = GcHostRing{};
  ring_count_ = 0;
  gfxhub_ = UniquePointer<AmdNavi3xHub>();
  if (csb_.valid()) (void)memory_.release_vram(csb_);
  csb_ = VramBuffer{};
  if (queue_memory_.valid()) (void)memory_.release(queue_memory_);
  queue_memory_ = GttBuffer{};
  host_config_ = GcHostConfig{};
  inputs_ = GcStepInputs{};
  topology_ = KernelQueueTopology{};
  layout_ = Layout{};
  sw_done_ = false;
}

bool AmdNavi3xGcBlock::reset_ring(uint32_t i, uint32_t* affected) {
  *affected = 0;
  if (!running_ || !host_) [[unlikely]] return fail(GcBlockStatus::kNotReady);
  if (!host_->reset_ring(i, affected)) [[unlikely]] {
    power_status_ = host_->power_status();
    return fail(GcBlockStatus::kInit);
  }
  status_ = GcBlockStatus::kOk;
  return true;
}

bool AmdNavi3xGcBlock::soft_reset() {
  if (!running_ || !host_ || !init_) [[unlikely]] return fail(GcBlockStatus::kNotReady);
  // Steps 1 to 9. A timeout leaves the CP halted with the interrupts and safe mode restored, so the restart is still tried: if the
  // engine came back, the ring tests of 14.7 say so.
  power_status_ = gfx_soft_reset(gc_, time_, *config_.chip, config_.chip->gfx_pipes);
  host_->forget_after_reset();
  // Step 10: 7.3 step 14 again.
  init_result_ = init_->restart_from(GcStep::kGuiIdleOff);
  if (!init_result_.ok) [[unlikely]] return fail(GcBlockStatus::kInit);
  status_ = GcBlockStatus::kOk;
  return true;
}

}  // namespace hardware::amd_navi3x
