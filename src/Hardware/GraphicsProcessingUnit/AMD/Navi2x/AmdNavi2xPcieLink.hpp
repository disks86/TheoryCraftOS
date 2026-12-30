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

// The PCI Express masks of DEV_INFO (Navi2x.md 17: pcie_gen and pcie_num_lanes come from them through AmdgpuCore's info_pcie_gen /
// info_pcie_lanes): the CAIL masks, the ASIC's link capabilities in bits 15:0 and the platform's in bits 31:16 (AmdCoreInfo.hpp).
//
//   link device   the GPU function, or, when it sits behind the board's own switch (an ATI switch downstream port above it, under an
//                 ATI or AMD switch upstream port), that upstream port: the ASIC's link to the platform is the switch's;
//   link partner  the port above the link device (the platform's root or switch port);
//   speed cap     the highest speed of LNKCAP2's supported-speeds vector (bits 7:1), or LNKCAP's maximum link speed (bits 3:0) when the
//                 vector is 0; width cap: LNKCAP's maximum link width (bits 9:4);
//   gen mask      every generation up to the cap (2.5 GT/s gen 1 ... 32 GT/s gen 5; a faster cap counts as gen 5); unknown: ASIC gen 1-3,
//                 platform gen 1-2;
//   width mask    every width up to the cap (x1, x2, x4, x8, x12, x16, x32; a width that is none of these sets nothing); unknown:
//                 x1/x2/x4/x8/x16;
//   root bus      a function with no bridge above it (the APUs) reports the defaults: platform gen 1-2 and ASIC gen 1-3, platform
//                 x1/x2/x4/x8/x16 and no ASIC width.
// The positions are the PCI Express base specification's; the walk and the defaults are facts the document leaves open (status file).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint16_t kPciVendorAti = 0x1002, kPciVendorAmd = 0x1022;
inline constexpr uint32_t kCailPlatformShift = 16;
inline constexpr uint32_t kCailDefaultGenMask = 0x00030007u;   // platform gen 1-2, ASIC gen 1-3
inline constexpr uint32_t kCailDefaultWidths = 0x2Fu;          // x1, x2, x4, x8, x16 (no x12, no x32)

// A link's capability: generation 1..5 (0: the capability could not be read) and maximum lanes (0xFF: could not be read).
struct PcieLinkCap {
  uint8_t gen = 0;
  uint8_t width = 0xFF;
};

// From the raw LNKCAP and LNKCAP2 registers.
PcieLinkCap pcie_link_cap(uint32_t lnkcap, uint32_t lnkcap2);
// The half-masks of one side (bits 15:0), cumulative up to the cap; `platform` selects that side's unknown generations (the unknown
// widths are the same on both sides).
uint32_t cail_gen_bits(PcieLinkCap cap, bool platform);
uint32_t cail_width_bits(PcieLinkCap cap);

struct PcieMasks {
  uint32_t gen_mask = 0;
  uint32_t mlw_mask = 0;
};
// The masks of the function at `gpu` on `bus` (the walk above). A device that answers all ones is read as having no capability.
PcieMasks pcie_masks(const IPciBus& bus, PciAddress gpu);

}  // namespace hardware::amd_navi2x
