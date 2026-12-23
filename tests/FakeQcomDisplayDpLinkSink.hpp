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

// A DisplayPort sink (and up to eight LTTPRs) that trains, behind IDpcdAux, plus the Qualcomm DP controller's LINK register region,
// written from docs/Hardware/Qualcomm/DisplayMdpDpu.md 12.7.3 .. 12.7.5 and the DisplayPort DPCD layout (not from any driver).
// What it models:
//  - DPCD as a 1 MiB array; LANE_COUNT_SET, LINK_BW_SET / LINK_RATE_SET give the link the sink sees.
//  - Per target (0 the sink, n repeater n): TRAINING_PATTERN_SET and TRAINING_LANEx_SET as written. A lane recovers its clock when a
//    pattern is set, it is among the first `cr_lanes_max` lanes, the rate is at most `cr_max_rate_khz` and its swing reaches
//    `need_swing`; it is equalised (CHANNEL_EQ_DONE and SYMBOL_LOCKED) when it has CR, an EQ pattern (2, 3 or 7) is set, the
//    pre-emphasis reaches `need_pre`, the lane count is at most `eq_max_lanes`, and `eq_never` is false; with an EQ pattern and the
//    rate above `cr_lost_on_eq_above_khz` the clock is lost again. INTERLANE_ALIGN_DONE when every active lane is equalised. The
//    adjust requests always ask for (need_swing, need_pre).
//  - The status bytes (sink 0x202..0x207, repeater n 0xf0030 + 0x50 (n - 1) ..) are recomputed on every read.
//  - Failures: a read or write of a given address fails; a hook runs on each status read (to unplug the sink).
//  - LINK region: STATE_CTRL sets MAINLINK_READY (pattern k -> bit 3 + k - 1 unless `pattern_never_ready`; SEND_VIDEO -> bit 0 and
//    the READY_FOR_VIDEO status of INTR_STATUS2 unless `no_ready_for_video`; PUSH_IDLE -> IDLE_PATTERN_SENT).
// Every DPCD access is logged with the fake clock's time.
#pragma once
#include <stdint.h>
#include <functional>
#include <set>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"
#include "RegisterModel.hpp"

namespace drivertest {

class FakeQcomDisplayDpLinkSink final : public hardware::IDpcdAux {
 public:
  struct Target {
    uint8_t need_swing = 0, need_pre = 0;
    uint8_t cr_lanes_max = 4;
    uint32_t cr_max_rate_khz = 0;           // 0: any
    uint32_t cr_lost_on_eq_above_khz = 0;   // 0: never
    uint8_t eq_max_lanes = 4;
    bool eq_never = false;
    uint8_t pattern = 0;
    uint8_t lane_set[4] = {};
    uint32_t pattern_writes = 0;
  };
  struct Access {
    uint64_t time_us;
    bool write;
    uint32_t address;
    std::vector<uint8_t> data;
  };

  std::vector<uint8_t> dpcd = std::vector<uint8_t>(0x100000, 0);
  Target targets[9];
  std::vector<Access> log;
  std::set<uint32_t> fail_read, fail_write;
  std::function<void(uint8_t target)> on_status_read;
  uint32_t status_reads = 0;

  RegisterModel link;
  bool pattern_never_ready = false, no_ready_for_video = false;
  uint32_t* intr_status2 = nullptr;       // the controller model's INTR_STATUS2 status bits
  uint32_t mainlink_ready = 0;

  explicit FakeQcomDisplayDpLinkSink(FakeDriverTime& time) : link("link", 0x1000), time_(time) {
    namespace r = hardware::qcom_display::dp_reg::dp_controller;
    link.define(r::kRegDpStateCtrl).on_write([this](uint64_t v) { state_write(static_cast<uint32_t>(v)); });
    link.define(r::kRegDpMainlinkReady).on_read([this](uint64_t) -> uint64_t { return mainlink_ready; });
  }

  // Receiver capabilities: revision, max rate code, lanes, and the flags.
  void set_caps(uint8_t revision, uint8_t rate_code, uint8_t lanes, bool enhanced, bool tps3, bool tps4, bool downspread, uint8_t interval = 0) {
    dpcd[0] = revision;
    dpcd[1] = rate_code;
    dpcd[2] = static_cast<uint8_t>(lanes | (enhanced ? 0x80 : 0) | (tps3 ? 0x40 : 0));
    dpcd[3] = static_cast<uint8_t>((downspread ? 1 : 0) | (tps4 ? 0x80 : 0));
    dpcd[0x0e] = interval;
  }
  void set_lttpr(uint8_t count, uint8_t rate_code = 0x1e, uint8_t lanes = 4) {
    dpcd[0xf0000] = 0x14;
    dpcd[0xf0001] = rate_code;
    dpcd[0xf0002] = count == 0 ? 0 : static_cast<uint8_t>(0x80 >> (count - 1));
    dpcd[0xf0004] = lanes;
  }

  uint32_t rate_khz() const {
    if (dpcd[0x100] != 0) return uint32_t{dpcd[0x100]} * 27'000;
    const uint32_t i = dpcd[0x115];
    return (uint32_t{dpcd[0x10 + 2 * i]} | uint32_t{dpcd[0x11 + 2 * i]} << 8) * 20;
  }
  uint8_t lanes() const { return dpcd[0x101] & 0x1f; }

