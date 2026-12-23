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

// Display PLL arithmetic (docs/Hardware/Intel/DisplayLegacy.md sections 12.5, 12.9, 12.10 and 12.13.2): the divider formulas and
// limit tables of Gen2 to Ivy Bridge and Valleyview/Cherryview, the five divider searches, the fixed DisplayPort and SDVO TV dividers,
// the FP/DPLL/DPLL_MD register encodings and their readback, the Haswell/Broadwell WRPLL divider search, and the Lynx Point iCLKIP
// divider. Pure functions: nothing here touches a register. All frequencies in kHz unless the name says otherwise.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

struct PllDividers {
  uint32_t n = 0, m1 = 0, m2 = 0, p1 = 0, p2 = 0;   // Cherryview m2: 22-bit binary fixed point (value << 22)
  // Derived by compute_pll(): M, P, VCO and the dot (port) clock.
  uint32_t m = 0, p = 0, vco = 0, dot = 0;
};

// The divider formula of a platform (section 12.5).
enum class PllFormula : uint8_t { I9xx, Pineview, Valleyview, Cherryview };
[[nodiscard]] PllFormula pll_formula(Platform platform);
// Fills m, p, vco and dot from the dividers. False when a divisor is zero.
[[nodiscard]] bool compute_pll(PllFormula formula, uint32_t reference_khz, PllDividers& dividers);

struct PllRange {
  uint32_t min, max;
};
struct PllLimits {
  PllRange dot, vco, n, m, m1, m2, p, p1;
  uint32_t dot_limit;
  uint32_t p2_slow, p2_fast;   // Valleyview/Cherryview: the p2 search runs from p2_fast down to p2_slow
};

// The limit tables of section 12.5.
enum class PllTable : uint8_t {
  I8xxDac, I8xxDvo, I8xxLvds, I9xxSdvo, I9xxLvds, G4xSdvo, G4xHdmi, G4xLvdsSingle, G4xLvdsDual, PineviewSdvo, PineviewLvds,
  IlkDac, IlkLvdsSingle, IlkLvdsDual, IlkLvdsSingle100, IlkLvdsDual100, Valleyview, Cherryview,
};
[[nodiscard]] const PllLimits& pll_limits(PllTable table);

// What a PLL drives (selects the table, p2 and the DPLL bits).
enum class PllOutput : uint8_t { Analog, Lvds, Dvo, Sdvo, Hdmi, DisplayPort, Tv, Dsi };

// Section 12.5 "Table selection". `lvds_ssc_100mhz`: an Ironlake-to-Ivy Bridge LVDS fed from a 100 MHz SSC reference.
[[nodiscard]] PllTable select_pll_table(Platform platform, PllOutput output, bool lvds_dual_link, bool lvds_ssc_100mhz);
// The p2 the i9xx, Pineview and g4x searches fix: LVDS by link (dual: p2_fast), others by the target against dot_limit.
[[nodiscard]] uint32_t select_p2(const PllLimits& limits, uint32_t target_khz, bool lvds, bool lvds_dual_link);
// Section 12.5 validity: n, p1, m1, m2 in range; m1 > m2 (i9xx formula only); p and m in range (not VLV/CHV); VCO and dot in range.
[[nodiscard]] bool pll_valid(PllFormula formula, const PllLimits& limits, const PllDividers& dividers);

// Section 12.5 searches. Empty when no dividers reach the target closely enough.
[[nodiscard]] Optional<PllDividers> find_pll(Platform platform, PllTable table, uint32_t target_khz, uint32_t reference_khz, bool lvds,
                                             bool lvds_dual_link);
// Section 12.5: the fixed DisplayPort dividers (link 162000 or 270000) of G4x, PCH platforms, Valleyview and Cherryview.
[[nodiscard]] Optional<PllDividers> dp_fixed_pll(Platform platform, uint32_t link_khz, uint32_t reference_khz);
// Section 12.13.2: the fixed dividers for an SDVO TV clock input (100000 to 200000 kHz).
[[nodiscard]] Optional<PllDividers> sdvo_tv_pll(uint32_t dot_khz);

// --- Register encoding (section 12.5 "Register encoding")

enum class PllReference : uint8_t { Dref, SdvoTvClock, LvdsSsc };

