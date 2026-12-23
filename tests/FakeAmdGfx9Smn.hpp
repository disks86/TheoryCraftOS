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

// Host tests only: the SMN space behind the NBIO PCIE_INDEX2 / PCIE_DATA2 pair of a GFX9 register BAR (docs/Hardware/AMD/Vega.md 7.1
// step 1: NBIO segment 0, indices 0x0E / 0x0F). A write to the index register selects an SMN address; a data read returns the SMN
// register's value and a data write stores it. Registers can be write-one-to-clear (the RAS status registers of 7.1a are cleared by
// writing their value back).
//
// Assumptions of this model: the index register reads back what was written; an SMN address never written reads 0 unless set().
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <utility>
#include <vector>
#include "RegisterModel.hpp"

namespace amdgfx9test {

class FakeAmdGfx9Smn {
 public:
  static constexpr uint64_t kIndexByte = 4 * 0x0E;
  static constexpr uint64_t kDataByte = 4 * 0x0F;

  explicit FakeAmdGfx9Smn(drivertest::RegisterModel& bar) : bar_(bar) {
    bar_.define(kIndexByte).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      index_ = static_cast<uint32_t>(v);
    });
    bar_.define(kDataByte)
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> guard(mutex_);
          ++reads_[index_];
          return values_[index_];
        })
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> guard(mutex_);
          const uint32_t value = static_cast<uint32_t>(v);
          writes_.push_back({index_, value});
          const auto w1c = w1c_.find(index_);
          if (w1c != w1c_.end()) {
            values_[index_] &= ~(value & w1c->second);
          } else {
            values_[index_] = value;
          }
        });
  }

  void set(uint32_t address, uint32_t value) {
    std::lock_guard<std::mutex> guard(mutex_);
    values_[address] = value;
  }
  void write_one_to_clear(uint32_t address, uint32_t mask = 0xFFFFFFFFu) {
    std::lock_guard<std::mutex> guard(mutex_);
    w1c_[address] = mask;
  }
  uint32_t value(uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    return values_[address];
  }
  std::vector<std::pair<uint32_t, uint32_t>> writes() {
    std::lock_guard<std::mutex> guard(mutex_);
    return writes_;
  }
  std::vector<uint32_t> writes_to(uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const auto& w : writes_) {
      if (w.first == address) out.push_back(w.second);
    }
    return out;
  }
  uint32_t read_count(uint32_t address) {
    std::lock_guard<std::mutex> guard(mutex_);
    return reads_[address];
  }
  void clear_log() {
    std::lock_guard<std::mutex> guard(mutex_);
    writes_.clear();
    reads_.clear();
  }

 private:
  drivertest::RegisterModel& bar_;
  std::mutex mutex_;
  uint32_t index_ = 0;
  std::map<uint32_t, uint32_t> values_, w1c_, reads_;
  std::vector<std::pair<uint32_t, uint32_t>> writes_;
};

}  // namespace amdgfx9test
