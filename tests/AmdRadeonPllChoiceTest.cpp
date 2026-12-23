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

// The PLL choice (RadeonKmsCore/AmdRadeonPllChoice) against every row of docs/Hardware/AMD/RadeonKmsCore.md 12.7, and the 12.6 rule
// for turning a PLL off when its CRTC is disabled.
#include <stdint.h>
#include <stdio.h>
#include <initializer_list>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPllChoice.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdRadeonChip chip(Family f, uint32_t flags = flag::kPcie) { return AmdRadeonChip(f, flags, 0x1234); }

PllRequest req(uint32_t crtc, bool dp, uint32_t clock = 148500, bool ext = false) {
  PllRequest r;
  r.crtc = crtc, r.dp = dp, r.clock_khz = clock, r.external_dp_clock = ext;
  return r;
}

PllUser user(uint32_t crtc, RadeonPll pll, bool dp = false, uint32_t clock = 148500, bool enabled = true) {
  PllUser u;
  u.crtc = crtc, u.pll = pll, u.dp = dp, u.clock_khz = clock, u.enabled = enabled;
  return u;
}

RadeonPll pick(const AmdRadeonChip& c, const PllRequest& r, std::initializer_list<PllUser> others, bool* ok = nullptr) {
  PllUser list[6];
  uint32_t n = 0;
  for (const PllUser& u : others) list[n++] = u;
  RadeonPll out = RadeonPll::None;
  const bool chosen = choose_pll(c, r, ArrayView<const PllUser>(list, n), &out);
  if (ok != nullptr) *ok = chosen;
  return chosen ? out : static_cast<RadeonPll>(0xfe);
}

constexpr RadeonPll kFailed = static_cast<RadeonPll>(0xfe);

void legacy_and_avivo() {
  CHECK(pick(chip(Family::RV770), req(0, true), {}) == RadeonPll::Ppll1);
  CHECK(pick(chip(Family::RV770), req(1, false), {user(0, RadeonPll::Ppll1)}) == RadeonPll::Ppll2);
  CHECK(pick(chip(Family::RS600, flag::kIgp), req(2, false), {}) == kFailed);
  CHECK(atom_pll_id(RadeonPll::Ppll1) == 0 && atom_pll_id(RadeonPll::Ppll2) == 1 && atom_pll_id(RadeonPll::Ppll0) == 2 &&
        atom_pll_id(RadeonPll::Dcpll) == 2 && atom_pll_id(RadeonPll::None) == 0xff);
}

void dce4_5_6() {
  const AmdRadeonChip cypress = chip(Family::Cypress), barts = chip(Family::Barts), tahiti = chip(Family::Tahiti);
  // DP with an external reference clock: none, on all three.
  CHECK(pick(cypress, req(0, true, 0, true), {}) == RadeonPll::None);
  CHECK(pick(barts, req(0, true, 0, true), {}) == RadeonPll::None);
  CHECK(pick(tahiti, req(0, true, 0, true), {}) == RadeonPll::None);
  // DP otherwise: PPLL0 on DCE6, the DCPLL on DCE5, a PPLL shared with another DP output on DCE4.
  CHECK(pick(tahiti, req(0, true), {user(1, RadeonPll::Ppll1, true)}) == RadeonPll::Ppll0);
  CHECK(pick(barts, req(0, true), {user(1, RadeonPll::Ppll1, true)}) == RadeonPll::Dcpll);
  CHECK(pick(cypress, req(0, true), {user(1, RadeonPll::Ppll2, true)}) == RadeonPll::Ppll2);
  CHECK(pick(cypress, req(0, true), {user(1, RadeonPll::Ppll1, false)}) == RadeonPll::Ppll2);   // not DP: no sharing, PPLL1 taken
  // Non-DP: share a PPLL a non-DP CRTC runs at the same clock; else the first free of PPLL1, PPLL2.
  CHECK(pick(cypress, req(2, false, 148500), {user(0, RadeonPll::Ppll2, false, 148500)}) == RadeonPll::Ppll2);
  CHECK(pick(cypress, req(2, false, 148500), {user(0, RadeonPll::Ppll2, false, 74250)}) == RadeonPll::Ppll1);
  CHECK(pick(cypress, req(2, false, 148500), {user(0, RadeonPll::Ppll2, true, 148500)}) == RadeonPll::Ppll1);
  CHECK(pick(tahiti, req(2, false), {user(0, RadeonPll::Ppll1, false, 25175), user(1, RadeonPll::Ppll2, false, 65000)}) == kFailed);
  // Disabled CRTCs and the CRTC itself do not hold a PLL.
  CHECK(pick(tahiti, req(2, false), {user(0, RadeonPll::Ppll1, false, 25175, false), user(2, RadeonPll::Ppll2, false, 65000)}) ==
        RadeonPll::Ppll1);
}

