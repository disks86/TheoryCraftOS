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

// A model of the UMC 8.7 ECC registers of Navi 21 (docs/Hardware/AMD/Navi2x.md 9.7), written from the document: 8 instances x 2
// channels behind the SMN pair PCIE_INDEX2 (byte 0x38) / PCIE_DATA2 (0x3C) of the register BAR. Per channel: GeccErrCntSel (the
// chip-select field picks which of the two counters GeccErrCnt reads and writes), MCUMC_STATUST0 and MCUMC_ADDRT0 as two dwords each.
// Assumptions of this model: the counter read is the low 16 bits of the selected chip select's counter (the uncorrectable half reads 0);
// a write to GeccErrCnt sets the selected counter; any SMN address outside the UMC registers is plain storage.
#pragma once
#include <map>
#include <mutex>
#include <vector>
#include "RegisterModel.hpp"

namespace navi2xtest {

class FakeUmc {
 public:
  struct Channel {
    uint32_t sel = 0;
    uint32_t count[2] = {};
    uint64_t status = 0;
    uint64_t address = 0;
  };
  static constexpr uint32_t kInstances = 8, kChannels = 2;

  FakeUmc() : bar("bar", 0x80000) {
    bar.define(0x38).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(lock_);
      index_ = static_cast<uint32_t>(v);
    });
    bar.define(0x3C)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(lock_);
          return access(index_, false, 0);
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(lock_);
          log.push_back({index_, static_cast<uint32_t>(v)});
          (void)access(index_, true, static_cast<uint32_t>(v));
        });
  }
  static uint32_t byte_address(uint32_t instance, uint32_t channel, uint32_t offset) {
    return (0x14000 + offset + instance * 0x40000 + channel * 0x400) * 4;
  }
  Channel& channel(uint32_t instance, uint32_t ch) { return channels_[instance][ch]; }

  struct Write {
    uint32_t address;
    uint32_t value;
  };
  drivertest::RegisterModel bar;
  std::vector<Write> log;

 private:
  uint32_t access(uint32_t address, bool write, uint32_t value) {
    for (uint32_t u = 0; u < kInstances; ++u) {
      for (uint32_t c = 0; c < kChannels; ++c) {
        Channel& ch = channels_[u][c];
        const uint32_t cs = ch.sel & 0xF;
        if (address == byte_address(u, c, 0x328)) {
          if (write) ch.sel = value;
          return ch.sel;
        }
        if (address == byte_address(u, c, 0x329)) {
          if (cs > 1) return 0;
          if (write) ch.count[cs] = value & 0xFFFF;
          return ch.count[cs] & 0xFFFF;
        }
        if (address == byte_address(u, c, 0x3C2) || address == byte_address(u, c, 0x3C2) + 4) {
          const bool high = address != byte_address(u, c, 0x3C2);
          if (write) {
            ch.status = high ? (ch.status & 0xFFFFFFFFull) | uint64_t{value} << 32 : (ch.status & ~0xFFFFFFFFull) | value;
          }
          return high ? static_cast<uint32_t>(ch.status >> 32) : static_cast<uint32_t>(ch.status);
        }
        if (address == byte_address(u, c, 0x3C4) || address == byte_address(u, c, 0x3C4) + 4) {
          const bool high = address != byte_address(u, c, 0x3C4);
          return high ? static_cast<uint32_t>(ch.address >> 32) : static_cast<uint32_t>(ch.address);
        }
      }
    }
    if (write) other_[address] = value;
    return other_[address];
  }

  std::mutex lock_;
  uint32_t index_ = 0;
  Channel channels_[kInstances][kChannels];
  std::map<uint32_t, uint32_t> other_;
};

}  // namespace navi2xtest
