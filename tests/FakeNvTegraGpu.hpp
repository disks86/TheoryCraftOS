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

// Host tests only: a model of the BAR0 registers of the Tegra integrated GPU that NvTegraGpu touches (docs/Hardware/Nvidia/Tegra.md 5.9, 7.7, 15.2-15.5),
// written from the document with literal offsets (not the unit's generated header), so a test compares two readings of the document.
//
// What it does:
// - Registers read what was last written. PMC_BOOT_0 (0x0) reads `boot0`. Every write goes to the EventLog as "g <offset> <value>" (hex).
// - Any access while `powered` is false is a violation (the board keeps it from the resource and PMC calls).
// - GPCPLL_CFG (0x137000): LOCK (bit 17) reads set after `lock_reads` reads of CFG once ENABLE (bit 0) is set, never with `never_lock`, and clear
//   while ENABLE is clear. ENABLE set while IDDQ (bit 1) is set is a violation.
// - GPCPLL_COEFF (0x137004) written while the PLL runs (ENABLE and SEL_VCO): a new M is a violation; a new PL is a violation on GK20A, and on GM20B
//   when it shares no bit with the old PL (a glitch); a new N without NDIV_SLOWDOWN.SLOWDOWN_USING_PLL (bit 22) is a violation. While the PLL runs
//   the VCO (parent x N / M) must stay inside [min_vco, max_vco], or it is a violation.
// - SEL_VCO (0x137100) bit 0 set on GK20A while CFG.LOCK reads clear is a violation.
// - NDIV_SLOWDOWN (0x13701c): EN_DYNRAMP (bit 31) without SLOWDOWN_USING_PLL is a violation; with both set, GPC_BCAST_NDIV_SLOWDOWN_DEBUG (0x1328a0)
//   bit 24 reads set after `ramp_reads` reads (never with `ramp_stuck`); clearing EN_DYNRAMP clears it.
// - GPCPLL_DVFS1 (0x137014): EN_DFS_CAL (bit 30) set makes CAL_DONE (bit 31) read set after `cal_reads` reads (never with `cal_stuck`).
// - PWR_PMU_IDLE_COUNT(i) (0x10a508 + 16 i): reads the count set by set_count; writing bit 31 resets it to 0. PWR_PMU_IDLE_INTR_STATUS (0x10a9ec)
//   is write-1-to-clear.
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

class FakeNvTegraGpu final : public hardware::driver::IRegisterSpace {
 public:
  FakeNvTegraGpu(EventLog* log, uint32_t boot0_value, bool is_gm20b) : log_(log) {
    boot0 = boot0_value;
    gm20b = is_gm20b;
    min_vco_khz = gm20b ? 1300000 : 1000000;
    max_vco_khz = gm20b ? 2600000 : 2064000;
  }

  uint32_t boot0 = 0;
  bool gm20b = false;
  bool powered = false;
  uint32_t parent_khz = 38400;
  uint32_t min_vco_khz, max_vco_khz;
  uint32_t lock_reads = 2, ramp_reads = 2, cal_reads = 1;
  bool never_lock = false, ramp_stuck = false, cal_stuck = false;
  uint32_t ramps = 0, locks = 0;
  std::vector<std::string> violations;

  uint64_t length() const override { return 0x1000000; }

