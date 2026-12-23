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

// Display clocks (docs/Hardware/Intel/DisplayLegacy.md sections 7.5 and 7.6): reading the core display clock (CDCLK) on every
// platform, choosing it on Broadwell, Valleyview and Cherryview from what the pipes need, and the raw clock.
//
// The decoding functions are pure (straps and register values in, kHz out) so that every table row can be tested; the read_*
// functions gather the inputs from the hardware. All frequencies are in kHz.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySideband.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// PCI configuration values the GMCH CDCLK readout needs (section 4).
struct ClockStraps {
  uint16_t gcfgc = 0;                 // GCFGC, word at 0xF0 of 0:2.0 (Gen3+)
  uint8_t hpllcc = 0;                 // HPLLCC, byte at 0xC0 of 0:0.3 (i85x)
  uint8_t host_bridge_revision = 0;   // revision ID of 0:0.0 (i85x)
};
[[nodiscard]] ClockStraps read_clock_straps(const IPciBus& bus, const Chip& chip);

// Section 7.5, HPLL VCO: MCHBAR HPLLVCO (bits 2:0) through the GPU BAR mirror; HPLLVCO_MOBILE on Pineview and the mobile parts.
// Empty on platforms without the table row, or when the index is outside the row.
[[nodiscard]] Optional<uint32_t> hpll_vco_from_index(const Chip& chip, uint8_t index);
[[nodiscard]] Optional<uint32_t> read_hpll_vco(driver::IRegisterSpace& mmio, const Chip& chip);

// Section 7.5: CDCLK of Gen2 to Gen4, Ironlake, Sandy Bridge and Ivy Bridge from the fixed values, the straps and (G33, G45, i965GM,
// GM45) the HPLL VCO. Empty when the platform reads it elsewhere (Haswell, Broadwell, Valleyview, Cherryview) or when the straps
// or VCO are not in the document's tables and the document gives no fallback (i965GM, GM45).
[[nodiscard]] Optional<uint32_t> gmch_cdclk(const Chip& chip, const ClockStraps& straps, uint32_t vco_khz);
// Section 7.5: Haswell/Broadwell CDCLK from LCPLL_CTL and the HSW_CDCLK_LIMIT fuse.
[[nodiscard]] Optional<uint32_t> lcpll_cdclk(const Chip& chip, uint32_t lcpll_ctl, bool cdclk_limited);
// Section 7.5, Valleyview/Cherryview: the CCK HPLL VCO from CCK_FUSE_REG, and a CCK clock from its clock-control register.
[[nodiscard]] uint32_t cck_hpll_vco(uint32_t cck_fuse);
[[nodiscard]] uint32_t cck_clock(uint32_t vco_khz, uint32_t clock_control);

namespace cck {
inline constexpr uint32_t kFuse = 0x08;
inline constexpr uint32_t kCzClockControl = 0x62;
inline constexpr uint32_t kDisplayClockControl = 0x6B;
inline constexpr uint32_t kDisplayReferenceClockControl = 0x6C;
}  // namespace cck

struct CdclkState {
  uint32_t cdclk = 0;
  uint32_t vco = 0;    // HPLL VCO where the platform has one in the formulas (VLV/CHV CCK VCO, GMCH HPLL VCO), else 0
};

// Reads the CDCLK the firmware left running. `sideband` is needed on Valleyview/Cherryview, `bus` on the GMCH platforms that read
// configuration space. Empty when a needed access fails or the value is outside the document's tables.
[[nodiscard]] Optional<CdclkState> read_cdclk(const Chip& chip, driver::IRegisterSpace& mmio, const IPciBus* bus, Sideband* sideband,
                                              const Fuses& fuses);

// The highest CDCLK the platform may run (Broadwell 675000, 540000 ULT, 450000 ULX or fused; Valleyview 400000; Cherryview 320000;
// every other platform cannot change it: `current`).
[[nodiscard]] uint32_t max_cdclk(const Chip& chip, const Fuses& fuses, uint32_t current);
// The guardband of section 7.5 in percent: 100 Haswell/Broadwell, 95 Cherryview, 90 elsewhere.
[[nodiscard]] uint32_t cdclk_guardband(Platform platform);

// One plane of a pipe for the plane ratios of section 7.5.
enum class PlaneKind : uint8_t { Primary, Sprite };
struct PlaneDemand {
  PlaneKind kind = PlaneKind::Primary;
  uint8_t bytes_per_pixel = 4;
  bool rgb = true;               // RGB format (G4x/ILK/SNB sprites have one less in their limit)
  uint32_t source_width = 0;     // for sprites: source and destination width (0: unscaled)
  uint32_t destination_width = 0;
};

// What one active pipe needs from the CDCLK.
struct PipeDemand {
  uint32_t pixel_rate_khz = 0;      // after panel fitter downscaling
  bool double_wide = false;
  bool ips = false;                 // Haswell/Broadwell
  bool fbc = false;                 // Haswell/Broadwell
  bool dp_audio = false;
  uint32_t dp_link_rate_khz = 0;    // port clock of a DP output (162000, 270000, 540000)
  uint8_t dp_lanes = 0;
  bool dsi = false;                 // Valleyview MIPI DSI
  ArrayView<const PlaneDemand> planes{};
};

// Section 7.5: the minimum CDCLK of one plane (`active_planes` counts the primary and sprites of the pipe, not the cursor).
[[nodiscard]] uint32_t plane_min_cdclk(Platform platform, uint32_t pixel_rate_khz, const PlaneDemand& plane, uint32_t active_planes, bool double_wide);
// Section 7.5: the minimum CDCLK of one pipe with every other user (IPS, FBC, audio, DSI, planes).
[[nodiscard]] uint32_t pipe_min_cdclk(Platform platform, const PipeDemand& pipe);

struct CdclkChoice {
  uint32_t cdclk = 0;
  uint8_t voltage_level = 0;
};
// Section 7.5: the CDCLK and voltage level for these active pipes on Broadwell, Valleyview or Cherryview (`vco_khz` is the CCK VCO
// on VLV/CHV). Empty when the need is above `max_cdclk` or the platform cannot change its CDCLK.
[[nodiscard]] Optional<CdclkChoice> choose_cdclk(Platform platform, ArrayView<const PipeDemand> pipes, uint32_t vco_khz, uint32_t max_cdclk_khz);

// Section 7.6: G4x/Pineview front-side-bus clock from CLKCFG (mobile parts and Pineview use the plain codes, desktop parts the ALT
// codes); empty for a code not in the table.
[[nodiscard]] Optional<uint32_t> fsb_from_clkcfg(const Chip& chip, uint32_t clkcfg);
// Section 7.6: Ironlake FSB (for the memory-bandwidth tables) from CSIPLL0 bits 9:0.
[[nodiscard]] Optional<uint32_t> ironlake_fsb_from_csipll0(uint32_t csipll0);
// Section 7.6: the raw clock (AUX dividers, PPS divider, backlight PWM). PCH platforms: PCH_RAWCLK_FREQ; VLV/CHV: the CCK reference
// clock (and RAWCLK_FREQ_VLV is written with it in MHz); G4x and Pineview: FSB / 4. Empty where it cannot be read and on the
// platforms for which the document gives no raw clock.
[[nodiscard]] Optional<uint32_t> read_raw_clock(const Chip& chip, driver::IRegisterSpace& mmio, Sideband* sideband);

}  // namespace hardware::intel_display_legacy
