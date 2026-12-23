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

// A window of VRAM for the AmdPolaris host tests: plain little-endian bytes behind driver::IRegisterSpace, as the CPU sees VRAM through the
// frame-buffer BAR. Accesses must be naturally aligned and inside the window; anything else is counted as a violation (the driver must
// never do it). Thread-safe.
#pragma once
#include <stdint.h>
#include <string.h>
#include <mutex>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace fakepolaris {

class FakeAmdPolarisVram final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeAmdPolarisVram(uint64_t bytes) : bytes_(bytes, 0) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!ok(offset, bytes)) return ~uint64_t{0};
    uint64_t value = 0;
    memcpy(&value, bytes_.data() + offset, bytes);
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    if (!ok(offset, bytes)) return;
    memcpy(bytes_.data() + offset, &value, bytes);
    ++writes_;
  }
  uint64_t length() const override { return bytes_.size(); }

  uint64_t qword(uint64_t offset) { return read(offset, 8); }
  uint64_t writes() { std::lock_guard<std::mutex> guard(mutex_); return writes_; }
  uint64_t violations() { std::lock_guard<std::mutex> guard(mutex_); return violations_; }

 private:
  bool ok(uint64_t offset, uint8_t bytes) {
    const bool good = (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8) && (offset % bytes) == 0 && offset <= bytes_.size() &&
                      bytes <= bytes_.size() - offset;
    if (!good) ++violations_;
    return good;
  }

  std::vector<uint8_t> bytes_;
  uint64_t writes_ = 0, violations_ = 0;
  std::mutex mutex_;
};

}  // namespace fakepolaris
