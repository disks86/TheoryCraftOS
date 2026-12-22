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

// Device interrupts for driver units: one interface over the GIC (ARM), the driver-unit MSI vectors (x86-64) and a fake that a test raises by hand.
//
// A unit attaches a fast routine to a line. It runs in interrupt context, on any core, possibly while the unit's own thread is in the middle of a
// register sequence: it may only read and write the device's registers and touch atomics, must not allocate, sleep or take a Mutex, and answers whether the
// interrupt was its device's (lines are shared: the RK3588 NPU core and its IOMMU use one). The work that follows (starting the next task, completing a
// fence) belongs in a thread: DeferredWork below, signalled from the fast routine.
//
//   static bool on_interrupt(void* context) { return static_cast<Core*>(context)->acknowledge(); }   // reads the status, masks, work_.signal()
//   if (!lines.attach(device.interrupts[0].number, true, true, &on_interrupt, &core, "rknn")) ... poll instead
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/Optional.hpp"

namespace hardware::driver {

using InterruptRoutine = bool (*)(void* context);

class IInterruptLines {
 public:
  // Attaches `routine` to line `number` (PlatformInterrupt::number, or a number from allocate_message_line()). Several routines may share a line; each is
  // called until one says the interrupt was its own... all are called on a level-triggered line, since more than one device may be asking. False if the
  // platform has no way to deliver the line (the unit then polls), or the line's table is full.
  [[nodiscard]] virtual bool attach(uint32_t number, bool level, bool active_high, InterruptRoutine routine, void* context, const char* name) = 0;
  // Detaches it and returns only when no core is still inside the routine, so the context may be destroyed afterwards. Must not be called from the routine.
  virtual void detach(uint32_t number, InterruptRoutine routine, void* context) = 0;
  // A line for a message-signalled interrupt (PCI MSI / MSI-X) that no firmware table numbers, and what to program into the device for it: on x86-64
  // `vector` is the interrupt vector for the message data. Empty when there are none left or the platform has no message interrupts here.
  struct MessageLine {
    uint32_t number = 0;
    uint32_t vector = 0;
  };
  virtual Optional<MessageLine> allocate_message_line() = 0;

 protected:
  constexpr IInterruptLines() = default;
  ~IInterruptLines() = default;
};

// The routines sharing one line, and the bookkeeping that lets detach() wait for a running one. Lock-free on the interrupt side: dispatch() takes no lock, so
// it can run in an interrupt handler on every architecture; attach() and detach() are serialized by the owner (a Mutex in the implementations).
class SharedInterruptLine {
 public:
  static constexpr uint32_t kMaxSharers = 4;

  [[nodiscard]] bool add(InterruptRoutine routine, void* context) {
    for (Sharer& s : sharers_) {
      if (__atomic_load_n(&s.routine, __ATOMIC_RELAXED) != nullptr) continue;
      __atomic_store_n(&s.context, context, __ATOMIC_RELAXED);
      __atomic_store_n(&s.routine, routine, __ATOMIC_RELEASE);   // published last: a dispatch that sees the routine sees its context
      return true;
    }
    return false;
  }
  // Takes it out and waits until no dispatch is running. `relax` is called while waiting (cpu_relax in the kernel, a yield in tests).
  template <class Relax>
  bool remove(InterruptRoutine routine, void* context, Relax&& relax) {
    bool found = false;
    for (Sharer& s : sharers_) {
      if (__atomic_load_n(&s.routine, __ATOMIC_RELAXED) == routine && __atomic_load_n(&s.context, __ATOMIC_RELAXED) == context) {
        // Sequentially consistent, here and in dispatch(): this side stores the slot and then loads the count, the other side raises the count and then
        // loads the slot, and with weaker orders both could miss the other's store (the routine would then run after remove() returned).
        __atomic_store_n(&s.routine, static_cast<InterruptRoutine>(nullptr), __ATOMIC_SEQ_CST);
        found = true;
        break;
      }
    }
    while (__atomic_load_n(&running_, __ATOMIC_SEQ_CST) != 0) relax();
    return found;
  }
  bool empty() const {
    for (const Sharer& s : sharers_)
      if (__atomic_load_n(&s.routine, __ATOMIC_RELAXED) != nullptr) return false;
    return true;
  }
  // Calls every routine; true if one of them took the interrupt.
  bool dispatch() {
    __atomic_fetch_add(&running_, 1u, __ATOMIC_SEQ_CST);
    bool handled = false;
    for (Sharer& s : sharers_) {
      const InterruptRoutine routine = __atomic_load_n(&s.routine, __ATOMIC_SEQ_CST);
      if (routine) handled |= routine(__atomic_load_n(&s.context, __ATOMIC_RELAXED));
    }
    __atomic_fetch_sub(&running_, 1u, __ATOMIC_ACQ_REL);
    return handled;
  }

 private:
  struct Sharer {
    InterruptRoutine routine = nullptr;
    void* context = nullptr;
  };
  Sharer sharers_[kMaxSharers];
  uint32_t running_ = 0;
};

// The thread half of an interrupt: a routine that runs in a thread of its own each time signal() is called (calls that come while it runs are folded into
// one more run). Where no thread can be started (before the scheduler runs; single-threaded host tests) the owner calls pump() from its own loop instead.
class DeferredWork {
 public:
  using Routine = void (*)(void* context);

  DeferredWork() = default;
  ~DeferredWork() { stop(); }
  DeferredWork(const DeferredWork&) = delete;
  DeferredWork& operator=(const DeferredWork&) = delete;

  // Sets the routine and tries to start its thread. False: there is no thread, and the routine runs only from pump().
  bool start(const char* name, Routine routine, void* context) {
    routine_ = routine;
    context_ = context;
    __atomic_store_n(&stopping_, false, __ATOMIC_RELEASE);
    thread_ = kernel::spawn(&thread_main, this, name);
    return thread_ != nullptr;
  }
  bool threaded() const { return thread_ != nullptr; }
  // From any context, interrupt handlers included.
  void signal() {
    __atomic_store_n(&pending_, true, __ATOMIC_RELEASE);
    event_.set();   // (always, thread or not: a signal that arrives while start() or stop() runs must not read thread_, and is not lost)
  }
  // Runs the routine now, in the caller, if it was signalled. True if it ran.
  bool pump() {
    if (!routine_ || !__atomic_exchange_n(&pending_, false, __ATOMIC_ACQ_REL)) return false;
    routine_(context_);
    return true;
  }
  // Ends the thread (after the run in progress). The routine is not called again.
  void stop() {
    if (!thread_) {
      routine_ = nullptr;
      return;
    }
    __atomic_store_n(&stopping_, true, __ATOMIC_RELEASE);
    event_.set();
    (void)kernel::join(thread_, 0);
    thread_ = nullptr;
    routine_ = nullptr;
  }

 private:
  static void thread_main(void* argument) {
    DeferredWork* self = static_cast<DeferredWork*>(argument);
    for (;;) {
      (void)self->event_.wait(0);
      if (__atomic_load_n(&self->stopping_, __ATOMIC_ACQUIRE)) return;
      if (__atomic_exchange_n(&self->pending_, false, __ATOMIC_ACQ_REL)) self->routine_(self->context_);
    }
  }
  Routine routine_ = nullptr;
  void* context_ = nullptr;
  kernel::Thread* thread_ = nullptr;
  kernel::Event event_{true};   // auto-reset
  bool pending_ = false;
  bool stopping_ = false;
};

}  // namespace hardware::driver
