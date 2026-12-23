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

// The command engine of a virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md sections 6, 10 and 14): the control queue (index 0) and the cursor
// queue (index 1), command buffers in DMA memory, the 24-byte header, response checking, fences and waits.
//
// A command is copied into a slot: one DMA block per slot with the command (and small inline data such as memory entries) at the start and
// room for the response after it. Large device-readable data that the caller already holds in DMA memory (a SUBMIT_3D stream) is chained
// after the command as separate descriptors. A chain is command, data, response (device-writable), as section 6 orders it; a cursor command
// is one device-readable descriptor.
//
// Fences (section 6, "Fences"): every fenced command takes the next number of one 64-bit counter when it is queued, so numbers rise in queue
// order. A command on a ring of a context that has rings is on that ring's timeline (FLAG_INFO_RING_IDX and ring_idx); every other fenced
// command is on the global timeline. A fenced response signals its fence and every lower fence of the same timeline.
//
// Waiting: wait loops reap the used rings themselves, call the owner's idle hook (the interrupt routine when no line is attached, and
// DeferredWork::pump), and delay through the ITimeSource. Every wait is bounded; a command that times out keeps its slot until the device
// answers it (the device still owns its buffers), and its result is dropped then.
//
// Locking: one kernel::Mutex (lock_) over the queues and the slots. It is never held while waiting, while calling the idle hook, or while the
// device is notified... the notification is a register write, done under the lock so that publishes and kicks stay in order.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuTransport.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVirtqueue.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuStatus : uint8_t {
  Ok,
  DeviceError,       // the device answered with an error type (>= 0x1200), or with an OK type other than the one expected
  ShortResponse,     // fewer bytes than the response needs
  Timeout,           // no answer within the wait
  QueueFull,         // no slot or no descriptors became free within the wait
  BadRequest,        // the request itself is malformed (too large, no header)
  NotRunning,        // the engine is stopped or the device was lost
  OutOfMemory,
};
const char* vgpu_status_name(VgpuStatus status);

// What a command is.
struct VgpuRequest {
  ConstByteView command;                            // the whole fixed part, header included (type and ctx_id set by the caller)
  ConstByteView inline_data;                        // copied right after the command (memory entries)
  ArrayView<const VgpuVirtqueue::Segment> data;     // device-readable DMA data the caller owns, chained after the command (kept until answered)
  uint32_t response_bytes = 24;                     // bytes of response expected in the slot (the header at least); 0 on the cursor queue
  // Optional device-writable DMA memory the caller owns, chained after the slot's response part for a response longer than the slot holds
  // (a large capset). The device writes the response as one stream: the first response_bytes go to the slot, the rest here. Kept by the
  // caller until answered. bytes 0: none.
  VgpuVirtqueue::Segment response_tail;
  uint32_t expect = 0;                              // the OK type wanted (0: any OK type)
  bool fence = false;
  int16_t ring = -1;                                // 0..63: a ring of the command's context (FLAG_INFO_RING_IDX)
  uint16_t queue = 0;                               // 0 control, 1 cursor
  uint64_t timeout_us = 0;                          // 0: kDefaultTimeoutUs
};

struct VgpuResult {
  VgpuStatus status = VgpuStatus::NotRunning;
  uint32_t type = 0;          // the response's type (0 if none)
  uint32_t written = 0;       // bytes the device wrote
  uint64_t fence = 0;         // the fence number the command had (0: none)
};

class VgpuControl {
 public:
  static constexpr uint16_t kControlQueue = 0, kCursorQueue = 1, kQueueCount = 2;
  static constexpr uint32_t kSlots = 32;
  static constexpr uint32_t kSlotBytes = 8192;
  static constexpr uint32_t kRequestBytes = 4096;                       // command plus inline data
  static constexpr uint32_t kResponseBytes = kSlotBytes - kRequestBytes;  // the largest response (EDID: 1056; capsets above this are refused)
  static constexpr uint64_t kDefaultTimeoutUs = 5'000'000;                // section 6: 5 s for display info, capset info and capsets
  static constexpr uint64_t kPollIntervalUs = 50;
  static constexpr uint32_t kMaxRings = 64;
  static constexpr uint32_t kHeaderBytes = 24;

  using IdleHook = void (*)(void* context);

  VgpuControl() = default;
  VgpuControl(const VgpuControl&) = delete;
  VgpuControl& operator=(const VgpuControl&) = delete;

