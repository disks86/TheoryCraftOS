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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcDump.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

constexpr uint32_t kAllEvents = (uint32_t{1} << kEventCount) - 1;
// Copies larger than half the area are refused: the ring and the flop-reset buffers live in the other half, and a wait for space that can
// never come would only time out.
constexpr uint32_t kMaxCopyBytes = VivGcCommandArea::kBytes / 2;
// A VG job's block around the user's stream: the TLB flush before it, the completion event and the END after it (8 bytes each).
constexpr uint32_t kVgHeadWords = 2, kVgTailWords = 4;

}  // namespace

const char* submit_status_name(SubmitStatus status) {
  switch (status) {
    case SubmitStatus::Done: return "submitted";
    case SubmitStatus::Stopped: return "core stopped";
    case SubmitStatus::Suspended: return "core suspended";
    case SubmitStatus::BadStream: return "bad command stream";
    case SubmitStatus::BadPipe: return "core has no such pipe";
    case SubmitStatus::Busy: return "no event, ring slot or command space in time";
    case SubmitStatus::PowerFailed: return "power-up failed";
    case SubmitStatus::HardwareError: return "MMU restore or ring start failed";
    case SubmitStatus::BadPerfRequest: return "bad performance-counter request";
  }
  return "unknown";
}

const char* start_status_name(StartStatus status) {
  switch (status) {
    case StartStatus::Done: return "running";
    case StartStatus::BadConfig: return "missing services";
    case StartStatus::PowerFailed: return "power-up failed";
    case StartStatus::NoGpu: return "no GPU answered";
    case StartStatus::Unsupported: return "VG core with FE2.0 and MMUv2: not driven";
    case StartStatus::ResetFailed: return "soft reset failed";
    case StartStatus::OutOfMemory: return "out of memory";
    case StartStatus::NoAddressSpace: return "command area outside the GPU's reach";
    case StartStatus::NoWaitLinkFe: return "multi-channel FE core: not driven";
  }
  return "unknown";
}

// --- start and stop ----------------------------------------------------------------------------------------------------------------------

