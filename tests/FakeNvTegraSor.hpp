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

// Host tests only: a model of the Tegra124-194 SOR register file (docs/Hardware/Nvidia/Tegra.md 5.5, 6.3, 12.11), a DisplayPort sink that trains, an
// SCDC sink on a DDC bus, the clock-parent switch and an eDP panel. Written from the document with literal word offsets (the model includes none of the
// unit's headers; the per-SoC words that move, PLL1 and DP_PADCTL0, are given to the constructor).
//
// What the SOR model does:
// - Every word reads what was last written (0 at reset); every write goes to the EventLog as "s <word> <value>" and to `history`.
// - SOR_SUPER_STATE0 (0x001): a write of 1 latches SUPER_STATE1 (0x002). SOR_TEST (0x016) ATTACHED (bit 10) and HEAD_MODE (bits 9:8) read the latched
//   ATTACHED (bit 3) and HEAD_MODE (bits 1:0); SOR_PWR (0x015) MODE_SAFE (bit 28) reads 1 unless the latched MODE_NORMAL (bit 2) is set. With
//   `attach_stuck` SOR_TEST reads 0. SOR_STATE0 (0x003) writes of 1 are counted in `state_updates`.
// - SOR_PWR, SOR_LANE_SEQ_CTL (0x021) and SOR_PWM_CTL (0x033): a write with TRIGGER (bit 31) keeps it set for `trigger_reads` reads (never with
//   `pwr_stuck`, `lane_stuck`, `pwm_stuck`). LANE_SEQ_CTL STATE_BUSY (bit 28) reads 0. Each LANE_SEQ_CTL trigger is kept in `lane_sequences` with the
//   DP_PADCTL0 value of that moment.
// - SOR_PLL1 TERM_COMPOUT (bit 15) reads 1 while TMDS_TERMADJ (bits 12:9) is above `term_target`, so the calibration's search ends at `term_target`.
// - SOR_CRCA (0x01d) VALID reads 1 once SOR_CRC_CNTRL (0x011) bit 0 is written (not with `crc_stuck`); a write of 1 clears it. SOR_CRCB (0x01e)
//   reads `crc_value`.
// - SOR_INT_STATUS (0x11c) is write-1-to-clear; raise(bits) sets bits and says whether INT_ENABLE (0x11e) & INT_MASK (0x11d) pass them.
// - SOR_AUDIO_HDA_ELD_BUFWR (0x10c) writes are kept in `eld_writes`.
// - Any access while `clock_on` or `out_of_reset` is false is a violation.
//
// The DP sink: a DPCD of `dpcd` bytes (capabilities set by the test). TRAINING_PATTERN_SET (0x102) and TRAINING_LANEx_SET (0x103..) are taken as
// written; LINK_BW_SET (0x100) is the rate. A read of the lane status (0x202..) answers for the pattern in force: pattern 1: CR_DONE on the lanes whose
// swing is at least `cr_swing` (never at a rate in `cr_fail_codes`); patterns 2 and 3: CR_DONE stays, CHANNEL_EQ_DONE and SYMBOL_LOCKED on the lanes
// whose pre-emphasis is at least `eq_pre_emphasis` (never at a rate in `eq_fail_codes`), and INTERLANE_ALIGN_DONE when every lane in LANE_COUNT_SET
// has them. ADJUST_REQUEST (0x206/0x207) asks for `cr_swing` and `eq_pre_emphasis`; ADJUST_REQUEST_POST_CURSOR2 (0x20C) for `post_cursor`. The time
// of each pattern write and status read is kept so a test can see the AUX read interval.
//
// Assumptions (from the same agent as the driver): the SOR's sequencers finish by themselves after a few reads; a latched SUPER_STATE1 becomes the
// attach and head state at once; the sink's lane status follows the drive levels without hysteresis.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <utility>
#include <vector>
#include "DriverEventLog.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/I2cEdid.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSor.hpp"

