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

// Host tests only: a model of the reset registers of an Xe-HPG / Xe-LPG GT (docs/Hardware/Intel/XeHPG.md 15.4), on the BAR 0 register
// model of FakeIntelXeHpgGt.hpp. Written from the document's engine-reset steps and GDRST table, not from the driver.
//
// What it models, per engine base given to add_engine():
//  - RING_MI_MODE (base + 0x9c): a masked register; bit 8 (stop) set makes bit 9 (idle) read 1, unless the engine is in `never_idle`;
//  - RING_RESET_CTL (base + 0xd0): masked; bit 0 (request) set makes bit 1 (ready) read 1 unless the engine is in `never_ready`, cleared
//    again with the request; bit 2 (catastrophic error) is set by catastrophic() and cleared by a masked write of bit 2;
// and per GT (`gt_offset` 0 or 0x380000):
//  - GDRST (gt_offset + 0x941c): a write records the bits (gdrst_writes) and the engines in those domains lose their stop and request bits;
//    the bits read back set for `gdrst_busy_reads` reads, for ever with `gdrst_hangs`.
// Assumptions: readiness and idleness are immediate (the timeouts are tested with engines that never answer); the GDRST bit of an engine is
// the one in the 15.4 table, given to add_engine() by the test.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <set>
#include <vector>
#include "RegisterModel.hpp"

namespace xehpgtest {

class FakeXeHpgReset {
 public:
  FakeXeHpgReset(drivertest::RegisterModel& regs, uint32_t gt_offset) : regs_(regs), gdrst_(gt_offset + 0x941c) {
    regs_.define(gdrst_).on_write([this](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      const uint32_t bits = static_cast<uint32_t>(v);
      gdrst_writes.push_back(bits);
      busy_left_ = gdrst_hangs ? ~0u : gdrst_busy_reads;
      for (auto& [base, e] : engines_) {
        if ((e.domain & bits) != 0 || (bits & 1u)) {
          e.mi_mode = 0;
          e.reset_ctl &= ~3u;
        }
      }
      pending_ = bits;
    }).on_read([this](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      if (pending_ == 0) return 0;
      if (busy_left_ == ~0u) return pending_;
      if (busy_left_ == 0) {
        pending_ = 0;
        return 0;
      }
      --busy_left_;
      return pending_;
    });
  }

  void add_engine(uint32_t base, uint32_t domain_bit) {
    {
      std::lock_guard<std::mutex> guard(mutex_);
      engines_[base].domain = domain_bit;
    }
    regs_.define(base + 0x9c).on_write([this, base](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      Engine& e = engines_[base];
      e.mi_mode = masked(e.mi_mode, static_cast<uint32_t>(v));
      if ((e.mi_mode & (1u << 8)) && !never_idle.count(base)) ++e.stops;
    }).on_read([this, base](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      const Engine& e = engines_[base];
      const bool idle = (e.mi_mode & (1u << 8)) && !never_idle.count(base);
      return e.mi_mode | (idle ? (1u << 9) : 0u);
    });
    regs_.define(base + 0xd0).on_write([this, base](uint64_t v) {
      std::lock_guard<std::mutex> guard(mutex_);
      Engine& e = engines_[base];
      const uint32_t mask = static_cast<uint32_t>(v >> 16), value = static_cast<uint32_t>(v & 0xFFFF);
      if ((mask & value & (1u << 2)) != 0) e.reset_ctl &= ~(1u << 2);   // the catastrophic error cleared
      e.reset_ctl = (e.reset_ctl & ~(mask & 1u)) | (value & mask & 1u);
      if (e.reset_ctl & 1u) ++e.requests;
    }).on_read([this, base](uint64_t) -> uint64_t {
      std::lock_guard<std::mutex> guard(mutex_);
      const Engine& e = engines_[base];
      const bool ready = (e.reset_ctl & 1u) && !never_ready.count(base);
      return (e.reset_ctl & ~2u) | (ready ? 2u : 0u);
    });
  }
  void catastrophic(uint32_t base) {
    std::lock_guard<std::mutex> guard(mutex_);
    engines_[base].reset_ctl |= 1u << 2;
  }
  uint32_t requests(uint32_t base) {
    std::lock_guard<std::mutex> guard(mutex_);
    return engines_[base].requests;
  }
  uint32_t reset_ctl(uint32_t base) {
    std::lock_guard<std::mutex> guard(mutex_);
    return engines_[base].reset_ctl;
  }

  // --- failure switches
  std::set<uint32_t> never_idle, never_ready;   // engine bases
  uint32_t gdrst_busy_reads = 2;
  bool gdrst_hangs = false;
  // --- observations
  std::vector<uint32_t> gdrst_writes;

 private:
  struct Engine {
    uint32_t domain = 0;
    uint32_t mi_mode = 0;
    uint32_t reset_ctl = 0;
    uint32_t stops = 0, requests = 0;
  };
  static uint32_t masked(uint32_t old, uint32_t v) {
    const uint32_t mask = v >> 16;
    return (old & ~mask) | (v & mask & 0xFFFFu);
  }

  drivertest::RegisterModel& regs_;
  uint32_t gdrst_;
  std::mutex mutex_;
  std::map<uint32_t, Engine> engines_;
  uint32_t pending_ = 0;
  uint32_t busy_left_ = 0;
};

}  // namespace xehpgtest