StartStatus VivGcGpu::start(const VivGcGpuConfig& config) {
  if (!config.allocator || !config.time || !config.registers || config.freq_scale > VivGcHardware::kMaxFreqScale) [[unlikely]]
    return StartStatus::BadConfig;
  kernel::ScopedMutex guard(mutex_);
  if (started_) [[unlikely]] return StartStatus::BadConfig;
  config_ = config;
  allocator_ = config.allocator;
  time_ = config.time;
  registers_ = config.registers;
  freq_scale_ = config.freq_scale;
  lost_ = false;
  suspended_ = false;
  runtime_suspended_ = false;
  running_ = false;
  completed_ = 0;
  events_used_ = 0;
  job_head_ = job_count_ = 0;
  fe20_busy_ = false;
  vg_started_ = 0;
  statistics_ = VivGcStatistics{};

  auto fail = [&](StartStatus status) {
    tear_down();
    status_ = start_status_name(status);
    return status;
  };
  if (!power_up_locked()) [[unlikely]] {
    status_ = start_status_name(StartStatus::PowerFailed);
    return StartStatus::PowerFailed;
  }
  const IdentifyStatus identified = identify(*registers_, identity_);
  if (identified == IdentifyStatus::NoGpu) [[unlikely]] return fail(StartStatus::NoGpu);
  const bool vg = VivGcVgCore::has_fe20(identity_);
  // Section 13: the VG core is programmed through the MMUv1 table registers; no source shows a VG core with MMUv2.
  if (vg && identity_.mmu != MmuVersion::V1) [[unlikely]] return fail(StartStatus::Unsupported);
  event_pool_ = vg ? kAllEvents & ~(uint32_t{1} << kVgStopEvent) : kAllEvents;
  // Section 10 "Other front ends": an MCFE core has no WAIT/LINK FE, so the kernel ring below cannot run on it.
  if (identity_.has(kMinor10_Mcfe)) [[unlikely]] return fail(StartStatus::NoWaitLinkFe);
  has_async_blt_ = identity_.has(kMinor10_AsyncBlt);
  hardware_ = UniquePointer<VivGcHardware>::make(*allocator_, *registers_, identity_, *time_);
  if (!hardware_) [[unlikely]] return fail(StartStatus::OutOfMemory);
  if (vg) {
    vg_ = UniquePointer<VivGcVgCore>::make(*allocator_, *hardware_, *time_);
    if (!vg_) [[unlikely]] return fail(StartStatus::OutOfMemory);
  }

  // Memory: the command area, the linear window it decides, the bad page and the address space (section 9).
  if (!area_.initialize(*allocator_)) [[unlikely]] return fail(StartStatus::OutOfMemory);
  const LinearWindow window = choose_linear_window(identity_, area_.physical_base());
  memory_base_ = static_cast<uint32_t>(window.memory_base);
  if (window.disable_fast_clear) {
    identity_.fast_clear_disabled_by_window = true;
    identity_.clear(kFeatures_FastClear);
    identity_.view.features.clear(MesaFeature::FastClear);
  }
  if (!bad_page_.initialize(*allocator_)) [[unlikely]] return fail(StartStatus::OutOfMemory);
  space_ = UniquePointer<VivGcAddressSpace>::make(*allocator_, *allocator_, identity_.mmu);
  if (!space_ || !space_->initialize(bad_page_.physical(), memory_base_)) [[unlikely]] return fail(StartStatus::OutOfMemory);
  if (identity_.mmu == MmuVersion::V2) {
    const MapStatus mapped =
        space_->map_kernel_at(VivGcAddressSpace::kCommandAreaAddress, area_.physical_base(), VivGcCommandArea::kBytes, false);
    if (mapped == MapStatus::OutOfMemory) [[unlikely]] return fail(StartStatus::OutOfMemory);
    if (mapped != MapStatus::Done) [[unlikely]] return fail(StartStatus::NoAddressSpace);
    area_.set_gpu_base(VivGcAddressSpace::kCommandAreaAddress);
    if (identity_.security == SecurityMode::KernelSecure) {
      if (!pta_.initialize(*allocator_)) [[unlikely]] return fail(StartStatus::OutOfMemory);
      const Optional<uint32_t> index = pta_.allocate_index();
      if (!index) [[unlikely]] return fail(StartStatus::OutOfMemory);
      pta_index_ = *index;
    }
  } else {
    // MMUv1: the FE reaches the area through the linear window, which covers 2 GiB above memory_base.
    const uint64_t offset = area_.physical_base() - memory_base_;
    if (area_.physical_base() < memory_base_ || offset > VivGcAddressSpace::kMmuv1Base - VivGcCommandArea::kBytes) [[unlikely]]
      return fail(StartStatus::NoAddressSpace);
    // FE20 starts only at 64-byte aligned addresses (section 13); the area's blocks are 4 KiB granules from its base.
    if (vg && (offset & (fe20::kBufferAlignment - 1)) != 0) [[unlikely]] return fail(StartStatus::NoAddressSpace);
    area_.set_gpu_base(static_cast<uint32_t>(offset));
  }
  if (!vg && !build_ring_locked()) [[unlikely]] return fail(StartStatus::OutOfMemory);

  // Section 7 (section 13 for the VG core): reset, clock, initialisation.
  if (!(vg ? vg_->soft_reset() : hardware_->soft_reset(freq_scale_))) [[unlikely]] return fail(StartStatus::ResetFailed);
  if (!apply_clock_locked(freq_scale_)) [[unlikely]] return fail(StartStatus::PowerFailed);
  initialize_hardware_locked();

  // Interrupts last: from here the routine may run.
  __atomic_add_fetch(&session_, 1u, __ATOMIC_ACQ_REL);
  started_ = true;
  line_attached_ = config.interrupts && config.has_interrupt &&
                   config.interrupts->attach(config.interrupt, config.interrupt_level, config.interrupt_active_high, &VivGcGpu::on_interrupt, this, config.name);
  (void)work_.start(config.name, &VivGcGpu::on_work, this);   // false: pumped from poll()
  idle_since_us_ = time_->now_us();
  status_ = line_attached_ ? "running" : "running (polled)";
  return StartStatus::Done;
}

bool VivGcGpu::build_ring_locked() {
  const Optional<VivGcCommandArea::Block> ring_block = area_.allocate(VivGcRing::kBytes);
  if (!ring_block) [[unlikely]] return false;
  ring_block_ = *ring_block;
  has_flop_block_ = false;
  if (identity_.needs_ppu_flop_reset) {
    const Optional<VivGcCommandArea::Block> flop = area_.allocate(VivGcFlopReset::kBytes);
    if (!flop || !flop_reset_.prepare(area_.view(*flop), area_.gpu_address(*flop))) [[unlikely]] return false;
    flop_block_ = *flop;
    has_flop_block_ = true;
  }
  ring_ = UniquePointer<VivGcRing>::make(*allocator_, area_.words(ring_block_), area_.gpu_address(ring_block_), identity_, config_.ring_options);
  return ring_.get() != nullptr;
}

void VivGcGpu::stop() {
  {
    kernel::ScopedMutex guard(mutex_);
    if (!started_) {
      tear_down();
      return;
    }
    stopping_ = true;
  }
  if (line_attached_) {
    config_.interrupts->detach(config_.interrupt, &VivGcGpu::on_interrupt, this);
    line_attached_ = false;
  }
  work_.stop();
  kernel::ScopedMutex guard(mutex_);
  const bool fe20_was_busy = fe20_busy_;
  fail_all_locked();
  if (running_ && powered()) {
    if (!vg_) {
      (void)ring_->stop(*hardware_);
    } else if (fe20_was_busy) {
      (void)vg_->soft_reset();   // FE20 has no stop of its own: a job still running is cut off by the reset
    }
  }
  running_ = false;
  tear_down();
  started_ = false;
  stopping_ = false;
  status_ = "stopped";
}

