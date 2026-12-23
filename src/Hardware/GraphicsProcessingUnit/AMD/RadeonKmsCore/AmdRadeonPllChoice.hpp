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

// Which pixel PLL a CRTC uses on ATOM chips (docs/Hardware/AMD/RadeonKmsCore.md 12.7), and whether disabling a CRTC turns its PLL off
// (12.6). Pure functions of the request and of what the other enabled CRTCs use: the caller (the family unit's mode set, under its
// mode-set lock) passes the other CRTCs' state.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_radeon {

// The ATOM PLL ids (AtomBios.Constants): PPLL1 0, PPLL2 1, DCPLL and PPLL0 2, invalid 0xff ("none": the encoder runs from the
// external DP reference clock).
enum class RadeonPll : uint8_t { Ppll1 = 0, Ppll2 = 1, Ppll0 = 2, Dcpll = 3, None = 0xff };
// The pll_id argument of SetPixelClock.
uint8_t atom_pll_id(RadeonPll pll);

struct PllRequest {
  uint32_t crtc = 0;
  bool dp = false;                  // the encoder drives DisplayPort (DP, eDP, a DP bridge)
  bool external_dp_clock = false;   // the board has an external DP reference clock
  bool uniphy_a_link_a = false;     // DCE6.1: the encoder's transmitter is UNIPHY A, link A
  uint32_t clock_khz = 0;           // the adjusted pixel clock
};

// Another CRTC and what it runs.
struct PllUser {
  uint32_t crtc = 0;
  bool enabled = false;
  bool dp = false;
  uint32_t clock_khz = 0;
  RadeonPll pll = RadeonPll::None;
};

// 12.7. False when no PLL is free (the mode set fails).
[[nodiscard]] bool choose_pll(const AmdRadeonChip& chip, const PllRequest& request, ArrayView<const PllUser> others, RadeonPll* out);
// 12.6: whether disabling a CRTC that runs `pll` turns the PLL off (SetPixelClock with a zero clock): not when another enabled CRTC
// shares it; PPLL0 only on Aruba, Kaveri, Bonaire and Hawaii; never the DCPLL or "none".
bool pll_turn_off(const AmdRadeonChip& chip, RadeonPll pll, ArrayView<const PllUser> others);

}  // namespace hardware::amd_radeon
