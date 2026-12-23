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

// Changing the core display clock (docs/Hardware/Intel/DisplayLegacy.md section 7.5, "Changing the CDCLK"): Broadwell through pcode
// and the LCPLL FCLK switch, Valleyview through the Punit, the CCK divider and the Bunit, Cherryview through the Punit; then the PFI
// credits of Valleyview and Cherryview. The value to change to comes from choose_cdclk (IntelDisplayLegacyClocks.hpp).
//
// The caller serializes a change with mode sets (the document allows the pipes to stay on during a Broadwell change, but not a mode set
// running at the same time).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyClocks.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

namespace cdclk {
// Broadwell LCPLL_CTL frequency field (bits 27:26) per CDCLK.
[[nodiscard]] inline Optional<uint32_t> bdw_lcpll_frequency(uint32_t cdclk_khz) {
  switch (cdclk_khz) {
    case 450000: return uint32_t{0u << 26};
    case 540000: return uint32_t{1u << 26};
    case 337500: return uint32_t{2u << 26};
    case 675000: return uint32_t{3u << 26};
    default: return {};
  }
}
// The voltage level of a Broadwell CDCLK (section 7.5): 337500 → 2, 450000 → 0, 540000 → 1, 675000 → 3.
[[nodiscard]] inline Optional<uint8_t> bdw_voltage_level(uint32_t cdclk_khz) {
  switch (cdclk_khz) {
    case 337500: return uint8_t{2};
    case 450000: return uint8_t{0};
    case 540000: return uint8_t{1};
    case 675000: return uint8_t{3};
    default: return {};
  }
}
// CDCLK_FREQ: the CDCLK in MHz, rounded, minus 1.
[[nodiscard]] constexpr uint32_t cdclk_freq_value(uint32_t cdclk_khz) { return (cdclk_khz + 500u) / 1000u - 1u; }

// PFI credits (GCI_CONTROL): PFI_CREDIT(x) for x in 8..15; PFI_CREDIT_63, the resend bit and VGA_FAST_MODE_DISABLE are in reg::.
[[nodiscard]] constexpr uint32_t pfi_credit(uint32_t x) { return (x - 8u) << 28; }

struct PfiWrites {
  uint32_t first;    // VGA_FAST_MODE_DISABLE | PFI_CREDIT(default)
  uint32_t second;   // VGA_FAST_MODE_DISABLE | credits | PFI_CREDIT_RESEND
};
// The two GCI_CONTROL values for this CDCLK and CZ clock (Valleyview default 8, 15 when CDCLK >= CZ; Cherryview default 12, 63).
[[nodiscard]] Optional<PfiWrites> pfi_writes(Platform platform, uint32_t cdclk_khz, uint32_t czclk_khz);

// Valleyview/Cherryview Punit DSPSSPM frequency fields (guarantee and status).
inline constexpr uint32_t kVlvGuaranteeShift = 14, kVlvGuaranteeMask = 3u << 14, kVlvStatusShift = 30, kVlvStatusMask = 3u << 30;
inline constexpr uint32_t kChvGuaranteeShift = 8, kChvGuaranteeMask = 0x1Fu << 8, kChvStatusShift = 24, kChvStatusMask = 0x1Fu << 24;
inline constexpr uint64_t kPunitPollUs = 500;
inline constexpr uint64_t kPunitTimeoutUs = 50000;
inline constexpr uint64_t kCckPollUs = 100;
inline constexpr uint64_t kCckTimeoutUs = 50000;
inline constexpr uint64_t kFclkSwitchTimeoutUs = 100;
inline constexpr uint64_t kFclkReturnTimeoutUs = 1;
// Bunit BISOC low 7 bits.
inline constexpr uint32_t kBisocMask = 0x7F;
[[nodiscard]] constexpr uint32_t bisoc_value(uint32_t cdclk_khz) { return cdclk_khz == 400000 ? 18u : 12u; }
}  // namespace cdclk

// Section 7.5: changes the CDCLK to `choice` (from choose_cdclk). `vco_khz` is the CCK HPLL VCO on Valleyview/Cherryview (from
// read_cdclk), unused on Broadwell.
//
// Broadwell: LCPLL_CTL is checked first (step 2 reads only): if the CDCLK is not running from the LCPLL, WrongState and nothing is
// sent. If the pcode change request fails, nothing changes (SidebandFailed). If the FCLK switch does not complete, the frequency is not changed, the CDCLK goes back to the LCPLL and pcode gets the current level
// (Timeout). If FCLK_DONE does not clear after the switch back, the rest of the sequence still runs and Timeout is returned.
// Valleyview/Cherryview: a Punit or CCK status that does not follow the request gives Timeout; a sideband failure SidebandFailed.
// The steps already done stay done (the document gives no way back); the PFI credits are written only after every other step.
// Other platforms: WrongPlatform. A value the platform cannot run: InvalidArgument. No sideband where one is needed: NoSideband.
[[nodiscard]] DisplayStatus set_cdclk(const DisplayIo& io, const CdclkChoice& choice, uint32_t vco_khz);

// The PFI credit writes alone (Valleyview, Cherryview), for the resume path and after a CDCLK change. Reads the CZ clock from the CCK.
[[nodiscard]] DisplayStatus program_pfi_credits(const DisplayIo& io, uint32_t cdclk_khz, uint32_t vco_khz);

}  // namespace hardware::intel_display_legacy
