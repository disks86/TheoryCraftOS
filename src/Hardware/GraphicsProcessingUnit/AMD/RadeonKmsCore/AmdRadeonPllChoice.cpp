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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPllChoice.hpp"

namespace hardware::amd_radeon {

namespace {

// Another enabled CRTC (not the one being set) that matches.
template <typename Match>
bool find_user(const PllRequest& request, ArrayView<const PllUser> others, Match&& match, RadeonPll* pll) {
  for (const PllUser& u : others) {
    if (!u.enabled || u.crtc == request.crtc || u.pll == RadeonPll::None) continue;
    if (match(u)) {
      *pll = u.pll;
      return true;
    }
  }
  return false;
}

bool in_use(const PllRequest& request, ArrayView<const PllUser> others, RadeonPll pll) {
  RadeonPll found = RadeonPll::None;
  return find_user(request, others, [pll](const PllUser& u) { return u.pll == pll; }, &found);
}

// The first PLL of `order` no other enabled CRTC uses.
bool first_free(const PllRequest& request, ArrayView<const PllUser> others, ArrayView<const RadeonPll> order, RadeonPll* out) {
  for (const RadeonPll pll : order) {
    if (!in_use(request, others, pll)) {
      *out = pll;
      return true;
    }
  }
  return false;
}

bool share_dp(const PllRequest& request, ArrayView<const PllUser> others, RadeonPll* out) {
  return find_user(request, others, [](const PllUser& u) { return u.dp; }, out);
}

bool share_clock(const PllRequest& request, ArrayView<const PllUser> others, RadeonPll* out) {
  return find_user(request, others, [&request](const PllUser& u) { return !u.dp && u.clock_khz == request.clock_khz; }, out);
}

constexpr RadeonPll kOrder12[] = {RadeonPll::Ppll1, RadeonPll::Ppll2};
constexpr RadeonPll kOrder01[] = {RadeonPll::Ppll0, RadeonPll::Ppll1};
constexpr RadeonPll kOrder21[] = {RadeonPll::Ppll2, RadeonPll::Ppll1};
constexpr RadeonPll kOrder210[] = {RadeonPll::Ppll2, RadeonPll::Ppll1, RadeonPll::Ppll0};

}  // namespace

uint8_t atom_pll_id(RadeonPll pll) {
  switch (pll) {
    case RadeonPll::Ppll1: return 0;
    case RadeonPll::Ppll2: return 1;
    case RadeonPll::Ppll0:
    case RadeonPll::Dcpll: return 2;
    case RadeonPll::None: return 0xff;
  }
  return 0xff;
}

bool choose_pll(const AmdRadeonChip& chip, const PllRequest& request, ArrayView<const PllUser> others, RadeonPll* out) {
  // Before DCE4: the PLL is the CRTC's (P1PLL for CRTC 1, P2PLL for CRTC 2).
  if (!chip.dce4()) {
    if (request.crtc > 1) [[unlikely]] return false;
    *out = request.crtc == 0 ? RadeonPll::Ppll1 : RadeonPll::Ppll2;
    return true;
  }
  const bool dce41 = chip.is(Family::Palm) || chip.is(Family::Sumo) || chip.is(Family::Sumo2);
  if (dce41) {
    if (request.dp && request.external_dp_clock) {
      *out = RadeonPll::None;
      return true;
    }
    return first_free(request, others, ArrayView<const RadeonPll>(kOrder12, 2), out);
  }
  if (chip.is(Family::Aruba)) {
    if (request.uniphy_a_link_a) {
      *out = RadeonPll::Ppll2;
      return true;
    }
    if (request.dp) {
      if (request.external_dp_clock) {
        *out = RadeonPll::None;
        return true;
      }
      if (share_dp(request, others, out)) return true;
    } else if (share_clock(request, others, out)) {
      return true;
    }
    return first_free(request, others, ArrayView<const RadeonPll>(kOrder01, 2), out);
  }
  if (chip.dce8()) {
    if (request.dp) {
      if (request.external_dp_clock) {
        *out = RadeonPll::None;
        return true;
      }
      if (share_dp(request, others, out)) return true;
    } else if (share_clock(request, others, out)) {
      return true;
    }
    if (chip.is(Family::Kabini) || chip.is(Family::Mullins)) return first_free(request, others, ArrayView<const RadeonPll>(kOrder21, 2), out);
    return first_free(request, others, ArrayView<const RadeonPll>(kOrder210, 3), out);
  }
  // DCE4, DCE5, DCE6 discrete.
  if (request.dp) {
    if (request.external_dp_clock) {
      *out = RadeonPll::None;
      return true;
    }
    if (chip.dce6()) {
      *out = RadeonPll::Ppll0;
      return true;
    }
    if (chip.dce5()) {
      *out = RadeonPll::Dcpll;
      return true;
    }
    if (share_dp(request, others, out)) return true;
  } else if (share_clock(request, others, out)) {
    return true;
  }
  return first_free(request, others, ArrayView<const RadeonPll>(kOrder12, 2), out);
}

bool pll_turn_off(const AmdRadeonChip& chip, RadeonPll pll, ArrayView<const PllUser> others) {
  if (pll == RadeonPll::None || pll == RadeonPll::Dcpll) return false;
  if (pll == RadeonPll::Ppll0 && !(chip.is(Family::Aruba) || chip.is(Family::Kaveri) || chip.is(Family::Bonaire) ||
                                   chip.is(Family::Hawaii))) {
    return false;
  }
  for (const PllUser& u : others) {
    if (u.enabled && u.pll == pll) return false;
  }
  return true;
}

}  // namespace hardware::amd_radeon