namespace drivertest {

class FakeNvTegraSor final : public hardware::driver::IRegisterSpace {
 public:
  FakeNvTegraSor(EventLog* log, uint32_t pll1_word, uint32_t padctl0_word) : log_(log), pll1_(pll1_word), padctl0_(padctl0_word) {}

  bool clock_on = false, out_of_reset = false;
  bool pwr_stuck = false, lane_stuck = false, pwm_stuck = false, attach_stuck = false, crc_stuck = false;
  uint32_t trigger_reads = 2;
  uint32_t term_target = 5;
  uint32_t crc_value = 0xC0FFEE;
  uint32_t state_updates = 0;
  std::vector<std::string> violations;
  std::vector<std::pair<uint32_t, uint32_t>> history;
  std::vector<uint32_t> eld_writes;
  struct LaneSequence {
    uint32_t value, padctl0;
  };
  std::vector<LaneSequence> lane_sequences;

  uint64_t length() const override { return 0x1000; }

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    check(offset, bytes, "read");
    uint32_t value = get(word);
    switch (word) {
      case 0x015: value = (value & ~0x10000000u) | ((latched_ & 0x4) ? 0 : 0x10000000u); return trigger(word, value, pwr_stuck);
      case 0x016: {
        uint32_t test = value & ~0x700u;
        if (!attach_stuck) test |= ((latched_ & 0x8) ? 0x400u : 0) | (latched_ & 0x3) << 8;
        return test;
      }
      case 0x021: return trigger(word, value & ~0x10000000u, lane_stuck);
      case 0x033: return trigger(word, value, pwm_stuck);
      case 0x01d: return crc_valid_ ? 1u : 0u;
      case 0x01e: return crc_value;
      default: break;
    }
    if (word == pll1_) {
      const uint32_t termadj = value >> 9 & 0xF;
      value = (value & ~0x8000u) | (termadj > term_target ? 0x8000u : 0);
    }
    return value;
  }

  void write(uint64_t offset, uint8_t bytes, uint64_t value64) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t word = static_cast<uint32_t>(offset / 4);
    const uint32_t value = static_cast<uint32_t>(value64);
    check(offset, bytes, "write");
    if (log_) log_->add("s " + hex(word) + " " + hex(value));
    history.emplace_back(word, value);
    switch (word) {
      case 0x11c: regs_[word] = get(word) & ~value; return;
      case 0x001: if (value == 1) latched_ = get(0x002); break;
      case 0x003: state_updates += value == 1; break;
      case 0x011: if ((value & 1) && !crc_stuck) crc_valid_ = true; break;
      case 0x01d: if (value & 1) crc_valid_ = false; return;
      case 0x10c: eld_writes.push_back(value); break;
      case 0x021: if (value & 0x80000000u) lane_sequences.push_back({value, get(padctl0_)}); break;
      default: break;
    }
    if (word == 0x015 || word == 0x021 || word == 0x033) pending_[word] = (value & 0x80000000u) ? trigger_reads : 0;
    regs_[word] = value;
  }

  uint32_t reg(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(word);
  }
  void poke(uint32_t word, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[word] = value;
  }
  std::vector<uint32_t> writes_of(uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    std::vector<uint32_t> out;
    for (const auto& w : history)
      if (w.first == word) out.push_back(w.second);
    return out;
  }
  // The position in `history` of the first write to `word` with (value & mask) == expected at or after `from`; -1 if none.
  long find(uint32_t word, uint32_t mask, uint32_t expected, long from = 0) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    for (long i = from; i < static_cast<long>(history.size()); ++i)
      if (history[static_cast<size_t>(i)].first == word && (history[static_cast<size_t>(i)].second & mask) == expected) return i;
    return -1;
  }
  bool raise(uint32_t bits) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[0x11c] = get(0x11c) | bits;
    return (bits & get(0x11e) & get(0x11d)) != 0;
  }
  bool attached() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return latched_ & 0x8;
  }
  void set_power(bool clock, bool reset_released) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    clock_on = clock;
    out_of_reset = reset_released;
  }
  size_t violation_count() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return violations.size();
  }
  void clear_history() {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    history.clear();
    eld_writes.clear();
    lane_sequences.clear();
  }

 private:
  static std::string hex(uint32_t v) {
    char text[16];
    snprintf(text, sizeof(text), "0x%x", v);
    return text;
  }
  uint32_t get(uint32_t word) const {
    const auto found = regs_.find(word);
    return found == regs_.end() ? 0 : found->second;
  }
  uint32_t trigger(uint32_t word, uint32_t value, bool stuck) {
    uint32_t& left = pending_[word];
    if (!(value & 0x80000000u)) return value;
    if (stuck) return value;
    if (left > 0 && --left > 0) return value;
    regs_[word] = value & ~0x80000000u;
    return regs_[word];
  }
  void check(uint64_t offset, uint8_t bytes, const char* what) {
    if (bytes != 4 || offset % 4 != 0) violations.push_back(std::string("unaligned ") + what + " " + hex(static_cast<uint32_t>(offset)));
    if (!clock_on || !out_of_reset) violations.push_back(std::string(what) + " while unpowered at word " + hex(static_cast<uint32_t>(offset / 4)));
  }

  EventLog* log_;
  uint32_t pll1_, padctl0_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
  std::map<uint32_t, uint32_t> pending_;
  uint32_t latched_ = 0;
  bool crc_valid_ = false;
};

