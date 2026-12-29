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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsInit.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a2xx {

using adreno_cs::Generation;

namespace {

// The job's buffers, the table switch, and a context save and restore (at most 25 and 18 dwords).
constexpr uint32_t kStreamReserveDwords = 80 + kMaxBuffersPerJob * 4 + 48;

// Atomic helpers for the interrupt-side counters (the fast routine writes them; status readers load them).
inline void bump(uint32_t& counter) { __atomic_add_fetch(&counter, 1u, __ATOMIC_RELAXED); }
inline void put(uint32_t& field, uint32_t value) { __atomic_store_n(&field, value, __ATOMIC_RELAXED); }
inline uint32_t get(const uint32_t& field) { return __atomic_load_n(&field, __ATOMIC_RELAXED); }

}  // namespace

const char* gpu_error_name(GpuError error) {
  switch (error) {
    case GpuError::None: return "ok";
    case GpuError::NotReady: return "not running";
    case GpuError::OutOfMemory: return "out of memory";
    case GpuError::NoFirmware: return "no firmware";
    case GpuError::MmuMap: return "GPU address space";
    case GpuError::Upload: return "microcode upload";
    case GpuError::Stream: return "bad command buffer";
    case GpuError::RingFull: return "ring full (CP stuck)";
    case GpuError::RingNotDrained: return "CP_ME_INIT did not complete";
    case GpuError::Busy: return "GPU did not go idle";
    case GpuError::TooManyBuffers: return "too many command buffers";
    case GpuError::QueueFull: return "too many jobs in flight";
    case GpuError::Suspended: return "suspended";
    case GpuError::Power: return "clocks did not come back";
    case GpuError::BadSpace: return "not an address space of this GPU";
    case GpuError::BadContext: return "not a context of this GPU and address space";
  }
  return "?";
}

AdrenoA2xxGpu::AdrenoA2xxGpu(driver::IRegisterSpace& registers, driver::ITimeSource& time, allocators::IAllocator& allocator)
    : registers_(registers), time_(time), allocator_(allocator), snapshot_(allocator), stream_(allocator) {}

// --- Bring-up ---

GpuError AdrenoA2xxGpu::initialize(const ChipIdentity& chip, const AdrenoA2xxFirmware& firmware, const GpuOptions& options) {
  shutdown();
  if (!firmware.loaded()) [[unlikely]] return GpuError::NoFirmware;
  kernel::ScopedMutex guard(mutex_);
  chip_ = chip;
  options_ = options;
  firmware_ = &firmware;
  queue_ = UniquePointer<JobQueue>::make(allocator_);
  if (!queue_ || !stream_.reserve(kStreamReserveDwords) || !space_.initialize(allocator_, this)) [[unlikely]] {
    release_memory();
    return GpuError::OutOfMemory;
  }
  if (!ring_memory_.allocate(allocator_, adreno_cs::kRingBytes, 4096, driver::DmaZone::Below4G) ||
      !memptrs_memory_.allocate(allocator_, adreno_cs::kMemptrsBytes, 4096, driver::DmaZone::Below4G) ||
      !helper_memory_.allocate(allocator_, kHelperBytes, 4096, driver::DmaZone::Below4G)) [[unlikely]] {
    release_memory();
    return GpuError::OutOfMemory;
  }
  // The CP reads the ring and writes memptrs (the fence) through the MMU.
  if (space_.map(ring_memory_.bus(), adreno_cs::kRingBytes, Access::Read, &ring_gpu_) != MapStatus::Done ||
      space_.map(memptrs_memory_.bus(), adreno_cs::kMemptrsBytes, Access::ReadWrite, &memptrs_gpu_) != MapStatus::Done ||
      space_.map(helper_memory_.bus(), kHelperBytes, Access::Read, &helper_gpu_) != MapStatus::Done) [[unlikely]] {
    release_memory();
    return GpuError::MmuMap;
  }
  if (!ring_.attach(ring_memory_.view(), ring_gpu_) || !memptrs_.attach(memptrs_memory_.view().first(adreno_cs::kMemptrsBytes), memptrs_gpu_))
      [[unlikely]] {
    release_memory();
    return GpuError::OutOfMemory;
  }
  // The helper page holds the dummy draws' zero indices.
  helper_memory_.view().fill(0);
  GpuError error = hardware_init();
  if (error == GpuError::None) error = start_cp();
  if (error != GpuError::None) [[unlikely]] {
    power_down_locked();
    release_memory();
    return error;
  }
  state_ = State::Running;
  last_check_us_ = last_activity_us_ = time_.now_us();
  return GpuError::None;
}

GpuError AdrenoA2xxGpu::hardware_init() {
  const ChipInfo& info = chip_.info();
  __atomic_store_n(&fatal_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  // 1. Halt the ME before anything else (the A20x upload problem).
  w(reg::kCpMeCntl, kMeCntlHalt);
  // 2. Keep the block clocks on through the reset.
  w(reg::kRbbmPmOverride1, kPmOverride1ResetValue);
  w(reg::kRbbmPmOverride2, kPmOverride2ResetValue);
  // 3. Reset everything and hold it 30 ms.
  w(reg::kRbbmSoftReset, kSoftResetAll);
  time_.delay_us(kSoftResetHoldUs);
  w(reg::kRbbmSoftReset, 0);
  // 4. The A225's large instruction store.
  if (info.a225) w(reg::kSqFlowControl, kSqFlowControlA225);
  // 5. RBBM_CNTL: KGSL's longer register-clock hold on A20x (16: "GPU hang otherwise"), mainline's value on A22x.
  w(reg::kRbbmCntl, info.a20x ? kRbbmCntlA20x : kRbbmCntlA22x);
  // 6-10. The MH MMU.
  w(reg::kMhMmuMpuBase, kMpuBase);
  w(reg::kMhMmuMpuEnd, kMpuEnd);
  w(reg::kMhMmuConfig, mmu_config(options_.mmu_behaviour));
  w(reg::kMhMmuVaRange, kMmuVaRange);
  w(reg::kMhMmuPtBase, space_.table().base());
  current_table_ = space_.table().base();
  w(reg::kMhMmuTranError, space_.table().tran_error());
  w(reg::kMhMmuInvalidate, kMmuInvalidateAll | kMmuInvalidateTc);
  // 11-12. Arbiter, and the Z470 boundary check on A22x.
  w(reg::kMhArbiterConfig, kArbiterConfig);
  if (info.a22x()) w(reg::kMhClntIntfCtrlConfig1, kClntIntfCtrlConfig1A22x);
  // 13. Shader program registers.
  w(reg::kSqVsProgram, 0);
  w(reg::kSqPsProgram, 0);
  // 14. Clock gating on again (MSM8960: KGSL keeps SX_SCLK, and PERM_SCLK on A22x, forced on).
  const bool msm8960 = is_msm8960(options_.soc);
  w(reg::kRbbmPmOverride1, msm8960 ? kPmOverride1Msm8960 : 0);
  w(reg::kRbbmPmOverride2, msm8960 && info.a22x() ? kPmOverride2Msm8960A22x : 0);
  // 15-19. Debug and interrupt enables.
  w(reg::kRbbmDebug, kRbbmDebugValue);
  w(reg::kRbbmIntCntl, kRbbmIntRdErr);
  w(reg::kCpIntCntl, kCpIntEnabled);
  w(reg::kSqIntCntl, 0);
  w(reg::kMhInterruptMask, kMhIntEnabled);
  // 20. GMEM size.
  w(reg::kRbEdramInfo, edram_info_value(info));
  return GpuError::None;
}

GpuError AdrenoA2xxGpu::start_cp() {
  // 21. Software ring state. The CP's state after a reset belongs to no context: the next job restores its own.
  ring_.reset();
  current_context_ = nullptr;
  memptrs_memory_.view().fill(0);
  memptrs_.clean();
  // 22-23. The ring.
  uint32_t cntl = 0;
  if (!adreno_cs::rb_cntl_value(adreno_cs::kRingBytes, adreno_cs::kRptrBlockBytes, false, &cntl) || cntl != kRbCntlValue) [[unlikely]]
    return GpuError::Upload;
  w(reg::kCpRbCntl, cntl);
  w(reg::kCpRbBase, ring_gpu_);
  // 24-25. ME and PFP microcode (CP_DEBUG = 0x02000000 first, both from address 0, dword 0 skipped).
  if (adreno_cs::upload_through_ports(registers_, Generation::A2xx, firmware_->pm4(), firmware_->pfp()) != adreno_cs::LoadError::None) [[unlikely]]
    return GpuError::Upload;
  // 26-27.
  w(reg::kCpQueueThresholds, adreno_cs::kQueueThresholdsA2xx);
  w(reg::kCpMeCntl, 0);
  // 28-29. CP_ME_INIT, then protected mode unless the legacy PM4 has none.
  stream_.clear();
  adreno_cs::StreamWriter writer(Generation::A2xx, stream_);
  adreno_cs::MeInitParams params;
  for (uint32_t i = 0; i < 8; ++i) params.a2xx_context_shadow[i] = kContextShadowOffsets[i];
  params.a2xx_a225 = chip_.info().a225;
  params.a2xx_protection = firmware_->supports_protection();
  adreno_cs::write_me_init(writer, params);
  if (!writer.ok()) [[unlikely]] return GpuError::Stream;
  if (ring_.write_stream(Generation::A2xx, stream_.view(), *this, time_) != adreno_cs::RingStatus::Ok) [[unlikely]] return GpuError::RingFull;
  // 30. The doorbell.
  const uint32_t wptr = ring_.commit();
  w(reg::kCpRbWptr, wptr);
  // 31. Idle: the ring drained and GUI_ACTIVE clear.
  switch (adreno_cs::wait_idle(*this, wptr, *this, time_, kIdleWaitUs)) {
    case adreno_cs::IdleStatus::Idle: return GpuError::None;
    case adreno_cs::IdleStatus::RingNotDrained: return GpuError::RingNotDrained;
    default: return GpuError::Busy;
  }
}

void AdrenoA2xxGpu::power_down_locked() {
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  mask_interrupts();
  w(reg::kCpMeCntl, kMeCntlHalt);
}

void AdrenoA2xxGpu::mask_interrupts() {
  w(reg::kRbbmIntCntl, 0);
  w(reg::kCpIntCntl, 0);
  w(reg::kSqIntCntl, 0);
  w(reg::kMhInterruptMask, 0);
}

void AdrenoA2xxGpu::release_memory() {
  if (ring_gpu_) (void)space_.unmap(ring_gpu_);
  if (memptrs_gpu_) (void)space_.unmap(memptrs_gpu_);
  if (helper_gpu_) (void)space_.unmap(helper_gpu_);
  ring_gpu_ = memptrs_gpu_ = helper_gpu_ = 0;
  current_table_ = 0;
  current_context_ = nullptr;
  context_programs_ = UniquePointer<ContextSwitchPrograms>();
  ring_ = adreno_cs::Ring();
  memptrs_ = adreno_cs::Memptrs();
  ring_memory_.release();
  memptrs_memory_.release();
  helper_memory_.release();
  space_.shutdown();
  queue_ = UniquePointer<JobQueue>();
  firmware_ = nullptr;
  state_ = State::Off;
}

void AdrenoA2xxGpu::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ == State::Off) return;
  // Only a running GPU has its clocks: an idle, suspended or lost one was halted when it got there and is not touched.
  if (state_ == State::Running) power_down_locked();
  fail_all_locked();
  release_memory();
}

