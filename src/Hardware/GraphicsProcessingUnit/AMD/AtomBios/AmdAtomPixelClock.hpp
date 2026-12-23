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

// The pixel clock call sequence of a mode (docs/Hardware/AMD/AtomBios.md 12.11, and setpixelclock 7 / setdceclock 2.1 of 12.17):
//   1. the spread-spectrum request of the signal (`display_ss_request`, looked up with find_internal_ss of AmdAtomSpreadSpectrum);
//   2. AdjustDisplayPll crev 1/2/3 on the PLL input clock (HDMI deep colour, DVO 12-bit doubling);
//   3. the dividers: driver logic, behind IAtomPllDividers;
//   4. spread spectrum off on the PLL (unless shared), SetPixelClock crev 1, 2, 3, 5, 6, 7;
//   5. spread spectrum on with the 12.11 amount and step (program_ss).
// Also the display engine clock: SetPixelClock crev 5/6 on DCE5/DCE6, SetDCEClock 2.1 on DCE8 and later.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomSpreadSpectrum.hpp"

namespace hardware::amd_atom {

// Step 1: the ASIC_InternalSS_Info id and the clock (10 kHz) of a signal: DP ASIC_INTERNAL_SS_ON_DP at the link rate, LVDS the panel's SS
// id, DVI ..._ON_TMDS and HDMI ..._ON_HDMI at the pixel clock. False for a mode without spread spectrum (CRT, TV, DVO).
[[nodiscard]] bool display_ss_request(uint8_t encoder_mode, uint32_t pixel_clock_khz, uint32_t dp_link_rate_khz, uint8_t lcd_ss_id, uint8_t* id,
                                      uint32_t* clock_10khz);

// Step 2: the PLL input clock: HDMI deep colour scaled (10 bpc x 5/4, 12 bpc x 3/2, 16 bpc x 2), doubled for the DVO encoder in 12-bit mode.
uint64_t pll_input_clock_khz(uint32_t pixel_clock_khz, uint8_t encoder_mode, uint8_t bpc, bool dvo_12bit);

struct AtomAdjustPllArgs {
  uint32_t clock_khz = 0;           // the PLL input clock (pll_input_clock_khz)
  uint32_t dp_link_rate_khz = 0;    // crev 3, DP: passed instead of the clock
  uint8_t encoder_object_id = 0;    // ucTransmitterID: the encoder's 8-bit object id
  uint8_t encoder_mode = 0;
  bool spread_spectrum = false;     // SS enable config bit
  bool coherent = false;            // crev 3: coherent DVI (DP is always coherent)
  bool dual_link = false;           // crev 3
  uint8_t external_encoder_id = 0;  // crev 3: ucExtTransmitterID
};
struct AtomAdjustedPll {
  uint32_t clock_khz = 0;           // the adjusted PLL frequency
  uint8_t ref_div = 0, post_div = 0;   // crev 3: recommended dividers, 0 = none
};
// crev 1/2 return the adjusted clock / 10 in usPixelClock; crev 3 the u32 PLL frequency / 10 and the recommended dividers. BadRevision for
// any other revision.
[[nodiscard]] AtomError adjust_display_pll(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomAdjustPllArgs& args,
                                           AtomAdjustedPll* out, AtomRun* run = nullptr);

struct AtomPllDividers {
  uint16_t ref_div = 0, fb_div = 0;
  uint8_t frac_fb_div = 0;          // tenths (0-9)
  uint8_t post_div = 0;
};

struct AtomPixelClockArgs {
  uint8_t crtc = 0;
  uint8_t pll = 0;                  // ATOM_PPLL1, ATOM_PPLL2, ATOM_DCPLL/PPLL0, ATOM_EXT_PLL1, ...
  uint32_t pixel_clock_khz = 0;     // the mode's clock
  uint32_t adjusted_clock_khz = 0;  // the deep-colour scaled clock: passed instead for HDMI above 8 bpc (crev 1-6)
  AtomPllDividers dividers;
  uint8_t encoder_object_id = 0;    // crev 3+: ucTransmitterID
  uint8_t encoder_mode = 0;         // crev 3+
  uint8_t bpc = 8;                  // crev 5-7: HDMI deep colour flags / ratio
  bool external_ss = false;         // crev 3, 5, 6: the reference divider comes from the external SS source
};
// crev 1/2: clock / 10, dividers, PLL, CRTC, reference-divider source 1; crev 3: misc (CRTC2 select, external-SS reference source), encoder
// id and mode; crev 5: CRTC, u8 reference divider, fraction x 100000, the HDMI flags (10 bpc PIXEL_CLOCK_V5_MISC_HDMI_32BPP, 12 bpc
// ..._HDMI_30BPP: section 16), the external-SS source for PLLs below EXT_PLL1; crev 6: CRTC << 24 | clock / 10 and the V6 30/36/48 bpp
// flags; crev 7: clock in 100 Hz, DVI dual link above 165 MHz, the deep-colour ratio (the table computes the dividers). BadArgument for a
// value the revision cannot carry (a CRTC above 1 on crev 3, a reference divider above 255 on crev 5/6, 16 bpc HDMI on crev 5).
[[nodiscard]] AtomError set_pixel_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomPixelClockArgs& args,
                                        AtomRun* run = nullptr);