// A DisplayPort sink behind the SOR's AUX channel.
class FakeDpSink final : public hardware::nv_tegra::INvTegraSorAux {
 public:
  explicit FakeDpSink(FakeDriverTime* time) : dpcd(0x70000, 0), time_(time) {
    dpcd[0x000] = 0x12;   // DPCD 1.2
    dpcd[0x001] = 0x0a;   // HBR
    dpcd[0x002] = 0x84;   // 4 lanes, enhanced framing
    dpcd[0x003] = 0x01;   // max downspread
    dpcd[0x006] = 0x01;   // 8b/10b
  }

  std::vector<uint8_t> dpcd;
  uint32_t cr_swing = 1, eq_pre_emphasis = 1, post_cursor = 0;
  std::set<uint8_t> cr_fail_codes, eq_fail_codes;
  bool fail_reads = false, fail_enable = false;
  int enables = 0, disables = 0;
  uint32_t status_reads = 0;
  std::vector<std::pair<uint32_t, std::vector<uint8_t>>> writes;
  std::vector<uint64_t> pattern_times, status_times;   // when TRAINING_PATTERN_SET was written / the lane status read

  int aux_enable() override {
    if (fail_enable) return -5;
    ++enables;
    return 0;
  }
  void aux_disable() override { ++disables; }