// --- MMU, RPTR, idle ---

void AdrenoA2xxGpu::invalidate_tlb() {
  // Without its clocks (idle, suspended) the GPU is not written: the init that powers it up again invalidates the TLB (step 10).
  if (__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) w(reg::kMhMmuInvalidate, kMmuInvalidateAll | kMmuInvalidateTc);
}
uint32_t AdrenoA2xxGpu::read_rptr() { return r(reg::kCpRbRptr); }
bool AdrenoA2xxGpu::idle() { return (r(reg::kRbbmStatus) & kRbbmStatusGuiActive) == 0; }

// --- Submission ---

uint32_t AdrenoA2xxGpu::jobs_in_flight() const {
  kernel::ScopedMutex guard(mutex_);
  return queue_ ? queue_->count : 0;
}

void AdrenoA2xxGpu::emit_table_switch(adreno_cs::StreamWriter& writer, uint32_t table) {
  // 9, page-table switching: the MMU registers are protected, so protection is off around the writes (legacy microcode has none to turn off).
  const bool protection = firmware_->supports_protection();
  if (protection) writer.set_protected_mode(false);
  writer.wait_for_idle();
  writer.write_register(reg::kMhMmuPtBase, table);
  writer.write_register(reg::kMhMmuInvalidate, kMmuInvalidateAll | kMmuInvalidateTc);
  if (chip_.info().a20x) {
    // The VGT keeps stale translations: two dummy bin draws of three zero indices flush them.
    set_context_register(writer, reg::kPaSuScModeCntl, 0);
    set_draw_init_flags(writer, helper_gpu_);   // CP_SET_BIN_BASE_OFFSET on A20x
    for (uint32_t i = 0; i < 2; ++i)
      writer.packet(adreno_cs::op::kCpDrawIndxBin, {0u, kA20xDummyInitiator, 0u, 3u, helper_gpu_, kA20xDummyIndexBytes});
    writer.wait_for_idle();
  }
  writer.invalidate_state(kInvalidateStateAll);
  if (protection) writer.set_protected_mode(true);
}

