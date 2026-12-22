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

#include "Hardware/NeuralProcessingUnit/Rockchip/Rknn/RknnDevice.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::rknn {

const char* submit_error_name(SubmitError error) {
  static constexpr const char* kNames[] = {"none", "stopped", "no core", "bad task", "not mapped", "queue full"};
  const uint32_t index = static_cast<uint32_t>(error);
  return index < sizeof(kNames) / sizeof(kNames[0]) ? kNames[index] : "?";
}

RknnDevice::StartError RknnDevice::start(const Config& config) {
  kernel::ScopedMutex guard(mutex_);
  if (started_) [[unlikely]] return StartError::BadConfig;
  if (!config.allocator || !config.time || !config.resources || config.core_count == 0 || config.core_count > kMaxCores) [[unlikely]] return StartError::BadConfig;
  for (uint32_t i = 0; i < config.core_count; ++i) {
    const RknnCore::Config& c = config.cores[i].core;
    if (!c.pc || !c.cna || !c.core || !c.device || c.iommu_count == 0 || c.iommu_count > RknnIommu::kMaxInstances || c.index >= kMaxCores) [[unlikely]] return StartError::BadConfig;
    for (uint32_t k = 0; k < c.iommu_count; ++k)
      if (!c.iommu[k]) [[unlikely]] return StartError::BadConfig;
  }
  allocator_ = config.allocator;
  time_ = config.time;
  resources_ = config.resources;
  interrupts_ = config.interrupts;
  space_ = UniquePointer<RknnAddressSpace>::make(*allocator_, *allocator_);
  if (!space_ || !space_->initialize()) [[unlikely]] {
    space_ = UniquePointer<RknnAddressSpace>();
    return StartError::OutOfMemory;
  }
  core_count_ = config.core_count;
  uint32_t working = 0;
  bool out_of_memory = false;
  for (uint32_t i = 0; i < core_count_; ++i) {
    CoreState& state = cores_[i];
    RknnCore::Config core_config = config.cores[i].core;
    core_config.resources = resources_;
    core_config.time = time_;
    state.core = UniquePointer<RknnCore>::make(*allocator_, core_config);
    if (!state.core) [[unlikely]] {
      out_of_memory = true;
      break;
    }
    state.work_context = WorkContext{this, i};
    state.head = state.count = 0;
    state.running = false;
    state.statistics = RknnCoreStatistics{};
    state.interrupt = config.cores[i].interrupt;
    kernel::ScopedMutex core_guard(state.core->mutex());
    // 7.1, steps 6 and 7. No register is written: the first task's start sequence is enough.
    state.error = state.core->power_up();
    if (state.error == CoreError::None) {
      uint32_t version = 0, number = 0;
      state.error = state.core->read_version(&version, &number);
      state.version = version + (number & 0xFFFF);
      state.core->power_down();
    }
    state.failed_step = state.core->failed_step();
    state.resource_status = state.core->resource_status();
    npu_clock_assumed_ |= state.core->npu_clock_assumed();
    state.working = state.error == CoreError::None;
    if (!state.working) continue;
    ++working;
    // The line is shared with the core's IOMMU (4.1): both routines look at their own status first.
    if (interrupts_ && config.cores[i].has_interrupt) {
      const bool core_line = interrupts_->attach(state.interrupt, config.cores[i].level, config.cores[i].active_high, &RknnCore::interrupt_routine, state.core.get(), "rknn");
      const bool iommu_line =
          core_line && interrupts_->attach(state.interrupt, config.cores[i].level, config.cores[i].active_high, &RknnIommu::interrupt_routine, &state.core->iommu(), "rknn-iommu");
      if (core_line && !iommu_line) interrupts_->detach(state.interrupt, &RknnCore::interrupt_routine, state.core.get());
      state.line_attached = core_line && iommu_line;
    }
    state.core->set_completion(&state.work);
    (void)state.work.start("rknn-core", &work_routine, &state.work_context);   // (no thread: poll() pumps it)
    state.idle_since_us = time_->now_us();
  }
  if (out_of_memory || working == 0) [[unlikely]] {
    for (uint32_t i = 0; i < core_count_; ++i) {
      CoreState& state = cores_[i];
      if (!state.core) continue;
      if (state.line_attached) {
        interrupts_->detach(state.interrupt, &RknnCore::interrupt_routine, state.core.get());
        interrupts_->detach(state.interrupt, &RknnIommu::interrupt_routine, &state.core->iommu());
        state.line_attached = false;
      }
      state.work.stop();
      state.working = false;
      state.core = UniquePointer<RknnCore>();
    }
    core_count_ = out_of_memory ? 0 : core_count_;
    space_ = UniquePointer<RknnAddressSpace>();
    return out_of_memory ? StartError::OutOfMemory : StartError::NoCore;
  }
  __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
  __atomic_store_n(&started_, true, __ATOMIC_RELEASE);
  housekeeping_ = kernel::spawn(&housekeeping_main, this, "rknn");
  return StartError::None;
}