void dce41_61_8() {
  const AmdRadeonChip sumo = chip(Family::Sumo, flag::kIgp), aruba = chip(Family::Aruba, flag::kIgp);
  // DCE4.1: no sharing at all.
  CHECK(pick(sumo, req(0, true, 0, true), {}) == RadeonPll::None);
  CHECK(pick(sumo, req(1, false), {user(0, RadeonPll::Ppll1, false)}) == RadeonPll::Ppll2);
  CHECK(pick(sumo, req(1, true), {user(0, RadeonPll::Ppll1, true)}) == RadeonPll::Ppll2);
  CHECK(pick(sumo, req(2, true), {user(0, RadeonPll::Ppll1, true), user(1, RadeonPll::Ppll2)}) == kFailed);
  // DCE6.1: UNIPHY A link A always PPLL2; sharing; else PPLL0, PPLL1.
  PllRequest a = req(0, false);
  a.uniphy_a_link_a = true;
  CHECK(pick(aruba, a, {user(1, RadeonPll::Ppll2)}) == RadeonPll::Ppll2);
  CHECK(pick(aruba, req(0, true, 0, true), {}) == RadeonPll::None);
  CHECK(pick(aruba, req(0, true), {user(1, RadeonPll::Ppll1, true)}) == RadeonPll::Ppll1);
  CHECK(pick(aruba, req(0, false, 25175), {user(1, RadeonPll::Ppll1, false, 25175)}) == RadeonPll::Ppll1);
  CHECK(pick(aruba, req(0, false, 25175), {}) == RadeonPll::Ppll0);
  CHECK(pick(aruba, req(0, false, 25175), {user(1, RadeonPll::Ppll0, false, 65000)}) == RadeonPll::Ppll1);
  // DCE8: PPLL2, PPLL1, PPLL0; Kabini and Mullins have no PPLL0 in the order.
  const AmdRadeonChip bonaire = chip(Family::Bonaire), kabini = chip(Family::Kabini, flag::kIgp);
  CHECK(pick(bonaire, req(0, false), {}) == RadeonPll::Ppll2);
  CHECK(pick(bonaire, req(0, false), {user(1, RadeonPll::Ppll2, false, 1), user(2, RadeonPll::Ppll1, false, 2)}) == RadeonPll::Ppll0);
  CHECK(pick(kabini, req(0, false), {user(1, RadeonPll::Ppll2, false, 1), user(2, RadeonPll::Ppll1, false, 2)}) == kFailed);
  CHECK(pick(kabini, req(0, true), {user(1, RadeonPll::Ppll1, true)}) == RadeonPll::Ppll1);
  CHECK(pick(bonaire, req(0, true, 0, true), {user(1, RadeonPll::Ppll1, true)}) == RadeonPll::None);
}

void turn_off() {
  PllUser others[2] = {user(1, RadeonPll::Ppll1), user(2, RadeonPll::Ppll2, false, 1, false)};
  const ArrayView<const PllUser> v(others, 2);
  const AmdRadeonChip tahiti = chip(Family::Tahiti), kaveri = chip(Family::Kaveri, flag::kIgp), hawaii = chip(Family::Hawaii);
  CHECK(!pll_turn_off(tahiti, RadeonPll::Ppll1, v));   // shared with an enabled CRTC
  CHECK(pll_turn_off(tahiti, RadeonPll::Ppll2, v));    // the other user is disabled
  CHECK(!pll_turn_off(tahiti, RadeonPll::Ppll0, v) && pll_turn_off(kaveri, RadeonPll::Ppll0, v) && pll_turn_off(hawaii, RadeonPll::Ppll0, v));
  CHECK(pll_turn_off(chip(Family::Aruba, flag::kIgp), RadeonPll::Ppll0, v) && pll_turn_off(chip(Family::Bonaire), RadeonPll::Ppll0, v));
  CHECK(!pll_turn_off(tahiti, RadeonPll::Dcpll, v) && !pll_turn_off(tahiti, RadeonPll::None, v));
}

}  // namespace

int main() {
  legacy_and_avivo();
  dce4_5_6();
  dce41_61_8();
  turn_off();
  if (g_failed != 0) {
    printf("AmdRadeonPllChoiceTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonPllChoiceTest: all passed\n");
  return 0;
}