void AdrenoA2xxGpu::emit_tlb_flush(adreno_cs::StreamWriter& writer) {
  // KGSL's A20x freeze fix: the switch sequence without the table write and the dummy draws.
  const bool protection = firmware_->supports_protection();
  if (protection) writer.set_protected_mode(false);
  writer.wait_for_idle();
  writer.write_register(reg::kMhMmuInvalidate, kMmuInvalidateAll | kMmuInvalidateTc);
  writer.invalidate_state(kInvalidateStateAll);
  if (protection) writer.set_protected_mode(true);
}

SwitchEnvironment AdrenoA2xxGpu::switch_environment() const {
  SwitchEnvironment e;
  e.protection = firmware_->supports_protection();
  e.scratch_address = helper_gpu_;
  e.context_id_address = memptrs_gpu_ + adreno_cs::kMemptrsContextId;
  return e;
}

GpuError AdrenoA2xxGpu::emit_job(const Job& job) {
  stream_.clear();
  adreno_cs::StreamWriter writer(Generation::A2xx, stream_);
  const ChipInfo& info = chip_.info();
  const SwitchEnvironment environment = switch_environment();
  // The context switch works on copies of the states, kept only once the stream is in the ring.
  AdrenoA2xxContext* const old_context = current_context_;
  const bool context_change = job.context != old_context;
  ContextSwitchState old_state = old_context ? old_context->state_ : ContextSwitchState();
  ContextSwitchState new_state = job.context ? job.context->state_ : ContextSwitchState();
  uint32_t switches_without_draw = switches_without_draw_;
  // The old context is saved in its own table, before the switch.
  if (context_change && old_context && !old_context->options_.preamble) {
    emit_context_save(writer, info, old_context->commands_, environment, old_context->options_.save_shaders, old_context->options_.preserve_gmem,
                      old_state, switches_without_draw);
  }
  const bool switching = job.table != current_table_;
  if (switching) emit_table_switch(writer, job.table);
  else if (info.a20x) emit_tlb_flush(writer);
  if (context_change && job.context && !job.context->options_.preamble) {
    emit_context_restore(writer, info, job.context->commands_, environment, job.context->id_, job.context->options_.bin_base_offset, new_state);
  }
  new_state.ran_since_save = new_state.ran_since_save || job.context != nullptr;
  for (uint32_t i = 0; i < job.count; ++i) {
    const CommandBuffer& buffer = job.buffers[i];
    // Context-restore buffers run only after a context switch; IB targets are reached from other IBs and never called here.
    if (buffer.kind == BufferKind::IbTarget || (buffer.kind == BufferKind::ContextRestore && !job.context_switched)) continue;
    writer.indirect_buffer(buffer.gpu_address, buffer.dwords);
    writer.filler();
  }
  const uint32_t sequence = static_cast<uint32_t>(job.fence);
  writer.write_register(reg::kCpScratchReg2, sequence);
  writer.wait_for_idle();
  writer.event_write(adreno_cs::event::kCacheFlushTs, false, fence_gpu_address(), sequence);
  writer.packet(adreno_cs::op::kCpInterrupt, {kCpInterruptRb});
  if (!writer.ok()) [[unlikely]] return GpuError::Stream;
  if (ring_.write_stream(Generation::A2xx, stream_.view(), *this, time_) != adreno_cs::RingStatus::Ok) [[unlikely]] return GpuError::RingFull;
  w(reg::kCpRbWptr, ring_.commit());
  if (switching) {
    current_table_ = job.table;
    __atomic_add_fetch(&table_switches_, 1u, __ATOMIC_RELAXED);
  }
  if (old_context) old_context->state_ = old_state;
  if (job.context) job.context->state_ = new_state;
  switches_without_draw_ = switches_without_draw;
  if (context_change) {
    current_context_ = job.context;
    __atomic_add_fetch(&context_switches_, 1u, __ATOMIC_RELAXED);
  }
  return GpuError::None;
}

