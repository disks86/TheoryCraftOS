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

// Host tests only: the display's power controls as docs/Hardware/Intel/DisplaySkylakeAndLater.md 15.1, 15.2 and 6.2 describe them, on a
// RegisterModel.
//
// Assumptions of this model (each a reading of the document, not of hardware):
//   - The request groups (main 0x45400-0x4540C, AUX 0x45440-0x4544C, DDI 0x45450-0x4545C): a well's state bit 2i follows the OR of the
//     request bits 2i+1 of every requester at once (no delay), shown in the DRIVER register only; `stuck` names wells whose state never
//     comes on, `stuck_on` wells whose state never goes off.
//   - SKL_FUSE_STATUS reads "everything distributed" unless `fuses_missing` names power gates.
//   - DC_STATE_EN stores what is written; `dc_ignore_writes` makes that many writes have no effect (the DMC overwriting the request),
//     `dc_stuck` makes every write ignored. Bits 10, 11 and 29 are read-only and `dc_readonly` is their value.
//   - XELPDP_DP_AUX_CH_CTL POWER_STATUS (18) and XE2LPD_PICA_PW_CTL status (30) follow their request bits unless stuck.
//   - The pcode mailbox completes every command at once; TGL_PCODE_TCCOLD answers `tc_cold_reply` in DATA0 and ICL_PCODE_EXIT_TCCOLD
//     the error code `exit_tc_cold_error` (`pcode_error` for every other command).
//   - The Dekel window of each Type-C port reads DKL_CMN_UC_DW_27 with the health bit set unless `dekel_unhealthy`.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "RegisterModel.hpp"

namespace drivertest {

class FakeIntelDisplaySklPower {
 public:
  static constexpr uint32_t kMain = 0x45400, kAux = 0x45440, kDdi = 0x45450;
  static constexpr uint32_t kFuse = 0x42000, kDcStateEn = 0x45504, kPica = 0x16FE04;
  static constexpr uint32_t kMailbox = 0x138124, kData0 = 0x138128, kData1 = 0x13812C;

  RegisterModel r{"display", 0x200000};
  uint32_t stuck[3] = {0, 0, 0};       // per group (main, AUX, DDI): bit i = well index i never turns on
  uint32_t stuck_on[3] = {0, 0, 0};    // ... never turns off
  uint32_t fuses_missing = 0;          // bit n: power gate n never distributes
  uint32_t dc_ignore_writes = 0;
  bool dc_stuck = false;
  uint32_t dc_readonly = 0;
  bool aux_status_stuck = false, pica_stuck = false;
  uint32_t tc_cold_reply = 0;
  uint32_t exit_tc_cold_error = 0;
  uint32_t pcode_error = 0;
  bool dekel_unhealthy = false;
  std::vector<uint32_t> pcode_commands;   // MAILBOX values (without READY) in order

