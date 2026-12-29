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

// Host tests only: a model of the BAR0 registers of the Tegra integrated GPU's mc, privring and ltc units (docs/Hardware/Nvidia/Tegra.md 7.8,
// NVE0Kepler.md 5.7 and 14.2, MaxwellPascal.md 5.1, 5.4, 5.6, 7.1, 7.3), written from the documents with literal offsets so a test compares two readings
// of them.
//
// What it does:
// - Registers read what was last written (or what `set` put there). Every write is logged as "u <offset> <value>", every read as "r <offset>" (hex).
// - PMC_ENABLE (0x200) bit 5 is the PRIV_RING unit. A ring command written to 0x12004c while bit 5 is clear is a violation (the ring is in reset).
// - 0x12004c: a non-zero command (bits 5:0) reads back for `ack_reads` reads, then 0 (never with `ack_stuck`). Command 4 starts the ring (`starts`);
//   command 2 (acknowledge) clears the ring status words 0x120058 and 0x12005c when it completes.
// - 0x070004 / 0x070010 (L2 invalidate / flush): writing 1 makes bits 1:0 read 1 for `l2_reads` reads (never with `l2_stuck`). Starting one while
//   either is busy is a violation.
// - LTS interrupt status: GK20A at 0x141020 + 0x2000 c + 0x400 s, GM20B and GP10B at 0x14040c + 0x2000 c + 0x200 s; writing a value clears those bits.
//   PMC_INTR_LTC (0x17c; on GP10B 0x1c0, and 0x17c reads 0) is read-only: one bit per LTC with a non-zero slice status, plus `ltc_extra`.
// - PMC_INTR (0x100) reads bit 25 while PMC_INTR_LTC is non-zero, bit 30 while a ring status word is non-zero, plus `intr_extra`.
// - GP10B: 0x160 + 4 leaf (EN_SET) ORs into the leaf's enable, 0x180 + 4 leaf (EN_CLEAR) clears; `enable(leaf)` is the result.
// - ZBC: a colour or depth word written to the data registers lands in the entry the index register (bits 3:0) names: `zbc_color(i, w)`, `zbc_depth(i)`.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include "DriverEventLog.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeNvTegraGpuUnits final : public hardware::driver::IRegisterSpace {
 public:
  FakeNvTegraGpuUnits(EventLog* log, bool gk20a, bool pascal, uint64_t length = 0x1000000) : gk20a_(gk20a), pascal_(pascal), length_(length), log_(log) {}

  uint32_t ack_reads = 2, l2_reads = 2;
  bool ack_stuck = false, l2_stuck = false;
  uint32_t ltc_extra = 0, intr_extra = 0;
  uint32_t starts = 0, acks = 0, l2_ops = 0;
  std::vector<std::string> violations;

  uint64_t length() const override { return length_; }

  void set(uint32_t offset, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[offset] = value;
  }
  uint32_t get(uint32_t offset) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    auto it = regs_.find(offset);
    return it == regs_.end() ? 0 : it->second;
  }
  uint32_t lts_offset(uint32_t c, uint32_t s) const { return gk20a_ ? 0x141020 + 0x2000 * c + 0x400 * s : 0x14040c + 0x2000 * c + 0x200 * s; }
  void set_lts(uint32_t c, uint32_t s, uint32_t status) { set(lts_offset(c, s), status); }
  uint32_t lts(uint32_t c, uint32_t s) { return get(lts_offset(c, s)); }
  uint32_t enable(uint32_t leaf) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return enable_[leaf];
  }
  uint32_t zbc_color(uint32_t index, uint32_t word) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return color_[index & 15][word & 3];
  }
  uint32_t zbc_depth(uint32_t index) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return depth_[index & 15];
  }
  uint32_t zbc_stencil(uint32_t index) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return stencil_[index & 15];
  }

  uint64_t read(uint64_t offset, uint8_t) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t o = static_cast<uint32_t>(offset);
    note("r", o, 0, false);
    if (o == 0x12004c) {
      uint32_t v = get(o);
      if ((v & 0x3f) != 0 && !ack_stuck) {
        if (cmd_left_ > 0) --cmd_left_;
        if (cmd_left_ == 0) {
          if ((v & 0x3f) == 2) {
            regs_[0x120058] = 0;
            regs_[0x12005c] = 0;
            ++acks;
          }
          v &= ~0x3fu;
          regs_[o] = v;
        }
      }
      return v;
    }
    if (o == 0x070004 || o == 0x070010) {
      uint32_t& left = o == 0x070004 ? inv_left_ : flush_left_;
      if (left > 0 && !l2_stuck) --left;
      return left > 0 ? 1 : 0;
    }
    if (o == 0x17c) return pascal_ ? 0 : ltc_pending();
    if (o == 0x1c0) return pascal_ ? ltc_pending() : 0;
    if (o == 0x100) {
      uint32_t v = intr_extra;
      if (ltc_pending() != 0) v |= 0x02000000;
      if (get(0x120058) != 0 || get(0x12005c) != 0) v |= 0x40000000;
      return v;
    }
    return get(o);
  }

  void write(uint64_t offset, uint8_t, uint64_t value64) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t o = static_cast<uint32_t>(offset);
    const uint32_t v = static_cast<uint32_t>(value64);
    note("u", o, v, true);
    if (o == 0x12004c) {
      if ((v & 0x3f) != 0 && (get(0x200) & 0x20) == 0 && !pascal_) violations.push_back("ring command while the PRIV_RING unit is in reset");
      if ((v & 0x3f) == 4) ++starts;
      cmd_left_ = ack_reads;
      regs_[o] = v;
      return;
    }
    if (o == 0x070004 || o == 0x070010) {
      if (inv_left_ > 0 || flush_left_ > 0) violations.push_back("L2 operation started while another runs");
      (o == 0x070004 ? inv_left_ : flush_left_) = (v & 1) ? l2_reads : 0;
      ++l2_ops;
      return;
    }
    if (is_lts(o)) {
      regs_[o] = get(o) & ~v;
      return;
    }
    if (pascal_ && (o == 0x160 || o == 0x164)) {
      enable_[(o - 0x160) / 4] |= v;
      return;
    }
    if (pascal_ && (o == 0x180 || o == 0x184)) {
      enable_[(o - 0x180) / 4] &= ~v;
      return;
    }
    const uint32_t index_reg = gk20a_ ? 0x17ea44 : 0x17e338;
    const uint32_t color_reg = gk20a_ ? 0x17ea48 : 0x17e33c;
    const uint32_t depth_reg = gk20a_ ? 0x17ea58 : 0x17e34c;
    const uint32_t index = get(index_reg) & 15;
    if (o >= color_reg && o < color_reg + 16) color_[index][(o - color_reg) / 4] = v;
    if (o == depth_reg) depth_[index] = v;
    if (pascal_ && o == 0x17e204) stencil_[index] = v;
    regs_[o] = v;
  }

 private:
  bool is_lts(uint32_t o) const {
    for (uint32_t c = 0; c < 16; ++c)
      for (uint32_t s = 0; s < 8; ++s)
        if (o == lts_offset(c, s)) return true;
    return false;
  }
  uint32_t ltc_pending() {
    uint32_t bits = ltc_extra;
    for (uint32_t c = 0; c < 16; ++c)
      for (uint32_t s = 0; s < 8; ++s)
        if (get(lts_offset(c, s)) != 0) bits |= 1u << c;
    return bits;
  }
  void note(const char* kind, uint32_t o, uint32_t v, bool with_value) {
    if (!log_) return;
    char text[48];
    if (with_value) snprintf(text, sizeof(text), "%s 0x%x 0x%x", kind, o, v);
    else snprintf(text, sizeof(text), "%s 0x%x", kind, o);
    log_->add(text);
  }

  bool gk20a_, pascal_;
  uint64_t length_;
  EventLog* log_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
  uint32_t cmd_left_ = 0, inv_left_ = 0, flush_left_ = 0;
  uint32_t enable_[2] = {};
  uint32_t color_[16][4] = {};
  uint32_t depth_[16] = {};
  uint32_t stencil_[16] = {};
};

}  // namespace drivertest
