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

// A DisplayPort sink behind an AUX channel for the Intel display tests: a 1 MiB DPCD, the 8b/10b training behaviour of a DPRX and
// of up to eight LTTPRs (clock recovery once each lane's swing reaches what the hop wants, equalisation once its pre-emphasis does),
// 128b/132b EQ and CDS after a number of status reads, the MST payload table and ACT, and failure injection (AUX errors per
// address, a hop that never locks, a 128b/132b "LT failed").
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLinkTraining.hpp"

namespace drivertest {

class FakeIntelDisplaySklDpSink final : public hardware::IDpcdAux {
 public:
  static constexpr uint32_t kSize = 0x100000;
  struct Hop {
    uint8_t want_swing[4] = {}, want_pre[4] = {};
    bool never_cr = false, never_eq = false;
  };

  FakeIntelDisplaySklDpSink() : dpcd(kSize, 0) {}

  // A DP 1.4 sink: HBR3 x4, enhanced framing, TPS3/TPS4, downspread.
  void dp14(uint8_t lanes = 4, uint8_t rate = 0x1E) {
    dpcd[0x000] = 0x14, dpcd[0x001] = rate, dpcd[0x002] = uint8_t(lanes | 0xC0), dpcd[0x003] = 0x81, dpcd[0x006] = 0x01;
  }
  // Adds 128b/132b with the UHBR rates and the interval byte.
  void uhbr(uint8_t rates, uint8_t interval) {
    dpcd[0x000] = 0x14;
    dpcd[0x00E] |= 0x80;
    for (uint32_t i = 0; i < 16; ++i) dpcd[0x2200 + i] = dpcd[i];
    dpcd[0x2200] = 0x20;
    dpcd[0x2206] = 0x03;
    dpcd[0x220E] = 0;
    dpcd[0x2215] = rates, dpcd[0x2216] = interval;
  }
  // `count` LTTPRs (capability field), all wanting the levels of `hop`.
  void lttprs(uint8_t count) {
    constexpr uint8_t kCnt[9] = {0, 0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01};
    dpcd[0xF0000] = 0x14, dpcd[0xF0001] = 0x1E, dpcd[0xF0002] = kCnt[count], dpcd[0xF0004] = 4;
  }

