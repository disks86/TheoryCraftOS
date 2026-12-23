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

// The PCI side of a Kepler function (docs/Hardware/Nvidia/NVE0Kepler.md section 4): the walk that finds BAR0 (16 MiB of registers),
// BAR1 (the VRAM aperture) and the second aperture (BAR2, reported as BAR3 when BAR1 is 64-bit) with their sizes, memory decoding and
// bus mastering on and back, the subsystem IDs that pick a product name (PciIds companion), and the x86 MSI message address.
//
// Configuration space is reached through IPciBus's dword accesses. The command register's upper half is the status register, whose
// bits clear when written with one: every write of the command dword writes zeros there.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace hardware::nv_kepler {

inline constexpr uint16_t kNvKeplerPciVendor = 0x10de;
inline constexpr uint16_t kNvKeplerPciCommand = 0x04;
inline constexpr uint16_t kNvKeplerPciSubsystem = 0x2c;
inline constexpr uint16_t kNvKeplerPciCommandMemory = 1u << 1, kNvKeplerPciCommandBusMaster = 1u << 2;
constexpr uint16_t nvk_pci_bar_offset(uint8_t index) { return static_cast<uint16_t>(0x10 + 4u * index); }

struct NvKeplerPciBar {
  uint8_t index = 0;          // the BAR register it starts in
  bool wide = false;          // 64-bit (takes index + 1 too)
  bool prefetchable = false;
  uint64_t base = 0;          // the bus address the firmware assigned
  uint64_t bytes = 0;         // its size, a power of two
};

struct NvKeplerPciBars {
  NvKeplerPciBar bar0, bar1, bar2;   // registers, VRAM aperture, instance aperture (section 4)
};

enum class NvKeplerPciStatus : uint8_t {
  Ok,
  NoDevice,    // the configuration space reads all-ones
  NotNvidia,   // another vendor
  BadBar0,     // BAR0 missing, I/O, unassigned or smaller than 16 MiB
  BadBar1,     // no assigned memory BAR after BAR0
  BadBar2,     // no assigned memory BAR after BAR1
};
const char* nvk_pci_status_name(NvKeplerPciStatus status);

// Memory BAR `index`: its register and its size (memory decoding off while all-ones is written, register and command put back). False
// for an I/O BAR, an index past 5 (past 4 for a 64-bit BAR), an unimplemented BAR or a dead function.
[[nodiscard]] bool nvk_pci_read_bar(const IPciBus& bus, PciAddress function, uint8_t index, NvKeplerPciBar* out);
// Section 4: BAR0 at index 0, BAR1 the first memory BAR after it, BAR2 the first memory BAR after BAR1, each skipping the upper half of
// a 64-bit BAR before it.
[[nodiscard]] NvKeplerPciStatus nvk_pci_find_bars(const IPciBus& bus, PciAddress function, NvKeplerPciBars* out);

// Memory decoding and bus mastering on; `*previous` gets the command register as it was. False for a dead function or one that keeps
// either bit off (the command register is then put back).
[[nodiscard]] bool nvk_pci_enable(const IPciBus& bus, PciAddress function, uint16_t* previous);
// Puts the two bits nvk_pci_enable sets back as they were in `previous`; every other bit stays as it is now.
void nvk_pci_restore(const IPciBus& bus, PciAddress function, uint16_t previous);

struct NvKeplerPciSubsystemId {
  uint16_t vendor = 0, device = 0;
};
NvKeplerPciSubsystemId nvk_pci_subsystem(const IPciBus& bus, PciAddress function);

// The x86 MSI address of a core's interrupt-message (APIC) id: 0xfee00000 | id << 12. False above 255 (the 8-bit destination field)
// and on architectures that have no such address (they hand out no message lines either).
[[nodiscard]] bool nvk_msi_address(uint64_t apic_id, uint64_t* address);

}  // namespace hardware::nv_kepler