// Step 3: the divider search of the chip unit (RadeonKmsCore, DisplayCore). `adjusted` carries the recommended dividers of crev 3.
class IAtomPllDividers {
 public:
  virtual AtomError compute(uint32_t clock_khz, const AtomAdjustedPll& adjusted, AtomPllDividers* out) = 0;

 protected:
  IAtomPllDividers() = default;
  ~IAtomPllDividers() = default;
};

struct AtomPixelClockPlan {
  AtomPixelClockArgs clock;         // dividers and adjusted clock are filled by the sequence
  bool adjust = true;               // DCE3 and later: AdjustDisplayPll first
  AtomAdjustPllArgs adjust_args;    // spread_spectrum is set from `ss` by the sequence
  bool dvo_12bit = false;
  // Spread spectrum (step 1 looked it up; ss_found false = none).
  bool ss_found = false;
  AtomSpreadSpectrum ss;
  AtomSsGeneration ss_generation = AtomSsGeneration::Dce5;
  bool pll_shared = false;          // another enabled CRTC uses the PLL: spread spectrum is not disabled
  uint32_t reference_clock_10khz = 0;
};
struct AtomPixelClockResult {
  AtomAdjustedPll adjusted;
  AtomPllDividers dividers;
  AtomSsAction ss_disable = AtomSsAction::Nothing, ss_enable = AtomSsAction::Nothing;
};
// Steps 2-5 in order; stops at the first failure.
[[nodiscard]] AtomError program_pixel_clock(AmdAtomInterpreter& interpreter, IAmdAtomHost& host, const AmdAtomImage& image,
                                            const AtomPixelClockPlan& plan, IAtomPllDividers& dividers, AtomPixelClockResult* result);

// The display engine clock on DCE5/DCE6: SetPixelClock crev 5 (CRTC invalid, DCPLL, clock in the pixel clock field) or crev 6
// (ulDispEngClkFreq = clock / 10 on `dce6_pll`). BadRevision for other revisions.
[[nodiscard]] AtomError set_display_engine_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, uint32_t clock_khz, uint8_t dce6_pll,
                                                 AtomRun* run = nullptr);
// The DCE6 display-clock PLL: PPLL0 on Tahiti, Pitcairn, Verde and Oland, EXT_PLL1 on the other DCE6 chips.
uint8_t dce6_display_clock_pll(bool tahiti_pitcairn_verde_oland);

struct AtomDceClockArgs {
  uint32_t clock_khz = 0;
  uint8_t type = 0;                 // DCE_CLOCK_TYPE_DISPCLK / _DPREFCLK / _PIXELCLK
  uint8_t source = 0;               // the clock source (ATOM_GCK_DFS, a PLL id, ...)
  uint8_t flags = 0;                // DPREFCLK: DCE_CLOCK_FLAG_PLL_REFCLK_SRC_*
  uint8_t crtc = 0;
};
// SetDCEClock 2.1 (DCE8 and later): the clock in 10 kHz units; *actual_khz is the frequency the table returns in the same field. BadRevision
// for any other revision.
[[nodiscard]] AtomError set_dce_clock(AmdAtomInterpreter& interpreter, const AmdAtomImage& image, const AtomDceClockArgs& args, uint32_t* actual_khz,
                                      AtomRun* run = nullptr);

}  // namespace hardware::amd_atom