void RknnDevice::stop() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return;
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
  if (housekeeping_) {
    (void)kernel::join(housekeeping_, 0);
    housekeeping_ = nullptr;
  }
  for (uint32_t i = 0; i < core_count_; ++i) {
    CoreState& state = cores_[i];
    if (!state.core) continue;
    {
      kernel::ScopedMutex core_guard(state.core->mutex());
      if (state.running) {
        state.core->stop_task();
        state.core->recover();   // (quiets the core whatever the task was doing)
        ++state.statistics.resets;
        state.running = false;
      }
      while (state.count != 0) finish_job(state, true, 0);
      state.working = false;
      state.core->set_completion(nullptr);
    }
    if (state.line_attached) {
      interrupts_->detach(state.interrupt, &RknnCore::interrupt_routine, state.core.get());
      interrupts_->detach(state.interrupt, &RknnIommu::interrupt_routine, &state.core->iommu());
      state.line_attached = false;
    }
    state.work.stop();
    kernel::ScopedMutex core_guard(state.core->mutex());
    if (state.core->powered()) {
      state.core->power_down();
      ++state.statistics.power_downs;
    }
  }
  for (uint32_t i = 0; i < core_count_; ++i) cores_[i].core = UniquePointer<RknnCore>();
  space_ = UniquePointer<RknnAddressSpace>();
  __atomic_store_n(&started_, false, __ATOMIC_RELEASE);
}

uint32_t RknnDevice::working_cores() const {
  uint32_t n = 0;
  for (uint32_t i = 0; i < core_count_; ++i) n += __atomic_load_n(&cores_[i].working, __ATOMIC_RELAXED);
  return n;
}

CoreError RknnDevice::core_error(uint32_t core) const { return core < core_count_ ? cores_[core].error : CoreError::Off; }

bool RknnDevice::create_buffer(uint64_t bytes, RknnBuffer* out) {
  if (!started() || !space_ || bytes == 0) [[unlikely]] return false;
  if (!out->memory.allocate(*allocator_, bytes, kPageBytes, driver::DmaZone::Anywhere)) [[unlikely]] return false;
  // The core and its IOMMU take 40-bit physical addresses (7.1).
  if (out->memory.bus() >= kPhysicalAddressLimit || out->memory.size() > kPhysicalAddressLimit - out->memory.bus() || !space_->map(out->memory, &out->iova)) [[unlikely]] {
    out->memory.release();
    out->iova = 0;
    return false;
  }
  return true;
}

void RknnDevice::destroy_buffer(RknnBuffer& buffer) {
  if (!buffer.valid()) return;
  if (space_) (void)space_->unmap(buffer.iova, buffer.memory.size());
  buffer.memory.release();
  buffer.iova = 0;
}

void RknnDevice::finish_job(CoreState& state, bool failed, uint32_t errors) {
  const Job& job = state.queue[state.head];
  const uint64_t fence = job.fence;
  if (failed) {
    state.failed[state.failed_next % 16] = FailedJob{fence, errors};
    ++state.failed_next;
    ++state.statistics.jobs_failed;
  } else {
    ++state.statistics.jobs_done;
  }
  state.head = (state.head + 1) % kJobQueueDepth;
  --state.count;
  state.running = false;
  state.timeline.signal(fence, failed);
}

void RknnDevice::detach(CoreState& state) {
  RknnCore& core = *state.core;
  if (!core.iommu().enabled()) return;
  core.detach();
  if (core.detach_status() != IommuStatus::Ok) [[unlikely]] {
    ++state.statistics.iommu_detach_failures;
    state.statistics.last_detach_failure = core.detach_status();
  }
}

void RknnDevice::start_next(CoreState& state) {
  RknnCore& core = *state.core;
  while (state.count != 0) {
    const Job& job = state.queue[state.head];
    if (!core.powered()) {
      if (core.power_up() != CoreError::None) [[unlikely]] {
        finish_job(state, true, 0);
        continue;
      }
      ++state.statistics.power_ups;
    }
    if (core.attach(*space_) != CoreError::None) [[unlikely]] {
      ++state.statistics.iommu_attach_failures;
      state.statistics.last_attach_failure = core.iommu_status();
      finish_job(state, true, 0);
      continue;
    }
    if (core.start_task(*space_, job.tasks[0].regcmd, job.tasks[0].regcmd_words) != CoreError::None) [[unlikely]] {
      detach(state);
      finish_job(state, true, 0);
      continue;
    }
    state.running = true;
    state.task = 0;
    state.job_started_us = time_->now_us();
    return;
  }
  state.idle_since_us = time_->now_us();
}

