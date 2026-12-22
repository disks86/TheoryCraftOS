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

// Host test IFirmwareCall: records every call in the shared EventLog ("smc 0x82000003 0xff 0x14c 0x8 0x1") and answers what the test scripted.
#pragma once
#include <stdint.h>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/FirmwareCall.hpp"

namespace drivertest {

class FakeFirmwareCall final : public hardware::driver::IFirmwareCall {
 public:
  struct Call {
    uint32_t function;
    uint64_t a1, a2, a3, a4;
  };
  explicit FakeFirmwareCall(EventLog* log = nullptr) : log_(log) {}

  bool is_available = true;     // available(): false makes a driver skip its calls
  uint64_t result = 0;          // what call() answers once the script is used up

  // The next calls answer these, in order.
  void script(std::initializer_list<uint64_t> results) {
    std::lock_guard<std::mutex> guard(mutex_);
    script_.insert(script_.end(), results);
  }
  bool available() const override { return is_available; }
  uint64_t call(uint32_t function, uint64_t a1, uint64_t a2, uint64_t a3, uint64_t a4 = 0) override {
    std::lock_guard<std::mutex> guard(mutex_);
    calls_.push_back({function, a1, a2, a3, a4});
    if (log_) log_->add("smc " + hex(function) + " " + hex(a1) + " " + hex(a2) + " " + hex(a3) + " " + hex(a4));
    if (!is_available) return ~uint64_t{0};
    if (script_.empty()) return result;
    const uint64_t value = script_.front();
    script_.pop_front();
    return value;
  }
  std::vector<Call> calls() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return calls_;
  }
  uint64_t call_count() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return calls_.size();
  }

 private:
  mutable std::mutex mutex_;
  EventLog* log_;
  std::vector<Call> calls_;
  std::deque<uint64_t> script_;
};

}  // namespace drivertest
