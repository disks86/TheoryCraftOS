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

// Host tests only: an Xe-LP GT as docs/Hardware/Intel/Gen12XeLP.md describes it (sections 5, 6.2, 6.3, 7.2), written from the document
// and not from the driver. It is the wave 1 rig (FakeIntelMemRig.hpp: the register model with every Gen12 forcewake well following its
// request, the unit's forcewake and uncore objects, a driver clock) with the Xe-LP registers on top.
//
// Assumptions of this model (each one a reading of the document, not a measurement):
//  1. A masked register (5: "masked") stores only the bits whose enable bit (31:16) is set; it reads back bits 15:0 and 0 in 31:16.
//  2. A steered register (6.3) has one copy per DSS (or L3 bank pair). With MCR_SELECTOR (0xfdc) bit 31 set a write goes to every copy;
//     otherwise to the copy bits 26:24 select. A read returns the copy bits 26:24 select; a fused-off copy reads 0. The selector resets
//     to multicast (bit 31 set, DSS 0), the state the wave 1 unit's multicast writes rely on.
//  3. The fuse registers (7.2) read what the test sets (`fuses`), and are read-only.
//  4. GLOBAL_MOCS, LNCFCMOCS, FORCE_TO_NONPRIV and the workaround registers read back what was written, except `locked` registers
//     (firmware locked, 16.1 Wa_14015795083), which ignore writes.
#pragma once
#include <stdint.h>
#include <map>
#include <mutex>
#include <set>
#include "FakeIntelMemRig.hpp"

namespace drivertest {

struct FakeIntelXeLpGt {
  static constexpr uint32_t kSelector = 0xfdc;
  static constexpr uint32_t kCopies = 8;

  explicit FakeIntelXeLpGt(hardware::intel_mem::Platform platform) : rig(platform), regs(rig.gt.regs) {
    regs.define(kSelector).reset_value(0x80000000u);
  }

  // A plain register (reads back what was written).
  void plain(uint32_t offset, uint32_t reset = 0) { regs.define(offset).reset_value(reset); }
  // A register firmware locked: writes are ignored.
  void locked(uint32_t offset, uint32_t value) { regs.define(offset).reset_value(value).read_only(0xFFFFFFFFu); }
  // A masked register (assumption 1).
  void masked(uint32_t offset, uint32_t reset = 0) {
    {
      std::lock_guard<std::mutex> g(m_);
      shadow_[offset] = reset & 0xFFFFu;
    }
    regs.define(offset).reset_value(reset & 0xFFFFu).on_write([this, offset](uint64_t v) {
      std::lock_guard<std::mutex> g(m_);
      const uint32_t mask = static_cast<uint32_t>(v >> 16) & 0xFFFFu;
      uint32_t& s = shadow_[offset];
      s = (s & ~mask) | (static_cast<uint32_t>(v) & mask);
      regs.poke(offset, s);
    });
  }
  // A steered register (assumption 2), masked or not. `present` is the mask of copies that exist.
  void steered(uint32_t offset, uint32_t present, bool is_masked, uint32_t reset = 0) {
    {
      std::lock_guard<std::mutex> g(m_);
      Steered& s = steered_[offset];
      s.present = present;
      s.masked = is_masked;
      for (uint32_t i = 0; i < kCopies; ++i) s.copy[i] = ((present >> i) & 1u) ? reset : 0;
    }
    regs.define(offset)
        .on_write([this, offset](uint64_t v) {
          const uint32_t sel = static_cast<uint32_t>(regs.peek(kSelector));
          std::lock_guard<std::mutex> g(m_);
          Steered& s = steered_[offset];
          const bool multicast = (sel & 0x80000000u) != 0;
          const uint32_t target = (sel >> 24) & 7u;
          for (uint32_t i = 0; i < kCopies; ++i) {
            if (!((s.present >> i) & 1u) || (!multicast && i != target)) continue;
            if (s.masked) {
              const uint32_t mask = static_cast<uint32_t>(v >> 16) & 0xFFFFu;
              s.copy[i] = (s.copy[i] & ~mask) | (static_cast<uint32_t>(v) & mask);
            } else {
              s.copy[i] = static_cast<uint32_t>(v);
            }
          }
          ++s.writes;
        })
        .on_read([this, offset](uint64_t) -> uint64_t {
          const uint32_t sel = static_cast<uint32_t>(regs.peek(kSelector));
          std::lock_guard<std::mutex> g(m_);
          Steered& s = steered_[offset];
          const uint32_t target = (sel >> 24) & 7u;
          ++s.reads_of[target];
          return s.copy[target];
        });
  }
  uint32_t copy(uint32_t offset, uint32_t index) {
    std::lock_guard<std::mutex> g(m_);
    return steered_.at(offset).copy[index];
  }
  void set_copy(uint32_t offset, uint32_t index, uint32_t value) {
    std::lock_guard<std::mutex> g(m_);
    steered_.at(offset).copy[index] = value;
  }
  uint32_t copy_reads(uint32_t offset, uint32_t index) {
    std::lock_guard<std::mutex> g(m_);
    return steered_.at(offset).reads_of[index];
  }
  uint32_t masked_value(uint32_t offset) {
    std::lock_guard<std::mutex> g(m_);
    return shadow_.at(offset);
  }

  // Fuse values (assumption 3).
  void set_fuses(uint32_t mirror_fuse3, uint32_t eu_disable, uint32_t slice, uint32_t dss, uint32_t vebox_vdbox) {
    const uint32_t offsets[] = {0x9118, 0x9134, 0x9138, 0x913c, 0x9140};
    const uint32_t values[] = {mirror_fuse3, eu_disable, slice, dss, vebox_vdbox};
    for (uint32_t i = 0; i < 5; ++i) regs.define(offsets[i]).reset_value(values[i]).read_only(0xFFFFFFFFu);
  }

  IntelMemRig rig;
  RegisterModel& regs;

 private:
  struct Steered {
    uint32_t present = 0;
    bool masked = false;
    uint32_t copy[kCopies] = {};
    uint32_t reads_of[kCopies] = {};
    uint32_t writes = 0;
  };
  std::mutex m_;
  std::map<uint32_t, uint32_t> shadow_;
  std::map<uint32_t, Steered> steered_;
};

}  // namespace drivertest