void RknnDevice::service(CoreState& state) {
  RknnCore& core = *state.core;
  if (!state.running || !core.take_completion()) return;
  core.stop_task();   // 10.4
  ++state.statistics.tasks;
  const uint32_t errors = core.take_errors(false);
  state.statistics.bus_errors += errors != 0;
  Job& job = state.queue[state.head];
  if (errors == 0 && state.task + 1 < job.task_count) {
    ++state.task;
    if (core.start_task(*space_, job.tasks[state.task].regcmd, job.tasks[state.task].regcmd_words) == CoreError::None) return;
    detach(state);
    state.statistics.busy_us += time_->now_us() - state.job_started_us;
    finish_job(state, true, 0);
    start_next(state);
    return;
  }
  detach(state);
  state.statistics.busy_us += time_->now_us() - state.job_started_us;
  finish_job(state, errors != 0, errors);
  start_next(state);
}

void RknnDevice::check_timeout(CoreState& state) {
  RknnCore& core = *state.core;
  const uint64_t now = time_->now_us();
  if (state.running) {
    if (now - state.job_started_us < kJobTimeoutUs) return;
    // 15.2. The job is not run again; its fence is signalled as failed so that nobody waits forever.
    const uint32_t errors = core.take_errors(true);
    state.statistics.bus_errors += errors != 0;
    core.stop_task();
    core.recover();
    ++state.statistics.resets;
    ++state.statistics.jobs_timed_out;
    state.statistics.busy_us += now - state.job_started_us;
    finish_job(state, true, errors);
    start_next(state);
    return;
  }
  if (state.count == 0 && core.powered() && now - state.idle_since_us >= kAutosuspendUs) {
    core.power_down();
    ++state.statistics.power_downs;
  }
}

void RknnDevice::poll() {
  if (!started()) return;
  for (uint32_t i = 0; i < core_count_; ++i) {
    CoreState& state = cores_[i];
    if (!__atomic_load_n(&state.working, __ATOMIC_ACQUIRE)) continue;
    kernel::ScopedMutex guard(state.core->mutex());
    if (!state.working) continue;
    if (!state.line_attached && state.running) {
      // No interrupt line: look at the status the routines would have been called for.
      (void)state.core->handle_interrupt();
      (void)state.core->iommu().handle_interrupt();
    }
    service(state);
    check_timeout(state);
  }
}

void RknnDevice::work_routine(void* context) {
  const WorkContext* work = static_cast<const WorkContext*>(context);
  CoreState& state = work->device->cores_[work->core];
  kernel::ScopedMutex guard(state.core->mutex());
  if (state.working) work->device->service(state);
}

void RknnDevice::housekeeping_main(void* context) {
  RknnDevice* device = static_cast<RknnDevice*>(context);
  while (!__atomic_load_n(&device->stopping_, __ATOMIC_ACQUIRE)) {
    device->poll();
    kernel::sleep_us(kHousekeepingUs);
  }
}

uint32_t RknnDevice::queued(uint32_t core) {
  CoreState& state = cores_[core];
  kernel::ScopedMutex guard(state.core->mutex());
  return state.working ? state.count : UINT32_MAX;
}

