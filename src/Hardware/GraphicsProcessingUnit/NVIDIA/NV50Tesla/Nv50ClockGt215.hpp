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

// I3a: engine reclocking on the GT215 family and MCP89 (docs/Hardware/Nvidia/NV50Tesla.md 15.3, "Engine reclocking on GT215", steps
// 1-7). Core, shader, display, vdec and host; the memory clock goes through the PMU's MEMX process (15.6) and is not changed here.
//
// Step 1 (the plan) reads only the source controls' VCO selections and works out, per domain, either a divider word for its source
// control (27, 100 or 108 MHz, or the domain's VCO divided by sdiv > 4) or, for core and shader when no divider lands within -2 .. +3
// MHz, a PLL: its input source set to the PLL table's reference by a divider, and the coefficients from the 15.3 search. Steps 2-7
// halt the engines, pause PFIFO (10.10), program each domain through its two source controls and PLL, and undo the halt. A wait that
// runs out in step 2 undoes what was done and changes no clock; a PLL that does not lock in step 4 is left bypassed on its divider
// source (the document's recovery) and the remaining domains are still programmed, the call then reports LockFailed.
//
// All frequencies are in kHz. Nothing is synchronized: the device calls these under its lock, with no channel being edited.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Clock.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kGt215FbDelay = 0x10002c, kGt215HostMaster = 0x00c040, kGt215HostIdle = 0x00c044;
inline constexpr uint32_t kGt215EngineGate = 0x020060, kGt215Pending = 0x000100, kGt215EngineIdle = 0x00251c;
inline constexpr uint32_t kGt215SourceMask = 0x003f3141;
inline constexpr uint32_t kGt215IdxCore = 0x00, kGt215IdxShader = 0x01, kGt215IdxHost = 0x1d, kGt215IdxDisplay = 0x20,
                          kGt215IdxVdec = 0x21;
inline constexpr uint32_t kGt215FixedHostKhz = 277000;

// A PLL table entry of the VBIOS (the caller converts it): the reference its input source must be set to, and the search limits.
struct Nv50Gt215PllLimits {
  uint32_t ref_khz = 0;               // must be 27000, 100000, 108000 or a divider of the input source's VCO
  uint32_t vco_max = 0;               // kHz
  uint32_t in_min = 0, in_max = 0;    // kHz, the reference divided by M
  uint32_t m_min = 1, m_max = 255, n_min = 1, n_max = 255, p_min = 1, p_max = 63;
};

struct Nv50Gt215ClockTarget {
  uint32_t core = 0;               // 0 = unchanged
  uint32_t core_intermediate = 0;  // the "core_intm" divider clock (VBIOS performance entry); needed when the core takes a PLL
  uint32_t shader = 0, display = 0, vdec = 0;
  uint32_t host = 0;               // 277000 = the fixed 277 MHz output, otherwise a divider on source 0x1d
};

// One domain as step 1 chose it.
struct Nv50Gt215Domain {
  bool set = false;       // the domain is programmed
  bool pll = false;       // through the PLL (core and shader only), else the divider word
  uint32_t word = 0;      // divider: the source word; PLL: the word of its input source (idx - 0x10)
  uint32_t coef = 0;      // PLL: P << 16 | N << 8 | M
  uint32_t khz = 0;       // what it gives
  uint32_t fb_delay = 0;  // core and core_intm: max((kHz + 7566) / 15133, 18) of the target
};
struct Nv50Gt215ClockPlan {
  Nv50Gt215Domain core, core_intermediate, shader, display, vdec, host;
  bool host_fixed = false;   // host from the fixed 277 MHz output
};

// A divider word for `khz` from source control `idx` (15.3 step 1), with the clock it gives; false when none is possible (sdiv <= 4,
// a VCO selection that is not one of the three, or a VCO that is off).
[[nodiscard]] bool nv50_gt215_divider(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t reference_khz, uint32_t idx,
                                      uint32_t khz, uint32_t* word, uint32_t* out_khz);
// The 15.3 PLL search: the coefficient word, or 0 when no N, M, P lies within the limits.
[[nodiscard]] uint32_t nv50_gt215_pll_search(const Nv50Gt215PllLimits& limits, uint32_t khz, uint32_t* out_khz);

[[nodiscard]] Nv50ClockStatus nv50_gt215_clock_plan(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz,
                                                    const Nv50Gt215PllLimits& core_pll, const Nv50Gt215PllLimits& shader_pll,
                                                    const Nv50Gt215ClockTarget& target, Nv50Gt215ClockPlan* plan);
// Steps 2-7 for a plan.
[[nodiscard]] Nv50ClockStatus nv50_gt215_clock_program(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                       const Nv50Gt215ClockPlan& plan);
// Plans and programs.
[[nodiscard]] Nv50ClockStatus nv50_gt215_clock_set(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                                   uint32_t crystal_khz, const Nv50Gt215PllLimits& core_pll,
                                                   const Nv50Gt215PllLimits& shader_pll, const Nv50Gt215ClockTarget& target,
                                                   Nv50Gt215ClockPlan* plan = nullptr);

}  // namespace hardware::nv_nv50
