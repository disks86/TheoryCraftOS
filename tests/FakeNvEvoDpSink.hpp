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

// Host tests only: a DisplayPort sink (and up to eight LTTPRs in front of it) at the DPCD level, for the NvEvo link training tests. It is
// written from the DisplayPort training rules as DisplayEvo.md 12.7.4 uses them, not from the driver code:
//
// - Each hop (0 = the sink, r = LTTPR r) has its own TRAINING_PATTERN_SET, TRAINING_LANEx_SET, status and adjust registers at the addresses
//   of 12.7.4.1 / 12.7.4.2 (sink: 0x102, 0x103, 0x202, 0x206; LTTPR r: 0xf0010, 0xf0011, 0xf0030, 0xf0033 + (r-1)*0x50).
// - Clock recovery (pattern 1): a lane reports CR_DONE once its swing is at least `need_swing` of the hop; until then it asks for one
//   more swing level (with `hold_swing`, the same level again). A hop with `cr_never` never reports CR_DONE (the driver must stop at
//   maximum swing, or after five tries at one swing level).
// - Channel equalisation (pattern 2, 3 or 7): CR_DONE stays (unless `lose_cr`); a lane reports CHANNEL_EQ_DONE and SYMBOL_LOCKED once its
//   pre-emphasis is at least `need_pre` and `eq_reads` status reads have been made in this phase; INTERLANE_ALIGN_DONE when every lane
//   does. Until then it asks for `need_pre` pre-emphasis at the current swing, and post-cursor2 level `want_pc2` at 0x20c.
// - LANE_COUNT_SET (0x101 bits 4:0) gives the lanes the status covers.
// Every write and the order of the accesses is recorded; reads or writes at chosen addresses can be made to fail.
#pragma once
#include <stdint.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Dpcd.hpp"

namespace nvevotest {

class FakeNvEvoDpSink final : public hardware::IDpcdAux {
 public:
  struct Hop {
    uint8_t need_swing = 0;
    uint8_t need_pre = 0;
    uint32_t eq_reads = 1;
    bool cr_never = false;
    bool hold_swing = false;
    bool lose_cr = false;
    bool eq_never = false;
    uint8_t want_pc2 = 0;
    // state
    uint32_t eq_seen = 0;
  };
  struct Access {
    uint32_t address;
    std::vector<uint8_t> bytes;
    bool write;
  };

  FakeNvEvoDpSink() : dpcd_(0x100000, 0), hops_(9) {}

  bool dpcd_read(uint32_t address, ByteView out) override {
    if (address == fail_read_at_ || address + out.size() > dpcd_.size()) return false;
    refresh(address);
    std::vector<uint8_t> got;
    for (size_t i = 0; i < out.size(); ++i) {
      out[i] = dpcd_[address + i];
      got.push_back(out[i]);
    }
    log_.push_back(Access{address, got, false});
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (address == fail_write_at_ || address + data.size() > dpcd_.size()) return false;
    std::vector<uint8_t> put;
    for (size_t i = 0; i < data.size(); ++i) {
      dpcd_[address + i] = data[i];
      put.push_back(data[i]);
    }
    log_.push_back(Access{address, put, true});
    // A new pattern starts a phase.
    for (uint32_t h = 0; h < hops_.size(); ++h) {
      if (address <= pattern_addr(h) && pattern_addr(h) < address + data.size()) hops_[h].eq_seen = 0;
    }
    return true;
  }

  // The receiver capabilities: revision, max rate, max lanes with flags (0x80 EF, 0x40 TPS3), byte 3 (0x80 TPS4, 0x01 downspread),
  // AUX_RD_INTERVAL.
  void caps(uint8_t rev, uint8_t bw, uint8_t lanes_flags, uint8_t byte3 = 0, uint8_t interval = 0) {
    dpcd_[0] = rev;
    dpcd_[1] = bw;
    dpcd_[2] = lanes_flags;
    dpcd_[3] = byte3;
    dpcd_[0xe] = interval;
  }
  // `count` LTTPRs (0 to 8) with field revision `rev`, maximum rate and lanes.
  void lttprs(uint32_t count, uint8_t rev = 0x14, uint8_t bw = 0x1e, uint8_t lanes = 4) {
    dpcd_[0xf0000] = rev;
    dpcd_[0xf0001] = bw;
    dpcd_[0xf0002] = count == 0 ? 0 : static_cast<uint8_t>(0x80u >> (count - 1));
    dpcd_[0xf0004] = lanes;
  }

