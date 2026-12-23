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

// Fences of a VMware SVGA device (Svga.md 10.4, 14, 15).
//
// A fence is SVGA_CMD_FENCE {sequence} in the command stream. When the device has executed everything before it, it stores the sequence in
// SVGA_FIFO_FENCE (SVGA II) or SVGA_REG_FENCE (SVGA3) and raises SVGA_IRQFLAG_ANY_FENCE. Sequences are 32-bit, non-zero and wrap; a sequence s has passed
// when (last read - s) < 2^24 (Linux's interrupt-path rule; with fewer than 2^24 outstanding fences, which kOutstanding guarantees, it agrees with the
// 2^31 rule of its fence manager). The unit's waiters see a driver::FenceTimeline: emit() hands out its next number and keeps the pair {number,
// sequence} in a small in-order ring; update() reads the device's fence and signals every number whose sequence has passed.
//
// Waiting (wait()):
//   - with the fence goal (one waiter at a time): SVGA II with SVGA_CAP_IRQMASK, a line, and FIFO SVGA_FIFO_FENCE_GOAL: the SDK's SVGA_SyncToFence
//     (goal written, FENCE_GOAL enabled (acknowledged first), checked again, the doorbell, checked once more, sleep, mask cleared). SVGA3 with
//     SVGA_CAP2_EXTRA_REGS: SVGA_REG_FENCE_GOAL (84) = the sequence and SVGA_IRQFLAG_REG_FENCE_GOAL. That register's comparison is not described by any
//     source (Svga.md 19); the wait re-reads the fence every slice, so a goal that never fires only costs latency.
//   - otherwise with ANY_FENCE enabled for the time of the wait, or by polling.
//   - without fence support (no command buffers, no CMD_BUFFERS_2, no SVGA_FIFO_CAP_FENCE: QEMU) no command is emitted; the wait is SYNC and BUSY polled
//     to 0, after which the unit writes its own counter into SVGA_FIFO_FENCE as Linux does, and everything emitted before is done.
//   The default limit is 5 s (Svga.md 15).
//
// emit() writes through an IVmwSvgaCommandSink (the FIFO or the command buffers). Emitters are serialized so that sequences enter the stream in the
// order they were handed out; a sequence whose command could not be written is taken back.
//
// Lock order: emit lock, then the sink's locks; the ring lock is innermost and never held across a call out. update() takes only the ring lock, so the
// thread half may call it while an emitter waits for room in the sink.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIdentify.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/VMware/Svga/VmwSvgaRegisterFile.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vmw_svga {

// Where commands go: the SVGA II FIFO or the command buffers. Whole commands in, a multiple of 4 bytes.
class IVmwSvgaCommandSink {
 public:
  [[nodiscard]] virtual bool submit_commands(ConstByteView commands) = 0;

 protected:
  constexpr IVmwSvgaCommandSink() = default;
  ~IVmwSvgaCommandSink() = default;
};

// The FIFO as a sink.
class VmwSvgaFifoSink final : public IVmwSvgaCommandSink {
 public:
  explicit VmwSvgaFifoSink(VmwSvgaFifo& fifo) : fifo_(fifo) {}
  [[nodiscard]] bool submit_commands(ConstByteView commands) override { return fifo_.write(commands) == FifoStatus::Ok; }

 private:
  VmwSvgaFifo& fifo_;
};

enum class FenceEmitStatus : uint8_t {
  Ok,
  NotStarted,
  SinkFailed,   // the command could not be written (FIFO locked up, command buffers failed)
  Busy,         // kOutstanding fences outstanding and the oldest did not pass within the wait limit
};

// Whether sequence `sequence` has passed when the device reports `last` (Svga.md 10.4).
constexpr bool fence_sequence_passed(uint32_t last, uint32_t sequence) { return static_cast<uint32_t>(last - sequence) < (1u << 24); }

