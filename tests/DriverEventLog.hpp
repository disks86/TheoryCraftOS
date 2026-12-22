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

// Host tests only: one ordered record that the driver test doubles (RegisterModel, FakeResourceControl, FakeInterruptLines, FakeDriverTime) all write to, so a test can
// assert an order across them ("the clock is enabled before the first register write", "the reset pulse comes after the interrupt is masked").
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <mutex>
#include <string>
#include <vector>

namespace drivertest {

struct EventLog {
  // Read it directly only while no other thread adds (after the threads of a test have been joined).
  std::vector<std::string> events;

  // (locked: the doubles of a test with several threads share one log)
  void add(const std::string& event) {
    std::lock_guard<std::mutex> guard(mutex_);
    events.push_back(event);
  }
  void clear() {
    std::lock_guard<std::mutex> guard(mutex_);
    events.clear();
  }
  uint64_t size() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return events.size();
  }
  // The index of the first event at or after `from` that equals `event`, or -1.
  int64_t find(const std::string& event, uint64_t from = 0) const {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint64_t i = from; i < events.size(); ++i)
      if (events[i] == event) return static_cast<int64_t>(i);
    return -1;
  }
  bool contains(const std::string& event) const { return find(event) >= 0; }
  // True if the events of `wanted` occur in this order (others may lie between them).
  bool in_order(const std::vector<std::string>& wanted) const {
    uint64_t at = 0;
    for (const std::string& w : wanted) {
      const int64_t found = find(w, at);
      if (found < 0) return false;
      at = static_cast<uint64_t>(found) + 1;
    }
    return true;
  }
  void dump() const {
    std::lock_guard<std::mutex> guard(mutex_);
    for (uint64_t i = 0; i < events.size(); ++i) fprintf(stderr, "  [%llu] %s\n", static_cast<unsigned long long>(i), events[i].c_str());
  }

 private:
  mutable std::mutex mutex_;
};

inline std::string hex(uint64_t value) {
  char text[24];
  snprintf(text, sizeof text, "0x%llx", static_cast<unsigned long long>(value));
  return text;
}

}  // namespace drivertest
