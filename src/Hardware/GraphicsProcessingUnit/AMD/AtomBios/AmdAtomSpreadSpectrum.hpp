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

// Spread spectrum (docs/Hardware/AMD/AtomBios.md 15.3, and step 5 of the 12.11 pixel-clock sequence):
//
//   - ASIC_InternalSS_Info (master data 26) frev 1, 2, 3: first entry with the clock id and clock <= ulTargetClockRange; the rate unit and
//     percentage divider by revision and mode; engine/memory entries only when FirmwareInfo has the matching capability bit;
//   - the APU override of IntegratedSystemInfo crev 6-9 (TMDS, HDMI, LVDS);
//   - PPLL_SS_Info (master data 18), the pre-DCE4 display PLL list: first entry with the wanted id, and the DP id rule;
//   - EnableSpreadSpectrumOnPPLL (command 65) for every display generation, and the AVIVO register path that turns spread spectrum off
//     without the table.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomError.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomImage.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomInterpreter.hpp"

namespace hardware::amd_atom {

struct AtomSpreadSpectrum {
  uint16_t percentage = 0;            // in 1/percentage_divider of a percent
  uint16_t percentage_divider = 100;  // 100, or 1000 for an ASIC_InternalSS_Info 3 entry with SS_MODE_V3_PERCENTAGE_DIV_BY_1000
  uint32_t rate = 0;                  // in `rate_unit`, after the 15.3 division
  bool rate_in_khz = false;           // true: kHz (frev 1, and the engine/memory entries divided by 100); false: 10 Hz
  uint8_t type = 0;                   // ucSpreadSpectrumMode (internal) / ucSpreadSpectrumType (PPLL): bit 0 centre spread, bit 1 external
  uint8_t id = 0;                     // ucClockIndication (internal) / ucSS_Id (PPLL)
  uint32_t target_clock = 0;          // internal: ulTargetClockRange (10 kHz)
  // PPLL_SS_Info only: the codes passed to the table unchanged.
  uint8_t step = 0, delay = 0, range = 0, recommended_ref_div = 0;

