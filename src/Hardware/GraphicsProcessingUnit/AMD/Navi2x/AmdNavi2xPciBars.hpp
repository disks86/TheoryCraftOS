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

// The PCI memory BARs of a GC 10.3 GPU (docs/Hardware/AMD/Navi2x.md 4, Navi1x.md 4): BAR 0 the frame-buffer aperture (64-bit,
// prefetchable, resizable), BAR 2 the doorbells (64-bit), BAR 5 the registers (32-bit). IPciBus gives a BAR's base only; the size comes
// from the Resizable BAR control of BAR 0 (AmdgpuCore.md 4.1) where the function has that capability, and otherwise from the sizing probe
// of the PCI Local Bus Specification 3.0 section 6.2.5.1: memory decoding off, all-ones written to the BAR (both dwords of a 64-bit
// one), the bits that stayed writable give the size, then the BAR and the command register written back as they were.
//
// Threads: the device's start, one call at a time (the probe changes the BAR for a moment).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePci.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint8_t kFrameBufferBar = 0, kDoorbellBar = 2;

struct PciBar {
  uint64_t base = 0;
  uint64_t bytes = 0;
  bool wide = false;           // a 64-bit BAR (the next BAR register is its upper half)
  bool prefetchable = false;
};

enum class BarStatus : uint8_t {
  kOk,
  kBadIndex,       // not 0-5, or a 64-bit BAR in register 5
  kNotMemory,      // an I/O BAR
  kNotAssigned,    // base 0: the firmware gave it no address
  kGone,           // the function reads all-ones
  kBadSize,        // the read-back is not a valid size mask (no writable bit, or a hole in the mask)
};
const char* bar_status_name(BarStatus status);

// The probe. Nothing stays changed: the BAR and the command register are written back in every case.
[[nodiscard]] BarStatus probe_memory_bar(const IPciBus& bus, PciAddress function, uint8_t index, PciBar* out);
// BAR 0: the base from the BAR, the size from the Resizable BAR control when the function has one (no configuration write), else the probe.
[[nodiscard]] BarStatus frame_buffer_bar(const IPciBus& bus, amd_core::AmdCorePciFunction& function, PciBar* out);

}  // namespace hardware::amd_navi2x
