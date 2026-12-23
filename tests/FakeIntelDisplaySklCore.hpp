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

// Host tests only: the display core as docs/Hardware/Intel/DisplaySkylakeAndLater.md 7.1 drives it, on top of the power model
// (FakeIntelDisplaySklPower.hpp: wells, fuses, DC_STATE_EN). Added here, each a reading of the document:
//   - LCPLL1_CTL and BXT_DE_PLL_ENABLE lock as soon as they are enabled (and the CD2X frequency request is acknowledged), unless
//     `pll_stuck`.
//   - DBUF_CTL_S(n): the power state [30] follows the request [31] unless slice n is in `dbuf_stuck`.
//   - XELPDP_INITIATE_PMDEMAND_REQUEST(1) [31] clears itself unless `pm_demand_stuck`.
//   - DG2_PHY_MISC(phy) (with `snps_model`): the DP TX acknowledge bits stay set for the PHYs in `snps_uncalibrated`, read 0 otherwise.
//   - The pcode mailbox completes every command at once with `pcode_error`; the CD clock control command answers "ready" in DATA0.
//   - Everything else is plain storage.
#pragma once
#include <stdint.h>
#include <vector>
#include "FakeIntelDisplaySklPower.hpp"

namespace drivertest {

class FakeIntelDisplaySklCore {
 public:
  static constexpr uint32_t kLcpll1 = 0x46010, kDePll = 0x46070, kPmRequest1 = 0x45234;
  static constexpr uint32_t kLock = 1u << 30, kEnable = 1u << 31, kFreqReq = 1u << 23, kFreqAck = 1u << 22;

  FakeIntelDisplaySklPower power;
  RegisterModel& r = power.r;
  bool pll_stuck = false;
  uint32_t dbuf_stuck = 0;
  bool pm_demand_stuck = false;
  bool snps_model = false;        // DG2: PHY_MISC is DG2_PHY_MISC
  uint32_t snps_uncalibrated = 0;
  std::vector<uint32_t> pcode_commands;

  FakeIntelDisplaySklCore() {
    r.define(kLcpll1).on_write([this](uint64_t v) {
      if (!pll_stuck) r.poke(kLcpll1, (v & kEnable) ? (v | kLock) : (v & ~uint64_t(kLock)));
    });
    r.define(kDePll).on_write([this](uint64_t v) {
      if (pll_stuck) return;
      uint64_t s = (v & kEnable) ? (v | kLock) : (v & ~uint64_t(kLock));
      s = (v & kFreqReq) ? (s | kFreqAck) : (s & ~uint64_t(kFreqAck));
      r.poke(kDePll, s);
    });
    const uint32_t slices[4] = {0x45008, 0x44FE8, 0x44300, 0x44304};
    for (uint32_t s = 0; s < 4; ++s) {
      const uint32_t offset = slices[s];
      r.define(offset).on_write([this, offset, s](uint64_t v) {
        const bool on = (v >> 31) & 1u;
        const bool state = ((dbuf_stuck >> s) & 1u) ? ((r.peek(offset) >> 30) & 1u) : on;
        r.poke(offset, (v & ~(1u << 30)) | (state ? 1u << 30 : 0u));
      });
    }
    r.define(kPmRequest1).on_write([this](uint64_t v) {
      if (!pm_demand_stuck) r.poke(kPmRequest1, v & ~(1u << 31));
    });
    const uint32_t misc[5] = {0x64C00, 0x64C04, 0x64C08, 0x64C0C, 0x64C14};
    for (uint32_t phy = 0; phy < 5; ++phy) {
      r.define(misc[phy]).on_read([this, phy](uint64_t v) -> uint64_t {
        if (!snps_model) return v;   // (the same offsets are ICL_PHY_MISC on versions 11-13)
        return ((snps_uncalibrated >> phy) & 1u) ? (v | (0xFu << 20)) : (v & ~uint64_t(0xFu << 20));
      });
    }
    r.define(FakeIntelDisplaySklPower::kMailbox).on_write([this](uint64_t v) {
      const uint32_t mbox = uint32_t(v);
      if (!(mbox & (1u << 31))) return;
      pcode_commands.push_back(mbox & ~(1u << 31));
      if ((mbox & 0xFFu) == 0x7) r.poke(FakeIntelDisplaySklPower::kData0, 1);
      r.poke(FakeIntelDisplaySklPower::kMailbox, (mbox & ~((1u << 31) | 0xFFu)) | (power.pcode_error & 0xFFu));
    });
  }
};

}  // namespace drivertest
