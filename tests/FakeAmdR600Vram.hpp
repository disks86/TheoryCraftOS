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

// A window onto video memory for the R600/R700 host tests: byte storage behind an IRegisterSpace (the CPU's BAR 0 mapping), with
// little-endian accesses of 1, 2, 4 or 8 bytes, a count of reads and writes, and out-of-range accesses recorded instead of
// performed. Thread safe.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeAmdR600Vram final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeAmdR600Vram(uint64_t bytes) : bytes_(bytes, 0) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++reads_;
    if (!inside(offset, bytes)) return ~uint64_t{0};
    uint64_t value = 0;
    for (uint8_t i = 0; i < bytes; ++i) value |= uint64_t{bytes_[offset + i]} << (8 * i);
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> guard(mutex_);
    ++writes_;
    if (!inside(offset, bytes)) return;
    for (uint8_t i = 0; i < bytes; ++i) bytes_[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  uint64_t length() const override { return bytes_.size(); }
  // The storage itself, for a device model that reads and writes VRAM as the GPU (not counted, not locked: the models run in the
  // thread that wrote the register that started them).
  uint8_t* data() { return bytes_.data(); }

  uint64_t peek64(uint64_t offset) {
    std::lock_guard<std::mutex> guard(mutex_);
    uint64_t value = 0;
    for (uint8_t i = 0; i < 8 && offset + i < bytes_.size(); ++i) value |= uint64_t{bytes_[offset + i]} << (8 * i);
    return value;
  }
  uint64_t reads() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return reads_;
  }
  uint64_t writes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return writes_;
  }
  uint64_t out_of_range() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return out_of_range_;
  }

 private:
  bool inside(uint64_t offset, uint8_t bytes) {
    const bool ok = (bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8) && offset <= bytes_.size() && bytes <= bytes_.size() - offset;
    if (!ok) ++out_of_range_;
    return ok;
  }

  mutable std::mutex mutex_;
  std::vector<uint8_t> bytes_;
  uint64_t reads_ = 0, writes_ = 0, out_of_range_ = 0;
};

}  // namespace drivertest
