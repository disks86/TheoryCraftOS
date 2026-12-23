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

// The NV04-style PLL registers in PRAMDAC (docs/Hardware/Nvidia/DisplayEvo.md 5.3, 12.1.4, 7.1 step 3, 16): the coefficient decode for
// every register form (one register, the NV30/NV35 folded second stage, the second VPLL_B / VPLL2_B register, the 0x680580 one-stage
// flags), the output frequency, the coefficient encode (NV30NV40.md "Writing a PLL", high registers), the reference clock with the C51
// rule (VideoBios.md "PLL limits table" fix-ups), PLL_COEFF_SELECT for a head, and the NV11 check that puts a VPLL found outside its
// VBIOS limits back to the lowest valid clock. The M/N/P search for a new clock is the VideoBios unit's (INvEvoBios::set_vpll).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoBios.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoNv04Vga.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// Which PRAMDAC PLL (all in head 0's register block).
enum class NvEvoNv04PllId : uint8_t { Core, Memory, Vpll1, Vpll2 };

struct NvEvoNv04PllCoeffs {
  uint8_t m1 = 0, n1 = 0;
  uint8_t m2 = 1, n2 = 1;   // 1 / 1 for a one-stage setting
  uint8_t log2p = 0;
  bool two_stage = false;
};

// The raw registers of one PLL: the coefficient register, its second register (two-register form only) and 0x680580.
struct NvEvoNv04PllRegisters {
  uint32_t coeff = 0;
  uint32_t coeff_b = 0;
  uint32_t r580 = 0;
};

// Register offsets of a PLL: the coefficient register and the second one (+0x70, or +0x5c for VPLL2).
constexpr uint32_t nv_evo_nv04_pll_register(NvEvoNv04PllId id) {
  constexpr uint32_t kRegs[4] = {0x680500, 0x680504, 0x680508, 0x680520};
  return kRegs[static_cast<uint32_t>(id) & 3u];
}
constexpr uint32_t nv_evo_nv04_pll_register_b(NvEvoNv04PllId id) {
  return id == NvEvoNv04PllId::Vpll2 ? 0x68057cu : nv_evo_nv04_pll_register(id) + 0x70u;
}
// 0x680580 flag that forces the pixel PLL of a head to one stage (bit 8 VPLL1, bit 28 VPLL2); 0 for the core and memory PLLs.
constexpr uint32_t nv_evo_nv04_pll_single_flag(NvEvoNv04PllId id) {
  return id == NvEvoNv04PllId::Vpll1 ? 0x100u : id == NvEvoNv04PllId::Vpll2 ? 0x10000000u : 0u;
}
// Whether the chip has the 0x680580 one-stage flags (NV1x, and the Curie chips above 0x40).
constexpr bool nv_evo_nv04_has_580(const NvEvoNv04Config& config) {
  return (config.chipset >= 0x10 && config.chipset < 0x20) || config.chipset > 0x40;
}

// Reads a PLL's registers (the second register only in the two-register form, 0x680580 only where it exists).
NvEvoNv04PllRegisters nv_evo_nv04_pll_read(driver::IRegisterSpace& bar0, const NvEvoNv04Config& config, NvEvoNv04PllId id);
// Decodes the coefficients from the registers for the chip's form (12.1.4).
NvEvoNv04PllCoeffs nv_evo_nv04_pll_decode(const NvEvoNv04Config& config, NvEvoNv04PllId id, const NvEvoNv04PllRegisters& regs);
// f = refclk * N1 * N2 / (M1 * M2) >> log2P, in kHz; 0 when M1 or M2 is 0 (a PLL that is not programmed).
uint32_t nv_evo_nv04_pll_khz(const NvEvoNv04PllCoeffs& coeffs, uint32_t refclk_khz);
// Encodes coefficients over `old` (the bits outside the coefficient fields are kept). BadArgument for a value the form cannot hold
// (Single: one stage, M/N up to 255, log2P up to 7; Folded: M1 up to 15, M2 up to 7, N2 up to 31; TwoRegister: M2/N2 up to 255).
[[nodiscard]] NvEvoStatus nv_evo_nv04_pll_encode(const NvEvoNv04Config& config, NvEvoNv04PllId id, const NvEvoNv04PllCoeffs& coeffs,
                                                 const NvEvoNv04PllRegisters& old, NvEvoNv04PllRegisters& out);
// Writes PLL registers in the order of NV30NV40.md "Writing a PLL": POWERCTRL_1 field of the PLL = 1 (NV34-class chips 0x32 to 0x34
// for the pixel PLLs), the Curie 0x00c040 source bits cleared, 0x680580 if it changes, the second register, the first, then both
// power registers restored. Nothing is written when all three already hold the values.
void nv_evo_nv04_pll_write(driver::IRegisterSpace& bar0, const NvEvoNv04Config& config, NvEvoNv04PllId id, const NvEvoNv04PllRegisters& regs);

// The crystal (0x101000 bits 22 and 6: 13.5, 14.318, 27 or 25 MHz) in kHz.
uint32_t nv_evo_nv04_crystal_khz(driver::IRegisterSpace& bar0);
// The reference clock of a PLL: `limits_refclk_khz` when the VBIOS gives one, else the crystal; on C51 (chipset 0x4e) a pixel PLL whose
// SEL_CLK bit (5 for VPLL1, 7 for VPLL2) is set runs from 200 MHz when CR27 is below 0xa3, else 25 MHz.
uint32_t nv_evo_nv04_refclk_khz(NvEvoNv04Vga& vga, NvEvoNv04PllId id, uint32_t limits_refclk_khz);

// PLL_COEFF_SELECT for head `head` from the current value (12.1.4): the VPLL1, VPLL2 and TV fields kept, bit 2 on Curie, bits 8 and 10
// below chipset 0x41, then the head's group (head 0 bits 9 and 28, head 1 bits 11 and 29).
uint32_t nv_evo_nv04_pll_select(const NvEvoNv04Config& config, uint32_t current, uint32_t head);

// Whether a one-stage pixel PLL setting lies inside its VBIOS limits (M1, N1 and log2P in range).
bool nv_evo_nv04_pll_in_limits(const NvEvoNv04PllCoeffs& coeffs, const NvEvoPllLimits& limits);
// NV11 (chipset 0x11, 7.1 step 3, 16): each head's VPLL that lies outside the head's VBIOS limits is programmed to M1 = max M, N1 = min N,
// log2P = max usable P. Ok on every other chip (nothing to do); NotFound when the VBIOS gives no limits for a head.
[[nodiscard]] NvEvoStatus nv_evo_nv11_vpll_check(NvEvoNv04Vga& vga, const INvEvoBios& bios);

}  // namespace hardware::nv_evo
