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

// Host tests only: a driver::ITimeSource whose clock moves only when the driver waits. A poll with a 10 ms timeout "takes" exactly 10 ms and no real time;
// what the device does meanwhile is scheduled with at().
//
// Thread-safe. The clock never goes backwards, and a thread that waited `us` finds it at least `us` later; waits of several threads that overlap are not
// added up (as on a real clock), so a test with threads must not expect an exact time.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <mutex>
#include <string>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeDriverTime final : public hardware::driver::ITimeSource {
 public:
  explicit FakeDriverTime(EventLog* log = nullptr) : log_(log) {}

  uint64_t now_us() const override {
    std::lock_guard<std::mutex> guard(mutex_);
    return now_;
  }
  void delay_us(uint64_t us) override {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      total_delay_ += us;
      ++delays_;
      if (log_) log_->add("delay " + std::to_string(us));
    }
    advance(us);
  }
  // Moves the clock without a wait having been asked for (time passing between two driver calls), running what is due.
  void advance(uint64_t us) {
    uint64_t target;
    {
      std::lock_guard<std::mutex> guard(mutex_);
      target = now_ + us;
    }
    for (;;) {
      std::function<void()> due;
      {
        std::lock_guard<std::mutex> guard(mutex_);
        const auto first = timers_.begin();
        if (first == timers_.end() || first->first > target) {
          if (now_ < target) now_ = target;   // (never backwards: another thread may have waited past this one's target meanwhile)
          return;
        }
        if (now_ < first->first) now_ = first->first;
        due = std::move(first->second);
        timers_.erase(first);
      }
      due();   // (unlocked: it may read the clock or schedule more)
    }
  }
  // Runs `action` when the clock reaches now + `after_us` (during the delay_us or advance that passes it).
  void at(uint64_t after_us, std::function<void()> action) {
    std::lock_guard<std::mutex> guard(mutex_);
    timers_.emplace(now_ + after_us, std::move(action));
  }
  uint64_t total_delay_us() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return total_delay_;
  }
  uint64_t delay_count() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return delays_;
  }

 private:
  mutable std::mutex mutex_;
  EventLog* log_;
  uint64_t now_ = 1000000;   // (not 0: a driver that treats 0 as "never" is caught)
  uint64_t total_delay_ = 0, delays_ = 0;
  std::multimap<uint64_t, std::function<void()>> timers_;
};

}  // namespace drivertest
