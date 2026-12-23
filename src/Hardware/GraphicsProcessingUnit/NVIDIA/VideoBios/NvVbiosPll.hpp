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

// PLLs as the VBIOS describes them (docs/Hardware/Nvidia/VideoBios.md section 12, "PLL limits table", "PLL algorithms", "Programming the
// PLLs"): the limits table of every version with the fixed type -> register maps and the fix-ups, the single-stage, two-stage and GT215
// coefficient searches, and the register writes of devinit's pll_set per generation. Integer arithmetic only (the unit is built for the
// AArch64 kernel without floating point).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosDirectory.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/VideoBios/NvVbiosPerf.hpp"

namespace hardware {
namespace nv_vbios {

// PLL types of the limits table.
inline constexpr uint8_t kPllCore = 0x01, kPllShader = 0x02, kPllNvio = 0x03, kPllMemory = 0x04, kPllVdec = 0x05, kPllZ = 0x40,
                         kPllR1 = 0x41, kPllR2 = 0x42, kPllVpll0 = 0x80, kPllVpll1 = 0x81, kPllVpll2 = 0x82, kPllVpll3 = 0x83;
inline constexpr uint32_t kPllUnlimited = 0xffffffff;

// What the limits lookups and algorithms need to know about the board.
struct NvVbiosPllContext {
  uint16_t chipset = 0;        // PMC_BOOT_0 chipset (selects the fixed maps and the programming)
  uint8_t chip = 0;            // the VBIOS chip byte (BIT 'i' +2 or BMP +12): the algorithms' and fix-ups' conditions
  uint8_t bios_major = 0;      // the VBIOS major version
  const NvVbiosBmpInfo* bmp = nullptr;   // for the BMP VCO fall-back
  uint32_t crystal_khz = 0;    // from the straps (crystal_from_straps); used for a reference clock of 0
  // C51 VPLL quirk inputs, read by the caller: SEL_CLK (0x680524) and CR27.
  bool c51_state = false;
  uint32_t sel_clk = 0;
  uint8_t cr27 = 0;
};

// The crystal frequency (kHz) from PEXTDEV_BOOT_0 (0x101000) bits 22 and 6.
uint32_t crystal_from_straps(uint32_t pextdev_boot0);
// The fixed type -> register map of the chips with limits tables below version 0x30. False when the chipset or type has none.
[[nodiscard]] bool pll_register_for_type(uint16_t chipset, uint8_t type, uint32_t* reg);

struct NvVbiosPllLimits {
  uint8_t version = 0;         // table version (0: no table, fall-back limits)
  uint8_t type = 0;            // 0 when the table does not carry it (versions below 0x30)
  uint32_t reg = 0;
  uint32_t vco1_min = 0, vco1_max = 0, vco2_min = 0, vco2_max = 0;            // kHz; vco2_max 0 = no second stage
  uint32_t vco1_in_min = 0, vco1_in_max = kPllUnlimited, vco2_in_min = 0, vco2_in_max = kPllUnlimited;   // kHz
  uint8_t n1_min = 0, n1_max = 0, m1_min = 0, m1_max = 0, n2_min = 0, n2_max = 0, m2_min = 0, m2_max = 0;
  uint8_t p_min = 0, p_max = 0, p_max_usable = 0, p_bias = 0;
  uint32_t ref_khz = 0;
};

// The table's pointer: BIT 'C' (`bit_pointer`, 0 = none) or BMP +142 (`bmp`'s field). Lookup by type (`by_type`) or register. Absent
// when neither exists (the caller uses fallback_pll_limits()), UnknownVersion, Truncated, Invalid.
[[nodiscard]] NvVbiosTableStatus find_pll_limits(const NvVbiosRom& rom, uint32_t bit_pointer, const NvVbiosPllContext& context, bool by_type,
                                                 uint32_t key, NvVbiosPllLimits* out);
// The limits for a board without a usable table, then the fix-ups. False when `key` maps to no register.
[[nodiscard]] bool fallback_pll_limits(const NvVbiosPllContext& context, bool by_type, uint32_t key, NvVbiosPllLimits* out);

// --- Algorithms --------------------------------------------------------------------------------------------------------------------------

struct NvVbiosPllCoefficients {
  uint32_t n1 = 0, m1 = 0, n2 = 1, m2 = 1;
  uint32_t p = 0;          // log2 P (NV04 algorithms) or the plain divider (GT215)
  uint32_t fn = 0;         // GT215 fractional part (16 bits, signed in units of 1/8192 of the reference)
  uint32_t khz = 0;        // the frequency these give
};

// NV04 single-stage search (N2 = M2 = 1). 0 when nothing fits.
[[nodiscard]] uint32_t pll_calc_single(const NvVbiosPllLimits& limits, const NvVbiosPllContext& context, uint32_t khz, NvVbiosPllCoefficients* out);
// NV04 - NV4x two-stage search.
[[nodiscard]] uint32_t pll_calc_double(const NvVbiosPllLimits& limits, const NvVbiosPllContext& context, uint32_t khz, NvVbiosPllCoefficients* out);
// The NV04-style choice: single-stage when the limits have no VCO2 or the PLL has one stage.
[[nodiscard]] uint32_t pll_calc_nv04(const NvVbiosPllLimits& limits, const NvVbiosPllContext& context, bool single_stage, uint32_t khz,
                       NvVbiosPllCoefficients* out);
// GT215 and later; `fractional` for PLLs with a sigma-delta modulator (the VPLLs).
[[nodiscard]] uint32_t pll_calc_gt215(const NvVbiosPllLimits& limits, uint32_t khz, bool fractional, NvVbiosPllCoefficients* out);

// --- Programming -------------------------------------------------------------------------------------------------------------------------

enum class NvVbiosPllGeneration : uint8_t { Nv04, Nv40, Nv50, Gt215, Gf100, Gv100, Tu102, Ga100 };
NvVbiosPllGeneration pll_generation(uint16_t chipset);

enum class NvVbiosPllStatus : uint8_t {
  Ok,
  NoSolution,    // no coefficients within the limits
  Unsupported,   // a PLL whose programming is in another document (NV04 - NV4x two-stage, GT215+ non-display PLLs)
  NoLimits,      // the register is in no limits table and no fixed map
  TableError,    // the limits table is truncated or invalid
};

// Writes computed coefficients into the PLL (section 12, pll_set table). `limits` names the PLL (type and register).
[[nodiscard]] NvVbiosPllStatus program_pll(driver::IRegisterSpace& bar0, NvVbiosPllGeneration generation, const NvVbiosPllLimits& limits,
                                           const NvVbiosPllCoefficients& c);
// devinit's pll_set: find the limits of the PLL at `reg` (or of `type` when by_type), compute and program `khz`. *out gets the
// coefficients when given.
[[nodiscard]] NvVbiosPllStatus set_pll(const NvVbiosRom& rom, uint32_t bit_pointer, const NvVbiosPllContext& context,
                                       driver::IRegisterSpace& bar0, bool by_type, uint32_t key, uint32_t khz,
                                       NvVbiosPllCoefficients* out = nullptr);

}  // namespace nv_vbios
}  // namespace hardware
