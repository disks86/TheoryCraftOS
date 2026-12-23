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

// Bay Trail clocks (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 15, "Bay Trail clocks"), read from the clock control unit (CCK,
// IOSF sideband port 0x14) through the IIntelMemSideband of IntelGen7Sideband:
//
//   HPLL VCO        CCK 0x08 bits 1:0: 800, 1600, 2000 or 2400 MHz
//   divided clock   a CCK divider register: bits 4:0 the divider, bits 12:8 the divider in effect (a change is in progress while they
//                   differ); output = round(2 x reference / (divider + 1))
//   CZ clock        CCK 0x62 applied to the HPLL VCO
//   GPLL reference  CCK 0x67 applied to the CZ clock: gpll_ref_kHz of the Punit frequency-code formula (IntelGen7Rps)
//
// The CZ clock is also the unit of the Bay Trail RC6 residency counters (IntelGen7Rc6) and of the C0 counters of the RPS decision.
// Ivy Bridge and Haswell have no CCK: every call is for Bay Trail only (the caller checks the variant).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

inline constexpr uint32_t kCckHpllFuse = 0x08, kCckCzClock = 0x62, kCckGpllReference = 0x67;
inline constexpr uint32_t kCckDisplayCore = 0x6b, kCckDisplayReference = 0x6c;   // the display's (DisplayLegacy), same formula
inline constexpr uint32_t kCckDividerMask = 0x1f, kCckDividerStatusShift = 8;

struct BytClocks {
  uint32_t hpll_khz = 0;
  uint32_t cz_khz = 0;
  uint32_t gpll_reference_khz = 0;
};

// The HPLL VCO frequency selected by CCK register 0x08 (bits 1:0; the other bits are ignored).
uint32_t byt_hpll_vco_khz(uint32_t cck_fuse);
// A divided clock from its CCK register value and the reference. Busy (nothing written) while bits 12:8 differ from bits 4:0; Dead for an
// all-ones value (the sideband returned no data); BadArgument for a zero reference.
[[nodiscard]] intel_mem::MemStatus byt_divided_clock_khz(uint32_t value, uint32_t reference_khz, uint32_t* khz);
// One divided clock read through the sideband: Timeout when the transaction fails, then as byt_divided_clock_khz.
[[nodiscard]] intel_mem::MemStatus byt_read_divided_clock(intel_mem::IIntelMemSideband& sideband, uint32_t reg, uint32_t reference_khz,
                                                          uint32_t* khz);
// HPLL, CZ and GPLL reference in that order (each the reference of the next). `*out` is written only on Ok.
[[nodiscard]] intel_mem::MemStatus byt_read_clocks(intel_mem::IIntelMemSideband& sideband, BytClocks* out);

}  // namespace hardware::intel_gen7
