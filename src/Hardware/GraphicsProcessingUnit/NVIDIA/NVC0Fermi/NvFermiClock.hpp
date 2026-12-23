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

// The Fermi clock tree (docs/Hardware/Nvidia/NVC0Fermi.md 15.2 and 15.3): reading every domain and the memory clock from the source
// selects, the fixed-source dividers, the SPPLLs, the domain PLLs and the MPLL; and programming a set of domains in the five stages of
// 15.2, each domain on whichever of the divider path and the PLL path comes closer to its target. The PLL search of 15.3 is NvVbios'
// `pll_calc_gt215` (the same steps), with the limits the VBIOS gives for the PLL's register and the reference read from the PLL's own
// source divider. All frequencies are in kHz.
//
// Not synchronized: the device serializes clock changes (they run with the engines idle).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPll.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// The clock domains of 15.2 (the value is the domain index: the bit of 0x137100 and the slot of 0x137250 + idx*4).
enum class NvFermiClockDomain : uint8_t {
  Gpc = 0x00,     // GPCPLL: the shader ("hot") clock; nouveau shows half of it as "core"
  Rop = 0x01,     // ROPPLL; absent on GF108 (its ROPs run from the XBAR clock)
  Hub07 = 0x02,   // the crossbar (XBAR) clock
  Hub06 = 0x07,   // the core clock NVPLL (PLL at 0x1370e0)
  Hub01 = 0x08,   // no PLL of its own: HUB06's PLL is its PLL path
  Copy = 0x09,    // the hub clock of PGRAPH and the copy engines; HUB06's PLL
  Pmu = 0x0c,     // the PMU (daemon) clock; dividers only
  Vdec = 0x0e,    // the video falcons; HUB06's PLL
};
inline constexpr NvFermiClockDomain kNvfClockDomains[] = {NvFermiClockDomain::Gpc,   NvFermiClockDomain::Rop,  NvFermiClockDomain::Hub07,
                                                          NvFermiClockDomain::Hub06, NvFermiClockDomain::Hub01, NvFermiClockDomain::Copy,
                                                          NvFermiClockDomain::Pmu,   NvFermiClockDomain::Vdec};
inline constexpr uint32_t kNvfClockDomainCount = sizeof(kNvfClockDomains) / sizeof(kNvfClockDomains[0]);
// The domains whose PLL path may be used (15.2: 0, 1, 2, 7, 8, 9, 14).
inline constexpr uint32_t kNvfClockPllPathMask = 0x00004387;

inline constexpr uint32_t kNvfSppll0 = 0x00e800, kNvfSppll1 = 0x00e820;
inline constexpr uint32_t kNvfMpll = 0x132000, kNvfMpllSource = 0x132020;
inline constexpr uint32_t kNvfClockSelect = 0x137100;

constexpr uint8_t nvf_clock_index(NvFermiClockDomain d) { return static_cast<uint8_t>(d); }
// Whether the chip has the domain (ROP is absent on GF108).
bool nvf_clock_domain_present(const NvFermiChip& chip, NvFermiClockDomain domain);
// The domains with a PLL of their own: GPC, ROP, HUB07 and HUB06.
constexpr bool nvf_clock_domain_has_pll(NvFermiClockDomain d) { return nvf_clock_index(d) <= 2 || d == NvFermiClockDomain::Hub06; }
// The PLL the domain's PLL path uses: 0x137000 + idx*0x20 below 7, 0x1370e0 (HUB06's) for 7 and above.
constexpr uint32_t nvf_clock_pll_register(NvFermiClockDomain d) {
  return nvf_clock_index(d) < 7 ? 0x137000u + nvf_clock_index(d) * 0x20u : 0x1370e0u;
}

// ---- Reading (15.2) ----

