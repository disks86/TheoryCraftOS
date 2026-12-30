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

// The core clocks of GM107 / GM108 (docs/Hardware/Nvidia/MaxwellPascal.md section 15 and table 1.3, "Clocks = GK104": the Kepler clock
// tree of docs/Hardware/Nvidia/NVE0Kepler.md 15.1):
//
//   reading:  the VCOs 0x00e800 / 0x00e820, the per-domain PLLs 0x137000 + idx * 0x20 with their references (0x137120 / 0x137140), the
//             domain sources and dividers (0x137160 / 0x1371d0), the PLL select 0x137100, the final post-divider 0x137250, and the
//             memory PLLs 0x132020 / 0x132000 chosen by 0x1373f4;
//   choosing: the divider path and (inexact, domain in 0xff87) the PLL path for a target frequency, the closer one (the divider on a
//             tie), with the PLL limits of the VBIOS PLL table;
//   programming: the seven stages of 15.1 with their domain masks (0x7f, 0x7f, 0xff80, 0xff, 0xff80, 0x7f, 0xff80), every stage for all
//             domains before the next.
//
// Integer arithmetic only (the kernel has no floating point on every architecture). Where the text of 15.1 leaves a choice open, the
// choice is the one that keeps the computed frequency equal to what the stages leave in the hardware (see the comments at
// nvmaxwell_clk_calc and the status file's decisions).
//
// Not synchronized: the device owns the clock registers while it changes a level (NvMaxwellPerf).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MaxwellPascal/NvMaxwellStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosRom.hpp"

