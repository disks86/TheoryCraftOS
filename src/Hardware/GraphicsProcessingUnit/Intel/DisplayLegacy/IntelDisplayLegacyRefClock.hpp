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

// The PCH reference clocks (docs/Hardware/Intel/DisplayLegacy.md section 7.4):
//   - Ironlake to Ivy Bridge: PCH_DREF_CONTROL, computed from the outputs and the VBT and applied in the documented steps.
//   - Lynx Point: the CLKOUT_DP clock of the iCLK unit (over SBI): enable with or without spread and FDI, disable, bend, the FDI mPHY
//     programming of LPT-H, and the decision whether to touch it at all (a CPU PLL may be running from it).
//   - The Lynx Point part of the LCPLL disable sequence (section 12.9 step 1).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"

namespace hardware::intel_display_legacy {

// iCLK registers (SBI destination iCLK) of sections 7.4 and 12.10.
namespace iclk {
inline constexpr uint16_t kSscDivIntPhase = 0x0200;    // SBI_SSCDIVINTPHASE
inline constexpr uint16_t kSscDithPhase = 0x0204;      // SBI_SSCDITHPHASE
inline constexpr uint16_t kSscCtl = 0x020C;            // SBI_SSCCTL
inline constexpr uint16_t kSscDivIntPhase6 = 0x0600;   // SBI_SSCDIVINTPHASE6
inline constexpr uint16_t kSscCtl6 = 0x060C;           // SBI_SSCCTL6
inline constexpr uint16_t kSscAuxDiv6 = 0x0610;        // SBI_SSCAUXDIV6
inline constexpr uint16_t kGen0 = 0x1F00;              // SBI_GEN0 (LPT-LP)
inline constexpr uint16_t kDbuff0 = 0x2A00;            // SBI_DBUFF0 (LPT-H)
inline constexpr uint32_t kSscCtlDisable = 1u << 0;
inline constexpr uint32_t kSscCtlPathAlt = 1u << 3;
inline constexpr uint32_t kGen0BuffEnableDisable = 1u << 0;   // SBI_GEN0_CFG_BUFFENABLE_DISABLE
inline constexpr uint32_t kAuxDivSelect = 1u << 4;            // SBI_SSCAUXDIV6 bit 4
inline constexpr uint32_t kDithPhaseOdd = 0xAAAAAAABu;
}  // namespace iclk

// --- Ironlake to Ivy Bridge (PCH_DREF_CONTROL)

struct DrefInputs {
  bool has_panel = false;          // an LVDS or eDP panel exists
  bool panel_uses_ssc = false;     // the VBT says the panel uses spread spectrum
  bool has_cpu_edp = false;        // a CPU eDP on port A
  bool ck505 = false;              // IBX: the VBT says a CK505 clock chip is present
  bool pll_uses_ssc = false;       // a running PCH PLL uses the SSC input (see pch_plls_use_ssc)
};

// The final PCH_DREF_CONTROL value for `current` (section 7.4). Bits the document does not decide (superspread, SSC4) keep their value.
[[nodiscard]] uint32_t compute_dref_control(Pch pch, const DrefInputs& inputs, uint32_t current);
// Whether a running PCH PLL takes the SSC input (PCH_DPLL(n) with DPLL_VCO_ENABLE and the reference field = spread spectrum).
[[nodiscard]] bool pch_plls_use_ssc(const DisplayIo& io);
// Computes and applies the value in the documented steps, each followed by a posting read and 200 us. Nothing is written when the
// value is already right. WrongPlatform without an IBX or CPT PCH. `inputs.pll_uses_ssc` is filled in from the PLLs when `read_plls`.
[[nodiscard]] DisplayStatus program_dref_control(const DisplayIo& io, DrefInputs inputs, bool read_plls = true);

// --- Lynx Point (iCLK over SBI)

// Whether a CPU PLL (SPLL, WRPLL1/2) runs from the PCH SSC reference, read from SPLL_CTL, WRPLL_CTL and FUSE_STRAP: then CLKOUT_DP
// must be left alone.
[[nodiscard]] bool lpt_cpu_plls_use_pch_ssc(const DisplayIo& io);
// Enable CLKOUT_DP (steps 1 to 3). FDI needs spread, and LPT-LP has no FDI: InvalidArgument otherwise.
[[nodiscard]] DisplayStatus lpt_clkout_dp_enable(const DisplayIo& io, bool with_spread, bool with_fdi);
[[nodiscard]] DisplayStatus lpt_clkout_dp_disable(const DisplayIo& io);
// The SBI_SSCDIVINTPHASE low half for a bend of `steps` (-50 to 50 in steps of 5); empty for any other value.
[[nodiscard]] Optional<uint16_t> lpt_bend_divintphase(int32_t steps);
[[nodiscard]] DisplayStatus lpt_bend_clkout_dp(const DisplayIo& io, int32_t steps);
// The FDI mPHY sequence of LPT-H (sideband reset, then the read-modify-writes of the table).
[[nodiscard]] DisplayStatus lpt_program_fdi_mphy(const DisplayIo& io);
// The decision of section 7.4: leave the clock alone when a CPU PLL uses it; otherwise with a VGA output bend it to 0 and enable it
// with spread (and FDI on LPT-H); else disable it.
[[nodiscard]] DisplayStatus lpt_update_pch_refclk(const DisplayIo& io, bool vga_present);
// Section 12.9 LCPLL disable step 1: LPT-LP clears PCH_LP_PARTITION_LEVEL_DISABLE; then CLKOUT_DP is disabled.
[[nodiscard]] DisplayStatus lpt_lcpll_prepare(const DisplayIo& io);

}  // namespace hardware::intel_display_legacy