  FakeIntelDisplaySklPower() {
    const uint32_t bases[3] = {kMain, kAux, kDdi};
    for (uint32_t g = 0; g < 3; ++g) {
      for (uint32_t reg = 0; reg < 4; ++reg) {
        r.define(bases[g] + reg * 4).on_write([this, g](uint64_t) { update_group(g); });
      }
    }
    r.define(kFuse).on_read([this](uint64_t) -> uint64_t {
      uint32_t value = 1u << 31;
      for (uint32_t pg = 0; pg <= 27; ++pg) {
        if (!((fuses_missing >> pg) & 1u)) value |= 1u << (27 - pg);
      }
      return value;
    });
    r.define(kDcStateEn).on_write([this](uint64_t v) {
      const uint32_t old = dc_value_;
      if (dc_stuck || dc_ignore_writes) {
        if (dc_ignore_writes) --dc_ignore_writes;
        r.poke(kDcStateEn, old);
        return;
      }
      dc_value_ = (uint32_t(v) & ~kReadOnly) | (dc_readonly & kReadOnly);
      r.poke(kDcStateEn, dc_value_);
    });
    r.define(kPica).on_write([this](uint64_t v) {
      const bool on = (v >> 31) & 1u;
      if (!pica_stuck) r.poke(kPica, (v & ~(1u << 30)) | (on ? 1u << 30 : 0u));
    });
    for (uint32_t aux = 0; aux < 9; ++aux) {
      for (uint32_t offset : {aux_ctl(14, aux), aux_ctl(20, aux)}) {
        if (offset == 0) continue;
        r.define(offset).on_write([this, offset](uint64_t v) {
          const bool on = (v >> 19) & 1u;
          if (!aux_status_stuck) r.poke(offset, (v & ~(1u << 18)) | (on ? 1u << 18 : 0u));
        });
      }
    }
    r.define(kMailbox).on_write([this](uint64_t v) {
      const uint32_t mbox = uint32_t(v);
      if (!(mbox & (1u << 31))) return;
      pcode_commands.push_back(mbox & ~(1u << 31));
      uint32_t error = pcode_error;
      if ((mbox & 0xFFu) == 0x26) r.poke(kData0, tc_cold_reply);
      if ((mbox & 0xFFu) == 0x12) error = exit_tc_cold_error;
      r.poke(kMailbox, (mbox & ~((1u << 31) | 0xFFu)) | (error & 0xFFu));
    });
    for (uint32_t tc = 0; tc < 6; ++tc) {
      r.define(0x168000 + 0x1000 * tc + 0x36C).on_read([this](uint64_t) -> uint64_t { return dekel_unhealthy ? 0u : 0x8000u; });
    }
  }

  static uint32_t aux_ctl(uint32_t version, uint32_t aux) {
    if (aux < 3) return version >= 20 ? 0x16FA10 + 0x200 * aux : 0x64010 + 0x100 * aux;
    return aux <= 8 ? 0x16F210 + 0x200 * (aux - 3) : 0;
  }
  uint32_t dc_value() const { return dc_value_; }
  void set_dc_value(uint32_t value) {
    dc_value_ = value;
    r.poke(kDcStateEn, value);
  }
  uint32_t request(uint32_t group, uint32_t requester) const { return uint32_t(r.peek(base(group) + 4 * requester)); }
  // Sets a request bit as the BIOS (requester 0), KVMR (2) or DEBUG (3) would, and updates the state.
  void foreign_request(uint32_t group, uint32_t requester, uint32_t index, bool on) {
    const uint32_t offset = base(group) + 4 * requester;
    const uint32_t value = uint32_t(r.peek(offset));
    r.poke(offset, on ? value | (2u << (2 * index)) : value & ~(2u << (2 * index)));
    update_group(group);
  }
  bool state(uint32_t group, uint32_t index) const { return (r.peek(base(group) + 4) >> (2 * index)) & 1u; }

 private:
  static constexpr uint32_t kReadOnly = (1u << 10) | (1u << 11) | (1u << 29);
  static uint32_t base(uint32_t group) { return group == 0 ? kMain : group == 1 ? kAux : kDdi; }
  void update_group(uint32_t g) {
    uint32_t requests = 0;
    for (uint32_t reg = 0; reg < 4; ++reg) requests |= uint32_t(r.peek(base(g) + reg * 4));
    const uint32_t driver_offset = base(g) + 4;
    uint32_t driver = uint32_t(r.peek(driver_offset));
    for (uint32_t i = 0; i < 16; ++i) {
      const bool requested = (requests >> (2 * i + 1)) & 1u;
      const bool was = (driver >> (2 * i)) & 1u;
      bool now = requested;
      if ((stuck[g] >> i) & 1u) now = false;
      if (((stuck_on[g] >> i) & 1u) && was) now = true;
      driver = now ? driver | (1u << (2 * i)) : driver & ~(1u << (2 * i));
    }
    r.poke(driver_offset, driver);
  }
  uint32_t dc_value_ = 0;
};

}  // namespace drivertest