SubmitError RknnDevice::submit(const RknnJobDescription& job, RknnJobHandle* handle) {
  *handle = RknnJobHandle{};
  if (!started() || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return SubmitError::Stopped;
  if (job.task_count == 0 || job.task_count > kMaxTasksPerJob) [[unlikely]] return SubmitError::BadTask;
  for (uint32_t i = 0; i < job.task_count; ++i) {
    RegcmdCheck check;
    const CoreError error = RknnCore::check_task(*space_, job.tasks[i].regcmd, job.tasks[i].regcmd_words, &check);
    if (error == CoreError::NotMapped) [[unlikely]] return SubmitError::NotMapped;
    if (error != CoreError::None) [[unlikely]] return SubmitError::BadTask;
  }
  uint32_t chosen = UINT32_MAX;
  if (job.core >= 0) {
    if (static_cast<uint32_t>(job.core) >= core_count_ || !__atomic_load_n(&cores_[job.core].working, __ATOMIC_ACQUIRE)) [[unlikely]] return SubmitError::NoCore;
    chosen = static_cast<uint32_t>(job.core);
  } else {
    // An idle core first, else the shortest queue; equal cores take turns.
    const uint32_t first = __atomic_fetch_add(&next_core_, 1u, __ATOMIC_RELAXED);
    uint32_t best = UINT32_MAX;
    for (uint32_t k = 0; k < core_count_; ++k) {
      const uint32_t i = (first + k) % core_count_;
      if (!__atomic_load_n(&cores_[i].working, __ATOMIC_ACQUIRE)) continue;
      const uint32_t waiting = queued(i);
      if (waiting < best) {
        best = waiting;
        chosen = i;
      }
    }
    if (chosen == UINT32_MAX) [[unlikely]] return SubmitError::NoCore;
  }
  CoreState& state = cores_[chosen];
  kernel::ScopedMutex guard(state.core->mutex());
  if (!state.working || !__atomic_load_n(&accepting_, __ATOMIC_ACQUIRE)) [[unlikely]] return state.working ? SubmitError::Stopped : SubmitError::NoCore;
  if (state.count >= kJobQueueDepth) return SubmitError::QueueFull;   // (the caller waits for a job and tries again)
  Job& slot = state.queue[(state.head + state.count) % kJobQueueDepth];
  slot.task_count = job.task_count;
  for (uint32_t i = 0; i < job.task_count; ++i) slot.tasks[i] = job.tasks[i];
  slot.fence = state.timeline.create();   // (under the core's mutex: fences are handed out in queue order)
  ++state.count;
  handle->core = chosen;
  handle->fence = slot.fence;
  if (!state.running) start_next(state);
  return SubmitError::None;
}

driver::FenceStatus RknnDevice::wait(const RknnJobHandle& handle, uint64_t timeout_us) {
  if (handle.fence == 0 || handle.core >= kMaxCores) [[unlikely]] return driver::FenceStatus::Failed;
  driver::FenceTimeline& timeline = cores_[handle.core].timeline;
  uint64_t waited = 0;
  for (;;) {
    if (!threaded()) poll();
    if (timeline.finished(handle.fence)) return timeline.wait(handle.fence, 0);
    if (waited >= timeout_us) return driver::FenceStatus::TimedOut;
    if (threaded()) {
      // (the housekeeping thread and the cores' work threads do the work; this thread only sleeps)
      const uint64_t slice = timeout_us - waited < kHousekeepingUs ? timeout_us - waited : kHousekeepingUs;
      (void)timeline.wait(handle.fence, slice);
      waited += slice;
    } else {
      const uint64_t slice = 100;
      time_->delay_us(slice);
      waited += slice;
    }
  }
}

uint32_t RknnDevice::job_errors(const RknnJobHandle& handle) const {
  if (handle.core >= core_count_ || !cores_[handle.core].core) return 0;
  const CoreState& state = cores_[handle.core];
  kernel::ScopedMutex guard(state.core->mutex());
  for (const FailedJob& failed : state.failed)
    if (failed.fence == handle.fence && handle.fence != 0) return failed.errors;
  return 0;
}

bool RknnDevice::suspend() {
  kernel::ScopedMutex guard(mutex_);
  if (!started_) return true;
  __atomic_store_n(&accepting_, false, __ATOMIC_RELEASE);
  // Every queued job finishes or runs into its timeout: at most the queue's depth times the timeout, and a margin.
  const uint64_t limit = (kJobQueueDepth + 1) * (kJobTimeoutUs + 100'000);
  bool quiet = false;
  for (uint64_t waited = 0; waited <= limit && !quiet; waited += 1000) {
    poll();
    quiet = true;
    for (uint32_t i = 0; i < core_count_; ++i) {
      CoreState& state = cores_[i];
      if (!state.core) continue;
      kernel::ScopedMutex core_guard(state.core->mutex());
      quiet &= state.count == 0;
    }
    if (!quiet) time_->delay_us(1000);
  }
  if (!quiet) [[unlikely]] {
    __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
    return false;
  }
  for (uint32_t i = 0; i < core_count_; ++i) {
    CoreState& state = cores_[i];
    if (!state.core) continue;
    kernel::ScopedMutex core_guard(state.core->mutex());
    if (state.core->powered()) {
      state.core->power_down();
      ++state.statistics.power_downs;
    }
  }
  return true;
}

void RknnDevice::resume() {
  kernel::ScopedMutex guard(mutex_);
  if (started_ && !stopping_) __atomic_store_n(&accepting_, true, __ATOMIC_RELEASE);
}

RknnCoreStatistics RknnDevice::statistics(uint32_t core) const {
  if (core >= core_count_ || !cores_[core].core) return RknnCoreStatistics{};
  const CoreState& state = cores_[core];
  kernel::ScopedMutex guard(state.core->mutex());
  RknnCoreStatistics s = state.statistics;
  s.resets = state.core->reset_count();
  s.page_faults = static_cast<const RknnCore&>(*state.core).iommu().fault_count();
  s.iommu_bus_errors = static_cast<const RknnCore&>(*state.core).iommu().bus_error_count();
  return s;
}

uint64_t RknnDevice::busy_us() const {
  uint64_t total = 0;
  for (uint32_t i = 0; i < core_count_; ++i) total += statistics(i).busy_us;
  return total;
}

}  // namespace hardware::rknn
