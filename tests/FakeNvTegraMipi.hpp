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

// Host tests only: a model of the Tegra114-210 MIPI calibration block (docs/Hardware/Nvidia/Tegra.md 5.7, 7.6) with literal word offsets.
//
// What it does:
// - Words read what was last written. Every write goes to the EventLog as "m <word> <value>" (hex).
// - MIPI_CAL_STATUS (0x02) is write-1-to-clear. Setting CTRL.START (0x00 bit 0) starts a calibration: STATUS reads ACTIVE (bit 0) for `busy_reads`
//   reads, then DONE (bit 16) with ACTIVE clear; with `stuck` it stays ACTIVE. START reads back 0 once the calibration ends. A START while STATUS still
//   holds DONE from the last run (not cleared, 7.6 step 5) is a violation, and so is a START with no data pad selected.
// - Any access while `clock_on` is false is a violation (the board keeps it from the resource calls).
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraMipi final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeNvTegraMipi(EventLog* log) : log_(log) {}

  bool clock_on = false;
  bool stuck = false;
  uint32_t busy_reads = 3;
  uint32_t calibrations = 0;
  std::vector<std::string> violations;

  uint64_t length() const override { return 0x100; }

  uint64_t read(uint64_t offset, uint8_t) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    check(word);
    if (word == 0x02 && running_) {
      if (!stuck && busy_left_ > 0 && --busy_left_ == 0) {
        running_ = false;
        regs_[0x02] = (get(0x02) & ~1u) | 1u << 16;
        regs_[0x00] = get(0x00) & ~1u;
      } else {
        return get(0x02) | 1u;
      }
    }
    return get(word);
  }
  void write(uint64_t offset, uint8_t, uint64_t value64) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    const uint32_t value = static_cast<uint32_t>(value64);
    check(word);
    char text[48];
    snprintf(text, sizeof(text), "m 0x%x 0x%x", word, value);
    if (log_) log_->add(text);
    if (word == 0x02) {
      regs_[word] = get(word) & ~value;
      return;
    }
    if (word == 0x00 && (value & 1u) && !running_) {
      if (get(0x02) & (1u << 16)) violations.push_back("START with STATUS.DONE not cleared");
      bool any = false;
      for (uint32_t w = 0x05; w <= 0x11; ++w) any |= (get(w) & (1u << 21)) != 0;
      if (!any) violations.push_back("START with no pad selected");
      running_ = true;
      busy_left_ = busy_reads;
      ++calibrations;
    }
    regs_[word] = value;
  }
  uint32_t reg(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(word);
  }
  void set_clock(bool on) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    clock_on = on;
  }

 private:
  uint32_t get(uint32_t word) const {
    const auto found = regs_.find(word);
    return found == regs_.end() ? 0 : found->second;
  }
  void check(uint32_t word) {
    if (!clock_on) violations.push_back("access without clock at word " + std::to_string(word));
  }

  EventLog* log_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
  bool running_ = false;
  uint32_t busy_left_ = 0;
};

}  // namespace drivertest