  uint64_t read(uint64_t offset, uint8_t) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t o = static_cast<uint32_t>(offset);
    check(o);
    if (o == 0x0) return boot0;
    if (o == 0x137000) {
      uint32_t v = get(o) & ~(1u << 17);
      if ((v & 1) && !never_lock) {
        if (lock_left_ > 0) --lock_left_;
        if (lock_left_ == 0) {
          if (!locked_) ++locks;
          locked_ = true;
        }
      }
      return locked_ ? v | 1u << 17 : v;
    }
    if (o == 0x1328a0) {
      if (ramping_ && !ramp_stuck) {
        if (ramp_left_ > 0) --ramp_left_;
        if (ramp_left_ == 0) ramp_done_ = true;
      }
      return get(o) | (ramp_done_ ? 1u << 24 : 0);
    }
    if (o == 0x137014) {
      uint32_t v = get(o) & ~(1u << 31);
      if ((v & (1u << 30)) && !cal_stuck) {
        if (cal_left_ > 0) --cal_left_;
        if (cal_left_ == 0) v |= 1u << 31;
      }
      return v;
    }
    if (o >= 0x10a508 && o < 0x10a508 + 16 * 8 && (o - 0x10a508) % 16 == 0) return counts_[(o - 0x10a508) / 16];
    return get(o);
  }

  void write(uint64_t offset, uint8_t, uint64_t value64) override {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    const uint32_t o = static_cast<uint32_t>(offset);
    const uint32_t v = static_cast<uint32_t>(value64);
    check(o);
    char text[48];
    snprintf(text, sizeof(text), "g 0x%x 0x%x", o, v);
    if (log_) log_->add(text);
    if (o == 0x137000) {
      if ((v & 1) && (v & 2)) violations.push_back("PLL enabled in IDDQ");
      if ((v & 1) && !(get(o) & 1)) lock_left_ = lock_reads;
      if (!(v & 1)) locked_ = false;
      regs_[o] = v & ~(1u << 17);
      check_vco();
      return;
    }
    if (o == 0x137004) {
      const uint32_t old = get(o);
      if (running()) {
        if ((old & 0xff) != (v & 0xff)) violations.push_back("M changed while the PLL runs");
        const uint32_t opl = (old >> 16) & 0x3f, npl = (v >> 16) & 0x3f;
        if (opl != npl && (!gm20b || (opl & npl) == 0)) violations.push_back("PL changed with a glitch while the PLL runs");
        if (((old >> 8) & 0xff) != ((v >> 8) & 0xff) && !(get(0x13701c) & (1u << 22))) violations.push_back("N changed without slowdown");
      }
      regs_[o] = v;
      check_vco();
      return;
    }
    if (o == 0x137100) {
      if ((v & 1) && !gm20b && !locked_) violations.push_back("SEL_VCO set before lock");
      regs_[o] = v;
      check_vco();
      return;
    }
    if (o == 0x13701c) {
      if ((v & (1u << 31)) && !(v & (1u << 22))) violations.push_back("EN_DYNRAMP without SLOWDOWN_USING_PLL");
      if ((v & (1u << 31)) && !ramping_) {
        ramping_ = true;
        ramp_done_ = false;
        ramp_left_ = ramp_reads;
        ++ramps;
      }
      if (!(v & (1u << 31))) {
        ramping_ = false;
        ramp_done_ = false;
      }
      regs_[o] = v;
      return;
    }
    if (o == 0x137014) {
      if ((v & (1u << 30)) && !(get(o) & (1u << 30))) cal_left_ = cal_reads;
      regs_[o] = v & ~(1u << 31);
      return;
    }
    if (o >= 0x10a508 && o < 0x10a508 + 16 * 8 && (o - 0x10a508) % 16 == 0) {
      if (v & (1u << 31)) counts_[(o - 0x10a508) / 16] = 0;
      return;
    }
    if (o == 0x10a9ec) {
      regs_[o] = get(o) & ~v;
      return;
    }
    regs_[o] = v;
  }

  uint32_t reg(uint32_t offset) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    return get(offset);
  }
  void poke(uint32_t offset, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    regs_[offset] = value;
  }
  void set_count(uint32_t counter, uint32_t value) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    counts_[counter] = value;
  }
  void set_powered(bool on) {
    std::lock_guard<std::recursive_mutex> guard(mutex_);
    powered = on;
  }
  bool running() const { return (get(0x137000) & 1) && (get(0x137100) & 1); }
  // The GPC clock the PLL gives (kHz), 0 in bypass. GK20A dividers from the document's PL table; GM20B divider = PL.
  uint32_t gpc_khz() const {
    if (!running()) return 0;
    const uint32_t c = get(0x137004);
    const uint32_t m = c & 0xff, n = (c >> 8) & 0xff, pl = (c >> 16) & 0x3f;
    static const uint32_t kDiv[] = {1, 2, 3, 4, 5, 6, 8, 10, 12, 16, 12, 16, 20, 24, 32};
    const uint32_t div = gm20b ? pl : (pl < 15 ? kDiv[pl] : 1);
    if (m == 0 || div == 0) return 0;
    return static_cast<uint32_t>(uint64_t{parent_khz} * n / (uint64_t{m} * div) / 2);
  }

 private:
  uint32_t get(uint32_t o) const {
    const auto found = regs_.find(o);
    return found == regs_.end() ? 0 : found->second;
  }
  void check(uint32_t o) {
    if (!powered) violations.push_back("access while unpowered at " + std::to_string(o));
  }
  void check_vco() {
    if (!running()) return;
    const uint32_t c = get(0x137004);
    const uint32_t m = c & 0xff, n = (c >> 8) & 0xff;
    if (m == 0) {
      violations.push_back("PLL runs with M = 0");
      return;
    }
    const uint64_t vco = uint64_t{parent_khz} * n / m;
    if (vco < min_vco_khz || vco > max_vco_khz) violations.push_back("VCO out of range: " + std::to_string(vco));
  }

  EventLog* log_;
  std::recursive_mutex mutex_;
  std::map<uint32_t, uint32_t> regs_;
  uint32_t counts_[8] = {};
  uint32_t lock_left_ = 0, ramp_left_ = 0, cal_left_ = 0;
  bool locked_ = false, ramping_ = false, ramp_done_ = false;
};

}  // namespace drivertest
