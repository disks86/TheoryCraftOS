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

// Video memory for the AmdSi host tests: the CPU window of BAR 0 (docs/Hardware/AMD/SouthernSeaIslands.md section 4) as an IRegisterSpace over
// a byte array, little-endian, any access width, bounds-checked (an access outside counts as a violation and reads all ones). Also a reader of
// the GPU's view: `walk()` translates a per-process address through the two-level tables of 9.1 / 9.2 the way the VM walker does, written
// from the document independently of the driver's table code.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace amdsitest {

class FakeAmdSiVram final : public hardware::driver::IRegisterSpace {
 public:
  FakeAmdSiVram(uint64_t mc_start, uint64_t bytes) : mc_start_(mc_start), memory_(bytes, 0xA5) {}   // garbage until written

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::mutex> g(mutex_);
    if (offset > memory_.size() || bytes > memory_.size() - offset) {
      ++violations;
      return ~uint64_t{0};
    }
    uint64_t v = 0;
    for (uint8_t i = 0; i < bytes; ++i) v |= uint64_t{memory_[offset + i]} << (8 * i);
    ++reads;
    return v;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    std::lock_guard<std::mutex> g(mutex_);
    if (offset > memory_.size() || bytes > memory_.size() - offset) {
      ++violations;
      return;
    }
    for (uint8_t i = 0; i < bytes; ++i) memory_[offset + i] = static_cast<uint8_t>(value >> (8 * i));
    ++writes;
  }
  uint64_t length() const override { return memory_.size(); }

  // By MC address.
  uint64_t peek64(uint64_t mc) { return read(mc - mc_start_, 8); }
  void poke64(uint64_t mc, uint64_t value) { write(mc - mc_start_, 8, value); }
  uint64_t mc_start() const { return mc_start_; }

  // 9.1 / 9.2: the entry of `va` through the directory at `directory` with `block_size` (PAGE_TABLE_BLOCK_SIZE + 9). 0 when a directory entry is
  // not valid. `pde` receives the directory entry.
  uint64_t walk(uint64_t directory, uint32_t block_size, uint64_t va, uint64_t* pde = nullptr) {
    const uint64_t page = va >> 12;
    const uint64_t dir_entry = peek64(directory + (page >> block_size) * 8);
    if (pde) *pde = dir_entry;
    if ((dir_entry & 1) == 0) return 0;
    const uint64_t table = dir_entry & 0xFFFFFFF000ull;
    return peek64(table + (page & ((uint64_t{1} << block_size) - 1)) * 8);
  }

  uint64_t violations = 0, reads = 0, writes = 0;

 private:
  uint64_t mc_start_;
  std::vector<uint8_t> memory_;
  std::mutex mutex_;
};

}  // namespace amdsitest
