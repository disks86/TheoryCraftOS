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

// A register model of an Evergreen / Northern Islands GPU for the bring-up tests (docs/Hardware/AMD/EvergreenNorthernIslands.md): the
// MMIO aperture (a RegisterModel of 0x40000 bytes, enough for the context registers that gpu_init clears), the index/data windows of
// 6.1 that the sequences use (RCU, CG) as separate stores, and per-SE registers behind GRBM_GFX_INDEX (CC_RB_BACKEND_DISABLE and
// CC_GC_SHADER_PIPE_CONFIG). It also holds the RadeonKmsCore register access and the time source, so a test builds one object.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

// An index/data pair: a write to `index` selects, the data register reads and writes the store.
class FakeIndexPair {
 public:
  FakeIndexPair(RegisterModel& mmio, uint32_t index, uint32_t data) {
    mmio.define(index).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      selected_ = static_cast<uint32_t>(v);
    });
    mmio.define(data)
        .on_write([this](uint64_t v) {
          std::lock_guard<std::mutex> g(mutex_);
          store_[selected_] = static_cast<uint32_t>(v);
          ++writes_[selected_];
        })
        .on_read([this](uint64_t) -> uint64_t {
          std::lock_guard<std::mutex> g(mutex_);
          return store_[selected_];
        });
  }
  void set(uint32_t index, uint32_t value) {
    std::lock_guard<std::mutex> g(mutex_);
    store_[index] = value;
  }
  uint32_t get(uint32_t index) {
    std::lock_guard<std::mutex> g(mutex_);
    return store_[index];
  }
  uint32_t writes(uint32_t index) {
    std::lock_guard<std::mutex> g(mutex_);
    return writes_[index];
  }

 private:
  std::mutex mutex_;
  uint32_t selected_ = 0;
  std::map<uint32_t, uint32_t> store_;
  std::map<uint32_t, uint32_t> writes_;
};

class FakeAmdEvergreenGpu {
 public:
  static constexpr uint32_t kMaxSes = 4;
  static constexpr uint32_t kBroadcast = kMaxSes;   // the slot of the per-SE values that a read with SE broadcast selected returns
  explicit FakeAmdEvergreenGpu(const hardware::amd_evergreen::AmdEvergreenChip& chip)
      : chip(chip),
        mmio("mmio", 0x40000),
        rcu(mmio, 0x100, 0x104),
        cg(mmio, 0x8F8, 0x8FC),
        radeon_chip(chip.radeon()),
        windows(mmio, radeon_chip, time),
        hw{mmio, windows, time, this->chip} {
    mmio.define(0x802C).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> g(mutex_);
      const uint32_t se = static_cast<uint32_t>((v >> 16) & 0xFF);
      se_ = ((v >> 31) & 1) != 0 || se >= kMaxSes ? kBroadcast : se;
    });
    mmio.define(0x98F4).on_read([this](uint64_t) -> uint64_t { return per_se(rb_disable_); });
    mmio.define(0x8950).on_read([this](uint64_t) -> uint64_t { return per_se(simd_config_); });
  }
  // Per-SE values of CC_RB_BACKEND_DISABLE and CC_GC_SHADER_PIPE_CONFIG (what a read returns with that SE selected); `se` is 0 ..
  // kMaxSes - 1 or kBroadcast.
  void set_rb_disable(uint32_t se, uint32_t value) { rb_disable_[se <= kMaxSes ? se : kBroadcast] = value; }
  void set_simd_config(uint32_t se, uint32_t value) { simd_config_[se <= kMaxSes ? se : kBroadcast] = value; }

  hardware::amd_evergreen::AmdEvergreenChip chip;
  RegisterModel mmio;
  FakeDriverTime time;
  FakeIndexPair rcu;
  FakeIndexPair cg;
  hardware::amd_radeon::AmdRadeonChip radeon_chip;
  hardware::amd_radeon::AmdRadeonRegisterAccess windows;
  hardware::amd_evergreen::AmdEvergreenHardware hw;

 private:
  uint32_t per_se(const uint32_t (&values)[kMaxSes + 1]) {
    std::lock_guard<std::mutex> g(mutex_);
    return values[se_];
  }
  std::mutex mutex_;
  uint32_t se_ = kBroadcast;
  uint32_t rb_disable_[kMaxSes + 1] = {};
  uint32_t simd_config_[kMaxSes + 1] = {};
};

}  // namespace drivertest
