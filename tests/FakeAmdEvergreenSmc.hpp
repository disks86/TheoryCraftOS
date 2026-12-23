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

// A model of the SMC SRAM window of a discrete Evergreen/BTC/Cayman chip (docs/Hardware/AMD/EvergreenNorthernIslands.md 8.5) on top of
// tests/RegisterModel.hpp: SMC_SRAM_ADDR (0x200) selects a byte address, SMC_SRAM_DATA (0x204) reads and writes the dword there. Words
// are kept as the SMC sees them. Accesses without AUTO_INC_DIS, misaligned or past the SRAM are counted as violations.
#pragma once
#include <stdint.h>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAmdEvergreenSmc {
 public:
  FakeAmdEvergreenSmc(RegisterModel& mmio, uint32_t sram_bytes) : mmio_(mmio), sram_(sram_bytes / 4, 0) {
    mmio_.define(0x200).on_write([this](uint64_t value) {
      std::lock_guard<std::mutex> guard(mutex_);
      address_ = static_cast<uint32_t>(value & 0xFFFF);
      if ((value & (1u << 16)) == 0) ++bad_;
    });
    mmio_.define(0x204)
        .on_write([this](uint64_t value) {
          std::lock_guard<std::mutex> guard(mutex_);
          if (valid()) sram_[address_ / 4] = static_cast<uint32_t>(value);
          else ++bad_;
          ++data_writes_;
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          if (!valid()) {
            ++bad_;
            return 0;
          }
          return sram_[address_ / 4];
        });
  }

  uint32_t word(uint32_t address) const {
    std::lock_guard<std::mutex> guard(mutex_);
    return sram_[address / 4];
  }
  void set_word(uint32_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    sram_[address / 4] = value;
  }
  uint64_t bad_accesses() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return bad_;
  }
  uint64_t data_writes() const {
    std::lock_guard<std::mutex> guard(mutex_);
    return data_writes_;
  }

 private:
  bool valid() const { return (address_ & 3) == 0 && address_ / 4 < sram_.size(); }
  RegisterModel& mmio_;
  mutable std::mutex mutex_;
  std::vector<uint32_t> sram_;
  uint32_t address_ = 0;
  uint64_t bad_ = 0, data_writes_ = 0;
};

}  // namespace drivertest