GpuError AdrenoA2xxGpu::save_current_context_locked() {
  AdrenoA2xxContext* const context = current_context_;
  if (!context) return GpuError::None;
  if (context->options_.preamble) {
    current_context_ = nullptr;
    return GpuError::None;
  }
  stream_.clear();
  adreno_cs::StreamWriter writer(Generation::A2xx, stream_);
  ContextSwitchState state = context->state_;
  uint32_t switches_without_draw = switches_without_draw_;
  emit_context_save(writer, chip_.info(), context->commands_, switch_environment(), context->options_.save_shaders, context->options_.preserve_gmem,
                    state, switches_without_draw);
  if (!writer.ok()) [[unlikely]] return GpuError::Stream;
  if (ring_.write_stream(Generation::A2xx, stream_.view(), *this, time_) != adreno_cs::RingStatus::Ok) [[unlikely]] return GpuError::RingFull;
  w(reg::kCpRbWptr, ring_.commit());
  context->state_ = state;
  switches_without_draw_ = switches_without_draw;
  current_context_ = nullptr;
  __atomic_add_fetch(&context_switches_, 1u, __ATOMIC_RELAXED);
  return GpuError::None;
}

// --- Hardware contexts ---

AdrenoA2xxContext::~AdrenoA2xxContext() {
  if (space_ && gpustate_mapping_) (void)space_->unmap(gpustate_mapping_);
  if (space_ && gmem_gpu_) (void)space_->unmap(gmem_gpu_);
}

