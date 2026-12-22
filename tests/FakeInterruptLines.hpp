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

// Host test IInterruptLines: the test raises a line by hand (from any thread), and the routines attached to it run in the caller, as they would in the
// interrupt handler. Lines are found by number; message lines are handed out from 1000 up.
#pragma once
#include <stdint.h>
#include <map>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/InterruptLines.hpp"

namespace drivertest {

class FakeInterruptLines final : public hardware::driver::IInterruptLines {
 public:
  explicit FakeInterruptLines(EventLog* log = nullptr) : log_(log) {}

  bool refuse_attach = false;       // attach() answers false (a platform without interrupts: the unit must poll)
  uint32_t message_lines_left = 8;  // how many allocate_message_line() still hands out

  bool attach(uint32_t number, bool level, bool active_high, hardware::driver::InterruptRoutine routine, void* context, const char* name) override {
    if (refuse_attach || !routine) return false;
    std::lock_guard<std::mutex> owner(owner_mutex_);
    std::lock_guard<std::mutex> guard(mutex_);
    std::unique_ptr<Line>& line = lines_[number];
    if (!line) line = std::make_unique<Line>();
    if (!line->sharers.add(routine, context)) return false;
    ++line->attached;
    line->level = level;
    line->active_high = active_high;
    if (log_) log_->add("irq attach " + std::to_string(number) + " " + (name ? name : ""));
    return true;
  }
  void detach(uint32_t number, hardware::driver::InterruptRoutine routine, void* context) override {
    std::lock_guard<std::mutex> owner(owner_mutex_);
    Line* line = find(number);
    if (!line) return;
    if (line->sharers.remove(routine, context, [] { std::this_thread::yield(); })) {
      std::lock_guard<std::mutex> guard(mutex_);
      --line->attached;
      if (log_) log_->add("irq detach " + std::to_string(number));
    }
  }
  Optional<MessageLine> allocate_message_line() override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (message_lines_left == 0) return Optional<MessageLine>();
    --message_lines_left;
    const uint32_t number = next_message_++;
    return Optional<MessageLine>(MessageLine{number, 0x40u + (number - 1000u)});
  }

  // The device pulls the line: every attached routine runs. True if one of them said the interrupt was its own.
  bool raise(uint32_t number) {
    Line* line = find(number);
    if (!line) return false;
    const bool handled = line->sharers.dispatch();
    std::lock_guard<std::mutex> guard(mutex_);
    ++line->raised;
    line->unhandled += !handled;
    return handled;
  }
  uint32_t attached(uint32_t number) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = lines_.find(number);
    return found == lines_.end() ? 0 : found->second->attached;
  }
  uint32_t total_attached() const {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t total = 0;
    for (const auto& [number, line] : lines_) total += line->attached;
    return total;
  }
  uint32_t raised(uint32_t number) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = lines_.find(number);
    return found == lines_.end() ? 0 : found->second->raised;
  }
  uint32_t unhandled(uint32_t number) const {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = lines_.find(number);
    return found == lines_.end() ? 0 : found->second->unhandled;
  }

 private:
  struct Line {
    hardware::driver::SharedInterruptLine sharers;
    uint32_t attached = 0, raised = 0, unhandled = 0;
    bool level = true, active_high = true;
  };
  Line* find(uint32_t number) {
    std::lock_guard<std::mutex> guard(mutex_);
    const auto found = lines_.find(number);
    return found == lines_.end() ? nullptr : found->second.get();
  }
  std::mutex owner_mutex_;      // attach and detach, one at a time (SharedInterruptLine leaves that to its owner); never taken by raise()
  mutable std::mutex mutex_;    // the map and the counters
  std::map<uint32_t, std::unique_ptr<Line>> lines_;
  EventLog* log_;
  uint32_t next_message_ = 1000;
};

}  // namespace drivertest
