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

// The pre-OS display state of 9.9, read through DisplayCore's register map (the display engine's registers are in DisplayCore's
// companions, not in the Vega ones): D1VGA_CONTROL.D1VGA_MODE_ENABLE, and the size of what the firmware scans out.
//
// DCN 1.0 / 1.0.1 / 2.1: HUBP0_DCSURF_PRI_VIEWPORT_DIMENSION (width, height), as 9.9 says. DCE 12 / 12.1: 9.9 names SCL0_VIEWPORT_SIZE,
// whose index is in no companion (gap G-SCL0); the unit reads the extent of the primary graphics surface instead,
// DCP0_GRPH_X_END - DCP0_GRPH_X_START by DCP0_GRPH_Y_END - DCP0_GRPH_Y_START, which is at least the viewport (decision D36).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Vega/AmdGfx9Memory.hpp"

namespace hardware::amd_gfx9 {

// `registers` is the register BAR. `out->known` stays false for a chip without display, a display version DisplayCore does not identify
// as the chip's, or a register the version's table lacks.
void read_pre_os_display(driver::IRegisterSpace& registers, const Identity& identity, uint32_t external_revision, PreOsDisplay* out);

// 7.2 step 5.2, the legacy VGA release: VGA_HDP_CONTROL.VGA_MEMORY_DISABLE = 1 and VGA_RENDER_CONTROL.VGA_VSTATUS_CNTL = 0. Neither
// register is in a Vega or DisplayCore companion (G-VGAREG); the VGA block keeps its legacy dword layout on every display IP of 1.3
// (R600R700.Registers.md: VGA_RENDER_CONTROL 0x300, VGA_HDP_CONTROL 0x328, D1VGA_CONTROL 0x330 bytes), and DisplayCore gives
// D1VGA_CONTROL's place, so the two are taken 12 and 2 dwords below it (decision D43). The field positions are those of the same
// legacy tables (VGA_MEMORY_DISABLE bit 4, VGA_VSTATUS_CNTL bits 17:16).
inline constexpr uint32_t kVgaHdpControlBelowD1Vga = 2;     // dwords below D1VGA_CONTROL
inline constexpr uint32_t kVgaRenderControlBelowD1Vga = 12;
inline constexpr uint32_t kVgaMemoryDisable = 1u << 4;
inline constexpr uint32_t kVgaVstatusCntlMask = 3u << 16;

struct LegacyVgaRegisters {
  uint64_t hdp_control = 0;      // byte offsets in the register BAR
  uint64_t render_control = 0;
};
// False for a chip without display, a display version DisplayCore does not identify as the chip's, or offsets outside `registers`.
// Reads and writes nothing.
[[nodiscard]] bool legacy_vga_registers(driver::IRegisterSpace& registers, const Identity& identity, uint32_t external_revision,
                                        LegacyVgaRegisters* out);

enum class VgaReleaseStatus : uint8_t {
  kOk,
  kNoDisplay,        // nothing to do (the chip has no display, 7.2 step 5.2 "if the chip has display")
  kUnknownDisplay,   // the registers cannot be placed (legacy_vga_registers false): nothing written
  kDeviceLost,       // a register read all ones: nothing (more) written
};
// Each register is read, changed and written back only when the field is not yet as wanted.
[[nodiscard]] VgaReleaseStatus release_legacy_vga(driver::IRegisterSpace& registers, const Identity& identity, uint32_t external_revision);

}  // namespace hardware::amd_gfx9
