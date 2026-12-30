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

// Clocks of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 15.1, 15.2, 15.3).
//
// I1, reading: every domain of the three clock trees from the registers. G80-GT200 (the "nv50" tree): the PLLs NVPLL 0x4028, SPLL
// 0x4020, MPLL 0x4008, XPLL 0x4030 with one or two stages, their reference from CLK_MASTER 0xc040 (href) or from a reference PLL (the
// three variants of G80/GT200, G84-G92 and G94-G98), and the core, shader, memory, host, vdec and dom6 selections of 0xc040. MCP77/79:
// the 0xc054 master with hclkm4/hclkm2d3, the post-divided NVPLL and SPLL, cclk and vdec. GT215-GT218 and MCP89: the source controls
// 0x4120 + idx x 4 with their VCO path through the reference PLLs 0xe820 / 0xe8a0, the bypassable PLLs 0x4200, 0x4220, 0x4000 and the
// host selection; MCP89's reference is 0x471c MHz.
//
// I2, changing core and shader (and vdec, dom6) on the nv50 tree: the single-stage PLL search of 15.1 against the VBIOS limits, and the
// HWSQ script of 15.1 steps 1-6 (PFIFO frozen, memory paused, vdec and dom6 dividers through the safe source, core and shader detached,
// NVPLL and SPLL programmed, the shader from NVPLL when it is twice the core, memory resumed, PFIFO thawed), run through Nv50Hwsq.
// nvkm reclocks this tree by default only on G94 and later (chip.reclock_by_default); the caller decides.
//
// All frequencies are in kHz. Nothing is synchronized: the device calls these under its lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Hwsq.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kClkMaster = 0x00c040, kClkMasterMcp77 = 0x00c054, kClkRefSelect = 0x00c050, kClkRefG80 = 0x00e18c;
inline constexpr uint32_t kPllNv = 0x004028, kPllS = 0x004020, kPllM = 0x004008, kPllX = 0x004030, kRefPll = 0x00e810,
                          kRefPllCoef = 0x00e81c;
inline constexpr uint32_t kMcp77NvPost = 0x004040, kMcp77SPost = 0x004070, kMcp77Lock = 0x004080, kMcp77Vdec = 0x004600;
inline constexpr uint32_t kGt215Source = 0x004120, kGt215Source1 = 0x004160, kGt215PllCore = 0x004200, kGt215PllShader = 0x004220,
                          kGt215PllMemory = 0x004000, kGt215RefPll0 = 0x00e820, kGt215RefPll1 = 0x00e8a0, kMcp89Ref = 0x00471c;
inline constexpr uint32_t kHrefKhz = 100000;
inline constexpr uint32_t kHclkKhz = kHrefKhz * 27778u / 10000u;   // 277780
inline constexpr uint32_t kFifoFreeze = 0x002504;

struct Nv50Clocks {
  uint32_t core = 0, shader = 0, memory = 0, host = 0, vdec = 0, dom6 = 0;   // nv50 tree (0 = off or not readable)
  uint32_t cclk = 0;                                                          // MCP77/79
  uint32_t display = 0, pmu = 0;                                              // GT215 tree
};

// I1: every domain of the chip's tree. `crystal_khz` from the strap (1.2). False when the chip has no tree or the device is lost.
[[nodiscard]] bool nv50_clock_read(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, Nv50Clocks* out);

// The output of one PLL of the nv50 tree (15.1 "Reading a PLL output"), with its reference (the "Reference of a PLL" rules).
uint32_t nv50_clock_read_pll(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t base);
uint32_t nv50_clock_pll_reference(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint32_t base);

// ---- I2: the single-stage PLL search of 15.1 ----

struct Nv50PllLimits {
  uint32_t vco_min = 0, vco_max = 0;     // kHz
  uint32_t in_min = 0, in_max = 0;       // kHz, the reference divided by M
  uint32_t m_min = 1, m_max = 255, n_min = 1, n_max = 255;
  uint32_t p_min = 0, p_max = 0;         // p_max: the table's usable P maximum
  uint32_t p_bias = 0;                   // the table's P bias (the MPLL word of 15.6 step 6 carries it in bits 21:19)
};
struct Nv50PllSolution {
  uint32_t n = 0, m = 0, p = 0;
  uint32_t khz = 0;   // what these give; 0 = nothing found
};
// Closest N, M, P for `khz` from reference `ref_khz` (returns at once on an exact match).
Nv50PllSolution nv50_pll_search(const Nv50PllLimits& limits, uint32_t ref_khz, uint32_t khz);

// ---- I2: engine reclock on the nv50 tree (15.1 steps 1-6) ----

struct Nv50ClockTarget {
  uint32_t core = 0;     // kHz; 0 = leave core and shader alone
  uint32_t shader = 0;   // kHz (0 = twice the core, the lowest the rule of 16 allows)
  uint32_t vdec = 0;     // kHz; 0 = unchanged (also on G80, which has none)
  uint32_t dom6 = 0;     // kHz; 0 = unchanged
};
// What the calculation chose.
struct Nv50ClockPlan {
  Nv50PllSolution core;              // NVPLL
  bool shader_from_core = false;     // shader = NVPLL >> (P - 1)
  Nv50PllSolution shader;            // SPLL (when not from the core)
  bool vdec = false;
  uint8_t vdec_source = 0, vdec_divider = 0;   // 0xc040 bits 11:10, CLK_DIVS bits 10:8
  uint32_t vdec_khz = 0;
  bool dom6 = false;
  uint8_t dom6_source = 0, dom6_divider = 0;   // 0xc040 bits 27:26, CLK_DIVS bits 2:0
  uint32_t dom6_khz = 0;
};

enum class Nv50ClockStatus : uint8_t {
  Ok,
  Unsupported,    // not the nv50 tree (MCP77/79 and the GT215 family are programmed differently), or a domain the chip lacks
  NoSolution,     // no PLL coefficients within the limits, or a shader below twice the core
  BadArgument,
  ScriptFailed,   // the HWSQ script could not be built or did not finish
  DeviceLost,
  Timeout,        // GT215 (15.3 step 2): the engines did not halt or PFIFO did not pause within 2 s; nothing was changed
  LockFailed,     // GT215 (15.3 step 4): a PLL did not lock within 2 s; that domain was left on its divider source
};
const char* nv50_clock_status_name(Nv50ClockStatus status);

// The limits of NVPLL (`base` 0x4028) and SPLL (0x4020) come from the VBIOS PLL table; the caller converts them (Nv50Device does).
[[nodiscard]] Nv50ClockStatus nv50_clock_plan(const Nv50Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz,
                                              const Nv50PllLimits& nvpll, const Nv50PllLimits& spll, const Nv50ClockTarget& target,
                                              Nv50ClockPlan* plan);
// Builds the 15.1 script for `plan` from the registers' present values (into `script`) without running it.
[[nodiscard]] Nv50ClockStatus nv50_clock_script(const Nv50Chip& chip, driver::IRegisterSpace& bar0, const Nv50ClockPlan& plan,
                                                Nv50HwsqScript* script);
// Plans, builds and runs it.
[[nodiscard]] Nv50ClockStatus nv50_clock_set(const Nv50Chip& chip, driver::IRegisterSpace& bar0, driver::ITimeSource& time,
                                             uint32_t crystal_khz, const Nv50PllLimits& nvpll, const Nv50PllLimits& spll,
                                             const Nv50ClockTarget& target, Nv50ClockPlan* plan = nullptr);

}  // namespace hardware::nv_nv50