void VivGcGpu::tear_down() {
  running_ = false;
  fe20_busy_ = false;
  vg_started_ = 0;
  ring_.reset();
  if (space_) {
    space_->shutdown();
    space_.reset();
  }
  pta_.shutdown();
  bad_page_.shutdown();
  area_.shutdown();
  has_flop_block_ = false;
  dump_.reset();
  if (powered()) power_down_locked();
  vg_.reset();
  hardware_.reset();
}

// --- power -------------------------------------------------------------------------------------------------------------------------------

void VivGcGpu::initialize_hardware_locked() {
  hardware_->initialize();
  if (has_async_blt_) (void)async_blt_.initialize(*hardware_);   // (Done: the feature was checked)
}

bool VivGcGpu::power_up_locked() {
  if (config_.power && config_.power->power_up() != driver::ResourceStatus::Ok) [[unlikely]] return false;
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  return true;
}

void VivGcGpu::power_down_locked() {
  // The interrupt routine stops touching the registers first.
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  if (config_.power) config_.power->power_down();
}

bool VivGcGpu::apply_clock_locked(uint32_t step) {
  if (step > VivGcHardware::kMaxFreqScale) [[unlikely]] return false;
  if (identity_.has(kMinor2_DynamicFrequencyScaling)) {
    // The SoC clocks; one the platform cannot set stays as the firmware left it (VivGcPower names it in its note).
    if (config_.power) {
      const driver::ResourceStatus status = config_.power->set_scaled_rates(step);
      if (status != driver::ResourceStatus::Ok && status != driver::ResourceStatus::Unsupported) [[unlikely]] return false;
    }
  } else if (!hardware_->set_internal_clock(step)) [[unlikely]] {
    return false;
  }
  const uint64_t base = config_.power ? config_.power->base_rate_core() : 0;
  wait_cycles_ = VivGcHardware::fe_wait_cycles(base, step);
  if (ring_) ring_->set_wait_cycles(wait_cycles_);
  freq_scale_ = step;
  return true;
}

bool VivGcGpu::set_freq_scale(uint32_t step) {
  if (step > VivGcHardware::kMaxFreqScale) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !powered()) {
    // Applied at the next power-up.
    freq_scale_ = step;
    return true;
  }
  const uint32_t old = freq_scale_;
  if (!apply_clock_locked(step)) [[unlikely]] {
    (void)apply_clock_locked(old);
    return false;
  }
  return true;
}

bool VivGcGpu::units_idle_but_fe_mc() {
  const uint32_t mask = identity_.idle_mask & ~(reg::kHiIdleState_Fe.mask() | reg::kHiIdleState_Mc.mask());
  return (hardware_->read(reg::kHiIdleState) & mask) == mask;
}

bool VivGcGpu::runtime_suspend_locked() {
  if (job_count_ != 0 || runtime_suspended_) return job_count_ == 0;
  if (running_) {
    if (!units_idle_but_fe_mc()) return false;
    if (vg_) {
      // Every job completed; FE20 stopped at its END once HI_IDLE_STATE reports the FE idle (its stop interrupt may still be on its way).
      if ((hardware_->read(reg::kHiIdleState) & reg::kHiIdleState_Fe.mask()) == 0) return false;
      fe20_busy_ = false;
    } else if (!ring_->stop(*hardware_)) [[unlikely]] {
      return false;   // the FE did not go idle within 100 ms: stay powered
    }
    running_ = false;
  }
  power_down_locked();
  runtime_suspended_ = true;
  ++statistics_.runtime_suspends;
  return true;
}

bool VivGcGpu::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return false;
  if (suspended_) return true;
  process_locked();
  if (job_count_ != 0) return false;
  if (!runtime_suspend_locked()) return false;
  suspended_ = true;
  status_ = "suspended";
  return true;
}

bool VivGcGpu::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) [[unlikely]] return false;
  if (!suspended_) return true;
  suspended_ = false;
  if (!power_up_locked()) [[unlikely]] {
    status_ = "resume: power-up failed";
    return false;
  }
  runtime_suspended_ = false;
  ++statistics_.runtime_resumes;
  if (!apply_clock_locked(freq_scale_)) [[unlikely]] {
    power_down_locked();
    runtime_suspended_ = true;
    status_ = "resume: clock setting failed";
    return false;
  }
  initialize_hardware_locked();
  idle_since_us_ = time_->now_us();
  status_ = line_attached_ ? "running" : "running (polled)";
  return true;
}

void VivGcGpu::set_runtime_pm(bool enabled) {
  kernel::ScopedMutex guard(mutex_);
  runtime_pm_ = enabled;
  idle_since_us_ = time_ ? time_->now_us() : 0;
}

// --- MMU and ring ------------------------------------------------------------------------------------------------------------------------