struct DpllConfig {
  PllOutput output = PllOutput::Analog;
  PllReference reference = PllReference::Dref;
  uint8_t pixel_multiplier = 1;           // 1 to 6 (SDVO/HDMI); carried where the platform has a field (see encode_dpll)
  bool lvds_dual_link = false;
  bool lvds_ssc_100mhz = false;           // ILK-IVB FP_CB_TUNE factor
  bool ivb_vga_high_speed = false;        // Ivy Bridge with three pipes: VGA shares a PLL with HDMI (DPLL_SDVO_HIGH_SPEED)
  const PllDividers* reduced = nullptr;   // reduced-refresh dividers for FP1 and the FPA1 p1 field (nullptr: the same as FP0)
  uint8_t pipe = 0;                       // Valleyview/Cherryview DPLL: pipe B/C need the CRI clock
};

struct DpllRegisters {
  uint32_t fp0 = 0, fp1 = 0, dpll = 0, dpll_md = 0;
  bool has_dpll_md = false;   // Gen4 GMCH, Valleyview, Cherryview
};

// FP0/FP1 value for these dividers (Pineview: one-hot n). `pch` adds FP_CB_TUNE by the rule of section 12.5.
[[nodiscard]] uint32_t encode_fp(const Chip& chip, const PllDividers& dividers, const DpllConfig& config);
// The FP, DPLL and DPLL_MD values with the PLL running (DPLL_VCO_ENABLE set). Empty for dividers the register cannot hold (a p1 or
// p2 outside the encodings, a pixel multiplier out of range). Valleyview/Cherryview: only DPLL and DPLL_MD; the dividers go to the
// PHY over the sideband.
[[nodiscard]] Optional<DpllRegisters> encode_dpll(const Chip& chip, const PllDividers& dividers, const DpllConfig& config);
// Valleyview/Cherryview DPLL value (section 12.5): `dsi` leaves the VCO (and on VLV the external buffer) off.
[[nodiscard]] uint32_t vlv_chv_dpll(Platform platform, uint8_t pipe, bool dsi);
// Readback for section 7.8: the dividers an FP and DPLL value hold (GMCH and PCH layouts; not VLV/CHV). Empty if the DPLL is
// not enabled or a field is not one of its encodings. Gen2 LVDS does not hold p2 in DPLL: `lvds_dual_link` (from the LVDS port register,
// section 12.14) gives it.
[[nodiscard]] Optional<PllDividers> decode_dpll(const Chip& chip, uint32_t fp, uint32_t dpll, bool lvds, bool lvds_dual_link);

// --- Haswell/Broadwell WRPLL (section 12.9)

struct WrpllDividers {
  uint32_t r2 = 0, n2 = 0, p = 0;
};
// Searches the dividers for a pixel clock in Hz with the ppm budget of DisplayLegacy.Tables.md table 2.
[[nodiscard]] Optional<WrpllDividers> find_wrpll(uint64_t clock_hz);
// The ppm budget of a clock (table 2).
[[nodiscard]] uint32_t wrpll_budget_ppm(uint64_t clock_hz);
// WRPLL_CTL value with the LCPLL reference.
[[nodiscard]] uint32_t encode_wrpll(const WrpllDividers& dividers);
// The output clock in kHz: (ref * N2 / 10) / (P * R2) * 2 with ref = 2700000 kHz (section 12.9).
[[nodiscard]] uint32_t wrpll_clock_khz(const WrpllDividers& dividers, uint32_t reference_khz = 2700000);

// --- Lynx Point iCLKIP (section 12.10)

struct IclkipDividers {
  uint32_t divsel = 0, phaseinc = 0, auxdiv = 0;
};
[[nodiscard]] Optional<IclkipDividers> find_iclkip(uint32_t clock_khz);
// The clock those dividers produce (kHz).
[[nodiscard]] uint32_t iclkip_clock_khz(const IclkipDividers& dividers);
// SBI_SSCDIVINTPHASE6 value: DIVSEL bits 7:1, INCVAL bits 14:8, DIR 0, PROPAGATE.
[[nodiscard]] uint32_t encode_iclkip_divintphase(const IclkipDividers& dividers, uint32_t old_value);

}  // namespace hardware::intel_display_legacy
