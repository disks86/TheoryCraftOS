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

// Work a device does for a submit after submit() has returned, on a thread of its own and in the order it was handed over: a device that turns a recorded command
// buffer into its host's commands (VenusDevice) hands the recording over here, so the caller records the next command buffer while this one is turned over and
// sent - the two were one thread's work in turn, and that thread was all a game's frames went through.
//
// Every piece has a number, counted from 1 in the order of push(). wait(n) returns when the pieces up to n are done; whoever needs what a piece does to be done
// (the CPU reading memory it writes, something it uses being destroyed, a submit that must come after it) waits for its number first. The thread itself never
// waits: on it wait() returns at once, so the work may call back into what waits.
//
// A few pieces at most are held (kDepth); push() waits for room, so a caller that hands work over faster than it is done is held to its pace.
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "Utility/ArrayView.hpp"

namespace graphics {

class DeferredSubmits {
 public:
  using Run = void (*)(void* context, void* piece);
  // Called by push() with the piece's number before the thread can take it: the caller marks what the piece uses with it.
  using Numbered = void (*)(void* context, void* piece, uint64_t number);
  static constexpr uint32_t kDepth = 8;

  DeferredSubmits() = default;
  DeferredSubmits(const DeferredSubmits&) = delete;
  DeferredSubmits& operator=(const DeferredSubmits&) = delete;
  ~DeferredSubmits() { stop(); }

  // Starts the thread (once; false when there are no threads yet, or none could be made: the caller then does the work itself). One caller at a time.
  [[nodiscard]] bool start(Run run, void* context, const char* name) {
    if (started()) return true;
    if (!kernel::running()) return false;
    run_ = run;
    context_ = context;
    __atomic_store_n(&stop_, false, __ATOMIC_RELEASE);
    kernel::Thread* thread = kernel::spawn(&DeferredSubmits::main, this, name);
    if (!thread) [[unlikely]] return false;
    __atomic_store_n(&thread_, thread, __ATOMIC_RELEASE);
    return true;
  }
  // Does what is held, then ends the thread. Nothing may be pushed meanwhile.
  void stop() {
    kernel::Thread* thread = __atomic_load_n(&thread_, __ATOMIC_ACQUIRE);
    if (!thread) return;
    wait_all();
    __atomic_store_n(&stop_, true, __ATOMIC_RELEASE);
    work_.set();
    (void)kernel::join(thread);
    __atomic_store_n(&thread_, static_cast<kernel::Thread*>(nullptr), __ATOMIC_RELEASE);
  }
  bool started() const { return __atomic_load_n(&thread_, __ATOMIC_ACQUIRE) != nullptr; }
  // The calling thread is the one that does the work.
  bool on_thread() const {
    const kernel::Thread* thread = __atomic_load_n(&thread_, __ATOMIC_ACQUIRE);
    return thread && kernel::current_thread() == thread;
  }

  // Hands `piece` over; returns its number. Waits while kDepth pieces are held. Not from the thread itself, and only once started.
  uint64_t push(void* piece, Numbered numbered, void* numbered_context) {
    for (;;) {
      mutex_.lock();
      if (count_ < kDepth) break;
      mutex_.unlock();
      wait(done() + 1);   // (room when the oldest is done)
    }
    const uint64_t number = ++pushed_;
    if (numbered) numbered(numbered_context, piece, number);
    ArrayView<void*> ring{pieces_};
    ring[(first_ + count_) % kDepth] = piece;
    ++count_;
    mutex_.unlock();
    work_.set();
    return number;
  }

  uint64_t done() const { return __atomic_load_n(&done_, __ATOMIC_ACQUIRE); }
  // The number of the last piece handed over (0: none yet).
  uint64_t pushed() {
    mutex_.lock();
    const uint64_t number = pushed_;
    mutex_.unlock();
    return number;
  }
  // Returns when the pieces up to `number` are done (at once on the thread itself, which is doing one of them).
  void wait(uint64_t number) {
    if (done() >= number || on_thread()) return;
    for (;;) {
      // (several may wait: one that clears the flag after the thread set it for another only costs that one the timeout, after which it looks again)
      progress_.reset();
      if (done() >= number) return;
      (void)progress_.wait(kLookAgainUs);
    }
  }
  // ... when everything handed over so far is.
  void wait_all() {
    if (!started() || on_thread()) return;
    wait(pushed());
  }

 private:
  static constexpr uint64_t kLookAgainUs = 500;

  static void main(void* self) { static_cast<DeferredSubmits*>(self)->loop(); }
  void loop() {
    for (;;) {
      void* piece = nullptr;
      mutex_.lock();
      if (count_) piece = (ArrayView<void*>{pieces_})[first_];
      mutex_.unlock();
      if (!piece) {
        if (__atomic_load_n(&stop_, __ATOMIC_ACQUIRE)) return;
        (void)work_.wait();
        continue;
      }
      run_(context_, piece);
      mutex_.lock();
      first_ = (first_ + 1) % kDepth;
      --count_;
      mutex_.unlock();
      __atomic_fetch_add(&done_, 1, __ATOMIC_ACQ_REL);   // (after the piece left the list: whoever waits for room finds it)
      progress_.set();
    }
  }

  Run run_ = nullptr;
  void* context_ = nullptr;
  kernel::Thread* thread_ = nullptr;   // (atomic: read by every thread that asks whether it is this one)
  bool stop_ = false;
  kernel::Mutex mutex_;                // the list and pushed_
  void* pieces_[kDepth] = {};          // a ring: first_ the oldest, count_ of them; a piece stays in it while it is done
  uint32_t first_ = 0, count_ = 0;
  uint64_t pushed_ = 0;
  uint64_t done_ = 0;                  // (atomic)
  kernel::Event work_{true};           // a piece was pushed (or stop): the thread looks
  kernel::Event progress_;             // a piece was done: who waits looks
};

}  // namespace graphics
