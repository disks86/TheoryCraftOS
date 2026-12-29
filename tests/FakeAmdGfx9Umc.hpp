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

// Host tests only: the SMN space behind the NBIO PCIE_INDEX2 / PCIE_DATA2 pair (docs/Hardware/AMD/Vega.md 7.1 step 1) with the UMC
// error counters of 9.8: each UMC channel has one EccErrCnt per chip select, and the EccErrCnt register reads and writes the counter of
// the chip select that the channel's EccErrCntSel.EccErrCntCsSel [3:0] holds. Every other SMN address is plain storage (0 until set).
//
// Assumptions of this model: the index register reads back what was written; a dead device answers all ones to every data read; the
// write log is in SMN order with the chip select current at each counter access.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <utility>
#include <vector>
#include "RegisterModel.hpp"

namespace amdgfx9test {

class FakeAmdGfx9Umc {
 public:
  static constexpr uint64_t kIndexByte = 4 * 0x0E;
  static constexpr uint64_t kDataByte = 4 * 0x0F;

  struct Access {
    uint32_t address;
    uint32_t value;
    bool write;
  };

  explicit FakeAmdGfx9Umc(drivertest::RegisterModel& bar) : bar_(bar) {
    bar_.define(kIndexByte).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      index_ = static_cast<uint32_t>(v);
    });
    bar_.define(kDataByte)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          const uint32_t v = dead_ ? 0xFFFFFFFFu : load(index_);
          log_.push_back({index_, v, false});
          return v;
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          log_.push_back({index_, static_cast<uint32_t>(v), true});
          store(index_, static_cast<uint32_t>(v));
        });
  }

  // Registers channel `base_dword` with its EccErrCntSel / EccErrCnt indices.
  void add_channel(uint32_t base_dword, uint32_t sel_index, uint32_t cnt_index) {
    std::lock_guard<std::mutex> guard(mutex_);
    sel_[4 * (base_dword + sel_index)] = base_dword;
    cnt_[4 * (base_dword + cnt_index)] = {base_dword, 4 * (base_dword + sel_index)};
  }
  void set_counter(uint32_t base_dword, uint32_t chip_select, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    counters_[{base_dword, chip_select}] = value;
  }
  uint32_t counter(uint32_t base_dword, uint32_t chip_select) {
    std::lock_guard<std::mutex> guard(mutex_);
    return counters_[{base_dword, chip_select}];
  }
  void set(uint32_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    values_[address] = value;
  }
  void set64(uint32_t address, uint64_t value) {
    set(address, static_cast<uint32_t>(value));
    set(address + 4, static_cast<uint32_t>(value >> 32));
  }
  uint32_t value(uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    return values_[address];
  }
  uint64_t value64(uint32_t address) { return uint64_t{value(address + 4)} << 32 | value(address); }
  void set_dead(bool dead) {
    std::lock_guard<std::mutex> guard(mutex_);
    dead_ = dead;
  }
  std::vector<Access> log() {
    std::lock_guard<std::mutex> guard(mutex_);
    return log_;
  }
  std::vector<uint32_t> writes_to(uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const Access& a : log_) {
      if (a.write && a.address == address) out.push_back(a.value);
    }
    return out;
  }
  uint32_t reads_of(uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    uint32_t n = 0;
    for (const Access& a : log_) n += !a.write && a.address == address;
    return n;
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    log_.clear();
  }

 private:
  // Called with mutex_ held.
  uint32_t load(uint32_t address) {
    const auto cnt = cnt_.find(address);
    if (cnt != cnt_.end()) return counters_[{cnt->second.first, values_[cnt->second.second] & 0xFu}];
    return values_[address];
  }
  void store(uint32_t address, uint32_t value) {
    const auto cnt = cnt_.find(address);
    if (cnt != cnt_.end()) {
      counters_[{cnt->second.first, values_[cnt->second.second] & 0xFu}] = value & 0xFFFFu;
      return;
    }
    values_[address] = value;
  }

  drivertest::RegisterModel& bar_;
  std::mutex mutex_;
  uint32_t index_ = 0;
  bool dead_ = false;
  std::map<uint32_t, uint32_t> values_;
  std::map<uint32_t, uint32_t> sel_;                                  // EccErrCntSel byte address -> channel base
  std::map<uint32_t, std::pair<uint32_t, uint32_t>> cnt_;            // EccErrCnt byte address -> channel base, EccErrCntSel address
  std::map<std::pair<uint32_t, uint32_t>, uint32_t> counters_;        // (channel base, chip select) -> count
  std::vector<Access> log_;
};

}  // namespace amdgfx9test
