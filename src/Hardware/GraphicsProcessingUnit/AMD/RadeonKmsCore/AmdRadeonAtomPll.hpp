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

// Programming a pixel PLL through ATOM (docs/Hardware/AMD/RadeonKmsCore.md 12.8, AtomBios.md 12.11): the search flags of step 1, the
// HDMI deep-colour clock of step 2, AdjustDisplayPll (v1.1, v1.2, v1.3), the divider search, spread spectrum off, SetPixelClock (v1.1,
// v1.2, v1.3, v1.5, v1.6), the DCE4+ spread-spectrum amount and step, EnableSpreadSpectrumOnPPLL in its five forms (and the AVIVO
// register clear), the display-engine clock of step 8, and turning a CRTC's PLL off (12.6). Which spread-spectrum entry applies is
// atom_ss_lookup; reading that entry out of the BIOS data tables is the family unit's (AtomBios.md 15.3).
//
// Clocks are kHz unless a name says 10 kHz.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCall.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPll.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonPllChoice.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRegisterAccess.hpp"

namespace hardware::amd_radeon {

// One spread-spectrum entry of the BIOS (ASIC_InternalSS_Info or the PPLL SS table), as the family unit read it.
struct RadeonSpreadSpectrum {
  uint32_t percentage = 0;           // in 1/percentage_divider %
  uint32_t percentage_divider = 100; // 100, or 1000 when the v3 entry's mode has bit 0x10
  uint8_t type = 0;                  // bit 0 centre spread, bit 1 external (ATOM_EXTERNAL_SS_MASK)
  uint8_t step = 0, delay = 0, range = 0;
  uint32_t refdiv = 0;               // a reference divider the entry fixes (LCD), 0 none
  uint32_t rate = 0;                 // modulation rate, 10 Hz units
  uint32_t amount = 0;               // DCE4 and later: the amount field (computed by atom_ss_amount_step)
  uint32_t step16 = 0;               // DCE4 and later: the step (computed)
};

// Step 7: which table entry the output's spread spectrum comes from.
enum class SsTable : uint8_t { None, AsicInternal, Ppll };
struct SsLookup {
  SsTable table = SsTable::None;
  uint32_t id = 0;           // the ASIC_INTERNAL_SS_ON_* id, or the PPLL table id
  uint32_t clock_10khz = 0;  // the clock the ASIC_InternalSS entry is chosen for
};
// `encoder_mode` ATOM_ENCODER_MODE_*; `dp_link_khz` the DP link clock; `lcd_ss_id` the panel's SS id. DP before DCE4 gets none (the
// driver turns spread spectrum off for DP there after the lookup).
SsLookup atom_ss_lookup(const AmdRadeonChip& chip, uint8_t encoder_mode, uint32_t mode_clock_khz, uint32_t dp_link_khz, uint8_t lcd_ss_id);

// What the PLL is set up for.
struct AtomPllRequest {
  uint32_t crtc = 0;
  RadeonPll pll = RadeonPll::Ppll1;
  uint32_t mode_clock_khz = 0;
  uint8_t encoder_mode = 0;           // ATOM_ENCODER_MODE_*
  uint8_t encoder_object_id = 0;      // ENCODER_OBJECT_ID_* of the encoder (the transmitter id of the tables)
  uint8_t bridge_object_id = 0;       // the external DP bridge's encoder object id, 0 none
  bool lcd = false;                   // the encoder drives an LCD device
  bool dfp = false;                   // the encoder drives a DFP device
  bool tv = false;                    // the active device is a TV
  bool dac_encoder = false;           // chips before AVIVO: a DAC encoder
  bool lvds_encoder = false;          // chips before AVIVO: an LVDS encoder
  bool coherent = false;              // the DIG transmitter runs in coherent mode
  bool dual_link = false;             // a DVI output above 165 MHz
  uint32_t bpc = 8;                   // the monitor's bits per colour (HDMI deep colour)
  uint32_t dp_link_khz = 0;           // DP: the link clock (162000, 270000, 540000)
  bool imac11_1 = false;              // the iMac11,1 quirk of step 1
  bool ss_enabled = false;
  RadeonSpreadSpectrum ss;
};

// Step 1: the search flags into limits->flags (and limits->reference_div when an LCD's SS entry fixes it). Replaces the flags.
void atom_pll_flags(const AmdRadeonChip& chip, const AtomPllRequest& request, PllLimits* limits);
// Step 2: the HDMI deep-colour clock (10 bpc x 5/4, 12 bpc x 3/2, 16 bpc x 2); other modes and depths unchanged.
uint32_t atom_deep_colour_clock(uint8_t encoder_mode, uint32_t bpc, uint32_t clock_khz);

// Steps 2 to 3: the clock to program. On DCE3 and later AdjustDisplayPll is run (a reference or post divider it returns goes into
// `limits`); before DCE3, or without the table, the mode clock (doubled for the AVIVO DVO1 encoder) is the answer.
[[nodiscard]] AtomCall atom_adjust_pll(IAmdRadeonAtomRunner& runner, const AmdRadeonChip& chip, const AtomPllRequest& request,
                                       PllLimits* limits, uint32_t* adjusted_khz);

// SetPixelClock's arguments. A zero clock turns the PLL off (not possible with v1.1: NotApplicable, nothing run).
struct AtomPixelClock {
  uint32_t crtc = 0;          // ATOM_CRTC* or kAtomCrtcInvalid
  uint8_t pll_id = 0;         // the ATOM PLL id
  uint32_t clock_khz = 0;
  PllResult dividers;
  uint8_t encoder_mode = 0;
  uint8_t encoder_id = 0;
  uint32_t bpc = 8;
  bool external_ss = false;   // spread spectrum is on and its entry is external: the reference divider comes from outside
};
[[nodiscard]] AtomCall atom_set_pixel_clock(IAmdRadeonAtomRunner& runner, const AtomPixelClock& clock);

// Step 7 (DCE4 and later): the SS amount field and step from the dividers and the PLL's reference frequency (10 kHz).
[[nodiscard]] bool atom_ss_amount_step(const PllResult& dividers, uint32_t reference_freq, RadeonSpreadSpectrum* ss);

// Steps 5 and 7: spread spectrum on or off on `pll` for `crtc`. Off is skipped while another enabled CRTC uses the PLL; on is skipped
// for a zero percentage or an external entry. The argument form by chip; AVIVO before DCE3 clears the PLL's SS enable bit instead of
// a disable call.
[[nodiscard]] AtomCall atom_program_ss(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip,
                                       bool enable, RadeonPll pll, uint32_t crtc, const RadeonSpreadSpectrum& ss,
                                       ArrayView<const PllUser> others);
// The SS enable bit cleared directly: AVIVO_PxPLL_INT_SS_CNTL bit 0 before DCE4, EVERGREEN_PxPLL_SS_CNTL's enable bit on DCE4 and
// later (PPLL1 and PPLL2 only).
void atom_disable_ss_registers(AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip, RadeonPll pll);

struct AtomPllOutcome {
  uint32_t adjusted_khz = 0;  // the clock the dividers were searched for
  PllResult dividers;
  bool ss_programmed = false;
};
// Steps 1 to 7 for one CRTC: flags, AdjustDisplayPll, the divider search (the legacy search for TV outputs and chips before AVIVO, the
// AVIVO search otherwise), spread spectrum off, SetPixelClock, the amount and step, spread spectrum on. `limits` is
// the chosen PLL's (its flags are replaced; a divider fixed by the SS entry or AdjustDisplayPll replaces its own). `others`: the other CRTCs. "No PLL" is NotApplicable, nothing run.
[[nodiscard]] AtomCall atom_set_pll(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip,
                                    const AtomPllRequest& request, const PllLimits& limits, ArrayView<const PllUser> others,
                                    AtomPllOutcome* out);

// Step 8 (DCE4 and later, at start and resume): SetPixelClock v1.5 (DCPLL, CRTC invalid) or v1.6 (DCPLL on DCE4/DCE5, PPLL0 on DCE6,
// EXT_PLL1 on DCE6.1 and DCE8) with the default display clock (10 kHz). On DCE4 and DCE5 the DCPLL's spread spectrum (`dcpll_ss`, may be
// null) is turned off around it and on again.
[[nodiscard]] AtomCall atom_disp_eng_pll_init(IAmdRadeonAtomRunner& runner, AmdRadeonRegisterAccess& access, const AmdRadeonChip& chip,
                                              uint32_t dispclk_10khz, const RadeonSpreadSpectrum* dcpll_ss);

// 12.6: the PLL of a CRTC being disabled, turned off with a zero clock when pll_turn_off says so (NotApplicable otherwise).
[[nodiscard]] AtomCall atom_pll_off(IAmdRadeonAtomRunner& runner, const AmdRadeonChip& chip, uint32_t crtc, RadeonPll pll,
                                    ArrayView<const PllUser> others);

}  // namespace hardware::amd_radeon