  bool dpcd_read(uint32_t address, ByteView out) override {
    if (fail_reads || uint64_t{address} + out.size() > dpcd.size()) return false;
    if (address <= 0x202 && address + out.size() > 0x202) {
      refresh_status();
      ++status_reads;
      status_times.push_back(time_->now_us());
    }
    for (uint32_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (uint64_t{address} + data.size() > dpcd.size()) return false;
    std::vector<uint8_t> bytes;
    for (uint32_t i = 0; i < data.size(); ++i) {
      dpcd[address + i] = data[i];
      bytes.push_back(data[i]);
    }
    if (address == 0x102) pattern_times.push_back(time_->now_us());
    writes.emplace_back(address, bytes);
    return true;
  }
  // The values written to `address` (each write's first byte).
  std::vector<uint8_t> written(uint32_t address) const {
    std::vector<uint8_t> out;
    for (const auto& w : writes)
      if (w.first == address && !w.second.empty()) out.push_back(w.second[0]);
    return out;
  }

 private:
  void refresh_status() {
    const uint8_t pattern = dpcd[0x102] & 0x3;
    const uint8_t code = dpcd[0x100];
    const uint32_t lanes = dpcd[0x101] & 0x1F;
    bool all = lanes > 0;
    uint8_t lane_status[4] = {};
    for (uint32_t i = 0; i < 4; ++i) {
      const uint8_t set = dpcd[0x103 + i];
      const uint32_t vs = set & 3, pe = set >> 3 & 3;
      if (pattern == 1) {
        cr_[i] = vs >= cr_swing && !cr_fail_codes.count(code);
        lane_status[i] = cr_[i] ? 1 : 0;
      } else if (pattern == 2 || pattern == 3) {
        const bool eq = cr_[i] && pe >= eq_pre_emphasis && !eq_fail_codes.count(code);
        lane_status[i] = static_cast<uint8_t>((cr_[i] ? 1 : 0) | (eq ? 6 : 0));
      }
      if (i < lanes && (lane_status[i] & 7) != 7) all = false;
    }
    dpcd[0x202] = static_cast<uint8_t>(lane_status[0] | lane_status[1] << 4);
    dpcd[0x203] = static_cast<uint8_t>(lane_status[2] | lane_status[3] << 4);
    dpcd[0x204] = all ? 1 : 0;
    const uint8_t adjust = static_cast<uint8_t>((cr_swing & 3) | (eq_pre_emphasis & 3) << 2);
    dpcd[0x206] = static_cast<uint8_t>(adjust | adjust << 4);
    dpcd[0x207] = dpcd[0x206];
    dpcd[0x20C] = static_cast<uint8_t>((post_cursor & 3) * 0x55);
  }

  FakeDriverTime* time_;
  bool cr_[4] = {};
};

// An HDMI sink's SCDC on the DDC bus (address 0x54).
class FakeScdcBus final : public hardware::II2cBus {
 public:
  uint8_t regs[256] = {};
  bool fail = false;
  std::vector<std::pair<uint8_t, uint8_t>> writes;

  bool transfer(ArrayView<Message> messages) override {
    if (fail || messages.size() == 0 || messages[0].address != 0x54 || messages[0].read || messages[0].data.size() == 0) return false;
    const uint8_t offset = messages[0].data[0];
    if (messages[0].data.size() == 2) {
      regs[offset] = messages[0].data[1];
      writes.emplace_back(offset, messages[0].data[1]);
      if (offset == 0x20) regs[0x21] = messages[0].data[1] & 1;   // the sink scrambles as told
    }
    if (messages.size() > 1 && messages[1].read) {
      for (uint32_t i = 0; i < messages[1].data.size(); ++i) messages[1].data[i] = regs[(offset + i) & 0xFF];
    }
    return true;
  }
};

// The clock-parent switch: every call kept as "clock<-parent".
class FakeClockParents final : public hardware::nv_tegra::INvTegraClockParents {
 public:
  std::vector<std::string> calls;
  std::string fail_parent;
  hardware::driver::ResourceStatus set_parent(const hardware::driver::PlatformDevice&, StringView clock, StringView parent) override {
    const std::string c(clock.data(), clock.size()), p(parent.data(), parent.size());
    calls.push_back(c + "<-" + p);
    return p == fail_parent ? hardware::driver::ResourceStatus::Failed : hardware::driver::ResourceStatus::Ok;
  }
};

class FakeEdpPanel final : public hardware::nv_tegra::INvTegraSorPanel {
 public:
  std::vector<std::string> calls;
  bool fail_prepare = false, fail_enable = false;
  int prepare() override {
    calls.push_back("prepare");
    return fail_prepare ? -5 : 0;
  }
  int enable() override {
    calls.push_back("enable");
    return fail_enable ? -5 : 0;
  }
  void disable() override { calls.push_back("disable"); }
  void unprepare() override { calls.push_back("unprepare"); }
};

}  // namespace drivertest