  bool dpcd_read(uint32_t address, ByteView out) override {
    ++reads;
    if (address >= kSize || out.size() > kSize - address) return false;
    for (uint32_t i = 0; i < out.size(); ++i)
      if (address + i == fail_read) return false;
    refresh(address);
    for (uint32_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    // A firmware that takes what was kicked off: bit 7 of `busy_clears` drops once it was read set.
    if (busy_clears >= address && busy_clears - address < out.size()) dpcd[busy_clears] &= 0x7F;
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (address >= kSize || data.size() > kSize - address) return false;
    for (uint32_t i = 0; i < data.size(); ++i)
      if (address + i == fail_write) return false;
    if (nak_writes_left > 0 && address == nak_address) {
      --nak_writes_left;
      return false;
    }
    for (uint32_t i = 0; i < data.size(); ++i) {
      dpcd[address + i] = data[i];
      log.push_back({address + i, data[i]});
    }
    written(address, uint32_t(data.size()));
    return true;
  }

  // The bytes written to an address, in order.
  std::vector<uint8_t> writes_to(uint32_t address) const {
    std::vector<uint8_t> out;
    for (const auto& w : log)
      if (w.address == address) out.push_back(w.value);
    return out;
  }

  std::vector<uint8_t> dpcd;
  Hop hops[9];                         // 0: the DPRX, 1..8: LTTPR(n)
  uint32_t fail_read = 0xFFFFFFFF, fail_write = 0xFFFFFFFF;
  uint32_t nak_address = 0xFFFFFFFF, nak_writes_left = 0;
  uint32_t reads = 0;
  uint32_t busy_clears = 0xFFFFFFFF;
  // 128b/132b: EQ done after this many status reads in TPS2, CDS after this many in TPS2_CDS; LT failed raised when set.
  uint32_t eq_after = 2, cds_after = 2, eq_reads = 0, cds_reads = 0;
  bool lt_failed = false, intra_hop_busy = false;
  // MST: the payload table answers "updated" and "ACT handled" unless told not to.
  bool payload_updates = true, act_handles = true;
  std::vector<std::vector<uint8_t>> payload_writes;   // (vcpi, start, count) per allocation
  struct Logged {
    uint32_t address;
    uint8_t value;
  };
  std::vector<Logged> log;

 private:
  static uint32_t hop_base(uint32_t hop) { return 0xF0010 + 0x50 * (hop - 1); }

  void written(uint32_t address, uint32_t size) {
    const uint32_t end = address + size;
    if (address <= 0x102 && end > 0x102) {
      eq_reads = 0, cds_reads = 0;
    }
    if (address <= 0x1C2 && end > 0x1C2) {
      payload_writes.push_back({dpcd[0x1C0], dpcd[0x1C1], dpcd[0x1C2]});
      dpcd[0x2C0] = payload_updates ? 0x01 : 0x00;
    }
    if (address == 0x2C0 && size == 1) dpcd[0x2C0] = 0;   // write 1 to clear "updated"
  }

  void refresh(uint32_t address) {
    if (address == 0x205) dpcd[0x205] = intra_hop_busy ? 0x08 : 0;
    if (address == 0x2C0 && act_handles && !payload_writes.empty()) dpcd[0x2C0] |= 0x02;
    if (address >= 0x202 && address <= 0x207) refresh_hop(0, 0x102, 0x202, true);
    for (uint32_t h = 1; h <= 8; ++h)
      if (address >= hop_base(h) + 0x20 && address <= hop_base(h) + 0x24) refresh_hop(h, hop_base(h), hop_base(h) + 0x20, false);
  }

  void refresh_hop(uint32_t h, uint32_t pattern_reg, uint32_t status_reg, bool dprx) {
    const uint8_t pattern = dpcd[pattern_reg] & 0x0F;
    const uint8_t lanes = dpcd[0x101] & 0x1F;
    const bool uhbr = dpcd[0x108] == 0x02;
    const Hop& hop = hops[h];
    uint8_t lane_status[4] = {}, adjust[4] = {};
    uint8_t align = 0;
    if (uhbr && dprx) {
      bool eq = false, cds = false;
      if (pattern == 2 && ++eq_reads > eq_after) eq = true;
      if (pattern == 3) {
        eq = true;
        cds = ++cds_reads > cds_after;
      }
      for (uint32_t l = 0; l < 4; ++l) {
        adjust[l] = hop.want_swing[l];   // the FFE preset
        lane_status[l] = uint8_t((eq && !hop.never_eq ? 0x02 : 0) | (cds ? 0x04 : 0));
      }
      align = uint8_t((eq && !hop.never_eq ? 0x04 : 0) | (cds ? 0x08 : 0) | (lt_failed ? 0x10 : 0));
    } else {
      bool all_eq = lanes != 0;
      for (uint32_t l = 0; l < 4; ++l) {
        const uint8_t set = dpcd[pattern_reg + 1 + l];
        const uint8_t swing = set & 3u, pre = uint8_t(set >> 3 & 3u);
        const bool cr = !hop.never_cr && pattern != 0 && swing >= hop.want_swing[l];
        const bool eq = cr && !hop.never_eq && (pattern == 2 || pattern == 3 || pattern == 7) && pre >= hop.want_pre[l];
        lane_status[l] = uint8_t((cr ? 1 : 0) | (eq ? 6 : 0));
        adjust[l] = uint8_t(hop.want_swing[l] | hop.want_pre[l] << 2);
        if (l < lanes) all_eq &= eq;
      }
      align = all_eq ? 0x01 : 0x00;
    }
    dpcd[status_reg] = uint8_t(lane_status[0] | lane_status[1] << 4);
    dpcd[status_reg + 1] = uint8_t(lane_status[2] | lane_status[3] << 4);
    dpcd[status_reg + 2] = align;
    const uint32_t adjust_reg = dprx ? status_reg + 4 : status_reg + 3;
    dpcd[adjust_reg] = uint8_t(adjust[0] | adjust[1] << 4);
    dpcd[adjust_reg + 1] = uint8_t(adjust[2] | adjust[3] << 4);
  }
};

}  // namespace drivertest
