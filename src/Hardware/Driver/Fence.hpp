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

// "Job n has finished": the sync primitive between a unit's submission path and whoever waits for the result. A timeline hands out increasing numbers; the
// unit signals them in order from its completion path (the thread half of its interrupt), and any number of threads wait for one with a timeout. A job that
// was abandoned (hang recovery, device lost) is signalled as failed, so waiters never block forever. One timeline per independent queue of the hardware (an
// engine, a ring, an NPU core): numbers of different timelines are unrelated.
//
// Built on kernel::Mutex and kernel::ConditionVariable. signal() must run in a thread, not in an interrupt handler.
#pragma once
#include <stdint.h>
#include "Kernel/Sync.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::driver {

enum class FenceStatus : uint8_t {
  Done,
  Failed,     // the job was abandoned; its results are not valid
  TimedOut,   // not finished within the wait (it may still finish)
};

class FenceTimeline {
 public:
  static constexpr uint32_t kRememberedFailures = 32;

  // The number of the next job: wait() for it returns once it, or a later one, was signalled. Never 0.
  uint64_t create() { return __atomic_add_fetch(&created_, 1u, __ATOMIC_ACQ_REL); }
  uint64_t last_created() const { return __atomic_load_n(&created_, __ATOMIC_ACQUIRE); }
  uint64_t last_signalled() const { return __atomic_load_n(&signalled_, __ATOMIC_ACQUIRE); }
  // No lock: for a fast "is it done yet" before waiting.
  bool finished(uint64_t fence) const { return last_signalled() >= fence; }

  // Fence `fence` and every earlier one are finished. `failed` marks this one as abandoned (the earlier ones keep what they were signalled with; a fence
  // skipped over counts as done). Signalling a number at or below the last one signalled is ignored.
  void signal(uint64_t fence, bool failed = false) {
    {
      kernel::ScopedMutex guard(mutex_);
      if (fence <= signalled_) return;
      if (failed) {
        failures_[failure_next_ % kRememberedFailures] = fence;
        ++failure_next_;
      }
      __atomic_store_n(&signalled_, fence, __ATOMIC_RELEASE);
    }
    changed_.notify_all();
  }
  // Waits for `fence`. `timeout_us` 0 only looks. A failure is remembered for the last kRememberedFailures failed fences; older ones answer Done.
  [[nodiscard]] FenceStatus wait(uint64_t fence, uint64_t timeout_us) {
    kernel::ScopedMutex guard(mutex_);
    while (signalled_ < fence) {
      if (timeout_us == 0) return FenceStatus::TimedOut;
      // (a spurious wake starts the whole timeout again: the waits here are bounded by the unit's own job timeout, which signals the fence as failed)
      if (!changed_.wait(mutex_, timeout_us) && signalled_ < fence) return FenceStatus::TimedOut;
    }
    const uint32_t remembered = failure_next_ < kRememberedFailures ? failure_next_ : kRememberedFailures;
    for (uint32_t i = 0; i < remembered; ++i)
      if (failures_[i] == fence) return FenceStatus::Failed;
    return FenceStatus::Done;
  }

 private:
  uint64_t created_ = 0;
  // Written by the completion path, read by every waiter: on its own line, away from created_ (written by the submitting threads).
  alignas(kCacheLineBytes) uint64_t signalled_ = 0;
  kernel::Mutex mutex_;
  kernel::ConditionVariable changed_;
  uint64_t failures_[kRememberedFailures] = {};
  uint32_t failure_next_ = 0;
};

}  // namespace hardware::driver