bool VivGcGpu::ensure_running_locked() {
  if (running_) return true;
  if (vg_) {
    // Section 13: the VG core's MMU is the MMUv1 table (with the linear window the area is reached through); the TLB flush is at the head of
    // every job.
    const uint64_t root = space_->root();
    if (root >= (uint64_t{1} << 32)) [[unlikely]] return false;
    hardware_->write_linear_window(memory_base_);
    vg_->write_page_table(static_cast<uint32_t>(root));
    flushed_generation_ = space_->generation();
    running_ = true;
    return true;
  }
  VivGcMmu mmu(*hardware_);
  VivGcMmu::Status restored = VivGcMmu::Status::Done;
  if (identity_.mmu == MmuVersion::V1) {
    restored = mmu.restore_v1(memory_base_, space_->root());
  } else if (identity_.security == SecurityMode::KernelSecure) {
    restored = mmu.restore_v2_secure(pta_, pta_index_, space_->root(), area_.words(ring_block_), area_.physical(ring_block_), bad_page_.physical());
  } else {
    restored = mmu.restore_v2(area_.words(ring_block_), area_.physical(ring_block_), space_->root(), bad_page_.physical());
  }
  if (restored != VivGcMmu::Status::Done && restored != VivGcMmu::Status::AlreadyEnabled) [[unlikely]] return false;
  flushed_generation_ = space_->generation();
  if (!ring_->setup(wait_cycles_, has_flop_block_ ? &flop_reset_ : nullptr) || !ring_->start(*hardware_)) [[unlikely]] return false;
  running_ = true;
  return true;
}

Optional<uint32_t> VivGcGpu::allocate_event_locked() {
  const uint32_t free = ~events_used_ & event_pool_;
  if (free == 0) return {};
  const uint32_t event = static_cast<uint32_t>(__builtin_ctz(free));
  events_used_ |= uint32_t{1} << event;
  return event;
}

uint32_t VivGcGpu::free_events_locked() const { return static_cast<uint32_t>(__builtin_popcount(~events_used_ & event_pool_)); }

VivGcGpu::Job* VivGcGpu::job_by_fence_locked(uint64_t fence) {
  for (uint32_t i = 0; i < job_count_; ++i) {
    Job& job = jobs_[(job_head_ + i) % kMaxJobsInFlight];
    if (job.fence == fence) return &job;
  }
  return nullptr;
}

bool VivGcGpu::vg_prepare_locked(Job& job) {
  const Optional<uint32_t> event = allocate_event_locked();
  if (!event) [[unlikely]] return false;
  ArrayView<uint32_t> words = area_.words(job.block).first(job.words);
  VivGcFe20Writer head(words.first(kVgHeadWords));
  head.flush_mmu();
  VivGcFe20Writer tail(words.subview(job.words - kVgTailWords));
  if (VivGcVgCore::vg21(identity_)) {
    tail.event_vg21(*event, fe20::EventSource::PixelEngine);
  } else {
    tail.event_legacy(*event, fe20::LegacySource::Pe);
  }
  tail.end(kVgStopEvent);
  if (!head.ok() || !tail.ok()) [[unlikely]] {   // (cannot happen: the slots were sized for these commands)
    events_used_ &= ~(uint32_t{1} << *event);
    return false;
  }
  area_.clean(job.block, 0, job.words * 4);
  flushed_generation_ = space_->generation();
  job.event = *event;
  events_[*event] = EventSlot{job.fence, EventKind::Completion};
  return true;
}

bool VivGcGpu::vg_start_next_locked() {
  if (fe20_busy_ || vg_started_ >= job_count_) return true;
  const Job& job = jobs_[(job_head_ + vg_started_) % kMaxJobsInFlight];
  if (!vg_->start(area_.gpu_address(job.block), job.words / 2)) [[unlikely]] return false;
  ++vg_started_;
  fe20_busy_ = true;
  ++statistics_.vg_starts;
  return true;
}

bool VivGcGpu::put_on_ring_locked(Job& job) {
  if (vg_) return vg_prepare_locked(job);
  const bool perf = !job.perf.empty();
  if (free_events_locked() < (perf ? 3u : 1u)) [[unlikely]] return false;
  if (perf) {
    // Section 10 sync points around the job (section 15): the PRE one first; the ring patches its idle WAIT to the job's block next.
    const Optional<uint32_t> pre = allocate_event_locked();
    if (!pre || !ring_->sync_point(*pre)) [[unlikely]] {
      if (pre) events_used_ &= ~(uint32_t{1} << *pre);
      return false;
    }
    events_[*pre] = EventSlot{job.fence, EventKind::SyncPre};
  }
  const Optional<uint32_t> event = allocate_event_locked();
  if (!event) [[unlikely]] return false;   // (cannot happen: counted above)
  VivGcSubmission submission;
  submission.buffer = area_.words(job.block).first(job.words);
  submission.buffer_gpu = area_.gpu_address(job.block);
  submission.pipe = job.pipe;
  submission.event = *event;
  const uint64_t generation = space_->generation();
  if (generation != flushed_generation_) {
    submission.flush.kind = identity_.mmu == MmuVersion::V1 ? VivGcMmuFlush::Kind::V1 : VivGcMmuFlush::Kind::V2;
    submission.flush.pta_index = pta_index_;
    submission.flush.mtlb = space_->root();
  }
  if (!ring_->submit(submission)) [[unlikely]] {
    // (A PRE sync point already on the ring stays: its event restarts the FE and finds no job.)
    events_used_ &= ~(uint32_t{1} << *event);
    return false;
  }
  flushed_generation_ = generation;
  job.event = *event;
  events_[*event] = EventSlot{job.fence, perf ? EventKind::Body : EventKind::Completion};
  if (perf) {
    const Optional<uint32_t> post = allocate_event_locked();
    if (!post || !ring_->sync_point(*post)) [[unlikely]] {
      // The job is on the ring already and cannot be taken back: it completes on its return block's event, without the POST samples
      // and sequences (never reached: the events were counted and a sync point always fits the 4 KiB ring).
      if (post) events_used_ &= ~(uint32_t{1} << *post);
      events_[*event].kind = EventKind::Completion;
      ++statistics_.perf_failures;
    } else {
      events_[*post] = EventSlot{job.fence, EventKind::SyncPost};
    }
  }
  return true;
}

