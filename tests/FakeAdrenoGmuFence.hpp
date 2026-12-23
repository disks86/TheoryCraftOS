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

// Host tests only: a model of the GMU's AHB fence and the power-collapse keepalive, written from docs/Hardware/Qualcomm/AdrenoGmu.md sections
// 6.3, 6.4 and 7.4 step 7 (not from the driver). It sits on a test's GPU and GMU register models.
//
// - collapse(): the GMU starts an IFPC collapse and closes the fence (AO_AHB_FENCE_CTRL = 1, "drop"), unless PWR_COL_KEEPALIVE is 1, in which
//   case it refuses (returns false).
// - While the fence is closed, a host write to a fenced GPU register is dropped (the register keeps its old value) and flagged in
//   AHB_FENCE_STATUS: bit 1 for registers inside the range programmed in AHB_FENCE_RANGE_0 (bit 31 enable, count at 30:18, first register at
//   17:0), bit 0 for the other fenced registers given at construction (CP_RB_WPTR). The dropped write wakes the GMU: `wake_us` later the
//   fence opens (CTRL = 0). Setting the keepalive while collapsed wakes the GMU the same way.
// - While the fence is open, a write lands and clears the drop bit of its kind.
// Assumptions of this model (the document does not say): a landing write clears its drop bit (otherwise the driver's poll could never see it
// clear); the wake-up latency is a parameter; `never_wake` models a GMU that stays down.
#pragma once
#include <stdint.h>
#include <map>
#include <vector>
#include "FakeDriverTime.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeAdrenoGmuFence {
 public:
  static constexpr uint32_t kFenceCtrl = 0x23b10, kFenceRange0 = 0x23b11, kFenceStatus = 0x23b13;

  uint64_t wake_us = 35;
  bool never_wake = false;
  uint32_t collapses = 0, wakes = 0, dropped = 0, landed = 0, refused = 0;

  FakeAdrenoGmuFence(RegisterModel& gpu, RegisterModel& gmu, uint64_t gmu_offset, FakeDriverTime& time, uint32_t keepalive,
                     std::vector<uint32_t> fenced)
      : gpu_(gpu), gmu_(gmu), gmu_offset_(gmu_offset), time_(time), keepalive_(keepalive) {
    gmu_.define(byte(keepalive_)).on_write([this](uint64_t value) {
      if ((value & 1) && closed()) schedule_wake();
    });
    for (uint32_t reg : fenced) watch(reg);
  }

  // Makes `reg` (and its 64-bit neighbour if asked) a fenced register; registers of the range are watched once the range is known.
  void watch(uint32_t reg) {
    if (values_.count(reg)) return;
    values_[reg] = static_cast<uint32_t>(gpu_.peek(uint64_t{reg} * 4));
    gpu_.define(uint64_t{reg} * 4).on_write([this, reg](uint64_t value) { on_gpu_write(reg, static_cast<uint32_t>(value)); });
  }
  // Watches every register of the programmed range (call after the driver wrote AHB_FENCE_RANGE_0).
  void watch_range() {
    const uint32_t range = static_cast<uint32_t>(gmu_.peek(byte(kFenceRange0)));
    if (!(range & 0x80000000u)) return;
    for (uint32_t i = 0; i < ((range >> 18) & 0x1fff); ++i) watch((range & 0x3ffff) + i);
  }

  bool collapse() {
    if (gmu_.peek(byte(keepalive_)) & 1) {
      ++refused;
      return false;
    }
    ++collapses;
    gmu_.poke(byte(kFenceCtrl), 1);
    return true;
  }
  bool closed() const { return gmu_.peek(byte(kFenceCtrl)) != 0; }
  uint32_t value(uint32_t reg) const {
    const auto it = values_.find(reg);
    return it == values_.end() ? 0 : it->second;
  }
  uint64_t byte(uint32_t reg) const { return uint64_t{reg} * 4 - gmu_offset_; }

 private:
  bool in_range(uint32_t reg) const {
    const uint32_t range = static_cast<uint32_t>(gmu_.peek(byte(kFenceRange0)));
    const uint32_t first = range & 0x3ffff, count = (range >> 18) & 0x1fff;
    return (range & 0x80000000u) && reg >= first && reg - first < count;
  }
  void schedule_wake() {
    if (never_wake || wake_pending_) return;
    wake_pending_ = true;
    time_.at(wake_us, [this] {
      wake_pending_ = false;
      ++wakes;
      gmu_.poke(byte(kFenceCtrl), 0);
    });
  }
  void on_gpu_write(uint32_t reg, uint32_t value) {
    const uint32_t bit = in_range(reg) ? 2u : 1u;
    if (closed()) {
      ++dropped;
      gpu_.poke(uint64_t{reg} * 4, values_[reg]);   // the write did not land
      gmu_.poke_bits(byte(kFenceStatus), bit);
      schedule_wake();
      return;
    }
    ++landed;
    values_[reg] = value;
    gmu_.poke_bits(byte(kFenceStatus), 0, bit);
  }

  RegisterModel& gpu_;
  RegisterModel& gmu_;
  uint64_t gmu_offset_;
  FakeDriverTime& time_;
  uint32_t keepalive_;
  bool wake_pending_ = false;
  std::map<uint32_t, uint32_t> values_;
};

}  // namespace drivertest