namespace hardware::nv_maxwell {

// The domains of the table of 15.1. `index` selects the registers (0xff: memory, with its own PLLs); `position` is the domain's place in
// the VBIOS performance-level sub-entries (VideoBios.PerfTables.md 2, "GK104 and later").
enum class NvMaxwellClockDomain : uint8_t { Gpc, Rop, Hubk07, Hubk06, Hubk01, Pmu, Vdec, Mem, Count };
inline constexpr uint32_t kNvMaxwellClockDomains = static_cast<uint32_t>(NvMaxwellClockDomain::Count);
inline constexpr uint8_t kNvMaxwellMemIndex = 0xff;
struct NvMaxwellClockDomainInfo {
  NvMaxwellClockDomain domain;
  uint8_t index;
  uint8_t position;
  const char* name;
};
inline constexpr NvMaxwellClockDomainInfo kNvMaxwellClockDomainTable[kNvMaxwellClockDomains] = {
    {NvMaxwellClockDomain::Gpc, 0x0, 0, "gpc"},       {NvMaxwellClockDomain::Rop, 0x1, 2, "rop"},
    {NvMaxwellClockDomain::Hubk07, 0x2, 1, "hubk07"}, {NvMaxwellClockDomain::Hubk06, 0x7, 4, "hubk06"},
    {NvMaxwellClockDomain::Hubk01, 0x8, 5, "hubk01"}, {NvMaxwellClockDomain::Pmu, 0xc, 7, "pmu"},
    {NvMaxwellClockDomain::Vdec, 0xe, 6, "vdec"},     {NvMaxwellClockDomain::Mem, kNvMaxwellMemIndex, 3, "mem"},
};
constexpr const NvMaxwellClockDomainInfo& nvmaxwell_clock_domain(NvMaxwellClockDomain domain) {
  return kNvMaxwellClockDomainTable[static_cast<uint32_t>(domain)];
}

inline constexpr uint32_t kNvMaxwellClockIndices = 16;   // register index 0 .. 15
inline constexpr uint32_t kNvMaxwellVcoA = 0x00e800, kNvMaxwellVcoB = 0x00e820;
inline constexpr uint32_t kNvMaxwellMemRefPll = 0x132020, kNvMaxwellMemPll = 0x132000, kNvMaxwellMemRefFraction = 0x132030;
inline constexpr uint32_t kNvMaxwellDomainPll = 0x137000, kNvMaxwellPllSelect = 0x137100, kNvMaxwellPllRefSource = 0x137120,
                          kNvMaxwellPllRefDivider = 0x137140, kNvMaxwellDomainSource = 0x137160, kNvMaxwellDomainDivider = 0x1371d0,
                          kNvMaxwellPostDivider = 0x137250, kNvMaxwellMemRefSource = 0x137320, kNvMaxwellMemRefDivider = 0x137330,
                          kNvMaxwellMemSelect = 0x1373f4;
inline constexpr uint32_t kNvMaxwellPllPathDomains = 0xff87;   // 15.1 "choosing", step 2: domains 0, 1, 2 and 7..15
inline constexpr uint32_t kNvMaxwellPllDomains = 0x0087;       // domains with a PLL of their own at 0x137000 + idx * 0x20
// The programming stages (15.1) and their domain masks.
inline constexpr uint32_t kNvMaxwellClockStageMasks[7] = {0x007f, 0x007f, 0xff80, 0x00ff, 0xff80, 0x007f, 0xff80};
// The fixed sources of the divider path (15.1): the crystal, 100 MHz and 108 MHz.
inline constexpr uint32_t kNvMaxwellFixed100Khz = 100000, kNvMaxwellFixed108Khz = 108000;

constexpr uint32_t nvmaxwell_domain_pll(uint32_t index) { return kNvMaxwellDomainPll + index * 0x20; }

// --- Reading -----------------------------------------------------------------------------------------------------------------------------

// Each gives kHz. DeviceLost / PrivError when a register it needs reads all-ones / a PRI error. A source 15.1 does not describe (S bits
// 1:0 = 1, a memory select other than 1 or 2), a disabled PLL and one with a zero M or P read as 0 kHz (the domain does not run).
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_read_divider(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t source_reg,
                                                         uint32_t divider_reg, uint32_t* khz);
// One PLL: 0x00e800, 0x00e820, 0x132020, 0x132000 or a domain PLL (0x137000 + idx * 0x20 for idx 0, 1, 2, 7). BadArgument for another.
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_read_pll(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t pll, uint32_t* khz);
// A domain by register index (0 .. 15; BadArgument above).
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_read_index(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t index, uint32_t* khz);
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_read_mem(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t* khz);
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_read(driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvMaxwellClockDomain domain,
                                                 uint32_t* khz);

// --- Choosing settings -------------------------------------------------------------------------------------------------------------------

// The limits of one domain PLL, from the VBIOS PLL limits table (VideoBios.md 12) by the PLL's register.
struct NvMaxwellPllLimit {
  bool present = false;
  uint32_t vco_min = 0, vco_max = 0;   // kHz
  uint32_t in_min = 0, in_max = 0;     // kHz (in_max may be nv_vbios::kPllUnlimited)
  uint8_t m_min = 0, m_max = 0, n_min = 0, n_max = 0, p_min = 0, p_max = 0;
};
// Domains 0 .. 7 (only 0, 1, 2 and 7 have a PLL).
struct NvMaxwellPllLimitSet {
  NvMaxwellPllLimit pll[8];
};
// Looks up the PLLs of domains 0, 1, 2 and 7 by register. A PLL the table does not list (or a table that is truncated, invalid or of an
// unknown version) stays absent, which leaves that domain on the divider path. `bit_pointer` is BIT 'C' (0: none).
void nvmaxwell_clk_pll_limits(const nv_vbios::NvVbiosRom& rom, uint32_t bit_pointer, const nv_vbios::NvVbiosPllContext& context,
                              NvMaxwellPllLimitSet* out);
NvMaxwellPllLimit nvmaxwell_clk_pll_limit(const nv_vbios::NvVbiosPllLimits& limits);

// The PLL search of 15.1 step 2: P = vco_max / f clamped to [p_min, p_max]; M from (ref + in_max) / in_max (at least m_min) to
// (ref + in_min) / in_min (at most m_max); N = round(f * P * M / ref), N below n_min skipped, the search ends at N above n_max; the
// smallest error wins (the first on a tie). Returns the PLL output in kHz (0: nothing fits, *coef untouched) and *coef = P << 16 | N << 8 | M.
[[nodiscard]] uint32_t nvmaxwell_clk_pll_search(const NvMaxwellPllLimit& limit, uint32_t ref_khz, uint32_t khz, uint32_t* coef);
// The divider of 15.1 step 1: div = min(2 * ref / f, 65), at least 2. Returns 2 * ref / div and *field = div - 2. 0 for f = 0.
[[nodiscard]] uint32_t nvmaxwell_clk_divide(uint32_t ref_khz, uint32_t khz, uint32_t* field);

struct NvMaxwellClockSetting {
  uint32_t khz = 0;        // what the setting gives (0: the domain is not part of the level and every stage skips it)
  uint32_t dsrc = 0;       // the source word for 0x137160 + idx * 4 (stage 1, domains 0..6)
  uint32_t ddiv = 0;       // the source divider for 0x1371d0 + idx * 4 (0x80000000 | field when used)
  uint32_t mdiv = 0;       // the post-divider for 0x137250 + idx * 4 (0x80000000 | field, field << 8 on the PLL path)
  uint32_t coef = 0;       // PLL coefficients (P << 16 | N << 8 | M); 0 = no PLL setting
  uint32_t ssel = 0;       // 1 << idx when the PLL path is chosen
  uint32_t pll_khz = 0;    // the output of the domain's own PLL with `coef` (0 without one)
};

struct NvMaxwellClockLevel {
  NvMaxwellClockSetting index[kNvMaxwellClockIndices];
};

// 15.1 "choosing" for one domain, from the clock tree as it is now. `pll7_khz` is what PLL 0x1370e0 will give after the level (the input
// of the PLL path of domains 8..15). BadArgument for an index above 15, Ok with khz = 0 for a target of 0 (domain not in the level),
// Unsupported when neither path can give a clock (a source that does not run, no PLL reachable).
// Decisions where the text is open: the divider path's crystal source matches the crystal the strap names (15.1 writes 27000 for the
// 27 MHz boards); the VCO source keeps bit 8 of the current source word so the VCO the computation read is the one selected; domains 7..15,
// whose source and source divider no stage writes, compute the divider path from their source with bit 8 cleared (stage 3).
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_calc(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t index, uint32_t khz,
                                                 uint32_t pll7_khz, const NvMaxwellPllLimitSet& limits, NvMaxwellClockSetting* out);
// Every domain of `khz` (by register index; 0 = not part of the level), hubk06 (7) first so that domains 8..15 see its PLL.
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_calc_level(driver::IRegisterSpace& bar0, uint32_t crystal_khz,
                                                       const uint32_t (&khz)[kNvMaxwellClockIndices], const NvMaxwellPllLimitSet& limits,
                                                       NvMaxwellClockLevel* out);

// --- Programming -------------------------------------------------------------------------------------------------------------------------

// The seven stages of 15.1, every stage for all domains before the next. Timeout when a PLL does not lock (bit 17) or the select does not
// switch within 2 s; DeviceLost / PrivError on a dead read. A failure stops at that point (the domains already switched keep their new
// setting, the rest their old one).
[[nodiscard]] NvMaxwellStatus nvmaxwell_clk_program(driver::IRegisterSpace& bar0, driver::ITimeSource& time, const NvMaxwellClockLevel& level);

}  // namespace hardware::nv_maxwell