  std::vector<std::vector<uint8_t>> writes_to(uint32_t address) const {
    std::vector<std::vector<uint8_t>> out;
    for (const Access& a : log)
      if (a.write && a.address == address) out.push_back(a.data);
    return out;
  }
  // Order of the targets whose TRAINING_PATTERN_SET was written (consecutive duplicates folded).
  std::vector<uint8_t> pattern_targets() const {
    std::vector<uint8_t> out;
    for (const Access& a : log) {
      if (!a.write) continue;
      int t = a.address == 0x102 ? 0 : (a.address >= 0xf0010 && (a.address - 0xf0010) % 0x50 == 0 && a.address < 0xf0010 + 8 * 0x50) ? 1 + (a.address - 0xf0010) / 0x50 : -1;
      if (t >= 0 && (out.empty() || out.back() != t)) out.push_back(static_cast<uint8_t>(t));
    }
    return out;
  }

  bool dpcd_read(uint32_t address, ByteView out) override {
    if (fail_read.count(address)) return false;
    if (address + out.size() > dpcd.size()) return false;
    for (uint8_t t = 0; t < 9; ++t) {
      const uint32_t base = t == 0 ? 0x202 : 0xf0030 + 0x50 * (t - 1u);
      if (address <= base && address + out.size() > base) {
        refresh(t);
        ++status_reads;
        if (on_status_read) on_status_read(t);
      }
    }
    for (uint32_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    log.push_back({time_.now_us(), false, address, std::vector<uint8_t>(out.data(), out.data() + out.size())});
    return true;
  }

  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail_write.count(address)) return false;
    if (address + data.size() > dpcd.size()) return false;
    log.push_back({time_.now_us(), true, address, std::vector<uint8_t>(data.data(), data.data() + data.size())});
    for (uint32_t i = 0; i < data.size(); ++i) {
      const uint32_t a = address + i;
      dpcd[a] = data[i];
      for (uint8_t t = 0; t < 9; ++t) {
        const uint32_t pattern = t == 0 ? 0x102 : 0xf0010 + 0x50 * (t - 1u);
        if (a == pattern) {
          targets[t].pattern = data[i] & 0x0f ? static_cast<uint8_t>(data[i] & 0x0f) : 0;
          ++targets[t].pattern_writes;
        } else if (a > pattern && a <= pattern + 4) {
          targets[t].lane_set[a - pattern - 1] = data[i];
        }
      }
    }
    return true;
  }

 private:
  void refresh(uint8_t t) {
    Target& g = targets[t];
    const uint32_t rate = rate_khz();
    const uint8_t n = lanes();
    const bool eq_pattern = g.pattern == 2 || g.pattern == 3 || g.pattern == 7;
    uint8_t nib[4] = {};
    bool aligned = n != 0;
    for (uint8_t i = 0; i < 4; ++i) {
      const uint8_t swing = g.lane_set[i] & 3, pre = (g.lane_set[i] >> 3) & 3;
      bool cr = g.pattern != 0 && i < g.cr_lanes_max && (g.cr_max_rate_khz == 0 || rate <= g.cr_max_rate_khz) && swing >= g.need_swing;
      if (eq_pattern && g.cr_lost_on_eq_above_khz != 0 && rate > g.cr_lost_on_eq_above_khz) cr = false;
      const bool eq = cr && eq_pattern && pre >= g.need_pre && n <= g.eq_max_lanes && !g.eq_never;
      nib[i] = static_cast<uint8_t>((cr ? 1 : 0) | (eq ? 6 : 0));
      if (i < n && !eq) aligned = false;
    }
    const uint8_t adj = static_cast<uint8_t>(g.need_swing | g.need_pre << 2);
    const uint8_t adjust = static_cast<uint8_t>(adj | adj << 4);
    if (t == 0) {
      dpcd[0x202] = static_cast<uint8_t>(nib[0] | nib[1] << 4);
      dpcd[0x203] = static_cast<uint8_t>(nib[2] | nib[3] << 4);
      dpcd[0x204] = aligned ? 1 : 0;
      dpcd[0x206] = dpcd[0x207] = adjust;
    } else {
      const uint32_t b = 0xf0030 + 0x50 * (t - 1u);
      dpcd[b] = static_cast<uint8_t>(nib[0] | nib[1] << 4);
      dpcd[b + 1] = static_cast<uint8_t>(nib[2] | nib[3] << 4);
      dpcd[b + 2] = aligned ? 1 : 0;
      dpcd[b + 3] = dpcd[b + 4] = adjust;
    }
  }

  void state_write(uint32_t v) {
    mainlink_ready = 0;
    if ((v & 0xf) && !pattern_never_ready) mainlink_ready |= 1u << (3 + __builtin_ctz(v & 0xf));
    if ((v & 0x80) && !no_ready_for_video) {
      mainlink_ready |= 1;
      if (intr_status2) *intr_status2 |= 1;
    }
    if ((v & 0x100) && intr_status2) *intr_status2 |= 8;
  }

  FakeDriverTime& time_;
};

}  // namespace drivertest
