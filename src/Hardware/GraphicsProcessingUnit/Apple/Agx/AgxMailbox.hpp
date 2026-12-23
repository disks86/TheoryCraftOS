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

// The GPU coprocessor's run control and its asc-mailbox-v4 (Agx.md 5.1, 6.1): the only registers of the GPU the OS writes.
//
// The window is the `asc` range (the control block at 0, the mailbox at +0x8000). Senders are serialised by the mailbox's own mutex, so
// send() may be called from several threads; receive() is called by one consumer at a time (the RTKit layer's dispatcher). Neither may be
// called from an interrupt routine (send() sleeps while the FIFO is full).
//
// Interrupts (6.1, 14.1): the v4 mailbox has no enable or acknowledge register, and `recv-not-empty` is level-triggered: it stays asserted
// while the coprocessor-to-AP FIFO holds messages. The interrupt routine therefore empties the FIFO itself (reading RECV0/RECV1 pops it,
// which lowers the line) into a lock-free ring, and receive() takes from that ring. Once interrupt-driven, only the routine reads the
// hardware FIFO, so there is one reader of it at any time. `send-empty` is not used: a full send FIFO is polled every 100 us, the other way
// 6.1 allows, because masking a line at the interrupt controller is not offered to units (see the status file).
#pragma once
#include <stdint.h>
#include "AgxStatus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::agx {

struct MailboxMessage {
  uint64_t payload = 0;
  uint8_t endpoint = 0;
};

class AgxMailbox {
 public:
  static constexpr uint64_t kSendTimeoutUs = 500'000;   // 6.1: give up after 500 ms
  static constexpr uint64_t kSendPollUs = 100;          // 6.1: re-read A2I_CONTROL every 100 us

  // `asc` must hold the control block and the mailbox (at least 0x8000 + 0x4000 bytes).
  AgxMailbox(driver::IRegisterSpace& asc, driver::ITimeSource& time) : asc_(asc), time_(time) {}

  // False when the window is too small to hold the mailbox.
  [[nodiscard]] bool valid() const;

  // Sets CPU_CONTROL.RUN (read-modify-write of bit 4, 5.1). Harmless when the bootloader already started the coprocessor.
  void start_coprocessor();
  bool coprocessor_running();

  // Queues one message: waits while the send FIFO is full (TimedOut after 500 ms), then a write barrier, SEND0, SEND1.
  [[nodiscard]] Status send(MailboxMessage message);

  // Takes one received message if the receive FIFO holds one (RECV0, then RECV1, then a read barrier). False when it is empty.
  [[nodiscard]] bool receive(MailboxMessage* out);

  // A fast, side-effect-free look for an interrupt routine or a poll loop: the receive FIFO holds a message.
  bool has_message();

  // From the interrupt routine (or a wait loop standing in for it): moves every waiting message of the hardware FIFO into the ring, as
  // long as there is room. True when the FIFO held anything (the interrupt was this mailbox's). Lock-free; no sleeping.
  bool drain_from_interrupt();
  // Interrupt-driven: receive() takes only from the ring (the routine is the FIFO's one reader). Off: receive() reads the FIFO.
  void set_interrupt_driven(bool on) { __atomic_store_n(&interrupt_driven_, on, __ATOMIC_RELEASE); }
  bool interrupt_driven() const { return __atomic_load_n(&interrupt_driven_, __ATOMIC_ACQUIRE); }
  // Messages left in the hardware FIFO because the ring was full (the routine runs again while the line stays asserted).
  uint64_t ring_full_events() const { return __atomic_load_n(&ring_full_, __ATOMIC_RELAXED); }

  uint64_t messages_sent() const { return __atomic_load_n(&sent_, __ATOMIC_RELAXED); }
  uint64_t messages_received() const { return __atomic_load_n(&received_, __ATOMIC_RELAXED); }

  static constexpr uint32_t kRingEntries = 1024;   // a power of two

 private:
  [[nodiscard]] bool read_fifo(MailboxMessage* out);

  driver::IRegisterSpace& asc_;
  driver::ITimeSource& time_;
  kernel::Mutex send_lock_;
  uint64_t sent_ = 0, received_ = 0, ring_full_ = 0;
  bool interrupt_driven_ = false;
  bool draining_ = false;   // a producer is inside drain_from_interrupt()
  // Single producer (the interrupt routine), single consumer (receive()); head and tail on lines of their own.
  alignas(kCacheLineSeparation) uint32_t ring_head_ = 0;   // written by the producer
  alignas(kCacheLineSeparation) uint32_t ring_tail_ = 0;   // written by the consumer
  alignas(kCacheLineSeparation) MailboxMessage ring_[kRingEntries];
};

// The mailbox's interrupt path: `recv-not-empty` through IInterruptLines with the fast routine above, the thread half through
// DeferredWork calling the owner's dispatcher, and polling when the platform cannot deliver the line or no thread can run.
//
// A line that was attached but never fires (a platform that numbers the Apple interrupt controller's lines differently, see the status
// file) is caught by the wait loops: when a message has waited in the FIFO for longer than kInterruptGraceUs with the line attached, the
// line is detached and the mailbox polled from then on.
class AgxMailboxInterrupts {
 public:
  static constexpr uint64_t kInterruptGraceUs = 10'000;

  AgxMailboxInterrupts(AgxMailbox& mailbox, driver::ITimeSource& time) : mailbox_(mailbox), time_(time) {}
  ~AgxMailboxInterrupts() { stop(); }
  AgxMailboxInterrupts(const AgxMailboxInterrupts&) = delete;
  AgxMailboxInterrupts& operator=(const AgxMailboxInterrupts&) = delete;

  // Starts the thread half running `dispatch(context)` (it drains the mailbox), then attaches `recv_not_empty` when there is one and the
  // platform delivers it. Without the line the owner's wait loops poll; without a thread they pump. Never fails.
  void start(driver::IInterruptLines* lines, const driver::PlatformInterrupt* recv_not_empty, driver::DeferredWork::Routine dispatch, void* context);
  // Detaches the routine (no core is inside it afterwards), stops the thread half, and gives the FIFO back to receive().
  void stop();
  // A wait loop's step (thread context): without the interrupt, look at the FIFO here and signal the thread half; with it, check that it
  // really arrives; without a thread, run the thread half here.
  void poll();

  bool attached() const { return attached_; }
  bool threaded() const { return work_.threaded(); }
  // The line was given up because it never fired.
  bool fell_back() const { return fell_back_; }
  static bool on_interrupt(void* context);

 private:
  void detach();

  AgxMailbox& mailbox_;
  driver::ITimeSource& time_;
  driver::IInterruptLines* lines_ = nullptr;
  uint32_t line_ = 0;
  bool attached_ = false, started_ = false, fell_back_ = false;
  bool waiting_ = false;         // the wait loop saw a message the routine had not taken ...
  uint64_t waiting_since_ = 0;   // ... first at this time
  driver::DeferredWork work_;
};

}  // namespace hardware::agx
