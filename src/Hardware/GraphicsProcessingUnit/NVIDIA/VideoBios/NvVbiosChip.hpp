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

// Chip ranges of the NVIDIA video BIOS document (docs/Hardware/Nvidia/VideoBios.md section 1), by the chipset number of PMC_BOOT_0.
// Every rule of the document that names a range of chips goes through these, so that the ranges are written once.
//
//   NV04 - NV4x          0x04 - 0x4f and the NV4x-family IGPs 0x60 - 0x6f (C61, C67, C68, C73)
//   NV50 - GT21x, MCP89  0x50, 0x84 - 0xaf
//   GF100 - GK2xx        0xc0 - 0x10f (GF119 = 0xd9, GK104 = 0xe4, GK208 = 0x106/0x108)
//   GM107 - Turing       0x110 - 0x16f (GM20x = 0x120 - 0x12b, GP10x = 0x130 - 0x13b, GV100 = 0x140, TU10x = 0x162 - 0x168)
//   GA100 and later      0x170 and up (GH100 = 0x180, AD10x = 0x190 - 0x19x)
#pragma once
#include <stdint.h>

namespace hardware {
namespace nv_vbios {

// The NV40 family (card type NV_40) includes the 0x60 - 0x6f IGPs.
inline constexpr bool chip_is_nv40_family(uint16_t chipset) {
  return (chipset >= 0x40 && chipset < 0x50) || (chipset >= 0x60 && chipset < 0x70);
}
// NV04 - NV4x: the chips with the VGA-era CRTC registers per head and the BMP or early BIT images.
inline constexpr bool chip_is_pre_nv50(uint16_t chipset) { return chipset < 0x50 || (chipset >= 0x60 && chipset < 0x70); }
// NV50 - GT21x (MCP89 included).
inline constexpr bool chip_is_nv50_family(uint16_t chipset) { return chipset == 0x50 || (chipset >= 0x80 && chipset < 0xc0); }
inline constexpr bool chip_is_fermi_kepler(uint16_t chipset) { return chipset >= 0xc0 && chipset < 0x110; }
inline constexpr bool chip_is_maxwell_to_turing(uint16_t chipset) { return chipset >= 0x110 && chipset < 0x170; }
inline constexpr bool chip_is_ampere_or_later(uint16_t chipset) { return chipset >= 0x170; }
// GM20x - GP10x and GV100: the boards whose devinit runs on the PMU (section 7).
inline constexpr bool chip_has_pmu_devinit(uint16_t chipset) { return chipset >= 0x120 && chipset <= 0x140; }
// TU102 and later: the GPU firmware posts the board (section 7).
inline constexpr bool chip_is_turing_or_later(uint16_t chipset) { return chipset >= 0x160; }
// GH100 and later: the FSP boots the GPU, the driver neither waits for the GPU firmware nor runs FWSEC (section 7, 8). Ada (0x190 -
// 0x19f) has a larger chipset number than Hopper but still boots through FWSEC (section 5: "Turing - Ada"); Blackwell (0x1a0 and up)
// boots through the FSP like Hopper.
inline constexpr bool chip_boots_through_fsp(uint16_t chipset) {
  return (chipset >= 0x180 && chipset < 0x190) || chipset >= 0x1a0;
}
// GV100 and later moved the display registers (0x625f04, the SOR control at 0x680300).
inline constexpr bool chip_is_volta_or_later(uint16_t chipset) { return chipset >= 0x140; }

}  // namespace nv_vbios
}  // namespace hardware
