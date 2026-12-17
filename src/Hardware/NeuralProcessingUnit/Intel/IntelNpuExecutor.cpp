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


#include "Hardware/NeuralProcessingUnit/Intel/IntelNpuExecutor.hpp"
#include "Utility/AllocatedView.hpp"

namespace hardware {

namespace {
constexpr uint64_t kPage = 4096;
constexpr uint64_t whole_pages(uint64_t bytes) { return (bytes + kPage - 1) & ~(kPage - 1); }
}

IntelNpuExecutor::~IntelNpuExecutor() {
  lock();
  drop_context();
  unlock();
}

void IntelNpuExecutor::lock() {
  while (!try_lock()) {
    while (__atomic_load_n(&lock_, __ATOMIC_RELAXED)) __builtin_ia32_pause();
  }
}

void IntelNpuExecutor::drop_context() {
  if (ssid_ != 0) device_.destroy_context(ssid_);   // its queue and mappings go with it
  ssid_ = queue_ = 0;
}

bool IntelNpuExecutor::ensure_queue() {
  if (ssid_ != 0 && device_.context_faulted(ssid_)) drop_context();
  if (ssid_ == 0) {
    if (device_.create_context(&ssid_) != IntelNpuDeviceError::None) { ssid_ = 0; return false; }
    ++context_;
    if (device_.create_queue(ssid_, IntelNpuJsm::kBandNormal, &queue_) != IntelNpuDeviceError::None) { drop_context(); return false; }
  }
  return true;
}

void IntelNpuExecutor::recover_device() {
  ++recoveries_;
  device_.recover(wall_us());
}

// Submits the commands at `address` and services the device until they are done. When the NPU does not answer it is reset, so that it uses no memory afterwards
// (unless the device is Failed then: see memory_is_free()).
IntelNpuExecutor::Status IntelNpuExecutor::start_and_wait(uint64_t address, Result* result) {
  IntelNpuJob job;
  job.batch_buffer = address;
  uint32_t job_id = 0;
  const uint64_t start = config_.clock ? config_.clock->now_us() : 0;
  const IntelNpuDeviceError submitted = device_.submit(ssid_, queue_, job, &job_id);
  if (submitted != IntelNpuDeviceError::None) [[unlikely]] return submitted == IntelNpuDeviceError::Faulted ? Status::Faulted : Status::Rejected;
  IntelNpuJobResult done;
  for (uint32_t i = 0; i < config_.wait_tries; ++i) {
    const IntelNpuServiceResult s = device_.service();
    if (device_.take_job_result(job_id, &done)) {
      result->firmware_status = done.status;
      if (done.outcome != IntelNpuJobOutcome::Completed) [[unlikely]] return done.outcome == IntelNpuJobOutcome::ContextFault ? Status::Faulted : Status::Aborted;
      const uint64_t end = config_.clock ? config_.clock->now_us() : 0;
      if (end > start) __atomic_fetch_add(&busy_us_, end - start, __ATOMIC_RELAXED);
      return done.status == 0 ? Status::Ok : Status::Failed;
    }
    if (s.recovery_needed) [[unlikely]] {
      recover_device();
      device_.take_job_result(job_id, &done);
      return Status::Aborted;
    }
  }
  recover_device();
  device_.take_job_result(job_id, &done);
  return Status::Timeout;
}

// Does `work` with the device to itself, if that is running.
template <class Work>
IntelNpuExecutor::Result IntelNpuExecutor::timed(Work work) {
  Result result;
  lock();
  const uint64_t start = config_.clock ? config_.clock->now_us() : 0;
  if (device_.state() == IntelNpuDeviceState::Running) result.status = work(&result);
  const uint64_t end = config_.clock ? config_.clock->now_us() : 0;
  result.elapsed_us = end > start ? end - start : 0;
  unlock();
  return result;
}

IntelNpuExecutor::Result IntelNpuExecutor::execute(ConstByteView commands) {
  return timed([&](Result* result) {
    if (commands.empty() || commands.size() > config_.max_command_bytes) [[unlikely]] return Status::Empty;
    if (!ensure_queue()) [[unlikely]] return Status::NoMemory;
    const uint64_t bytes = whole_pages(commands.size());
    ArrayView<uint8_t> memory = allocate_dma_view<uint8_t>(allocator_, bytes, kPage);
    if (memory.empty()) [[unlikely]] return Status::NoMemory;
    memory.fill(0);
    memory.first(commands.size()).copy_from(commands);
    flush(memory);
    const IntelNpuDmaExtent extent[1] = {{intel_npu_bus_address(memory.data()), bytes}};
    IntelNpuPageTable::MapFlags flags;
    flags.read_only = true;
    Status status = Status::NoMemory;
    uint64_t va = 0;
    if (device_.map_buffer(ssid_, extent, bytes, flags, &va) == IntelNpuDeviceError::None) {
      status = start_and_wait(va, result);
      if (memory_is_free()) device_.unmap_buffer(ssid_, va, extent);
    }
    if (memory_is_free()) release_view(allocator_, memory);  // else left to the NPU, which could not be reset
    ++jobs_run_;
    jobs_failed_ += status != Status::Ok;
    return status;
  });
}

IntelNpuExecutor::Buffer IntelNpuExecutor::create_buffer(uint64_t bytes, Space space, bool writable) {
  Buffer buffer;
  if (bytes == 0 || bytes > UINT64_MAX - kPage) [[unlikely]] return buffer;
  bytes = whole_pages(bytes);
  ArrayView<uint8_t> memory = allocate_device_view<uint8_t>(allocator_, bytes, kPage);
  if (memory.empty()) [[unlikely]] return buffer;
  memory.fill(0);
  flush(memory);
  const IntelNpuDmaExtent extent[1] = {{intel_npu_bus_address(memory.data()), bytes}};
  IntelNpuPageTable::MapFlags flags;
  flags.read_only = !writable;
  lock();
  const bool mapped = device_.state() == IntelNpuDeviceState::Running && ensure_queue() &&
                      device_.map_buffer(ssid_, extent, bytes, flags, &buffer.address, space == Space::Data) == IntelNpuDeviceError::None;
  buffer.context = context_;
  unlock();
  if (mapped) buffer.memory = memory;
  else release_view(allocator_, memory);
  return buffer;
}

void IntelNpuExecutor::release_buffer(Buffer& buffer) {
  if (buffer.empty()) return;
  lock();
  if (ssid_ != 0 && buffer.context == context_) {
    const IntelNpuDmaExtent extent[1] = {{intel_npu_bus_address(buffer.memory.data()), buffer.memory.size()}};
    device_.unmap_buffer(ssid_, buffer.address, extent);
  }
  const bool free = memory_is_free();
  unlock();
  if (free) release_view(allocator_, buffer.memory);  // else left to the NPU, which could not be reset
  buffer = Buffer();
}

void IntelNpuExecutor::flush(ArrayView<uint8_t> part) const {
  if (!device_.snoop()) intel_npu_flush_cache(part);
}

IntelNpuExecutor::Result IntelNpuExecutor::run(const Buffer& commands) {
  return timed([&](Result* result) {
    if (commands.empty()) [[unlikely]] return Status::Empty;
    if (ssid_ == 0 || commands.context != context_ || device_.context_faulted(ssid_)) [[unlikely]] return Status::Rejected;
    const Status status = start_and_wait(commands.address, result);
    ++jobs_run_;
    jobs_failed_ += status != Status::Ok;
    return status;
  });
}

IntelNpuServiceResult IntelNpuExecutor::poll() {
  IntelNpuServiceResult result;
  if (!try_lock()) return result;   // execute() is running and services the device itself
  const uint32_t arrived = __atomic_load_n(&interrupts_, __ATOMIC_ACQUIRE);
  const bool fresh = arrived != interrupts_seen_;
  interrupts_seen_ = arrived;
  if (device_.state() == IntelNpuDeviceState::Running && (fresh || !config_.interrupts || ++idle_ >= config_.idle_polls)) {
    idle_ = 0;
    result = device_.service();
    if (result.recovery_needed) recover_device();
  }
  unlock();
  return result;
}

}  // namespace hardware
