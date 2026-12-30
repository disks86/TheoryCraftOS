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


// The size of the pre-OS frame buffer (docs/Hardware/AMD/Navi2x.md 9.1, AmdgpuCore.md 9.2 step 4): the frame buffer the video BIOS or
// the system firmware left scanning out at the bottom of VRAM, which the kernel's GPU memory keeps out of its allocators until the
// display is taken over. With D1VGA_CONTROL.D1VGA_MODE_ENABLE set it is the VGA allocation (9 MiB: 8 MiB of VGA emulation and 1 MiB of
// frame buffer, AmdgpuCore.md 9.2 step 4 and Vega.md); otherwise the primary pipe's viewport height x surface pitch x 4 bytes. The
// registers are DCN 3.0 / 3.1 registers at the display IP's segment bases from the discovery table (DisplayCore.md 4), generated from
// DisplayCore's register companions (AmdNavi2xDisplayRegisters.hpp). AmdgpuCore's stolen_vram then applies the rules of step 4: nothing
// on a virtual function or without a display block, nothing when less than 8 MiB of VRAM would be left.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint64_t kVgaAllocationBytes = 9ull << 20;

enum class PreOsFbStatus : uint8_t {
  kOk,
  kNoBases,          // a display block whose discovery entry lacks segment 1 or 2
  kRegisterFault,    // a display register read all ones (the device is gone)
};
const char* preos_fb_status_name(PreOsFbStatus status);

struct PreOsFbReport {
  bool measured = false;          // the registers were read (bare metal with a display block)
  bool vga_mode = false;          // D1VGA_MODE_ENABLE
  uint32_t viewport_height = 0;   // HUBP0 PRI_VIEWPORT_HEIGHT
  uint32_t pitch = 0;             // HUBPREQ0 DCSURF_SURFACE_PITCH.PITCH, in pixels as 9.1 multiplies it
  uint64_t scanout_bytes = 0;     // what the firmware scans out
  amd_core::StolenVram stolen;    // the reservation of AmdgpuCore.md 9.2 step 4 (total() is the bytes kept from VRAM offset 0)
};

// The registers are read only on bare metal with a display block (a virtual function's display is the host's). On a failure `out` holds
// what was read so far and nothing is reserved.
[[nodiscard]] PreOsFbStatus measure_preos_framebuffer(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, bool virtual_function,
                                                      uint64_t vram_bytes, PreOsFbReport* out);

}  // namespace hardware::amd_navi2x