  uint8_t& at(uint32_t address) { return dpcd_[address]; }
  Hop& hop(uint32_t h) { return hops_[h]; }
  const std::vector<Access>& log() const { return log_; }
  std::vector<std::vector<uint8_t>> writes_to(uint32_t address) const {
    std::vector<std::vector<uint8_t>> w;
    for (const Access& a : log_) {
      if (a.write && a.address == address) w.push_back(a.bytes);
    }
    return w;
  }
  uint32_t reads_of(uint32_t address) const {
    uint32_t n = 0;
    for (const Access& a : log_) n += !a.write && a.address == address;
    return n;
  }
  void clear_log() { log_.clear(); }

  uint32_t fail_read_at_ = 0xffffffffu;
  uint32_t fail_write_at_ = 0xffffffffu;

  static constexpr uint32_t pattern_addr(uint32_t h) { return h == 0 ? 0x102u : 0xf0010u + (h - 1) * 0x50u; }
  static constexpr uint32_t lane_set_addr(uint32_t h) { return h == 0 ? 0x103u : 0xf0011u + (h - 1) * 0x50u; }
  static constexpr uint32_t status_addr(uint32_t h) { return h == 0 ? 0x202u : 0xf0030u + (h - 1) * 0x50u; }
  static constexpr uint32_t adjust_addr(uint32_t h) { return h == 0 ? 0x206u : 0xf0033u + (h - 1) * 0x50u; }

 private:
  void refresh(uint32_t address) {
    for (uint32_t h = 0; h < hops_.size(); ++h) {
      if (address == status_addr(h)) compute(h, true);
    }
  }

  void compute(uint32_t h, bool status_read) {
    Hop& hop = hops_[h];
    const uint32_t lanes = dpcd_[0x101] & 0x1fu;
    const uint8_t pattern = dpcd_[pattern_addr(h)] & 0x0fu;
    uint8_t status[3] = {0, 0, 0}, adjust[2] = {0, 0};
    bool all_eq = lanes != 0;
    if (pattern == 2 || pattern == 3 || pattern == 7) hop.eq_seen += status_read ? 1u : 0u;
    uint8_t pc2 = 0;
    for (uint32_t l = 0; l < lanes && l < 4; ++l) {
      const uint8_t set = dpcd_[lane_set_addr(h) + l];
      const uint8_t vs = set & 3u, pe = (set >> 3) & 3u;
      uint8_t lane = 0, req_vs = vs, req_pe = pe;
      if (pattern == 1) {
        if (!hop.cr_never && vs >= hop.need_swing) lane = 0x1;
        else req_vs = hop.hold_swing ? vs : vs < 3 ? static_cast<uint8_t>(vs + 1) : 3;
        all_eq = false;
      } else if (pattern == 2 || pattern == 3 || pattern == 7) {
        lane = hop.lose_cr ? 0 : 0x1;
        if (!hop.eq_never && pe >= hop.need_pre && hop.eq_seen >= hop.eq_reads) lane |= 0x6;
        else all_eq = false;
        req_pe = hop.need_pre;
        pc2 = static_cast<uint8_t>(pc2 | (hop.want_pc2 & 3u) << (l * 2));
      } else {
        all_eq = false;
      }
      status[l >> 1] = static_cast<uint8_t>(status[l >> 1] | lane << ((l & 1) * 4));
      adjust[l >> 1] = static_cast<uint8_t>(adjust[l >> 1] | (req_pe << 2 | req_vs) << ((l & 1) * 4));
    }
    status[2] = all_eq ? 0x01 : 0x00;
    for (uint32_t i = 0; i < 3; ++i) dpcd_[status_addr(h) + i] = status[i];
    for (uint32_t i = 0; i < 2; ++i) dpcd_[adjust_addr(h) + i] = adjust[i];
    if (h == 0) dpcd_[0x20c] = pc2;
  }

  std::vector<uint8_t> dpcd_;
  std::vector<Hop> hops_;
  std::vector<Access> log_;
};

}  // namespace nvevotest