  // Allocates the queues and slots and hands the queues to the device (the device must be reset, features accepted). False: nothing kept.
  [[nodiscard]] bool start(allocators::IAllocator& allocator, VgpuTransport& transport, driver::ITimeSource& time, IdleHook idle, void* idle_context,
                           uint16_t vector_control = 0xFFFF, uint16_t vector_cursor = 0xFFFF);
  // Drops everything (after the device was reset: it holds nothing any more). Waiters give up with NotRunning.
  void stop();
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }

  // Sends a command and waits for its answer. `response` (optional) receives the response bytes (as many as fit). For a cursor command the
  // result is Ok as soon as the device has taken the buffer back.
  VgpuResult execute(const VgpuRequest& request, ByteView response = ByteView());
  // Sends a fenced command without waiting: the fence number, 0 if it could not be sent (`*status` says why). fence_done() / wait_fence() tell
  // when it has been answered; a failed answer is remembered (fence_failed()).
  uint64_t submit_async(const VgpuRequest& request, VgpuStatus* status = nullptr);
  [[nodiscard]] bool fence_done(uint64_t fence);
  [[nodiscard]] VgpuStatus wait_fence(uint64_t fence, uint64_t timeout_us);
  bool fence_failed(uint64_t fence) const;

  // Takes every answer the device has given (called by the device's completion work; waiters do it themselves too).
  void reap();
  // Waits until neither queue holds a command (suspend: section 15, 5 s per queue). False on a timeout.
  [[nodiscard]] bool drain(uint64_t timeout_us);

  uint64_t last_fence() const { return __atomic_load_n(&fence_counter_, __ATOMIC_ACQUIRE); }
  uint32_t device_errors() const;
  uint32_t timeouts() const { return __atomic_load_n(&timeouts_, __ATOMIC_RELAXED); }
  uint32_t error_responses() const { return __atomic_load_n(&error_responses_, __ATOMIC_RELAXED); }
  uint32_t last_error_type() const { return __atomic_load_n(&last_error_type_, __ATOMIC_RELAXED); }
  uint32_t last_error_command() const { return __atomic_load_n(&last_error_command_, __ATOMIC_RELAXED); }
  uint32_t busy_slots();

 private:
  struct Slot {
    driver::DmaBuffer memory;
    bool busy = false;
    bool queued = false;      // in a queue, not answered yet
    bool done = false;
    bool abandoned = false;   // its waiter gave up; free it when answered
    bool async = false;       // nobody waits; free it when answered
    bool fence_signalled = false;
    uint16_t queue = 0;
    uint16_t head = 0;
    uint32_t command_type = 0;
    uint32_t expect = 0;
    uint32_t response_bytes = 0;
    uint32_t written = 0;
    uint32_t response_type = 0;
    uint64_t fence = 0;
    uint32_t context = 0;     // the timeline: global, or ring `ring` of `context` when on_ring
    uint16_t ring = 0;
    bool on_ring = false;
  };
  struct FailedFence {
    uint64_t fence = 0;
  };
  static constexpr uint32_t kFailedFences = 32;

  // Slot index or -1; (lock_ held).
  int32_t queue_locked(const VgpuRequest& request, bool async, VgpuStatus* status);
  void reap_locked();
  void complete_locked(Slot& slot, uint32_t written);
  void signal_timeline_locked(const Slot& slot, uint64_t fence);
  void remember_failed_locked(uint64_t fence);
  void release_slot_locked(Slot& slot);
  VgpuStatus result_of_locked(const Slot& slot) const;
  void idle();

  VgpuTransport* transport_ = nullptr;
  driver::ITimeSource* time_ = nullptr;
  IdleHook idle_hook_ = nullptr;
  void* idle_context_ = nullptr;
  VgpuVirtqueue queues_[kQueueCount];
  int8_t head_to_slot_[kQueueCount][VgpuVirtqueue::kMaxSize] = {};
  Slot slots_[kSlots];
  FailedFence failed_[kFailedFences];
  uint32_t failed_next_ = 0;
  kernel::Mutex lock_;
  bool running_ = false;
  uint64_t fence_counter_ = 0;
  uint32_t timeouts_ = 0;
  uint32_t error_responses_ = 0;
  uint32_t last_error_type_ = 0;
  uint32_t last_error_command_ = 0;
};

}  // namespace hardware::virtio_gpu