void VivGcGpu::serve_sync_point_locked(const EventSlot& slot) {
  Job* job = job_by_fence_locked(slot.fence);
  if (job && powered()) {
    if (slot.kind == EventKind::SyncPre) {
      (void)perf_sample_pre(*hardware_, job->perf, job->pipe);   // (the requests were checked at submission)
    } else {
      (void)perf_sample_post(*hardware_, job->perf, job->pipe);
      if (job->fence > completed_) completed_ = job->fence;
    }
  }
  // The FE waits at the END: on to the WAIT/LINK after it (which a later submission may already have turned into a LINK).
  if (running_ && powered() && ring_->restart_after_sync_point(*hardware_)) ++statistics_.sync_points;
}

// --- buffers --------------------------------------------------------------------------------------------------------------------------

MapStatus VivGcGpu::map_buffer(uint64_t physical, uint64_t bytes, bool force_mmu, uint32_t* gpu_address) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_ || !space_) [[unlikely]] return MapStatus::NotReady;
  return space_->map(physical, bytes, true, force_mmu, gpu_address);
}

MapStatus VivGcGpu::map_buffer_at(uint32_t gpu_address, uint64_t physical, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_ || !space_) [[unlikely]] return MapStatus::NotReady;
  return space_->map_at(gpu_address, physical, bytes, true);
}

MapStatus VivGcGpu::map_page_list(ArrayView<const uint64_t> pages, bool writeable, uint32_t* gpu_address) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_ || !space_) [[unlikely]] return MapStatus::NotReady;
  return space_->map_list(pages, writeable, gpu_address);
}

MapStatus VivGcGpu::map_page_list_at(uint32_t gpu_address, ArrayView<const uint64_t> pages, bool writeable) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_ || !space_) [[unlikely]] return MapStatus::NotReady;
  return space_->map_list_at(gpu_address, pages, writeable);
}

bool VivGcGpu::unmap_buffer(uint32_t gpu_address, uint64_t bytes) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !space_) [[unlikely]] return false;
  return space_->unmap(gpu_address, bytes);
}

// --- submission --------------------------------------------------------------------------------------------------------------------------

void VivGcGpu::wait_a_moment_locked() {
  mutex_.unlock();
  time_->delay_us(kPollIntervalUs);
  (void)work_.pump();
  mutex_.lock();
}

