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

// Host tests only: a model of the Tegra20-124 HDMI block's register file (docs/Hardware/Nvidia/Tegra.md 5.6, 12.8, 14.2), written from the document with
// literal word offsets (it includes none of the unit's headers).
//
// What it does:
// - Every word reads what was last written (0 at reset). Every write goes to the EventLog as "h <word> <value>" (hex) and is kept in `history`.
// - SOR_PWR (0x055): a write with SETTING_NEW_TRIGGER (bit 31) makes bit 31 read 1 for `pending_reads` reads after the next write without it (the
//   "SETTING_NEW_DONE" write); with `pwr_stuck` it never clears.
// - INT_STATUS (0x0cc) is write-1-to-clear; raise(bits) sets bits and returns whether INT_ENABLE & INT_MASK let them reach the line.
// - SOR_AUDIO_HDA_ELD_BUFWR (0x0bc) writes are collected in `eld_writes`.
// - Any access while `clock_on` is false or `out_of_reset` is false (kept by the test board from the resource calls) is a violation.
//
// Assumptions (from the same agent as the driver): the SOR_PWR pending bit clears by itself after a few reads; nothing else in the block has behaviour.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <mutex>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraHdmi final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeNvTegraHdmi(EventLog* log) : log_(log) {}

  bool clock_on = false, out_of_reset = false;
  bool pwr_stuck = false;
  uint32_t pending_reads = 3;
  std::vector<std::string> violations;
  std::vector<std::pair<uint32_t, uint32_t>> history;
  std::vector<uint32_t> eld_writes;

  uint64_t length() const override { return 0x40000; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    check(offset, bytes, "read");
    if (word == 0x055 && pwr_pending_) {
      if (!pwr_stuck && pending_left_ > 0 && --pending_left_ == 0) {
        pwr_pending_ = false;
        regs_[0x055] &= ~0x80000000u;
      }
      return regs_[0x055] | 0x80000000u;
    }
    return get(word);
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    const uint32_t value = static_cast<uint32_t>(value64);
    check(offset, bytes, "write");
    if (log_) log_->add("h " + hex(word) + " " + hex(value));
    history.emplace_back(word, value);
    if (word == 0x0cc) {   // INT_STATUS: write 1 to clear
      regs_[word] = get(word) & ~value;
      return;
    }
    if (word == 0x0bc) eld_writes.push_back(value);
    if (word == 0x055) {
      if (value & 0x80000000u) {
        armed_ = true;
      } else if (armed_) {
        armed_ = false;
        pwr_pending_ = true;
        pending_left_ = pending_reads;
      }
    }
    regs_[word] = value;
  }

  uint32_t reg(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(word);
  }
  void poke(uint32_t word, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[word] = value;
  }
  bool written(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (const auto& w : history)
      if (w.first == word) return true;
    return false;
  }
  uint32_t write_count(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    uint32_t n = 0;
    for (const auto& w : history) n += w.first == word;
    return n;
  }
  // The values written to `word`, in order.
  std::vector<uint32_t> writes_of(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const auto& w : history)
      if (w.first == word) out.push_back(w.second);
    return out;
  }
  // The device raises interrupt status bits; true if they reach the line (INT_ENABLE & INT_MASK).
  bool raise(uint32_t bits) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[0x0cc] = get(0x0cc) | bits;
    return (bits & get(0x0ce) & get(0x0cd)) != 0;
  }
  void set_power(bool clock, bool reset_released) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    clock_on = clock;
    out_of_reset = reset_released;
  }
  size_t violation_count() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return violations.size();
  }
  void clear_history() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    history.clear();
    eld_writes.clear();
  }

 private:
  static std::string hex(uint32_t v) {
    char text[16];
    snprintf(text, sizeof(text), "0x%x", v);
    return text;
  }
  uint32_t get(uint32_t word) const {
    const auto found = regs_.find(word);
    return found == regs_.end() ? 0 : found->second;
  }
  void check(uint64_t offset, uint8_t bytes, const char* what) {
    if (bytes != 4 || offset % 4 != 0) violations.push_back(std::string("unaligned ") + what + " " + hex(static_cast<uint32_t>(offset)));
    if (!clock_on || !out_of_reset) violations.push_back(std::string(what) + " while unpowered at word " + hex(static_cast<uint32_t>(offset / 4)));
  }

  EventLog* log_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
  bool armed_ = false, pwr_pending_ = false;
  uint32_t pending_left_ = 0;
};

}  // namespace drivertest
