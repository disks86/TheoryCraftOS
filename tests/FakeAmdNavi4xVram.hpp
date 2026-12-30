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

// Host tests only: the CPU-visible part of a Navi 4x GPU's video memory as the frame-buffer BAR (BAR 0) shows it, as an
// IRegisterSpace over plain memory. Accesses are bounds- and alignment-checked (a bad one is recorded, reads all ones and is dropped),
// 64-bit writes are counted, and the whole aperture can be made to read all ones like a device that fell off the bus.
#pragma once
#include <stdint.h>
#include <string.h>
#include <mutex>
#include <string>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNavi4xVram final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeNavi4xVram(uint64_t bytes) : memory_(bytes, 0xA5) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!ok(offset, bytes, "read")) return ~uint64_t{0};
    if (dead_) return ~uint64_t{0};
    uint64_t value = 0;
    memcpy(&value, memory_.data() + offset, bytes);
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!ok(offset, bytes, "write") || dead_) return;
    memcpy(memory_.data() + offset, &value, bytes);
    ++writes_;
  }
  uint64_t length() const override { return memory_.size(); }

  uint64_t peek64(uint64_t offset) {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t value = 0;
    if (offset <= memory_.size() - 8) memcpy(&value, memory_.data() + offset, 8);
    return value;
  }
  // Bulk test access (no access counted): a copy of [offset, offset + bytes), and a fill of it (the BIST of a memory training).
  std::vector<uint8_t> snapshot(uint64_t offset, uint64_t bytes) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (offset > memory_.size() || bytes > memory_.size() - offset) return {};
    return std::vector<uint8_t>(memory_.begin() + static_cast<ptrdiff_t>(offset), memory_.begin() + static_cast<ptrdiff_t>(offset + bytes));
  }
  void fill(uint64_t offset, uint64_t bytes, uint8_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    if (offset > memory_.size() || bytes > memory_.size() - offset) return;
    memset(memory_.data() + offset, value, bytes);
  }
  uint64_t writes() {
    std::lock_guard<std::mutex> guard(mutex_);
    return writes_;
  }
  void set_dead(bool dead) {
    std::lock_guard<std::mutex> guard(mutex_);
    dead_ = dead;
  }
  std::vector<std::string> violations() {
    std::lock_guard<std::mutex> guard(mutex_);
    return violations_;
  }

 private:
  bool ok(uint64_t offset, uint8_t bytes, const char* what) {
    const bool good = (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8) && offset <= memory_.size() && bytes <= memory_.size() - offset &&
                      (offset & (bytes - 1)) == 0;
    if (!good) violations_.push_back(std::string("vram ") + what + " at " + std::to_string(offset) + " width " + std::to_string(bytes));
    return good;
  }

  std::mutex mutex_;
  std::vector<uint8_t> memory_;
  std::vector<std::string> violations_;
  uint64_t writes_ = 0;
  bool dead_ = false;
};

}  // namespace drivertest
