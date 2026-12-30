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

// The GFX6 DPM timing registers programmed once at DPM start (docs/Hardware/AMD/SouthernSeaIslands.Dpm.md 1.1 and 1.2, in the start-up
// order of SouthernSeaIslands.md 15.4): BSP (CG_BSP from calculate_u_and_p of ASI and PASI), GIT, TP (the 15 CG_FFCT entries and the
// automatic trend detection), TPP, SSTP, the display gap defaults, the voltage change control (CG_FTV = VRC) and the dynamic spread
// spectrum enable; at each display change the display gap, the DISP1 slow-select CRTC and the HasDisplay / NoDisplay message to the SMC;
// CG_FTV cleared when DPM stops.
//
// xclk is the timer reference clock of 15.5 (AmdSiSmc::timer_reference_khz) in 10 kHz units, as the drivers keep it. GFX7 has none of
// these registers in MMIO (its DPM is the SMU7 tables): every call refuses it with NotGfx6 and writes nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSmc.hpp"

namespace hardware::amd_si {

// Dpm.md 1.1 / 1.2 constants.
inline constexpr uint32_t kDpmAsi = 1000;            // RV770_ASI_DFLT
inline constexpr uint32_t kDpmPasi = 400000;         // CYPRESS_HASI_DFLT
inline constexpr uint32_t kDpmBspShift = 16;         // the b of calculate_u_and_p for BSP
inline constexpr uint32_t kDpmGicst = 0x200;
inline constexpr uint32_t kDpmFfctCount = 15;
inline constexpr uint32_t kDpmFfctFirst = 0x24, kDpmFfctOthers = 0x22;
inline constexpr uint32_t kDpmTpc = 0x200;
inline constexpr uint32_t kDpmSst = 0x00C8, kDpmSstu = 0;
inline constexpr uint32_t kDpmVrc = 0x00C000B3;      // SISLANDS_VRC_DFLT
inline constexpr uint32_t kDisplayGapIgnore = 3, kDisplayGapVblankOrWatermark = 0, kDisplayGapMchgVblank = 1;
inline constexpr uint32_t kSmcMsgNoDisplay = 0x5D, kSmcMsgHasDisplay = 0x5E;   // Smc companion (PPSMC_MSG_*)

// Dpm.md 1.2 step 1: ic = i * r / 100; bc = the number of right shifts of ic >> b until it is 0; u = (bc + 1) / 2; p = ic / 4^u.
struct UAndP {
  uint32_t u = 0;
  uint32_t p = 0;
};
UAndP calculate_u_and_p(uint32_t i, uint32_t r, uint32_t b);

// The register values of 1.2 for an xclk (10 kHz).
struct DpmTimingValues {
  uint32_t dsp = 0;      // CG_BSP: BSP = bsp, BSU = bsu (from ASI)
  uint32_t psp = 0;      // the same from PASI (kept for the SMC tables)
  uint32_t cg_git = 0;
  uint32_t cg_tpc = 0;
  uint32_t cg_ssp = 0;
  uint32_t cg_ftv = 0;
  uint32_t display_gap = 0;   // the CG_DISPLAY_GAP_CNTL fields of step 6 (DISP1/2_GAP = ignore, MCHG = vertical blank / ignore)
};
DpmTimingValues dpm_timing_values(uint32_t xclk_10khz);
// CG_FFCT_n of step 3: UTC and DTC = 0x24 for entry 0, 0x22 for the others.
uint32_t dpm_ffct_value(uint32_t entry);

enum class DpmTimingStatus : uint8_t {
  Ok,
  NotGfx6,     // GFX7: nothing written
  BadClock,    // xclk of 0
  BadCrtc,     // a CRTC mask naming CRTCs beyond the chip's
  SmcFailed,   // the display-configuration message was not answered with OK (the registers were written)
};
const char* dpm_timing_status_name(DpmTimingStatus status);

// Steps 1 to 8 in order. `engine_spread_spectrum`: the engine-clock spread is enabled (DYN_SPREAD_SPECTRUM_EN is set; it is left alone
// otherwise). `out` (optional) receives the values written.
[[nodiscard]] DpmTimingStatus program_dpm_timing(AmdSiRegisterAccess& access, const ChipInfo& info, uint32_t xclk_10khz,
                                                 bool engine_spread_spectrum, DpmTimingValues* out = nullptr);
// Step 6 at a display change: DISP1_GAP = 0 with at least one active CRTC (else 3), DISP2_GAP = 0 with two or more (else 3);
// DCCG_DISP1_SLOW_SELECT kept when it names an active CRTC, else the lowest active one (left alone with none active); then HasDisplay
// or NoDisplay to the SMC. Bit n of `active_crtcs` is CRTC n.
[[nodiscard]] DpmTimingStatus update_display_gap(AmdSiRegisterAccess& access, AmdSiSmc& smc, const ChipInfo& info, uint32_t active_crtcs);
// Step 7 when DPM stops: CG_FTV = 0.
[[nodiscard]] DpmTimingStatus stop_dpm_timing(AmdSiRegisterAccess& access, const ChipInfo& info);

}  // namespace hardware::amd_si
