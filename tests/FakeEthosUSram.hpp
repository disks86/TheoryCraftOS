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

// Host tests only: the CPU's window onto an `mmio-sram` pool (docs/Hardware/Arm/EthosU.md 4) as plain bytes behind IRegisterSpace. Accesses must be
// naturally aligned and inside the window (as on the bus); a misaligned or outside access is a violation. A "sram zeroed" line goes to the event log
// when the last byte becomes 0 after a write, so a test can put the zeroing in order with the NPU's register writes.
#pragma once
#include <stdint.h>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeEthosUSram final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeEthosUSram(uint64_t bytes, EventLog* log = nullptr) : bytes_(bytes, 0xA5), log_(log) {}

  uint64_t read(uint64_t offset, uint8_t width) override {
    std::lock_guard<std::mutex> g(m_);
    if (!valid(offset, width)) return ~uint64_t{0};
    uint64_t value = 0;
    for (uint8_t b = 0; b < width; ++b) value |= uint64_t{bytes_[offset + b]} << (8 * b);
    return value;
  }
  void write(uint64_t offset, uint8_t width, uint64_t value) override {
    bool zeroed = false;
    {
      std::lock_guard<std::mutex> g(m_);
      if (!valid(offset, width)) return;
      for (uint8_t b = 0; b < width; ++b) bytes_[offset + b] = static_cast<uint8_t>(value >> (8 * b));
      ++writes_;
      zeroed = offset + width == bytes_.size() && all_zero_locked();
    }
    if (zeroed && log_) log_->add("sram zeroed");
  }
  uint64_t length() const override { return bytes_.size(); }

  void fill(uint8_t value) { std::lock_guard<std::mutex> g(m_); for (uint8_t& b : bytes_) b = value; }
  bool all_zero() const { std::lock_guard<std::mutex> g(m_); return all_zero_locked(); }
  uint64_t writes() const { std::lock_guard<std::mutex> g(m_); return writes_; }
  std::vector<std::string> violations() const { std::lock_guard<std::mutex> g(m_); return violations_; }

 private:
  bool valid(uint64_t offset, uint8_t width) {
    if ((width != 1 && width != 2 && width != 4 && width != 8) || offset % width != 0 || offset > bytes_.size() || width > bytes_.size() - offset) {
      violations_.push_back("sram access at " + std::to_string(offset) + " width " + std::to_string(width));
      return false;
    }
    return true;
  }
  bool all_zero_locked() const {
    for (uint8_t b : bytes_) {
      if (b != 0) return false;
    }
    return true;
  }

  mutable std::mutex m_;
  std::vector<uint8_t> bytes_;
  EventLog* log_;
  uint64_t writes_ = 0;
  std::vector<std::string> violations_;
};

}  // namespace drivertest
