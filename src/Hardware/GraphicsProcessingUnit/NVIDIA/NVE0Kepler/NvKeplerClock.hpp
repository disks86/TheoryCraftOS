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

// The Kepler clock tree (docs/Hardware/Nvidia/NVE0Kepler.md 15.1): reading every domain (the 0xe800 / 0xe820 VCOs, the per-domain PLLs at
// 0x137000 + idx * 0x20 with their references through 0x137120 / 0x137140, the dividers 0x137160 / 0x1371d0, the PLL select 0x137100,
// the final post-divider 0x137250, the memory PLLs 0x132020 / 0x132000 chosen by 0x1373f4), choosing the divider or PLL settings for a
// target frequency, and programming a whole level in the seven stages of 15.1 with their domain masks (0x7f, 0x7f, 0xff80, 0xff,
// 0xff80, 0x7f, 0xff80). The domain PLL limits come from the VBIOS PLL table (nvk_clk_pll_limits); the level's frequencies from the
// VBIOS performance table (nvk_clk_level_from_pstate). No floating point: every computation is integer, as the document gives it.
//
// Not synchronized: the device owns the clock registers while it changes a level.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerVbios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPstate.hpp"

namespace hardware::nv_kepler {

// The domains of the table in 15.1. `index` selects the registers (0xff: memory, which has its own PLLs), `position` is the domain's
// place in the VBIOS performance-level entries.
enum class NvKeplerClockDomain : uint8_t { Gpc, Rop, Hubk07, Hubk06, Hubk01, Pmu, Vdec, Mem, Count };
inline constexpr uint32_t kNvKeplerClockDomains = static_cast<uint32_t>(NvKeplerClockDomain::Count);
struct NvKeplerClockDomainInfo {
  NvKeplerClockDomain domain;
  uint8_t index;
  uint8_t position;
  const char* name;
};
inline constexpr NvKeplerClockDomainInfo kNvKeplerClockDomainTable[kNvKeplerClockDomains] = {
    {NvKeplerClockDomain::Gpc, 0x0, 0, "gpc"},       {NvKeplerClockDomain::Rop, 0x1, 2, "rop"},
    {NvKeplerClockDomain::Hubk07, 0x2, 1, "hubk07"}, {NvKeplerClockDomain::Hubk06, 0x7, 4, "hubk06"},
    {NvKeplerClockDomain::Hubk01, 0x8, 5, "hubk01"}, {NvKeplerClockDomain::Pmu, 0xc, 7, "pmu"},
    {NvKeplerClockDomain::Vdec, 0xe, 6, "vdec"},     {NvKeplerClockDomain::Mem, 0xff, 3, "mem"},
};
constexpr const NvKeplerClockDomainInfo& nvk_clock_domain(NvKeplerClockDomain domain) {
  return kNvKeplerClockDomainTable[static_cast<uint32_t>(domain)];
}

inline constexpr uint32_t kNvKeplerClockIndices = 16;   // register index 0 .. 15
inline constexpr uint32_t kNvKeplerVcoA = 0x00e800, kNvKeplerVcoB = 0x00e820;
inline constexpr uint32_t kNvKeplerMemRefPll = 0x132020, kNvKeplerMemPll = 0x132000;
inline constexpr uint32_t kNvKeplerDomainPll = 0x137000, kNvKeplerPllSelect = 0x137100, kNvKeplerPllRefSource = 0x137120,
                          kNvKeplerPllRefDivider = 0x137140, kNvKeplerDomainSource = 0x137160, kNvKeplerDomainDivider = 0x1371d0,
                          kNvKeplerPostDivider = 0x137250, kNvKeplerMemRefSource = 0x137320, kNvKeplerMemRefDivider = 0x137330,
                          kNvKeplerMemSelect = 0x1373f4;
inline constexpr uint32_t kNvKeplerPllPathDomains = 0xff87;   // 15.1 "choosing", step 2
// The programming stages (15.1) and their domain masks.
inline constexpr uint32_t kNvKeplerClockStageMasks[7] = {0x007f, 0x007f, 0xff80, 0x00ff, 0xff80, 0x007f, 0xff80};

// --- Reading -----------------------------------------------------------------------------------------------------------------------------

// Each returns kHz, or DeviceLost when a register it needs reads all ones. A source the document does not describe (S bits 1:0 = 1)
// reads as 0 kHz, as does a disabled PLL or one with a zero M or P.
[[nodiscard]] NvKeplerStatus nvk_clk_read_vco(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t source, uint32_t* khz);
[[nodiscard]] NvKeplerStatus nvk_clk_read_divider(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t source, uint32_t divider,
                                                  uint32_t* khz);
[[nodiscard]] NvKeplerStatus nvk_clk_read_pll(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t pll, uint32_t* khz);
// A domain by register index (0 .. 15).
[[nodiscard]] NvKeplerStatus nvk_clk_read_index(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t index, uint32_t* khz);
[[nodiscard]] NvKeplerStatus nvk_clk_read(driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvKeplerClockDomain domain, uint32_t* khz);

// --- Choosing settings -------------------------------------------------------------------------------------------------------------------

struct NvKeplerClockSetting {
  uint32_t khz = 0;      // what the setting gives (0: the domain is not part of the level and every stage skips it)
  uint32_t dsrc = 0;     // the source word for 0x137160 + idx * 4
  uint32_t ddiv = 0;     // the source divider for 0x1371d0 + idx * 4 (0x80000000 | div when used)
  uint32_t mdiv = 0;     // the post-divider for 0x137250 + idx * 4
  uint32_t coef = 0;     // PLL coefficients (P << 16 | N << 8 | M), 0 = no PLL setting
  uint32_t ssel = 0;     // 1 << idx when the PLL path is chosen
};

struct NvKeplerClockLevel {
  NvKeplerClockSetting index[kNvKeplerClockIndices];
};

// The domain PLL limits (domains 0 .. 7) from the VBIOS PLL table, by the PLL's register. Absent entries are left with version 0 and
// make the PLL path unavailable for that domain.
struct NvKeplerPllLimitSet {
  bool present[8] = {};
  nv_vbios::NvVbiosPllLimits limits[8];
};
void nvk_clk_pll_limits(const NvKeplerVbios& vbios, NvKeplerPllLimitSet* out);

// 15.1 "choosing" for one domain: the divider path, then (not exact, domain in 0xff87) the PLL path, the closer one (the divider on a
// tie). `hubk06_khz` is the hub06 frequency of the same level (the input of domains above 7). BadArgument for an index above 15.
[[nodiscard]] NvKeplerStatus nvk_clk_calc(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t index, uint32_t khz,
                                          uint32_t hubk06_khz, const NvKeplerPllLimitSet& limits, NvKeplerClockSetting* out);
// Every domain of `khz` (by register index; 0 = not part of the level), hubk06 first.
[[nodiscard]] NvKeplerStatus nvk_clk_calc_level(driver::IRegisterSpace& bar0, uint32_t crystal_khz, const uint32_t (&khz)[kNvKeplerClockIndices],
                                                const NvKeplerPllLimitSet& limits, NvKeplerClockLevel* out);

// The frequencies of a VBIOS performance level (version 0x40 domain sub-entries, after the boost clamp) by register index, and the
// memory clock. BadFirmware for a P-state without domain sub-entries.
[[nodiscard]] NvKeplerStatus nvk_clk_level_from_pstate(const nv_vbios::NvVbiosPstate& pstate, uint32_t (&khz)[kNvKeplerClockIndices],
                                                       uint32_t* mem_khz);

// --- Programming -------------------------------------------------------------------------------------------------------------------------

// The seven stages of 15.1, every stage for all domains before the next. Timeout when a PLL does not lock (bit 17) or the select does
// not switch within 2 s; DeviceLost on all ones. A failure stops at that point (the domains already switched keep their new setting).
[[nodiscard]] NvKeplerStatus nvk_clk_program(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvKeplerClockLevel& level);

}  // namespace hardware::nv_kepler