  bool centre_spread() const { return (type & kCentreSpread) != 0; }
  bool external() const { return (type & kExternal) != 0; }
  // 15.3 step 3: the PLL uses the recommended reference divider when it is non-zero and spread spectrum is on.
  bool use_recommended_ref_div() const { return recommended_ref_div != 0 && percentage != 0 && !external(); }
  static constexpr uint8_t kCentreSpread = 0x01;
  static constexpr uint8_t kExternal = 0x02;
};

// ASIC_InternalSS_Info clock ids (ASIC_INTERNAL_*).
enum class AtomSsClock : uint8_t { Memory = 1, Engine = 2, Uvd = 3, Tmds = 4, Hdmi = 5, Lvds = 6, Dp = 7, Dcpll = 8, Vce = 10, Gpupll = 11 };

// The first ASIC_InternalSS_Info entry for `id` whose ulTargetClockRange is >= `clock_10khz`. `firmware_capability` is FirmwareInfo's
// usFirmwareCapability: without ATOM_BIOS_INFO_ENGINE_CLOCK_SS_SUPPORT / _MEMORY_CLOCK_SS_SUPPORT the engine / memory entries are not looked
// up. *found false (and None) when no entry matches. TableMissing when the image has no table, BadRevision for frev other than 1-3.
[[nodiscard]] AtomError find_internal_ss(const AmdAtomImage& image, AtomSsClock id, uint32_t clock_10khz, uint32_t firmware_capability,
                                         bool* found, AtomSpreadSpectrum* ss);

// APUs: IntegratedSystemInfo frev 1 crev 6-9 replace the percentage and the rate (10 Hz) of a TMDS, HDMI or LVDS entry with their own
// non-zero values. Other ids and other revisions leave `ss` unchanged (None); a table too short for the fields is TableMalformed.
[[nodiscard]] AtomError apply_integrated_ss_override(const AmdAtomImage& image, AtomSpreadSpectrum* ss);

// PPLL_SS_Info: the first entry whose ucSS_Id is `ss_id` ((size - 4) / 8 entries). *found false when none.
[[nodiscard]] AtomError find_ppll_ss(const AmdAtomImage& image, uint8_t ss_id, bool* found, AtomSpreadSpectrum* ss);
// Pre-DCE4 DP: id 0xF1 for 2.70 Gb/s, 0xF2 for 1.62 Gb/s with 0xF1 when 0xF2 is absent. (radeon then keeps DP spread off on DCE3.)
[[nodiscard]] AtomError find_ppll_ss_for_dp(const AmdAtomImage& image, bool link_2_70_gbps, bool* found, AtomSpreadSpectrum* ss);

// EnableSpreadSpectrumOnPPLL by display generation (15.3 step 4).
enum class AtomSsGeneration : uint8_t {
  PreAvivo,   // ENABLE_LVDS_SS_PARAMETERS; disabling touches nothing
  Avivo,      // R5xx, R6xx except DCE3: ENABLE_LVDS_SS_PARAMETERS_V2; disabling clears the PLL's INT_SS_CNTL bit 0 instead of calling
  Dce3,       // ENABLE_SPREAD_SPECTRUM_ON_PPLL
  Dce4,       // ..._V2 with the 12.11 amount and step
  Dce5,       // ..._V3 with the 12.11 amount and step (DCE5 and later)
};

// The display PLL and, for DCE4 and later, the dividers the 12.11 amount and step are computed from.
struct AtomSsPll {
  uint8_t pll = 0;                  // 0 = P1PLL, 1 = P2PLL, 2 = DCPLL (DCE4+; DCE5+ also P0PLL = DCPLL's select). DCE3: ucPpll.
  uint32_t fb_div = 0, frac_fb_div = 0, ref_div = 0;
  uint32_t reference_clock = 0;     // 10 kHz
};

enum class AtomSsAction : uint8_t {
  Nothing,             // skipped: nothing is called or written
  CallTable,           // EnableSpreadSpectrumOnPPLL with the parameters of `ps`
  ClearAvivoRegister,  // AVIVO: bit 0 of AVIVO_P1PLL_INT_SS_CNTL (0x458) or AVIVO_P2PLL_INT_SS_CNTL (0x45C) cleared
};

// What 15.3 step 5 does for this request. `pll_shared` is true when another enabled CRTC uses the same PLL (only matters for disabling).
AtomSsAction ss_action(AtomSsGeneration generation, bool enable, const AtomSpreadSpectrum& ss, bool pll_shared);

// The 8-byte parameter space for CallTable (2 dwords). BadArgument for a PLL the generation does not have, or a DCE4+ request whose
// reference clock / 100 is 0 (the step divides by it).
[[nodiscard]] AtomError build_ss_parameters(AtomSsGeneration generation, bool enable, const AtomSpreadSpectrum& ss, const AtomSsPll& pll,
                                            uint32_t ps[2]);
// 12.11 step 5: amount and step of the DCE4+ parameters.
struct AtomSsAmount {
  uint16_t amount_field = 0;   // (amount / 10) in bits 7:0, (amount - amount / 10) in bits 11:8
  uint16_t step = 0;
  uint32_t amount = 0;
};
[[nodiscard]] AtomError ss_amount(const AtomSpreadSpectrum& ss, const AtomSsPll& pll, AtomSsAmount* out);

// The whole of 15.3 step 5: decides, then calls the table or writes the AVIVO register. `run` receives the table run when there was one.
inline constexpr uint32_t kAvivoP1PllIntSsCntl = 0x458;   // byte offsets; the host takes dword indices (>> 2)
inline constexpr uint32_t kAvivoP2PllIntSsCntl = 0x45C;
[[nodiscard]] AtomError program_ss(AmdAtomInterpreter& interpreter, IAmdAtomHost& host, AtomSsGeneration generation, bool enable,
                                   const AtomSpreadSpectrum& ss, const AtomSsPll& pll, bool pll_shared, AtomSsAction* action = nullptr,
                                   AtomRun* run = nullptr);

}  // namespace hardware::amd_atom