GpuError AdrenoA2xxGpu::create_context(const ContextOptions& options, UniquePointer<AdrenoA2xxContext>& out, AdrenoA2xxAddressSpace* space) {
  out = UniquePointer<AdrenoA2xxContext>();
  kernel::ScopedMutex guard(mutex_);
  if (state_ == State::Off || state_ == State::Lost) [[unlikely]] return GpuError::NotReady;
  if (space == &space_) space = nullptr;
  if (space) {
    const Optional<uint64_t> ring = space->ready() ? space->translate(ring_gpu_) : Optional<uint64_t>();
    if (!ring || *ring != ring_memory_.bus()) [[unlikely]] return GpuError::BadSpace;
  }
  const ChipInfo& info = chip_.info();
  if (!context_programs_) {
    UniquePointer<ContextSwitchPrograms> programs = UniquePointer<ContextSwitchPrograms>::make(allocator_, allocator_);
    if (!programs || programs->build() != isa::ProgramError::None) [[unlikely]] return GpuError::OutOfMemory;
    context_programs_ = static_cast<UniquePointer<ContextSwitchPrograms>&&>(programs);
  }
  UniquePointer<AdrenoA2xxContext> context = UniquePointer<AdrenoA2xxContext>::make(allocator_);
  if (!context) [[unlikely]] return GpuError::OutOfMemory;
  AdrenoA2xxContext& c = *context;
  c.gpu_ = this;
  c.options_ = options;
  c.layout_ = context_layout(info, options.shadow_writes);
  AdrenoA2xxAddressSpace& target = space ? *space : space_;
  // The state buffer's GPU address must be 8 KiB aligned: one page more is mapped, and the image starts on the aligned page.
  const uint32_t bytes = c.layout_.total_bytes + kPageBytes;
  if (!c.gpustate_.allocate(allocator_, bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return GpuError::OutOfMemory;
  if (target.map(c.gpustate_.bus(), c.gpustate_.size(), Access::ReadWrite, &c.gpustate_mapping_) != MapStatus::Done) [[unlikely]] return GpuError::MmuMap;
  c.space_ = &target;
  c.job_space_ = space;
  c.gpustate_gpu_ = (c.gpustate_mapping_ + kGpustateAlignment - 1) & ~(kGpustateAlignment - 1);
  c.gpustate_view_ = c.gpustate_.view().subview(c.gpustate_gpu_ - c.gpustate_mapping_, c.layout_.total_bytes);
  c.gpustate_view_.fill(0);
  if (options.preserve_gmem) {
    const Optional<GmemShadowSize> size = gmem_shadow_size(info.gmem_bytes);
    if (!size) [[unlikely]] return GpuError::OutOfMemory;
    if (!c.gmem_.allocate(allocator_, size->bytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return GpuError::OutOfMemory;
    c.gmem_.view().fill(0);
    if (target.map(c.gmem_.bus(), c.gmem_.size(), Access::ReadWrite, &c.gmem_gpu_) != MapStatus::Done) [[unlikely]] return GpuError::MmuMap;
  }
  ContextBuildOptions build;
  build.gmem_shadow_address = c.gmem_gpu_;
  switch (build_context_commands(allocator_, info, c.layout_, c.gpustate_gpu_, c.gpustate_view_, *context_programs_, build, c.commands_)) {
    case ContextBuildError::None: break;
    case ContextBuildError::OutOfMemory: return GpuError::OutOfMemory;
    default: return GpuError::Stream;
  }
  c.id_ = ++next_context_id_;
  out = static_cast<UniquePointer<AdrenoA2xxContext>&&>(context);
  return GpuError::None;
}

GpuError AdrenoA2xxGpu::release_context(AdrenoA2xxContext& context, uint64_t timeout_us) {
  if (context.gpu_ != this) [[unlikely]] return GpuError::BadContext;
  uint64_t last = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    if (queue_) {
      for (uint32_t i = 0; i < queue_->count; ++i) {
        const Job& job = queue_->jobs[(queue_->head + i) % kMaxJobsInFlight];
        if (job.context == &context) last = job.fence;
      }
    }
  }
  if (last != 0 && wait(last, timeout_us) == driver::FenceStatus::TimedOut) [[unlikely]] return GpuError::Busy;
  kernel::ScopedMutex guard(mutex_);
  // Nothing is saved: the context goes away. The CP only has to stop naming it as the owner of its state.
  if (current_context_ == &context) current_context_ = nullptr;
  return GpuError::None;
}

uint32_t AdrenoA2xxGpu::current_context_id() const {
  kernel::ScopedMutex guard(mutex_);
  return current_context_ ? current_context_->id_ : 0;
}

GpuError AdrenoA2xxGpu::submit(ArrayView<const CommandBuffer> buffers, bool context_switched, uint64_t* fence_out, AdrenoA2xxAddressSpace* space,
                               AdrenoA2xxContext* context) {
  kernel::ScopedMutex guard(mutex_);
  if (state_ == State::Suspended) [[unlikely]] return GpuError::Suspended;
  if (state_ != State::Running && state_ != State::Idle) [[unlikely]] return GpuError::NotReady;
  if (buffers.size() > kMaxBuffersPerJob) [[unlikely]] return GpuError::TooManyBuffers;
  for (const CommandBuffer& buffer : buffers)
    if (buffer.dwords == 0 || (buffer.gpu_address & 3) != 0 || !in_window(buffer.gpu_address)) [[unlikely]] return GpuError::Stream;
  if (space == &space_) space = nullptr;
  // A per-process space must carry this GPU's ring: create_space() mapped it at the shared address.
  if (space) {
    const Optional<uint64_t> ring = space->ready() ? space->translate(ring_gpu_) : Optional<uint64_t>();
    if (!ring || *ring != ring_memory_.bus()) [[unlikely]] return GpuError::BadSpace;
  }
  if (context && (context->gpu_ != this || context->job_space_ != space)) [[unlikely]] return GpuError::BadContext;
  if (queue_->count == kMaxJobsInFlight) [[unlikely]] return GpuError::QueueFull;
  if (state_ == State::Idle) {
    const GpuError error = power_up_locked();
    if (error != GpuError::None) [[unlikely]] return error;
  }
  Job& job = queue_->jobs[(queue_->head + queue_->count) % kMaxJobsInFlight];
  // Every fence is created under this mutex, so the next one is known before the stream is built; it is created only once the stream is in the ring, so
  // a refused job consumes no number.
  job.fence = timeline_.last_created() + 1;
  job.count = static_cast<uint32_t>(buffers.size());
  job.context_switched = context_switched;
  job.context = context;
  job.space = space;
  job.table = space ? space->table().base() : space_.table().base();
  for (uint32_t i = 0; i < job.count; ++i) job.buffers[i] = buffers[i];
  const GpuError error = emit_job(job);
  if (error != GpuError::None) [[unlikely]] return error;
  const uint64_t fence = timeline_.create();
  (void)fence;   // (== job.fence: creation is serialised by mutex_)
  ++queue_->count;
  last_activity_us_ = time_.now_us();
  if (fence_out) *fence_out = job.fence;
  return GpuError::None;
}

uint64_t AdrenoA2xxGpu::completed_fence_locked() {
  const uint64_t last = timeline_.last_signalled();
  if (!memptrs_.valid()) return last;
  memptrs_.invalidate();
  const uint32_t delta = memptrs_.fence() - static_cast<uint32_t>(last);
  if (static_cast<int32_t>(delta) <= 0) return last;
  const uint64_t candidate = last + delta;
  // A value past every fence created is not one the CP wrote for us (a reset cleared memptrs, or the memory is garbage).
  return candidate <= timeline_.last_created() ? candidate : last;
}

void AdrenoA2xxGpu::retire_locked(uint64_t completed, bool failed_first) {
  if (!queue_) return;
  bool first = true;
  while (queue_->count != 0) {
    const Job& job = queue_->jobs[queue_->head];
    if (job.fence > completed) break;
    timeline_.signal(job.fence, failed_first && first);
    first = false;
    last_activity_us_ = time_.now_us();
    queue_->head = (queue_->head + 1) % kMaxJobsInFlight;
    --queue_->count;
  }
}

void AdrenoA2xxGpu::process_completions() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ != State::Running && state_ != State::Suspended) return;
  const uint64_t completed = completed_fence_locked();
  retire_locked(completed, false);
}

void AdrenoA2xxGpu::fail_all_locked() {
  if (!queue_) return;
  while (queue_->count != 0) {
    timeline_.signal(queue_->jobs[queue_->head].fence, true);
    queue_->head = (queue_->head + 1) % kMaxJobsInFlight;
    --queue_->count;
  }
}

driver::FenceStatus AdrenoA2xxGpu::wait(uint64_t fence, uint64_t timeout_us) {
  const uint64_t start = time_.now_us();
  for (;;) {
    if (timeline_.finished(fence)) return timeline_.wait(fence, 0);
    if (!interrupt_attached_) (void)handle_interrupt();
    if (!work_ || !work_->pump()) process_completions();
    if (timeline_.finished(fence)) return timeline_.wait(fence, 0);
    const uint64_t now = time_.now_us();
    bool check = false;
    {
      kernel::ScopedMutex guard(mutex_);
      if (state_ == State::Off || state_ == State::Lost) {
        // A lost GPU failed every job; a fence never created never comes.
        return fence <= timeline_.last_signalled() ? timeline_.wait(fence, 0) : driver::FenceStatus::Failed;
      }
      check = now - last_check_us_ >= kHangCheckPeriodUs;
    }
    if (check) (void)hang_check();
    if (now - start >= timeout_us) return timeline_.wait(fence, 0);
    time_.delay_us(100);
  }
}

// --- Housekeeping and runtime idle ---

void AdrenoA2xxGpu::poll() {
  if (!interrupt_attached_) (void)handle_interrupt();
  if (!work_ || !work_->pump()) process_completions();
  bool check = false;
  {
    kernel::ScopedMutex guard(mutex_);
    if (state_ != State::Running) return;
    check = time_.now_us() - last_check_us_ >= kHangCheckPeriodUs;
  }
  if (check) (void)hang_check();
  kernel::ScopedMutex guard(mutex_);
  idle_check_locked(time_.now_us());
}

void AdrenoA2xxGpu::idle_check_locked(uint64_t now) {
  if (state_ != State::Running || queue_->count != 0 || now - last_activity_us_ < kAutosuspendUs || fatal_error_seen()) return;
  // Every job retired, but the CP may still be finishing the tail of the last one (CP_INTERRUPT after the fence): power down only once the ring is
  // drained and the GPU idle; otherwise look again next time.
  if (read_rptr() != ring_.committed() || !idle()) return;
  // The context's state goes with the clocks: save it first, and power down once that has run (a later look).
  if (current_context_) {
    if (save_current_context_locked() != GpuError::None) [[unlikely]] current_context_ = nullptr;
    return;
  }
  power_down_locked();
  if (power_) power_->power_off();
  state_ = State::Idle;
  __atomic_add_fetch(&idle_downs_, 1u, __ATOMIC_RELAXED);
}

GpuError AdrenoA2xxGpu::power_up_locked() {
  if (power_ && !power_->power_on()) [[unlikely]] return GpuError::Power;
  GpuError error = hardware_init();
  if (error == GpuError::None) error = start_cp();
  if (error != GpuError::None) [[unlikely]] {
    power_down_locked();
    if (power_) power_->power_off();
    state_ = State::Lost;
    return error;
  }
  memptrs_.set_fence(static_cast<uint32_t>(timeline_.last_signalled()));
  memptrs_.clean();
  last_fence_seen_ = static_cast<uint32_t>(timeline_.last_signalled());
  retries_ = 0;
  state_ = State::Running;
  last_check_us_ = last_activity_us_ = time_.now_us();
  return GpuError::None;
}

bool AdrenoA2xxGpu::idle_off() const {
  kernel::ScopedMutex guard(mutex_);
  return state_ == State::Idle;
}

bool AdrenoA2xxGpu::suspended() const {
  kernel::ScopedMutex guard(mutex_);
  return state_ == State::Suspended;
}

// --- Per-process address spaces ---

GpuError AdrenoA2xxGpu::create_space(UniquePointer<AdrenoA2xxAddressSpace>& out) {
  out = UniquePointer<AdrenoA2xxAddressSpace>();
  kernel::ScopedMutex guard(mutex_);
  if (state_ == State::Off || state_ == State::Lost) [[unlikely]] return GpuError::NotReady;
  UniquePointer<AdrenoA2xxAddressSpace> space = UniquePointer<AdrenoA2xxAddressSpace>::make(allocator_);
  if (!space || !space->initialize(allocator_, this)) [[unlikely]] return GpuError::OutOfMemory;
  // The CP reads the ring and writes the fence through whichever table is current, and the A20x switch draws read the helper page.
  const MapStatus ring = space->map_at(ring_gpu_, ring_memory_.bus(), adreno_cs::kRingBytes, Access::Read);
  const MapStatus memptrs = ring == MapStatus::Done ? space->map_at(memptrs_gpu_, memptrs_memory_.bus(), adreno_cs::kMemptrsBytes, Access::ReadWrite)
                                                    : ring;
  const MapStatus helper = memptrs == MapStatus::Done ? space->map_at(helper_gpu_, helper_memory_.bus(), kHelperBytes, Access::Read) : memptrs;
  if (helper != MapStatus::Done) [[unlikely]] return helper == MapStatus::OutOfMemory ? GpuError::OutOfMemory : GpuError::MmuMap;
  out = static_cast<UniquePointer<AdrenoA2xxAddressSpace>&&>(space);
  return GpuError::None;
}

GpuError AdrenoA2xxGpu::release_space(AdrenoA2xxAddressSpace& space, uint64_t timeout_us) {
  if (&space == &space_) [[unlikely]] return GpuError::BadSpace;
  uint64_t last = 0;
  {
    kernel::ScopedMutex guard(mutex_);
    if (queue_) {
      for (uint32_t i = 0; i < queue_->count; ++i) {
        const Job& job = queue_->jobs[(queue_->head + i) % kMaxJobsInFlight];
        if (job.space == &space) last = job.fence;
      }
    }
  }
  if (last != 0 && wait(last, timeout_us) == driver::FenceStatus::TimedOut) [[unlikely]] return GpuError::Busy;
  kernel::ScopedMutex guard(mutex_);
  if (current_table_ != space.table().base() || state_ != State::Running) return GpuError::None;   // not in use (an init resets it to the shared one)
  // The CP still points at the table. With the GPU idle the switch back can be done by MMIO (9).
  if (adreno_cs::wait_idle(*this, ring_.committed(), *this, time_, kIdleWaitUs) != adreno_cs::IdleStatus::Idle) [[unlikely]] return GpuError::Busy;
  w(reg::kMhMmuPtBase, space_.table().base());
  w(reg::kMhMmuInvalidate, kMmuInvalidateAll | kMmuInvalidateTc);
  current_table_ = space_.table().base();
  return GpuError::None;
}

uint32_t AdrenoA2xxGpu::current_table() const {
  kernel::ScopedMutex guard(mutex_);
  return current_table_;
}

bool AdrenoA2xxGpu::copy_last_snapshot(AdrenoA2xxSnapshot& out) const {
  kernel::ScopedMutex guard(mutex_);
  if (!snapshot_.taken()) return false;
  return out.copy_from(snapshot_);
}

// --- Interrupts ---

bool AdrenoA2xxGpu::handle_mh() {
  const uint32_t status = r(reg::kMhInterruptStatus);
  const uint32_t handled = status & kMhIntEnabled;
  if (handled & (kMhIntAxiReadError | kMhIntAxiWriteError)) {
    bump(irq_.counts.axi_errors);
    put(irq_.counts.last_axi_error, r(kMhAxiError));
    w(kMhDebugCtrl, kMhDebugVirtualAddress);
    put(irq_.counts.last_axi_virtual, r(kMhDebugData));
    w(kMhDebugCtrl, kMhDebugPhysicalAddress);
    put(irq_.counts.last_axi_physical, r(kMhDebugData));
  }
  if (handled & kMhIntMmuPageFault) {
    bump(irq_.counts.page_faults);
    put(irq_.counts.last_page_fault, r(reg::kMhMmuPageFault));
  }
  if (handled) w(reg::kMhInterruptClear, handled);
  return handled != 0;
}

bool AdrenoA2xxGpu::handle_cp(uint32_t master) {
  // CP_INT_STATUS may read 0 for a moment while MASTER_INT_SIGNAL.CP is set: read both again, up to 10 times.
  uint32_t status = r(reg::kCpIntStatus);
  for (uint32_t i = 0; status == 0 && (master & kMasterIntCp) != 0 && i < kCpIntStatusRereads; ++i) {
    master = r(reg::kMasterIntSignal);
    status = r(reg::kCpIntStatus);
  }
  if (status == 0) {
    // Nothing acknowledged: the interrupt comes again, and the hang check looks at progress meanwhile.
    bump(irq_.counts.cp_empty_status);
    return false;
  }
  if (status & kCpIntFatal) {
    bump(irq_.counts.cp_fatal);
    put(irq_.counts.last_cp_fatal, status);
    // KGSL stops taking interrupts so that a broken stream does not storm; the hang check recovers.
    __atomic_store_n(&fatal_, true, __ATOMIC_RELEASE);
    mask_interrupts();
  }
  const uint32_t known = status & kCpIntEnabled;
  if (known) w(reg::kCpIntAck, known);
  return true;
}

bool AdrenoA2xxGpu::handle_rbbm() {
  const uint32_t status = r(reg::kRbbmIntStatus);
  if (status & kRbbmIntRdErr) {
    const uint32_t value = r(reg::kRbbmReadError);
    const ReadError e = decode_read_error(value);
    // A host read of CP_INT_STATUS (the read in handle_cp) is the common, harmless case; anything else is a driver bug.
    if (!(e.valid && e.from_cpu && e.dword == reg::kCpIntStatus)) {
      bump(irq_.counts.read_errors);
      put(irq_.counts.last_read_error, value);
    }
  }
  if (status) w(reg::kRbbmIntAck, status);
  return status != 0;
}

bool AdrenoA2xxGpu::handle_interrupt() {
  if (!__atomic_load_n(&powered_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t master = r(reg::kMasterIntSignal);
  if ((master & (kMasterIntMh | kMasterIntCp | kMasterIntRbbm)) == 0) return false;   // not this GPU's (or nothing pending)
  if (master & kMasterIntMh) (void)handle_mh();
  if (master & kMasterIntCp) (void)handle_cp(master);
  if (master & kMasterIntRbbm) (void)handle_rbbm();
  bump(irq_.counts.interrupts);
  if (work_) work_->signal();
  return true;
}

InterruptCounts AdrenoA2xxGpu::interrupt_counts() const {
  InterruptCounts c;
  const InterruptCounts& s = irq_.counts;
  c.interrupts = get(s.interrupts);
  c.page_faults = get(s.page_faults);
  c.axi_errors = get(s.axi_errors);
  c.cp_fatal = get(s.cp_fatal);
  c.cp_empty_status = get(s.cp_empty_status);
  c.read_errors = get(s.read_errors);
  c.last_page_fault = get(s.last_page_fault);
  c.last_axi_error = get(s.last_axi_error);
  c.last_axi_virtual = get(s.last_axi_virtual);
  c.last_axi_physical = get(s.last_axi_physical);
  c.last_cp_fatal = get(s.last_cp_fatal);
  c.last_read_error = get(s.last_read_error);
  return c;
}

// --- Hang check and recovery ---

HangVerdict AdrenoA2xxGpu::hang_check() {
  bool hung = false;
  {
    kernel::ScopedMutex guard(mutex_);
    last_check_us_ = time_.now_us();
    if (state_ != State::Running) return HangVerdict::Idle;
    // Completions whose interrupt was lost.
    retire_locked(completed_fence_locked(), false);
    if (queue_->count == 0) {
      retries_ = 0;
      return HangVerdict::Idle;
    }
    memptrs_.invalidate();
    const uint32_t fence = memptrs_.fence();
    if (fence != last_fence_seen_ && !fatal_error_seen()) {
      last_fence_seen_ = fence;
      retries_ = 0;
      return HangVerdict::Progressing;
    }
    // No fence progress: do the indirect-buffer pointers move?
    const uint32_t sample[4] = {r(reg::kCpIb1Base), r(reg::kCpIb1Bufsz), r(reg::kCpIb2Base), r(reg::kCpIb2Bufsz)};
    bool moved = false;
    for (uint32_t i = 0; i < 4; ++i) {
      moved |= sample[i] != ib_sample_[i];
      ib_sample_[i] = sample[i];
    }
    if (moved && retries_ < kHangRetries && !fatal_error_seen()) {
      ++retries_;
      return HangVerdict::Progressing;
    }
    hung = true;
  }
  if (hung) (void)recover();
  return HangVerdict::Hung;
}

bool AdrenoA2xxGpu::recover() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ != State::Running) return false;
  ++recoveries_;
  // Log the scratch registers and where the CP was.
  for (uint32_t i = 0; i < 8; ++i) hang_.scratch[i] = r(reg::kCpScratchReg0 + i);
  hang_.ib[0] = r(reg::kCpIb1Base);
  hang_.ib[1] = r(reg::kCpIb1Bufsz);
  hang_.ib[2] = r(reg::kCpIb2Base);
  hang_.ib[3] = r(reg::kCpIb2Bufsz);
  hang_.rptr = r(reg::kCpRbRptr);
  hang_.wptr = ring_.committed();
  // The register dump, with the GPU hung (so the instruction store too), before the reset clears what it shows. Running out of memory only
  // shortens it.
  (void)snapshot_.capture(registers_, chip_.info(), true);
  // Finish what did complete, then fail the oldest job: the one the CP is stuck in.
  retire_locked(completed_fence_locked(), false);
  hang_.failed_fence = 0;
  if (queue_->count != 0) {
    hang_.failed_fence = queue_->jobs[queue_->head].fence;
    retire_locked(hang_.failed_fence, true);
  }
  // Soft reset (1, read back, 0), then the full init.
  w(reg::kRbbmSoftReset, kSoftResetRecovery);
  (void)r(reg::kRbbmSoftReset);
  w(reg::kRbbmSoftReset, 0);
  GpuError error = hardware_init();
  if (error == GpuError::None) error = start_cp();
  if (error != GpuError::None) [[unlikely]] {
    power_down_locked();
    fail_all_locked();
    state_ = State::Lost;
    return false;
  }
  // Init cleared memptrs: the fence word starts at the last signalled job, so later completions widen correctly.
  memptrs_.set_fence(static_cast<uint32_t>(timeline_.last_signalled()));
  memptrs_.clean();
  last_fence_seen_ = static_cast<uint32_t>(timeline_.last_signalled());
  retries_ = 0;
  for (uint32_t& s : ib_sample_) s = 0;
  // The later jobs again, in order.
  for (uint32_t i = 0; i < queue_->count; ++i) {
    const Job& job = queue_->jobs[(queue_->head + i) % kMaxJobsInFlight];
    if (emit_job(job) != GpuError::None) [[unlikely]] {
      fail_all_locked();
      break;
    }
  }
  return true;
}

// --- Power ---

GpuError AdrenoA2xxGpu::suspend() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (state_ == State::Suspended) return GpuError::None;
    if (state_ == State::Idle) {
      // Already halted and without its clocks: nothing to wait for or to stop.
      state_ = State::Suspended;
      return GpuError::None;
    }
    if (state_ != State::Running) [[unlikely]] return GpuError::NotReady;
  }
  const uint64_t last = timeline_.last_created();
  if (last != 0 && wait(last, kIdleWaitUs) == driver::FenceStatus::TimedOut) [[unlikely]] {
    // Did not finish: recover so that nothing is left running, then fail what is left.
    (void)recover();
  }
  kernel::ScopedMutex guard(mutex_);
  if (state_ != State::Running) [[unlikely]] return GpuError::NotReady;
  // The current context's state is saved before the clocks go (an unsaved one is lost: resume restores from its images).
  if (current_context_ && save_current_context_locked() == GpuError::None) {
    (void)adreno_cs::wait_idle(*this, ring_.committed(), *this, time_, kIdleWaitUs);
  }
  current_context_ = nullptr;
  fail_all_locked();
  power_down_locked();
  state_ = State::Suspended;
  return GpuError::None;
}

GpuError AdrenoA2xxGpu::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (state_ == State::Running) return GpuError::None;
  if (state_ != State::Suspended) [[unlikely]] return GpuError::NotReady;
  GpuError error = hardware_init();
  if (error == GpuError::None) error = start_cp();
  if (error != GpuError::None) [[unlikely]] {
    power_down_locked();
    state_ = State::Lost;
    return error;
  }
  memptrs_.set_fence(static_cast<uint32_t>(timeline_.last_signalled()));
  memptrs_.clean();
  last_fence_seen_ = static_cast<uint32_t>(timeline_.last_signalled());
  state_ = State::Running;
  last_check_us_ = time_.now_us();
  return GpuError::None;
}

}  // namespace hardware::adreno_a2xx
