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

// The PCI function of an Xe-HPG / Xe-LPG device (docs/Hardware/Intel/XeHPG.md 4.1, 4.3, 4.4): D0 entry through the power-management
// capability, the two 64-bit memory BARs (BAR 0 GTTMMADR: registers in the first 4 MiB, the GGTT from 8 MiB; BAR 2 LMEMBAR:
// prefetchable, local memory on DG2 / ATS-M or the stolen window on Meteor Lake / Arrow Lake) sized with decoding off, then memory
// decoding and bus mastering on, and the DMA address limit (46 bits).
//
// The configuration space is reached through hardware::IPciBus; the BARs are those the firmware or the OS's PCI allocator assigned. A
// resize of BAR 2 (Resizable BAR) needs bridge windows reassigned and is the PCI layer's (see the status file): the unit works with any
// BAR 2 size and reports the CPU-visible part (9.1).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgStatus.hpp"

namespace hardware::intel_xehpg {

inline constexpr uint16_t kPciCommand = 0x04;
inline constexpr uint32_t kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;
inline constexpr uint16_t kPciBar0 = 0x10, kPciBar2 = 0x18;
inline constexpr uint8_t kPciCapabilityPm = 0x01;
inline constexpr uint16_t kPciPmControl = 4;                    // PMCSR, from the capability
inline constexpr uint32_t kPciPmStateMask = 3, kPciPmPmeStatus = 1u << 15;
inline constexpr uint64_t kD3hotRecoveryUs = 10'000;            // PCI power management: 10 ms from D3hot to D0
inline constexpr uint64_t kBar0MinBytes = 16ull << 20;
inline constexpr uint64_t kRegisterBytes = 4ull << 20;          // registers: BAR 0 bytes 0 to 4 MiB
inline constexpr uint64_t kGgttOffset = 8ull << 20;             // the GGTT entries: from 8 MiB
inline constexpr uint64_t kStolenWindowOffset = 8ull << 20;     // Meteor Lake BAR 2: the first 8 MiB unused

struct XeHpgBars {
  uint64_t bar0 = 0, bar0_bytes = 0;     // GTTMMADR
  uint64_t bar2 = 0, bar2_bytes = 0;     // LMEMBAR
  uint8_t dma_address_bits = 0;          // 46 (4.4)
  bool was_d3 = false;                   // the function was not in D0 and was brought there
  uint64_t registers() const { return bar0; }
  uint64_t ggtt() const { return bar0 + kGgttOffset; }
  uint64_t ggtt_bytes() const { return bar0_bytes - kGgttOffset; }
  // The highest DMA address + 1 the device can reach.
  uint64_t dma_limit() const { return uint64_t{1} << dma_address_bits; }
};

// Brings the function up (4.3): D0 (10 ms recovery from D3hot), the BARs sized with memory decoding off and restored, then memory decoding
// and bus mastering on. Dead when the configuration space reads all-ones; Timeout when the function does not reach D0; Invalid when a BAR
// is not a 64-bit memory BAR (BAR 2 also prefetchable), is unassigned, or BAR 0 is smaller than 16 MiB; BadArgument for an identity that is
// not valid. On failure the command register is put back (a function brought to D0 stays there).
[[nodiscard]] XeHpgStatus enable_pci(const XeHpgIdentity& identity, const IPciBus& bus, PciAddress address, driver::ITimeSource& time,
                                     XeHpgBars* out);
// Stop: bus mastering off (memory decoding stays for a later start or the firmware framebuffer).
void disable_bus_master(const IPciBus& bus, PciAddress address);
// The size of a 64-bit memory BAR at `offset` (sized with decoding off by the caller). 0 when the BAR is not a 64-bit memory BAR.
uint64_t size_bar64(const IPciBus& bus, PciAddress address, uint16_t offset, bool* prefetchable);

}  // namespace hardware::intel_xehpg