SubmitStatus VivGcGpu::submit(const VivGcJob& job, uint64_t* fence) {
  if (fence) *fence = 0;
  const uint64_t stream_bytes = job.stream.size() * 4;
  if (job.stream.empty() || (job.stream.size() & 1) != 0 || stream_bytes > kMaxCopyBytes) [[unlikely]] return SubmitStatus::BadStream;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || stopping_ || lost_) [[unlikely]] return SubmitStatus::Stopped;
  if (suspended_) [[unlikely]] return SubmitStatus::Suspended;
  const bool pipe_ok = vg_ ? job.pipe == Pipe::Vg
                            : (job.pipe == Pipe::ThreeD && identity_.pipe_3d()) || (job.pipe == Pipe::TwoD && identity_.pipe_2d());
  if (!pipe_ok) [[unlikely]] return SubmitStatus::BadPipe;
  if (!job.perf.empty()) {
    last_perf_error_ = check_perf_requests(job.perf, job.pipe);
    if (last_perf_error_ != PerfRequestError::None) [[unlikely]] return SubmitStatus::BadPerfRequest;
  }
  const uint32_t events_needed = job.perf.empty() ? 1u : 3u;
  // A 3D or 2D job's copy ends in the ring's LINK slot; a VG job's lies between the flush and the event and END (kVgHeadWords, kVgTailWords).
  const uint32_t copy_bytes = vg_ ? static_cast<uint32_t>(stream_bytes) + (kVgHeadWords + kVgTailWords) * 4
                                  : VivGcCommandArea::user_copy_bytes(static_cast<uint32_t>(stream_bytes));
  if (copy_bytes == 0 || copy_bytes > kMaxCopyBytes) [[unlikely]] return SubmitStatus::BadStream;
  if (vg_) {
    // Section 13: user space builds the VG streams; the kernel keeps the end of the job, the jumps, its events and its TLB flush.
    last_check_ = check_fe20_stream(job.stream);
    if (last_check_.error != StreamError::None) [[unlikely]] return SubmitStatus::BadStream;
  } else if (identity_.mmu == MmuVersion::V1) {
    // Section 10 "Command validation": on MMUv1 a stream reaches physical memory through the linear window, so it is checked first.
    last_check_ = check_user_stream(job.stream, job.relocation_offsets);
    if (last_check_.error != StreamError::None) [[unlikely]] return SubmitStatus::BadStream;
  }

  // Room on the ring: a job slot and an event (completions free both), and command-area space for the copy.
  const uint64_t deadline = time_->now_us() + kSubmitWaitUs;
  Optional<VivGcCommandArea::Block> block;
  for (;;) {
    if (!started_ || stopping_ || lost_) [[unlikely]] return SubmitStatus::Stopped;
    if (suspended_) [[unlikely]] return SubmitStatus::Suspended;
    if (job_count_ < kMaxJobsInFlight && free_events_locked() >= events_needed) {
      if (!block) block = area_.allocate(copy_bytes);
      if (block) break;
    }
    poll_locked();
    if (time_->now_us() >= deadline) [[unlikely]] {
      if (block) (void)area_.release(*block);
      return SubmitStatus::Busy;
    }
    wait_a_moment_locked();
  }

  // Power and the ring (after a runtime suspend, a resume or a recovery).
  if (runtime_suspended_) {
    if (!power_up_locked()) [[unlikely]] {
      (void)area_.release(*block);
      return SubmitStatus::PowerFailed;
    }
    runtime_suspended_ = false;
    ++statistics_.runtime_resumes;
    if (!apply_clock_locked(freq_scale_)) [[unlikely]] {
      power_down_locked();
      runtime_suspended_ = true;
      (void)area_.release(*block);
      return SubmitStatus::PowerFailed;
    }
    initialize_hardware_locked();
  }
  if (!ensure_running_locked()) [[unlikely]] {
    (void)area_.release(*block);
    return SubmitStatus::HardwareError;
  }

  Job& slot = jobs_[(job_head_ + job_count_) % kMaxJobsInFlight];
  slot = Job{};
  slot.block = *block;
  slot.words = copy_bytes / 4;
  slot.pipe = job.pipe;
  slot.perf = job.perf;
  ArrayView<uint32_t> copy = area_.words(slot.block).first(slot.words);
  if (vg_) {
    (void)copy.subview(kVgHeadWords, job.stream.size()).copy_from(job.stream);   // (head and tail are written by vg_prepare_locked)
  } else {
    (void)copy.copy_from(job.stream);   // (fits: copy_bytes >= stream bytes + 8)
    copy.subview(job.stream.size()).fill(0);
  }
  area_.clean(slot.block, 0, copy_bytes);
  // The fence is created only once the job is on the ring, so that fences stay in ring order and a refused job leaves no gap.
  slot.fence = timeline_.last_created() + 1;
  if (!put_on_ring_locked(slot)) [[unlikely]] {
    (void)area_.release(slot.block);
    return SubmitStatus::HardwareError;
  }
  const uint64_t created = timeline_.create();
  (void)created;   // (equal to slot.fence: every create() happens under this mutex)
  ++job_count_;
  ++statistics_.jobs_submitted;
  if (job_count_ == 1) hang_check_us_ = time_->now_us();
  if (vg_) (void)vg_start_next_locked();   // (checked at start: the block is 64-byte aligned and its count in range)
  if (fence) *fence = slot.fence;
  return SubmitStatus::Done;
}

