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

// The Fermi side of the display (docs/Hardware/Nvidia/NVC0Fermi.md section 12): which EVO generation each chip has (GT215 style on
// GF100-GF116, GF119 style on GF117 and GF119) with the classes of table 12, the display fuse of 7.2 that removes the engine, and the
// head, DAC, SOR and PIOR masks read through NvEvo (0x610184 on GT215 style; 0x612004 and the head count 0x022448 on GF119 style).
// Mode setting, channels and outputs are NvEvo's (DisplayEvo.md); this file decides whether there is a display and checks that NvEvo's
// description of the chip is the one section 12 gives.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"

namespace hardware::nv_fermi {

// The display classes of table 12.
struct NvFermiDisplayClasses {
  uint16_t root = 0, core = 0, base = 0, overlay = 0, overlay_imm = 0, cursor = 0;
};
NvFermiDisplayClasses nvf_display_classes(NvFermiDisplayStyle style);

struct NvFermiDisplay {
  bool present = false;            // false: fused off (0x022500 bit 0) or no heads / no outputs in the masks
  bool fused_off = false;
  NvFermiDisplayStyle style = NvFermiDisplayStyle::Gt215;
  nv_evo::NvEvoChip evo;           // NvEvo's description of the chip
  nv_evo::NvEvoResources resources;
  bool resources_read = false;
};

// The style and NvEvo's chip for `chip`, with the display fuse. Ok with present = false (and no NvEvo chip) when the fuse removes the
// engine. DeviceError when NvEvo describes the chip otherwise than section 12 (another family, other classes), NoDevice for all-ones.
[[nodiscard]] NvFermiStatus nvf_display_identify(const NvFermiChip& chip, driver::IRegisterSpace& bar0, NvFermiDisplay* out);
// Reads the masks through nv_evo_read_resources. On GT215 style 0x610184 is the copy NvEvo's engine init makes, so call this after it.
// A display with no head or no DAC, SOR or PIOR is marked not present (section 12). NoDevice for all-ones; Unsupported when the fuse
// removed the display.
[[nodiscard]] NvFermiStatus nvf_display_read_resources(driver::IRegisterSpace& bar0, NvFermiDisplay* display);

}  // namespace hardware::nv_fermi
