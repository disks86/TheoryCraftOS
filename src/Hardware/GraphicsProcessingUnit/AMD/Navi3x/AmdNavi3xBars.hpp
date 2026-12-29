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

// The bus resources of Navi3x.md section 4 (A7): the three memory BARs (0: the video memory aperture, 2: the doorbells, 5: the
// registers), their sizes by the standard PCI probe, the frame-buffer BAR grown to cover VRAM through the Resizable BAR capability
// (AmdgpuCore's AmdCorePciFunction does the resize), the CPU-visible part of VRAM, and on the APUs the carve-out: VRAM is system memory
// at GCMC_VM_FB_OFFSET << 24 (read through the MMHUB, AmdNavi3xHub::read_vram_location) rather than BAR 0, unless the device is
// passed through to a guest.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xHub.hpp"

namespace hardware::amd_navi3x {

inline constexpr uint8_t kApertureBar = 0, kDoorbellBar = 2, kRegisterBar = 5;
// The register BAR holds both GC segments and the HDP remap page at byte 0x7F000 (7.2 step 3): at least 512 KiB.
inline constexpr uint64_t kRegisterBarMinBytes = 0x80000;
// The doorbell BAR: every index of 4.1 (up to 0x190, 8 bytes each) lies in its first 4 KiB.
inline constexpr uint64_t kDoorbellBarMinBytes = 0x1000;

struct BarInfo {
  uint64_t base = 0;     // bus address
  uint64_t bytes = 0;
  bool wide = false;     // 64-bit (takes the next BAR as its high half)
  bool prefetchable = false;
};

enum class BarError : uint8_t {
  kNone,
  kGone,            // the function answers all-ones
  kIo,              // an I/O BAR where a memory BAR is expected
  kUnimplemented,   // the BAR reads back no size
  kBadIndex,        // index above 5, or a 64-bit BAR in slot 5
  kTooSmall,        // smaller than the unit needs
};
const char* bar_error_name(BarError error);

// The standard sizing probe: memory decoding off, all-ones written to the BAR (and its high half), the size mask read back, the
// original values and the command register restored. Nothing is left changed.
[[nodiscard]] BarError probe_memory_bar(const IPciBus& bus, PciAddress address, uint8_t bar, BarInfo* out);

// The three BARs of section 4, each checked against its minimum (BAR 0 has none: an APU's may be small).
struct GpuBars {
  BarInfo aperture, doorbells, registers;
};
[[nodiscard]] BarError probe_gpu_bars(const IPciBus& bus, PciAddress address, GpuBars* out);

// Where the CPU reaches VRAM (section 4).
struct VramWindow {
  uint64_t physical = 0;        // CPU physical (bus) address of the window
  uint64_t visible_bytes = 0;   // the part of VRAM the CPU sees through it
  bool carve_out = false;       // an APU's system-memory carve-out (not BAR 0)
};
// Discrete chips, or an APU passed through to a guest: BAR 0, visible = min(BAR 0 size, VRAM). APU: GCMC_VM_FB_OFFSET << 24
// (`location.fb_offset`), visible = the whole VRAM. False for a VRAM size of 0, an empty aperture on a discrete chip, or an APU whose
// FB offset reads 0.
[[nodiscard]] bool vram_window(bool apu, bool passthrough, const BarInfo& aperture, const VramLocation& location, uint64_t vram_bytes,
                               VramWindow* out);

// 4 / AmdgpuCore 4.1: grow BAR 0 to cover VRAM on a discrete chip. An APU, a VF, or a disabled option is left alone (kNotAllowed or the
// core's answer); the BAR is re-probed afterwards so `aperture` holds the size in force.
struct ResizeOutcome {
  amd_core::PciStatus status = amd_core::PciStatus::kOk;
  bool resized = false;
};
[[nodiscard]] ResizeOutcome grow_aperture(amd_core::AmdCorePciFunction& function, const IPciBus& bus, bool apu, bool virtual_function,
                                          bool enabled, uint64_t vram_bytes, BarInfo* aperture);

}  // namespace hardware::amd_navi3x
