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

// The render-side register set-up of docs/Hardware/Intel/Gen4Gen5.md that is not ring bring-up:
//
//  - clock gating, 7.4 (the display and PCH gating the table refers to is the DisplayLegacy unit's apply_clock_gating, which the device
//    runs with the display);
//  - the register workarounds of 7.5, applied after every reset and ring bring-up;
//  - (not here: the Ironlake tile-surface swizzle bit of DISP_ARB_CTL, 9.4, whose position no document of this tree gives; see the
//    status file's open gaps);
//  - render standby (15.2): never enabled; the Ironlake state is read for diagnosis.
//
// Every function writes exactly the documented sequence, in the document's order, with nothing else in between.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4DeviceTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen4 {

// 7.4 for the group, render units only. 965G: RENCLK_GATE_D1 = 0x70810000, D2 = 0, MI_ARB_STATE trickle-feed disable; 965GM: D1 =
// 0x20000000, D2 = 0, RAMCLK_GATE_D = 0, DEUC (16-bit) = 0, MI_ARB_STATE; G4X: D1 = 0, D2 = 0x2C0, RAMCLK_GATE_D = 0; Ironlake:
// PCH_3DCGDIS0 = 0x00040002, PCH_3DCGDIS1 = 0x800. Dead if the device answers all-ones afterwards.
[[nodiscard]] intel_mem::MemStatus apply_clock_gating(IntelGen4Mmio& mmio, Group group);

// The writes of 7.5 that apply to the group, in the table's order. MI_MODE bit 6 is read back except on the 965G (where the document
// says it does not stick); Invalid if it does not read back set elsewhere (the PRM requires it against a hardware deadlock), Dead if the
// device answers all-ones. ECOSKPD is never read back (the reference does not, and it does not stick on the 965G).
[[nodiscard]] intel_mem::MemStatus apply_workarounds(IntelGen4Mmio& mmio, Group group);

// Render standby (15.2): Ironlake's current state from RSTDBYCTL bits 22:20 (0 on, 1 RC1, 2 RC1E, 3 RS1, 4 RS2, 6 RS3), and whether
// firmware has it enabled (bit 23 clear). Unsupported on the other chips (965GM's power context is left off: PWRCTXA bit 0 stays 0).
struct RenderStandby {
  uint8_t state = 0;
  bool enabled = false;
};
[[nodiscard]] intel_mem::MemStatus read_render_standby(IntelGen4Mmio& mmio, Group group, RenderStandby* out);
const char* render_standby_state_name(uint8_t state);

}  // namespace hardware::intel_gen4