driver::FenceStatus VivGcGpu::wait(uint64_t fence, uint64_t timeout_us) {
  if (!time_) [[unlikely]] return driver::FenceStatus::Failed;
  const uint64_t start = time_->now_us();
  for (;;) {
    driver::FenceStatus status = timeline_.wait(fence, 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    poll();
    status = timeline_.wait(fence, 0);
    if (status != driver::FenceStatus::TimedOut) return status;
    if (time_->now_us() - start >= timeout_us) return driver::FenceStatus::TimedOut;
    time_->delay_us(kPollIntervalUs);
  }
}

uint64_t VivGcGpu::completed_fence() const { return timeline_.last_signalled(); }

uint32_t VivGcGpu::jobs_in_flight() const {
  kernel::ScopedMutex guard(mutex_);
  return job_count_;
}

// --- completion --------------------------------------------------------------------------------------------------------------------------

bool VivGcGpu::on_interrupt(void* context) {
  VivGcGpu* gpu = static_cast<VivGcGpu*>(context);
  if (!__atomic_load_n(&gpu->powered_, __ATOMIC_ACQUIRE)) return false;   // a powered-down core is not ours to read
  // Section 14: on ASYNC_BLT cores HI_BLT_INTR is read every time as well, and a zero acknowledge word alone does not mean "not ours".
  const VivGcInterruptCause cause = read_interrupt(*gpu->registers_, gpu->has_async_blt_);
  if (!cause.any()) return false;
  __atomic_fetch_or(&gpu->irq_.pending_events, cause.events, __ATOMIC_ACQ_REL);
  if (cause.blt_events) __atomic_fetch_or(&gpu->irq_.blt_events, cause.blt_events, __ATOMIC_ACQ_REL);
  if (cause.mmu_exception) __atomic_store_n(&gpu->irq_.mmu_exception, 1u, __ATOMIC_RELEASE);
  if (cause.axi_error) __atomic_store_n(&gpu->irq_.axi_error, 1u, __ATOMIC_RELEASE);
  __atomic_add_fetch(&gpu->irq_.count, 1u, __ATOMIC_RELAXED);
  gpu->work_.signal();
  return true;
}

void VivGcGpu::on_work(void* context) {
  VivGcGpu* gpu = static_cast<VivGcGpu*>(context);
  kernel::ScopedMutex guard(gpu->mutex_);
  gpu->process_locked();
}

void VivGcGpu::process_locked() {
  if (!started_ || !hardware_) return;
  uint32_t events = __atomic_exchange_n(&irq_.pending_events, 0u, __ATOMIC_ACQ_REL);
  while (events != 0) {
    const uint32_t event = static_cast<uint32_t>(__builtin_ctz(events));
    events &= events - 1;
    const uint32_t bit = uint32_t{1} << event;
    if (vg_ && event == kVgStopEvent) {
      // FE20 reached a job's END: it is free for the next job (started below, once completions are retired).
      if (fe20_busy_) {
        fe20_busy_ = false;
      } else [[unlikely]] {
        ++statistics_.spurious_events;
      }
      continue;
    }
    if ((events_used_ & bit) == 0) [[unlikely]] {
      ++statistics_.spurious_events;
      continue;
    }
    events_used_ &= ~bit;
    const EventSlot slot = events_[event];
    if (slot.kind == EventKind::Completion) {
      // Events can arrive out of order: the completed fence is the highest seen.
      if (slot.fence > completed_) completed_ = slot.fence;
    } else if (slot.kind != EventKind::Body) {
      serve_sync_point_locked(slot);
    }
  }
  if (const uint32_t blt = __atomic_exchange_n(&irq_.blt_events, 0u, __ATOMIC_ACQ_REL); blt != 0) {
    statistics_.async_blt_events += static_cast<uint64_t>(__builtin_popcount(blt));
    if (powered()) async_blt_.refresh(*hardware_);   // the read of HI_BLT_INTR updated FE_DESC_AVAIL (section 10 step 3)
  }
  if (__atomic_exchange_n(&irq_.axi_error, 0u, __ATOMIC_ACQ_REL) != 0 && powered()) {
    last_axi_ = decode_axi_error(*registers_);
    ++statistics_.axi_errors;
  }
  const bool mmu_fault = __atomic_exchange_n(&irq_.mmu_exception, 0u, __ATOMIC_ACQ_REL) != 0;
  retire_locked();
  if (mmu_fault && powered()) {
    last_fault_ = decode_mmu_fault(*registers_, identity_.mmu, identity_.security);
    ++statistics_.mmu_faults;
    // Section 14: the core is marked faulted and reset; the job that was running fails.
    if (job_count_ != 0) recover_locked(true);
  }
  if (vg_ && running_ && powered()) (void)vg_start_next_locked();
}

void VivGcGpu::retire_locked() {
  bool retired = false;
  while (job_count_ != 0 && jobs_[job_head_].fence <= completed_) {
    Job& job = jobs_[job_head_];
    (void)area_.release(job.block);
    timeline_.signal(job.fence);
    ++statistics_.jobs_done;
    job_head_ = (job_head_ + 1) % kMaxJobsInFlight;
    --job_count_;
    if (vg_started_ != 0) --vg_started_;
    retired = true;
  }
  if (retired) {
    hang_check_us_ = time_->now_us();
    if (job_count_ == 0) idle_since_us_ = hang_check_us_;
  }
}

void VivGcGpu::fail_all_locked() {
  while (job_count_ != 0) {
    Job& job = jobs_[job_head_];
    (void)area_.release(job.block);
    timeline_.signal(job.fence, true);
    ++statistics_.jobs_failed;
    job_head_ = (job_head_ + 1) % kMaxJobsInFlight;
    --job_count_;
  }
  events_used_ = 0;
  vg_started_ = 0;
  fe20_busy_ = false;
  (void)__atomic_exchange_n(&irq_.pending_events, 0u, __ATOMIC_ACQ_REL);
}

void VivGcGpu::poll() {
  (void)work_.pump();
  kernel::ScopedMutex guard(mutex_);
  poll_locked();
}

void VivGcGpu::poll_locked() {
  if (!started_ || stopping_ || !hardware_) return;
  if (!line_attached_ && powered()) (void)on_interrupt(this);
  process_locked();
  hang_check_locked();
  if (runtime_pm_ && !suspended_ && !runtime_suspended_ && job_count_ == 0 && powered() && !lost_ &&
      time_->now_us() - idle_since_us_ >= kAutosuspendUs) {
    if (!runtime_suspend_locked()) idle_since_us_ = time_->now_us();   // busy: try again a whole delay later
  }
}

// --- hang check and recovery -------------------------------------------------------------------------------------------------------------

void VivGcGpu::hang_check_locked() {
  if (job_count_ == 0 || !running_ || !powered()) return;
  const uint64_t now = time_->now_us();
  if (now - hang_check_us_ < kHangCheckUs) return;
  hang_check_us_ = now;
  const uint32_t dma = hardware_->read_fe(reg::kFeDmaAddress);
  bool progress = completed_ != hang_fence_;
  progress = progress || dma < hang_dma_address_ || dma - hang_dma_address_ > kFeProgressBytes;
  hang_fence_ = completed_;
  hang_dma_address_ = dma;
  if (jobs_[job_head_].pipe == Pipe::ThreeD) {
    hardware_->write(reg::kMcProfileConfig0, reg::kMcProfileConfig0_Fe.place(reg::kMcProfileConfig0_Fe_CurrentPrim));
    const uint32_t primitive = hardware_->read(reg::kMcProfileFeRead);
    progress = progress || primitive != hang_primitive_;
    hang_primitive_ = primitive;
  }
  if (progress) return;
  ++statistics_.hangs;
  recover_locked(false);
}

void VivGcGpu::take_dump_locked() {
  if (!dump_) dump_ = UniquePointer<ByteBuffer>::make(*allocator_, *allocator_);
  if (!dump_) [[unlikely]] {
    ++statistics_.dump_failures;
    return;
  }
  dump_->clear();
  uint8_t registers[kDumpRegisterCount * 8];
  if (!read_dump_registers(*hardware_, ByteView(registers, sizeof registers))) [[unlikely]] {
    ++statistics_.dump_failures;
    return;
  }
  VivGcDumpObject objects[3 + kMaxJobsInFlight];
  uint32_t count = 0;
  objects[count++] = {DumpType::Registers, 0, ConstByteView(registers, sizeof registers)};
  objects[count++] = {DumpType::Mmu, 0, space_->root_table()};
  if (ring_) objects[count++] = {DumpType::Ring, area_.gpu_address(ring_block_), area_.view(ring_block_)};
  for (uint32_t i = 0; i < job_count_; ++i) {
    const Job& job = jobs_[(job_head_ + i) % kMaxJobsInFlight];
    objects[count++] = {DumpType::CommandBuffer, area_.gpu_address(job.block), area_.view(job.block).first(uint64_t{job.words} * 4)};
  }
  if (write_devcoredump(*dump_, ArrayView<const VivGcDumpObject>(objects, count))) {
    ++statistics_.dumps;
  } else {
    dump_->clear();
    ++statistics_.dump_failures;
  }
}

void VivGcGpu::recover_locked(bool mmu_fault) {
  (void)mmu_fault;
  ++statistics_.recoveries;
  take_dump_locked();
  // The guilty job: the oldest one that did not finish.
  if (job_count_ != 0) {
    Job& guilty = jobs_[job_head_];
    (void)area_.release(guilty.block);
    timeline_.signal(guilty.fence, true);
    ++statistics_.jobs_failed;
    job_head_ = (job_head_ + 1) % kMaxJobsInFlight;
    --job_count_;
  }
  // Every allocated event is retired: the GPU will never signal them after the reset.
  events_used_ = 0;
  vg_started_ = 0;
  fe20_busy_ = false;
  (void)__atomic_exchange_n(&irq_.pending_events, 0u, __ATOMIC_ACQ_REL);
  running_ = false;
  if (ring_) ring_->forget_pipe();
  bool ok = vg_ ? vg_->soft_reset() : hardware_->soft_reset(freq_scale_);
  if (ok) {
    ok = apply_clock_locked(freq_scale_);
    initialize_hardware_locked();
  }
  // The remaining jobs go on the new ring in their order, with new events.
  if (ok && job_count_ != 0) {
    ok = ensure_running_locked();
    for (uint32_t i = 0; ok && i < job_count_; ++i) ok = put_on_ring_locked(jobs_[(job_head_ + i) % kMaxJobsInFlight]);
    if (ok && vg_) ok = vg_start_next_locked();
  }
  const uint64_t now = time_->now_us();
  hang_check_us_ = now;
  hang_fence_ = completed_;
  hang_dma_address_ = 0;
  hang_primitive_ = 0;
  idle_since_us_ = now;
  if (!ok) [[unlikely]] {
    // The core did not come back: nothing more runs on it.
    ++statistics_.recovery_failures;
    fail_all_locked();
    running_ = false;
    lost_ = true;
    status_ = "lost: the reset after a hang failed";
  }
}

ConstByteView VivGcGpu::last_dump() const { return dump_ ? dump_->view() : ConstByteView(); }

VivGcStatistics VivGcGpu::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  VivGcStatistics copy = statistics_;
  copy.interrupts = __atomic_load_n(&irq_.count, __ATOMIC_RELAXED);
  return copy;
}

}  // namespace hardware::viv_gc
