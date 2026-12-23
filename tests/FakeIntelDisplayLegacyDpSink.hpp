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

// A DisplayPort sink as DPCD (IDpcdAux) with a link training model, for the port tests of the Intel legacy display: the receiver
// capabilities, the link settings the source writes (downspread, lane count, rate), TRAINING_PATTERN_SET and TRAINING_LANEx_SET, and a
// link status that follows them. Clock recovery is reported for every lane once the pattern is 1, 2 or 3 and the swing written for
// the lane reaches `cr_swing` (the sink asks for cr_swing/eq_pre until then); channel equalisation, symbol lock and interlane alignment
// once the pattern is 2 or 3 and the pre-emphasis reaches `eq_pre`. A source check (`source_ok`) is asked at every status read, so the
// sink only locks when the source registers really send the pattern and drive the levels; SET_POWER is recorded. Writes to an address in
// `fail_writes` and status reads after `fail_status_after` reads fail.
#pragma once
#include <stdint.h>
#include <functional>
#include <set>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"

namespace intel_display_legacy_test {

class FakeDpSink final : public hardware::IDpcdAux {
 public:
  struct Write {
    uint32_t address;
    std::vector<uint8_t> data;
  };

  FakeDpSink() : dpcd_(0x1000, 0) {}

  // DPCD revision, DP_MAX_LINK_RATE code, lanes, enhanced framing, TPS3.
  void set_caps(uint8_t revision, uint8_t rate_code, uint8_t lanes, bool enhanced, bool tps3) {
    dpcd_[0x000] = revision;
    dpcd_[0x001] = rate_code;
    dpcd_[0x002] = static_cast<uint8_t>(lanes | (enhanced ? 0x80 : 0) | (tps3 ? 0x40 : 0));
    dpcd_[0x003] = 0x01;   // 0.5% downspread
    dpcd_[0x006] = 0x01;   // 8b/10b
  }
  hardware::Dpcd::Capabilities caps() {
    hardware::Dpcd::Capabilities c;
    (void)hardware::Dpcd::read_capabilities(*this, false, &c);
    return c;
  }

  uint8_t cr_swing = 0;
  uint8_t eq_pre = 0;
  bool never_lock = false;
  std::function<bool(uint8_t pattern, uint8_t lane_set)> source_ok;
  std::set<uint32_t> fail_writes;
  int fail_status_after = -1;

  bool dpcd_read(uint32_t address, ByteView out) override {
    if (address == 0x200) {
      ++status_reads_;
      if (fail_status_after >= 0 && status_reads_ > fail_status_after) return false;
      update_status();
    }
    if (address + out.size() > dpcd_.size()) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = dpcd_[address + i];
    return true;
  }

  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail_writes.count(address)) return false;
    if (address + data.size() > dpcd_.size()) return false;
    Write w{address, {}};
    for (uint64_t i = 0; i < data.size(); ++i) {
      dpcd_[address + i] = data[i];
      w.data.push_back(data[i]);
    }
    writes_.push_back(w);
    if (address == 0x600 && !data.empty()) power_states_.push_back(data[0]);
    return true;
  }

  uint8_t dpcd(uint32_t address) const { return dpcd_.at(address); }
  const std::vector<Write>& writes() const { return writes_; }
  const std::vector<uint8_t>& power_states() const { return power_states_; }
  int status_reads() const { return status_reads_; }
  // The patterns written to TRAINING_PATTERN_SET, in order.
  std::vector<uint8_t> patterns() const {
    std::vector<uint8_t> out;
    for (const Write& w : writes_) {
      if (w.address == 0x102 && !w.data.empty()) out.push_back(w.data[0]);
    }
    return out;
  }

 private:
  void update_status() {
    const uint8_t pattern = dpcd_[0x102] & 0x3;
    const uint32_t lanes = dpcd_[0x101] & 0x1F;
    bool all_eq = lanes > 0;
    uint8_t status[2] = {0, 0};
    for (uint32_t lane = 0; lane < lanes && lane < 4; ++lane) {
      const uint8_t set = dpcd_[0x103 + lane];
      const uint8_t swing = set & 0x3, pre = (set >> 3) & 0x3;
      const bool source = !source_ok || source_ok(pattern, set);
      const bool cr = !never_lock && source && pattern != 0 && swing >= cr_swing;
      const bool eq = cr && (pattern == 2 || pattern == 3) && pre >= eq_pre;
      all_eq = all_eq && eq;
      const uint8_t nibble = static_cast<uint8_t>((cr ? 1 : 0) | (eq ? 6 : 0));
      status[lane / 2] = static_cast<uint8_t>(status[lane / 2] | nibble << (lane % 2 * 4));
    }
    dpcd_[0x202] = status[0];
    dpcd_[0x203] = status[1];
    dpcd_[0x204] = all_eq ? 0x01 : 0x00;
    const uint8_t request = static_cast<uint8_t>((cr_swing & 3) | (eq_pre & 3) << 2);
    dpcd_[0x206] = static_cast<uint8_t>(request | request << 4);
    dpcd_[0x207] = dpcd_[0x206];
  }

  std::vector<uint8_t> dpcd_;
  std::vector<Write> writes_;
  std::vector<uint8_t> power_states_;
  int status_reads_ = 0;
};

}  // namespace intel_display_legacy_test
