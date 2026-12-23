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

#include "Hardware/NeuralProcessingUnit/Arm/EthosU/EthosUDevice.hpp"

namespace hardware::ethos_u {

namespace {

// The resources power_up() switched on (and power_down() switches off again), in the order they were taken.
constexpr uint32_t kTookDomain = 1u << 0, kTookCore = 1u << 1, kTookApb = 1u << 2;

constexpr StringView kCoreClock("core");   // 1.2: clocks "core" and "apb"
constexpr StringView kApbClock("apb");

bool overlaps(ConstByteView a, ConstByteView b) {
  if (a.empty() || b.empty()) return false;
  const uint64_t a0 = driver::dma_bus_address(a.data()), b0 = driver::dma_bus_address(b.data());
  return a0 < b0 + b.size() && b0 < a0 + a.size();
}

}  // namespace

const char* job_error_name(JobError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "broken", "bad stream", "bad regions", "unreachable buffer", "out of memory", "queue full"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

const char* job_failure_name(JobFailure failure) {
  static constexpr const char* kNames[] = {"none", "error bits", "timeout", "start refused", "power failed", "stopped"};
  const uint32_t index = static_cast<uint32_t>(failure);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

EthosUDevice::StartError EthosUDevice::start(const Config& config) {
  kernel::ScopedMutex life(life_);
  if (started_) [[unlikely]] return StartError::BadConfig;
  if (!config.allocator || !config.time || !config.registers || (config.resources && !config.device)) [[unlikely]] return StartError::BadConfig;
  if (config.sram && !config.sram->present()) [[unlikely]] return StartError::BadConfig;
  allocator_ = config.allocator;
  time_ = config.time;
  resources_ = config.resources;
  device_ = config.device;
  interrupts_ = config.interrupts;
  cache_ = config.cache;
  sram_ = config.sram;
  failed_step_ = "";
  core_error_ = CoreError::None;
  resource_status_ = driver::ResourceStatus::Ok;
  statistics_ = EthosUStatistics{};
  head_ = count_ = 0;
  running_ = false;
  failed_next_ = 0;
  for (FailedJob& failed : failed_) failed = FailedJob{};
  counting_ = false;
  broken_ = false;
  powered_ = false;
  taken_ = 0;
  has_domain_ = device_ && device_->reference(driver::PlatformReferenceKind::PowerDomain, "") != nullptr;
  has_core_clock_ = device_ && device_->reference(driver::PlatformReferenceKind::Clock, kCoreClock) != nullptr;
  has_apb_clock_ = device_ && device_->reference(driver::PlatformReferenceKind::Clock, kApbClock) != nullptr;
  clocks_assumed_ = resources_ == nullptr;

  core_ = UniquePointer<EthosUCore>::make(*allocator_, *config.registers, *time_, config.settings);
  if (!core_) [[unlikely]] {
    failed_step_ = "memory";
    return StartError::OutOfMemory;
  }
  core_->set_sram(sram_);
  // 7.1 step 2. The routine stays off the registers until the core is armed after its reset.
  interrupt_ = config.interrupt;
  line_attached_ = interrupts_ && config.has_interrupt &&
                   interrupts_->attach(interrupt_, config.level, config.active_high, &EthosUCore::interrupt_routine, core_.get(), "ethosu");
  core_->set_completion(&work_);
  (void)work_.start("ethosu", &work_routine, this);   // (no thread: poll() does the work)

  StartError error = StartError::None;
  {
    kernel::ScopedMutex guard(mutex_);
    if (!power_up()) [[unlikely]] {
      error = core_error_ == CoreError::None ? StartError::NoPower : StartError::NoDevice;
    } else {
      identity_ = core_->identity();
      validator_ = UniquePointer<EthosUStreamValidator>::make(*allocator_, stream_target(identity_));
      if (!validator_) [[unlikely]] {
        failed_step_ = "memory";
        error = StartError::OutOfMemory;
        power_down();
      }
    }
    idle_since_us_ = time_->now_us();
  }
  if (error != StartError::None) [[unlikely]] {
    if (line_attached_) interrupts_->detach(interrupt_, &EthosUCore::interrupt_routine, core_.get());
    line_attached_ = false;
    core_->set_completion(nullptr);
    work_.stop();
    validator_ = UniquePointer<EthosUStreamValidator>();
    core_ = UniquePointer<EthosUCore>();
    return error;
  }
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "ethosu");
  return StartError::None;
}

void EthosUDevice::stop() {
  kernel::ScopedMutex life(life_);
  if (!started_) return;
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  {
    kernel::ScopedMutex guard(mutex_);
    if (running_) {
      // Only a reset stops a stream (5.1). Whatever it answers, the power goes below.
      (void)core_->reset();
      statistics_.busy_us += time_->now_us() - job_started_us_;
    }
    while (count_ != 0) finish_job(JobFailure::Stopped, 0);
  }
  if (line_attached_) interrupts_->detach(interrupt_, &EthosUCore::interrupt_routine, core_.get());
  line_attached_ = false;
  core_->set_completion(nullptr);
  work_.stop();
  {
    kernel::ScopedMutex guard(mutex_);
    power_down();
    __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
  }
  validator_ = UniquePointer<EthosUStreamValidator>();
  core_ = UniquePointer<EthosUCore>();
}

// ------------------------------------------------------------------------------------------------------------------------------------------ power

bool EthosUDevice::power_up() {
  if (powered_) return true;
  uint32_t taken = 0;
  if (resources_) {
    // 7.1 step 3, 15.1: the domain, then the clocks. Unsupported: left as the firmware set it (taken to be on), and never switched off by this device.
    struct Step {
      bool present;
      uint32_t bit;
      const char* name;
    };
    const Step steps[] = {{has_domain_, kTookDomain, "power domain"}, {has_core_clock_, kTookCore, "core clock"}, {has_apb_clock_, kTookApb, "apb clock"}};
    for (const Step& step : steps) {
      if (!step.present) continue;
      driver::ResourceStatus status = driver::ResourceStatus::Ok;
      if (step.bit == kTookDomain) status = resources_->power_on(*device_, "");
      else status = resources_->clock_enable(*device_, step.bit == kTookCore ? kCoreClock : kApbClock);
      if (status == driver::ResourceStatus::Unsupported) {
        clocks_assumed_ = true;
        continue;
      }
      if (status != driver::ResourceStatus::Ok) [[unlikely]] {
        failed_step_ = step.name;
        resource_status_ = status;
        undo_resources(taken);
        return false;
      }
      taken |= step.bit;
    }
  }
  taken_ = taken;
  // 15.1: resume runs the whole reset sequence (7.2), the SRAM zeroed with it; a failure turns the clocks off again.
  core_error_ = core_->reset();
  if (core_error_ != CoreError::None) [[unlikely]] {
    failed_step_ = "reset";
    core_->disarm();
    undo_resources(taken_);
    taken_ = 0;
    return false;
  }
  pmu_counters_ = core_->pmu_counters();
  core_->arm();
  __atomic_store_n(&powered_, true, __ATOMIC_RELEASE);
  ++statistics_.power_ups;
  return true;
}

void EthosUDevice::undo_resources(uint32_t taken) {
  if (!resources_) return;
  // Reverse order; a refusal here cannot be undone and is not a reason to keep the rest on.
  if (taken & kTookApb) (void)resources_->clock_disable(*device_, kApbClock);
  if (taken & kTookCore) (void)resources_->clock_disable(*device_, kCoreClock);
  if (taken & kTookDomain) (void)resources_->power_off(*device_, "");
}

void EthosUDevice::power_down() {
  if (!powered_) return;
  if (counting_) core_->pmu().collect();   // (beyond Linux: the counts survive the power cycle)
  // 7.3 power down: interrupts acknowledged, power_q_enable; then the clocks and the domain (15.1: no register needs saving).
  core_->prepare_power_down();
  undo_resources(taken_);
  taken_ = 0;
  __atomic_store_n(&powered_, false, __ATOMIC_RELEASE);
  ++statistics_.power_downs;
}

bool EthosUDevice::recover_by_reset() {
  if (counting_) core_->pmu().collect();
  core_error_ = core_->reset();
  if (core_error_ == CoreError::None) {
    core_->arm();
    ++statistics_.error_resets;
    return true;
  }
  return recover_by_power_cycle();
}

bool EthosUDevice::recover_by_power_cycle() {
  // 15.2 step 3: suspend (clocks off) and resume (clocks on, reset). Without switchable clocks this is a reset.
  ++statistics_.recoveries;
  power_down();
  return power_up();
}

void EthosUDevice::give_up() {
  __atomic_store_n(&broken_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  while (count_ != 0) finish_job(JobFailure::PowerFailed, 0);
  power_down();
}

// ------------------------------------------------------------------------------------------------------------------------------------------- jobs

void EthosUDevice::clean(ConstByteView bytes) {
  ++statistics_.cleans;
  if (cache_) cache_->clean(bytes);
  else driver::dma_clean(bytes);
}

void EthosUDevice::invalidate(ConstByteView bytes) {
  ++statistics_.invalidates;
  if (cache_) cache_->invalidate(bytes);
  else driver::dma_invalidate(bytes);
}

void EthosUDevice::finish_job(JobFailure failure, uint32_t status) {
  Job& job = queue_[head_];
  if (running_) {
    // The NPU wrote these: the CPU's stale lines go before anyone is told the job is over. (Region 2 on the SRAM is not CPU memory.)
    for (uint32_t n = 0; n < kRegionCount; ++n) {
      if (((job.written >> n) & 1u) && job.regions[n]) invalidate(job.regions[n]->view());
    }
  }
  const uint64_t fence = job.fence;
  if (failure != JobFailure::None) {
    failed_[failed_next_ % kFailedJobsKept] = FailedJob{fence, status, failure};
    ++failed_next_;
    ++statistics_.jobs_failed;
  } else {
    ++statistics_.jobs_done;
  }
  job.stream.release();
  for (const driver::DmaBuffer*& region : job.regions) region = nullptr;
  head_ = (head_ + 1) % kJobQueueDepth;
  --count_;
  running_ = false;
  timeline_.signal(fence, failure != JobFailure::None);
}

void EthosUDevice::start_next() {
  while (count_ != 0 && !running_) {
    if (!powered_ && !power_up()) [[unlikely]] {
      finish_job(JobFailure::PowerFailed, 0);
      continue;
    }
    Job& job = queue_[head_];
    StreamStart start;
    start.stream = job.stream.bus();
    start.bytes = job.stream_bytes;
    for (uint32_t n = 0; n < kRegionCount; ++n) {
      if (!job.regions[n]) continue;
      start.region_base[n] = job.regions[n]->bus();
      start.regions |= static_cast<uint8_t>(1u << n);
    }
    if (job.sram_bytes != 0) {   // 10.1 step 3
      start.region_base[kSramRegion] = sram_->base();
      start.regions |= static_cast<uint8_t>(1u << kSramRegion);
    }
    // The CPU wrote the stream copy and whatever it put in the buffers: all of it to memory before the NPU reads.
    clean(job.stream.view().first(job.stream_bytes));
    for (const driver::DmaBuffer* region : job.regions) {
      if (region) clean(region->view());
    }
    const CoreError error = core_->start(start);
    if (error != CoreError::None) [[unlikely]] {
      core_error_ = error;
      finish_job(JobFailure::StartRefused, 0);
      // A core that is not ready or does not answer is brought back by a power cycle; a refused stream or address leaves it as it is.
      if ((error == CoreError::NotReady || error == CoreError::NoAnswer || error == CoreError::Busy) && !recover_by_power_cycle()) [[unlikely]] give_up();
      continue;
    }
    running_ = true;
    job_started_us_ = time_->now_us();
    return;
  }
  if (count_ == 0) idle_since_us_ = time_->now_us();
}

void EthosUDevice::service() {
  if (!core_) return;
  InterruptEvent event;
  if (!core_->take_event(&event)) return;
  if ((event.first & status::kPmuIrq) && counting_) core_->pmu().collect();   // P3: fold the wrap before the counter can wrap again
  if (!running_) return;   // (an interrupt with no job on the hardware: a PMU overflow while idle)
  const JobOutcome outcome = judge_status(identity_.product, event.after);
  if (outcome == JobOutcome::Running) {   // NPU_OP_IRQ or a PMU overflow: the stream goes on (14)
    ++statistics_.irq_events;
    return;
  }
  statistics_.busy_us += time_->now_us() - job_started_us_;
  if (outcome == JobOutcome::Done) {
    finish_job(JobFailure::None, event.after);
    start_next();
    return;
  }
  // D3: an error bit, or a stop short of the end. The soft reset clears the error state at once (Arm's drivers); the job is not run again.
  const bool recovered = recover_by_reset();
  finish_job(JobFailure::ErrorBits, event.after);
  if (!recovered) [[unlikely]] {
    give_up();
    return;
  }
  start_next();
}

void EthosUDevice::check_timeout() {
  if (running_) {
    if (time_->now_us() - job_started_us_ < kJobTimeoutUs) return;
    // 15.2 steps 1-2.
    uint32_t offset = 0;
    const Progress progress = core_->progress(&offset);
    // The interrupt may have come while the progress test ran (or there is no line): take it first.
    const uint64_t fence = queue_[head_].fence;
    if (!line_attached_) (void)core_->handle_interrupt();
    service();
    if (!running_ || queue_[head_].fence != fence) return;
    if (progress == Progress::Moving) {
      ++statistics_.extensions;
      job_started_us_ = time_->now_us();
      return;
    }
    // Step 3: stopped without an interrupt, or no progress. What it was at, for the log; then the power cycle, and the queue goes on.
    Job& job = queue_[head_];
    statistics_.hang_offset = offset;
    statistics_.hang_word = 0;
    if (offset <= job.stream_bytes - 4 && (offset & 3) == 0) {
      const ByteView words = job.stream.view();
      statistics_.hang_word = uint32_t{words[offset]} | (uint32_t{words[offset + 1]} << 8) | (uint32_t{words[offset + 2]} << 16) |
                              (uint32_t{words[offset + 3]} << 24);
    }
    const uint32_t status = core_->read_status();
    ++statistics_.jobs_timed_out;
    statistics_.busy_us += time_->now_us() - job_started_us_;
    const bool recovered = recover_by_power_cycle();
    finish_job(JobFailure::Timeout, status);
    if (!recovered) [[unlikely]] {
      give_up();
      return;
    }
    start_next();
    return;
  }
  // 15.1: autosuspend 50 ms after the last job, when there is something this device can switch off.
  if (powered_ && count_ == 0 && taken_ != 0 && time_->now_us() - idle_since_us_ >= kAutosuspendUs) power_down();
}

void EthosUDevice::poll() {
  if (!started()) return;
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !core_) return;
  if (!line_attached_ && running_) (void)core_->handle_interrupt();   // J4: no line, the routine is called from here
  service();
  check_timeout();
}

void EthosUDevice::work_routine(void* context) {
  EthosUDevice* device = static_cast<EthosUDevice*>(context);
  kernel::ScopedMutex guard(device->mutex_);
  device->service();
}

void EthosUDevice::housekeeping_main(void* context) {
  EthosUDevice* device = static_cast<EthosUDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

JobError EthosUDevice::submit(const EthosUJob& job, EthosUJobHandle* handle, EthosUSubmitDetail* detail) {
  *handle = EthosUJobHandle{};
  EthosUSubmitDetail scratch;
  EthosUSubmitDetail& out = detail ? *detail : scratch;
  out = EthosUSubmitDetail{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return broken() ? JobError::Broken : JobError::Stopped;
  if (job.stream.empty() || job.stream.size() > kMaxStreamBytes || (job.stream.size() & 3) != 0) [[unlikely]] {
    out.check.error = StreamError::BadLength;
    return JobError::BadStream;
  }
  for (const driver::DmaBuffer* region : job.regions) {
    if (region && (!region->valid() || !device_reaches(identity_.product, region->bus(), region->size()))) [[unlikely]] return JobError::Unreachable;
  }
  // The copy the NPU runs (17: the stream buffer is the kernel's, never the caller's), checked after it was made.
  driver::DmaBuffer copy;
  if (allocate_region_buffer(*allocator_, identity_.product, job.stream.size(), copy) != MemoryError::None) [[unlikely]] return JobError::OutOfMemory;
  if (!copy.view().copy_from(job.stream)) [[unlikely]] return JobError::OutOfMemory;
  const uint32_t bytes = static_cast<uint32_t>(job.stream.size());

  kernel::ScopedMutex guard(mutex_);
  if (!started_ || !accepting_) [[unlikely]] return broken_ ? JobError::Broken : JobError::Stopped;
  if (count_ >= kJobQueueDepth) return JobError::QueueFull;   // (the caller waits for a job and tries again)
  if (!validator_->check(copy.view().first(bytes), &out.check)) [[unlikely]] return JobError::BadStream;
  RegionBinding binding;
  for (uint32_t n = 0; n < kRegionCount; ++n) {
    const driver::DmaBuffer* region = job.regions[n];
    if (!region) continue;
    binding.bytes[n] = region->size();
    binding.bound |= static_cast<uint8_t>(1u << n);
    if (overlaps(job.stream, region->view())) binding.stream_buffer |= static_cast<uint8_t>(1u << n);
  }
  binding.sram_bytes = job.sram_bytes;
  out.regions = check_submit(out.check, binding, sram_bytes(), identity_.product, region_configuration(identity_.product), &out.region);
  if (out.regions != SubmitError::None) [[unlikely]] return JobError::BadRegions;

  Job& slot = queue_[(head_ + count_) % kJobQueueDepth];
  slot.stream = static_cast<driver::DmaBuffer&&>(copy);
  slot.stream_bytes = bytes;
  for (uint32_t n = 0; n < kRegionCount; ++n) slot.regions[n] = job.regions[n];
  slot.sram_bytes = job.sram_bytes;
  slot.used = out.check.used;
  slot.written = out.check.written;
  slot.fence = timeline_.create();   // (under mutex_: fences are handed out in queue order)
  ++count_;
  handle->fence = slot.fence;
  if (!running_) start_next();
  return JobError::None;
}

driver::FenceStatus EthosUDevice::wait(const EthosUJobHandle& handle, uint64_t timeout_us) {
  if (handle.fence == 0 || handle.fence > timeline_.last_created()) [[unlikely]] return driver::FenceStatus::Failed;
  uint64_t waited = 0;
  for (;;) {
    if (!threaded()) {
      poll();
      (void)work_.pump();
    }
    if (timeline_.finished(handle.fence)) return timeline_.wait(handle.fence, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    if (threaded()) {
      // (the housekeeping thread and the completion thread do the work; this thread only sleeps)
      const uint64_t slice = timeout_us - waited < kHousekeepingUs ? timeout_us - waited : kHousekeepingUs;
      (void)timeline_.wait(handle.fence, slice);
      waited += slice;
    } else {
      const uint64_t slice = 100;
      time_->delay_us(slice);
      waited += slice;
    }
  }
}

JobFailure EthosUDevice::job_failure(const EthosUJobHandle& handle, uint32_t* status) const {
  if (status) *status = 0;
  if (handle.fence == 0) return JobFailure::None;
  kernel::ScopedMutex guard(mutex_);
  for (const FailedJob& failed : failed_) {
    if (failed.fence != handle.fence) continue;
    if (status) *status = failed.status;
    return failed.failure;
  }
  return JobFailure::None;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- counters

PmuError EthosUDevice::count_events(const PmuCounterSet& set) {
  kernel::ScopedMutex guard(mutex_);
  if (!started_ || broken_) [[unlikely]] return PmuError::NotAttached;
  if (!powered_ && !power_up()) [[unlikely]] return PmuError::NotAttached;
  if (count_ == 0) idle_since_us_ = time_->now_us();
  const PmuError error = core_->pmu().configure(set);
  if (error != PmuError::None) [[unlikely]] return error;
  core_->pmu().start();
  counting_ = true;
  return PmuError::None;
}

void EthosUDevice::counter_totals(uint64_t* events, uint32_t count, uint64_t* cycles) {
  kernel::ScopedMutex guard(mutex_);
  if (core_ && powered_ && counting_) core_->pmu().collect();
  for (uint32_t i = 0; i < count; ++i) events[i] = core_ ? core_->pmu().event_total(i) : 0;
  if (cycles) *cycles = core_ ? core_->pmu().cycle_total() : 0;
}

void EthosUDevice::stop_counting() {
  kernel::ScopedMutex guard(mutex_);
  if (!core_ || !counting_) return;
  // The stop sequence needs the registers (15.3: Linux powers the device up for PERFMON_GET_VALUES as well).
  if (!powered_ && !power_up()) [[unlikely]] {
    counting_ = false;
    return;
  }
  if (count_ == 0) idle_since_us_ = time_->now_us();
  core_->pmu().stop();
  counting_ = false;
}

// ---------------------------------------------------------------------------------------------------------------------------------------- sleep

bool EthosUDevice::suspend() {
  kernel::ScopedMutex life(life_);
  if (!started_) return true;
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  // Every queued job finishes or runs into its timeout (each may be extended while it moves: bounded by the margin).
  const uint64_t limit = (kJobQueueDepth + 1) * (kJobTimeoutUs + 2 * kProgressWindowUs);
  bool quiet = false;
  for (uint64_t waited = 0; waited <= limit && !quiet; waited += 1000) {
    poll();
    (void)work_.pump();
    {
      kernel::ScopedMutex guard(mutex_);
      quiet = count_ == 0;
    }
    if (!quiet) time_->delay_us(1000);
  }
  if (!quiet) [[unlikely]] {
    if (!broken()) __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
    return false;
  }
  kernel::ScopedMutex guard(mutex_);
  power_down();
  return true;
}

void EthosUDevice::resume() {
  kernel::ScopedMutex life(life_);
  if (started_ && !stopping_ && !broken()) __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
}

EthosUStatistics EthosUDevice::statistics() const {
  kernel::ScopedMutex guard(mutex_);
  return statistics_;
}

}  // namespace hardware::ethos_u