class VmwSvgaFences {
 public:
  static constexpr uint32_t kOutstanding = 1024;            // far below 2^24 (10.4)
  static constexpr uint64_t kDefaultWaitUs = 5'000'000;     // Svga.md 15

  // `fifo` is the SVGA II FIFO (null on SVGA3).
  VmwSvgaFences(VmwSvgaRegisterFile& registers, VmwSvgaFifo* fifo, VmwSvgaIrq& irq, driver::ITimeSource& time)
      : registers_(registers), fifo_(fifo), irq_(irq), time_(time) {}
  VmwSvgaFences(const VmwSvgaFences&) = delete;
  VmwSvgaFences& operator=(const VmwSvgaFences&) = delete;

  // After enable_device(): `device_fence` is 14.5's value, the counter starts there. `sink` takes the fence commands (null: none can be emitted).
  void start(const VmwSvgaDeviceInfo& info, uint32_t device_fence, IVmwSvgaCommandSink* sink);
  // Abandons every outstanding fence (device lost, shutdown): they are signalled as failed. emit() fails until start() again.
  void stop();
  bool started() const { return started_; }
  // Whether the device stores fences (otherwise the idle fallback is used).
  bool emits_commands() const { return emit_commands_; }
  bool uses_goal() const { return goal_flag_ != 0; }

  // A fence behind everything written to the sink so far. `fence` is the timeline number to wait for.
  [[nodiscard]] FenceEmitStatus emit(uint64_t* fence);
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us = kDefaultWaitUs);
  bool finished(uint64_t fence) const { return timeline_.finished(fence); }
  // Commands were dropped (a command buffer that failed or was lost, 10.3 step 6): a fence among them may never pass. The next wait emits a new fence,
  // whose passing also passes every older sequence. (Not emitted here: this is called from the command-buffer scan, which may run inside an emit.)
  void note_commands_lost() { __atomic_store_n(&lost_, true, __ATOMIC_RELEASE); }
  uint64_t replacement_fences() const { return __atomic_load_n(&replacements_, __ATOMIC_ACQUIRE); }
  // Reads the device's fence and signals what passed. From the thread half (ANY_FENCE, a goal flag) and from waits.
  void update();

  uint32_t last_read() const { return __atomic_load_n(&last_read_, __ATOMIC_ACQUIRE); }
  uint32_t last_sequence() const { return sequence_; }
  uint32_t outstanding() const;
  driver::FenceTimeline& timeline() { return timeline_; }

 private:
  struct Pending {
    uint64_t number;
    uint32_t sequence;
  };
  uint32_t next_sequence(uint32_t s) const { return s + 1 == 0 ? 1u : s + 1; }
  uint32_t read_device();
  [[nodiscard]] driver::FenceStatus wait_impl(uint64_t fence, uint64_t timeout_us, bool emit_lock_held);
  [[nodiscard]] driver::FenceStatus wait_idle_fallback(uint64_t fence, uint64_t timeout_us, bool emit_lock_held);
  bool try_take_goal();

  VmwSvgaRegisterFile& registers_;
  VmwSvgaFifo* fifo_;
  VmwSvgaIrq& irq_;
  driver::ITimeSource& time_;
  IVmwSvgaCommandSink* sink_ = nullptr;
  driver::FenceTimeline timeline_;
  bool started_ = false;
  bool emit_commands_ = false;
  uint32_t goal_flag_ = 0;           // FENCE_GOAL (SVGA II) or REG_FENCE_GOAL (SVGA3); 0: no goal mechanism
  bool goal_taken_ = false;           // (atomic: one goal waiter at a time)
  kernel::Mutex emit_mutex_;
  uint32_t sequence_ = 0;             // the last sequence handed out (emit lock)

  mutable kernel::Mutex ring_mutex_;
  Pending ring_[kOutstanding] = {};
  uint32_t head_ = 0, count_ = 0;     // (ring lock)
  uint32_t last_read_ = 0;
  bool lost_ = false;
  uint64_t replacements_ = 0;
};

}  // namespace hardware::vmw_svga