// read_div(idx, src_reg, ctl_reg): the frequency of a fixed-source divider. 0 for a source of 1 (none named) or an SPPLL that is off.
uint32_t nvf_clock_read_div(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint8_t idx, uint32_t source_register, uint32_t control_register);
// The frequency of one of the PLLs 15.2 names (SPPLL0/1, MPLL and its source PLL, the four domain PLLs): ref * N / M / P with the
// reference of that PLL. 0 when it is off (ctrl bit 0 clear), when M or P is 0, or for another register.
uint32_t nvf_clock_read_pll(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t pll);
// The frequency of a domain: the PLL path when its 0x137100 bit is set, else the divider path, then the final divider of 0x137250.
uint32_t nvf_clock_read_domain(driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvFermiClockDomain domain);
// The memory clock: the MPLL when 0x1373f0 bit 1 is set, else read_div(0, 0x137300, 0x137310).
uint32_t nvf_clock_read_memory(driver::IRegisterSpace& bar0, uint32_t crystal_khz);

struct NvFermiClocks {
  uint32_t domain_khz[kNvfClockDomainCount] = {};   // in the order of kNvfClockDomains; 0 for an absent domain
  uint32_t memory_khz = 0;
  uint32_t core_khz = 0;                            // the GPC clock / 2, the clock nouveau reports as "core" (15.2)
  uint32_t khz(NvFermiClockDomain d) const;
};
// Every domain and the memory clock. NoDevice when BAR0 reads all-ones (0x137100), BadArgument for a crystal of 0.
[[nodiscard]] NvFermiStatus nvf_clock_read_all(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvFermiClocks* out);

// ---- Programming (15.2 steps 1-6, 15.3) ----

// The divider of 15.2 step 1: clamp(2 * source / target, 2, 65); the register value is divider - 2. The result is 2 * source / divider.
uint32_t nvf_clock_divide(uint32_t source_khz, uint32_t target_khz, uint32_t* register_value);

// What stage 0-4 write for one domain.
struct NvFermiClockSetting {
  NvFermiClockDomain domain = NvFermiClockDomain::Gpc;
  uint32_t target_khz = 0;
  uint32_t khz = 0;            // what the chosen path gives
  bool pll_path = false;       // stage 3 selects the PLL path
  uint32_t source = 0;         // stage 0: 0x137160 + idx*4 (divider path, idx < 7)
  uint32_t source_divider = 0; // stage 0: the 0x80003f3f field of 0x1371d0 + idx*4 (0x80000000 | d << 8 | d, 0 without a divider)
  uint32_t coefficients = 0;   // stage 2: P << 16 | N << 8 | M for the domain's own PLL, 0 when the PLL is not used (it is turned off)
  uint32_t pll_khz = 0;        // the PLL's output before the final divider (0 without one)
  uint32_t final_divider = 0;  // stage 4: the 0x3f3f field of 0x137250 + idx*4
};

// Chooses the path for `domain` at `target_khz` (15.2 step 1). `limits`: the VBIOS limits of nvf_clock_pll_register(domain) for a domain
// with its own PLL (nullptr: no PLL path); its reference is replaced by read_div(idx, 0x137120, 0x137140). `hub06`: for HUB01, COPY and
// VDEC, HUB06's setting when HUB06 is programmed in the same set (its PLL is their PLL path only when HUB06 uses it); nullptr: the
// running PLL 0x1370e0. BadArgument for a target of 0, Unsupported for a domain the chip does not have, DeviceError when no path gives
// a clock (every source read 0).
[[nodiscard]] NvFermiStatus nvf_clock_calc(const NvFermiChip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, NvFermiClockDomain domain,
                                           uint32_t target_khz, const nv_vbios::NvVbiosPllLimits* limits, const NvFermiClockSetting* hub06,
                                           NvFermiClockSetting* out);

// Runs stages 0 to 4 of 15.2 over `settings`, each stage for every domain in the given order before the next stage. BadArgument for an
// empty set or a domain given twice (nothing is written then); Timeout when a select bit or a PLL lock does not come within 2 s (the
// stages stop there: the domains already switched run from their divider path).
[[nodiscard]] NvFermiStatus nvf_clock_program(driver::IRegisterSpace& bar0, driver::ITimeSource& time, ArrayView<const NvFermiClockSetting> settings);

}  // namespace hardware::nv_fermi
