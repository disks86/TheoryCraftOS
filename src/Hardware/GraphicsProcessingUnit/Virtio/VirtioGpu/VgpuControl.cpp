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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuShared.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

const char* vgpu_status_name(VgpuStatus status) {
  switch (status) {
    case VgpuStatus::Ok: return "ok";
    case VgpuStatus::DeviceError: return "device error";
    case VgpuStatus::ShortResponse: return "short response";
    case VgpuStatus::Timeout: return "timeout";
    case VgpuStatus::QueueFull: return "queue full";
    case VgpuStatus::BadRequest: return "bad request";
    case VgpuStatus::NotRunning: return "not running";
    case VgpuStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

namespace {
constexpr uint32_t kMaxDataSegments = 8;
// Response types: OK types from 0x1100, errors from 0x1200 (section 6).
constexpr uint32_t kFirstOk = kRespOkNodata;
constexpr uint32_t kFirstError = kRespErrUnspec;
}  // namespace

bool VgpuControl::start(allocators::IAllocator& allocator, VgpuTransport& transport, driver::ITimeSource& time, IdleHook idle, void* idle_context,
                        uint16_t vector_control, uint16_t vector_cursor) {
  stop();
  const uint16_t vectors[kQueueCount] = {vector_control, vector_cursor};
  for (uint16_t q = 0; q < kQueueCount; ++q) {
    const uint16_t max = transport.queue_max_size(q);
    if (max == 0 || !queues_[q].create(allocator, max)) [[unlikely]] {
      stop();
      return false;
    }
  }
  for (Slot& slot : slots_) {
    if (!slot.memory.allocate(allocator, kSlotBytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] {
      stop();
      return false;
    }
  }
  for (uint16_t q = 0; q < kQueueCount; ++q) {
    if (!transport.enable_queue(q, queues_[q].size(), queues_[q].descriptor_bus(), queues_[q].driver_bus(), queues_[q].device_bus(), vectors[q])) [[unlikely]] {
      stop();
      return false;
    }
  }
  kernel::ScopedMutex guard(lock_);
  transport_ = &transport;
  time_ = &time;
  idle_hook_ = idle;
  idle_context_ = idle_context;
  __atomic_store_n(&running_, true, __ATOMIC_RELEASE);
  return true;
}

void VgpuControl::stop() {
  kernel::ScopedMutex guard(lock_);
  __atomic_store_n(&running_, false, __ATOMIC_RELEASE);
  for (Slot& slot : slots_) {
    slot.memory.release();
    slot.busy = slot.queued = slot.done = slot.abandoned = slot.async = slot.fence_signalled = false;
  }
  for (VgpuVirtqueue& queue : queues_) queue.destroy();
  for (auto& map : head_to_slot_)
    for (int8_t& entry : map) entry = -1;
  transport_ = nullptr;
}

void VgpuControl::idle() {
  if (idle_hook_) idle_hook_(idle_context_);
}

uint32_t VgpuControl::device_errors() const { return queues_[0].device_errors() + queues_[1].device_errors(); }

uint32_t VgpuControl::busy_slots() {
  kernel::ScopedMutex guard(lock_);
  uint32_t busy = 0;
  for (const Slot& slot : slots_) busy += slot.busy;
  return busy;
}

int32_t VgpuControl::queue_locked(const VgpuRequest& request, bool async, VgpuStatus* status) {
  if (!running_) [[unlikely]] {
    *status = VgpuStatus::NotRunning;
    return -1;
  }
  const bool cursor = request.queue == kCursorQueue;
  const bool shape_ok = request.queue < kQueueCount && request.command.size() >= kHeaderBytes &&
                        request.command.size() <= kRequestBytes && request.inline_data.size() <= kRequestBytes - request.command.size() &&
                        request.data.size() <= kMaxDataSegments && request.ring < static_cast<int16_t>(kMaxRings) &&
                        (cursor ? request.response_bytes == 0 && !request.fence && request.data.empty() && request.response_tail.bytes == 0
                                : request.response_bytes >= kHeaderBytes && request.response_bytes <= kResponseBytes &&
                                      request.response_tail.bytes <= UINT32_MAX - request.response_bytes);
  if (!shape_ok) [[unlikely]] {
    *status = VgpuStatus::BadRequest;
    return -1;
  }
  int32_t index = -1;
  for (uint32_t i = 0; i < kSlots; ++i) {
    if (!slots_[i].busy) {
      index = static_cast<int32_t>(i);
      break;
    }
  }
  if (index < 0) {
    *status = VgpuStatus::QueueFull;
    return -1;
  }
  Slot& slot = slots_[index];
  const ByteView memory = slot.memory.view();
  const uint64_t request_bytes = request.command.size() + request.inline_data.size();
  memory.first(request.command.size()).copy_from(request.command);
  if (!request.inline_data.empty()) memory.subview(request.command.size(), request.inline_data.size()).copy_from(request.inline_data);
  if (!cursor) memory.subview(kRequestBytes, kHeaderBytes).fill(0);   // no stale type if the device writes less than a header

  VgpuVirtqueue::Segment chain[kMaxDataSegments + 3];
  uint32_t count = 0;
  chain[count++] = {slot.memory.bus(), static_cast<uint32_t>(request_bytes), false};
  for (const VgpuVirtqueue::Segment& s : request.data) chain[count++] = {s.bus, s.bytes, false};
  if (!cursor) chain[count++] = {slot.memory.bus() + kRequestBytes, request.response_bytes, true};
  if (request.response_tail.bytes != 0) chain[count++] = {request.response_tail.bus, request.response_tail.bytes, true};
  const Optional<uint16_t> head = queues_[request.queue].add(ArrayView<const VgpuVirtqueue::Segment>(chain, count));
  if (!head.has_value()) {
    *status = VgpuStatus::QueueFull;   // (also a malformed data segment of zero bytes: the caller's bug, but nothing was queued)
    for (const VgpuVirtqueue::Segment& s : request.data)
      if (s.bytes == 0) [[unlikely]] *status = VgpuStatus::BadRequest;
    return -1;
  }
  // The header fields the engine owns: flags, the fence number, the ring.
  uint32_t flags = 0;
  uint64_t fence = 0;
  if (request.fence) {
    fence = ++fence_counter_;
    flags |= kFlagFence;
    if (request.ring >= 0) flags |= kFlagInfoRingIdx;
  }
  ByteWriter header(memory.first(kHeaderBytes));
  (void)header.reserve(CtrlHdr::kFlags);
  header.le32(flags);
  header.le64(fence);
  (void)header.reserve(CtrlHdr::kRingIdx - CtrlHdr::kCtxId);
  header.u8(request.fence && request.ring >= 0 ? static_cast<uint8_t>(request.ring) : 0);
  header.zeros(CtrlHdr::kPaddingBytes);

  slot.busy = slot.queued = true;
  slot.done = slot.abandoned = slot.fence_signalled = false;
  slot.async = async;
  slot.queue = request.queue;
  slot.head = head.value();
  ByteReader type(request.command);
  slot.command_type = type.le32();
  slot.expect = request.expect;
  slot.response_bytes = request.response_bytes + request.response_tail.bytes;   // (checked above not to wrap)
  slot.written = slot.response_type = 0;
  slot.fence = fence;
  ByteReader context(request.command.subview(CtrlHdr::kCtxId, 4));
  slot.context = context.le32();
  slot.on_ring = request.fence && request.ring >= 0;
  slot.ring = slot.on_ring ? static_cast<uint16_t>(request.ring) : 0;
  head_to_slot_[request.queue][slot.head] = static_cast<int8_t>(index);
  if (queues_[request.queue].publish()) transport_->notify(request.queue);
  *status = VgpuStatus::Ok;
  return index;
}

void VgpuControl::reap() {
  kernel::ScopedMutex guard(lock_);
  reap_locked();
}

void VgpuControl::reap_locked() {
  if (!running_) return;
  for (uint16_t q = 0; q < kQueueCount; ++q) {
    for (;;) {
      VgpuVirtqueue::Used used;
      const VgpuVirtqueue::Take taken = queues_[q].take(&used);
      if (taken == VgpuVirtqueue::Take::None) break;
      if (taken == VgpuVirtqueue::Take::DeviceError) [[unlikely]] continue;
      const int8_t index = head_to_slot_[q][used.head];
      head_to_slot_[q][used.head] = -1;
      if (index < 0 || !slots_[index].busy || !slots_[index].queued) [[unlikely]] continue;
      complete_locked(slots_[index], used.written);
    }
  }
}

void VgpuControl::complete_locked(Slot& slot, uint32_t written) {
  slot.queued = false;
  slot.done = true;
  slot.written = written;
  uint32_t flags = 0;
  uint64_t fence_id = 0;
  if (slot.queue == kControlQueue && written >= kHeaderBytes) {
    ByteReader response(slot.memory.view().subview(kRequestBytes, kHeaderBytes));
    slot.response_type = response.le32();
    flags = response.le32();
    fence_id = response.le64();
  }
  const VgpuStatus status = result_of_locked(slot);
  if (status == VgpuStatus::DeviceError) [[unlikely]] {
    // Section 6: an error response is logged with the command type; it is not retried.
    __atomic_fetch_add(&error_responses_, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&last_error_type_, slot.response_type, __ATOMIC_RELAXED);
    __atomic_store_n(&last_error_command_, slot.command_type, __ATOMIC_RELAXED);
  }
  if (slot.fence != 0) {
    slot.fence_signalled = true;
    if (status != VgpuStatus::Ok) [[unlikely]] remember_failed_locked(slot.fence);
    // The device completes the fences of one timeline in order: this one signals every lower one of the same timeline.
    if ((flags & kFlagFence) != 0 && fence_id == slot.fence) signal_timeline_locked(slot, slot.fence);
  }
  if (slot.async || slot.abandoned) release_slot_locked(slot);
}

void VgpuControl::signal_timeline_locked(const Slot& done, uint64_t fence) {
  for (Slot& other : slots_) {
    if (!other.busy || other.fence == 0 || other.fence >= fence || other.fence_signalled) continue;
    const bool same = other.on_ring == done.on_ring && (!done.on_ring || (other.context == done.context && other.ring == done.ring));
    if (same) other.fence_signalled = true;
  }
}

void VgpuControl::remember_failed_locked(uint64_t fence) {
  failed_[failed_next_].fence = fence;
  failed_next_ = (failed_next_ + 1) % kFailedFences;
}

bool VgpuControl::fence_failed(uint64_t fence) const {
  for (const FailedFence& f : failed_)
    if (f.fence == fence && fence != 0) return true;
  return false;
}

void VgpuControl::release_slot_locked(Slot& slot) {
  slot.busy = slot.queued = slot.done = slot.abandoned = slot.async = false;
}

VgpuStatus VgpuControl::result_of_locked(const Slot& slot) const {
  if (slot.queue == kCursorQueue) return VgpuStatus::Ok;   // no response: taken back means done
  if (slot.written < kHeaderBytes) [[unlikely]] return VgpuStatus::ShortResponse;
  if (slot.response_type >= kFirstError || slot.response_type < kFirstOk) [[unlikely]] return VgpuStatus::DeviceError;
  if (slot.expect != 0 && slot.response_type != slot.expect) [[unlikely]] return VgpuStatus::DeviceError;
  if (slot.written < slot.response_bytes) [[unlikely]] return VgpuStatus::ShortResponse;
  return VgpuStatus::Ok;
}

VgpuResult VgpuControl::execute(const VgpuRequest& request, ByteView response) {
  VgpuResult result;
  driver::ITimeSource* time = time_;
  if (!time || !running()) [[unlikely]] return result;
  const uint64_t timeout = request.timeout_us ? request.timeout_us : kDefaultTimeoutUs;
  const uint64_t start = time->now_us();
  int32_t index = -1;
  for (;;) {
    VgpuStatus status = VgpuStatus::Ok;
    {
      kernel::ScopedMutex guard(lock_);
      reap_locked();
      index = queue_locked(request, false, &status);
    }
    if (index >= 0) break;
    if (status != VgpuStatus::QueueFull) [[unlikely]] {
      result.status = status;
      return result;
    }
    // Section 6: with no room, kick and wait for completions to free slots.
    if (time->now_us() - start >= timeout) [[unlikely]] {
      __atomic_fetch_add(&timeouts_, 1u, __ATOMIC_RELAXED);
      result.status = VgpuStatus::QueueFull;
      return result;
    }
    idle();
    time->delay_us(kPollIntervalUs);
  }
  for (;;) {
    {
      kernel::ScopedMutex guard(lock_);
      if (!running_) [[unlikely]] {
        result.status = VgpuStatus::NotRunning;
        return result;
      }
      reap_locked();
      Slot& slot = slots_[index];
      if (slot.done) {
        result.status = result_of_locked(slot);
        result.type = slot.response_type;
        result.written = slot.written;
        result.fence = slot.fence;
        if (!response.empty() && slot.queue == kControlQueue) {
          const uint64_t bytes = slot.written < response.size() ? slot.written : response.size();
          const uint64_t available = bytes < kResponseBytes ? bytes : kResponseBytes;
          response.first(available).copy_from(slot.memory.view().subview(kRequestBytes, available));
        }
        release_slot_locked(slot);
        return result;
      }
      if (time->now_us() - start >= timeout) [[unlikely]] {
        slot.abandoned = true;   // the device still owns its buffers: the slot stays busy until it answers
        __atomic_fetch_add(&timeouts_, 1u, __ATOMIC_RELAXED);
        result.status = VgpuStatus::Timeout;
        result.fence = slot.fence;
        if (slot.fence) remember_failed_locked(slot.fence);
        return result;
      }
    }
    idle();
    time->delay_us(kPollIntervalUs);
  }
}

uint64_t VgpuControl::submit_async(const VgpuRequest& request, VgpuStatus* status) {
  VgpuStatus local = VgpuStatus::Ok;
  VgpuStatus& out = status ? *status : local;
  if (!request.fence) [[unlikely]] {
    out = VgpuStatus::BadRequest;
    return 0;
  }
  kernel::ScopedMutex guard(lock_);
  reap_locked();
  const int32_t index = queue_locked(request, true, &out);
  return index < 0 ? 0 : slots_[index].fence;
}

bool VgpuControl::fence_done(uint64_t fence) {
  kernel::ScopedMutex guard(lock_);
  reap_locked();
  if (fence == 0 || fence > fence_counter_) [[unlikely]] return false;
  for (const Slot& slot : slots_)
    if (slot.busy && slot.fence == fence && !slot.fence_signalled) return false;
  return true;
}

VgpuStatus VgpuControl::wait_fence(uint64_t fence, uint64_t timeout_us) {
  driver::ITimeSource* time = time_;
  if (!time) [[unlikely]] return VgpuStatus::NotRunning;
  if (fence == 0 || fence > last_fence()) [[unlikely]] return VgpuStatus::BadRequest;
  const uint64_t start = time->now_us();
  for (;;) {
    if (!running()) [[unlikely]] return VgpuStatus::NotRunning;
    if (fence_done(fence)) return fence_failed(fence) ? VgpuStatus::DeviceError : VgpuStatus::Ok;
    if (time->now_us() - start >= timeout_us) [[unlikely]] return VgpuStatus::Timeout;
    idle();
    time->delay_us(kPollIntervalUs);
  }
}

bool VgpuControl::drain(uint64_t timeout_us) {
  driver::ITimeSource* time = time_;
  if (!time || !running()) return true;
  const uint64_t start = time->now_us();
  for (;;) {
    {
      kernel::ScopedMutex guard(lock_);
      reap_locked();
      bool queued = false;
      for (const Slot& slot : slots_) queued |= slot.busy && slot.queued;
      if (!queued) return true;
    }
    if (time->now_us() - start >= timeout_us) [[unlikely]] return false;
    idle();
    time->delay_us(kPollIntervalUs);
  }
}

}  // namespace hardware::virtio_gpu
