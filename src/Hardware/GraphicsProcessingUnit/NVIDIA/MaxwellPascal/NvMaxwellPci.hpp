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

// The PCI side of a Maxwell / Pascal function (docs/Hardware/Nvidia/MaxwellPascal.md section 4): BAR0 (16 MiB of registers), BAR1 (the VRAM
// aperture) and the instance aperture (BAR2, which the PCI numbering calls BAR3 when BAR1 is 64-bit), with their sizes; memory decoding and
// bus mastering on and back; the subsystem IDs that name the product (PciIds companion); the x86 MSI message address.
//
// Configuration space is reached through IPciBus's dword accesses. The command register shares its dword with the status register, whose
// bits clear when written with one: every write of the command dword writes zeros there.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"

namespace hardware::nv_maxwell {

inline constexpr uint16_t kNvMaxwellPciVendor = 0x10de;
inline constexpr uint8_t kNvMaxwellPciClassDisplay = 0x03;
inline constexpr uint64_t kNvMaxwellBar0Bytes = 16ull << 20;   // section 4
inline constexpr uint16_t kNvMaxwellPciCommand = 0x04, kNvMaxwellPciSubsystem = 0x2c;
inline constexpr uint16_t kNvMaxwellPciCommandMemory = 1u << 1, kNvMaxwellPciCommandBusMaster = 1u << 2;

struct NvMaxwellPciBar {
  uint8_t index = 0;          // the BAR register it starts in
  bool wide = false;          // 64-bit: index + 1 holds the upper half
  bool prefetchable = false;
  uint64_t base = 0;          // the bus address the firmware assigned
  uint64_t bytes = 0;         // a power of two
};

struct NvMaxwellPciBars {
  NvMaxwellPciBar bar0, bar1, bar2;
  bool has_bar2 = false;      // section 4: every dGPU of the unit has one; GM20B / GP10B are not PCI functions
};

enum class NvMaxwellPciStatus : uint8_t {
  Ok,
  NoDevice,    // configuration space reads all-ones
  NotNvidia,   // another vendor
  BadBar0,     // missing, I/O, unassigned or smaller than 16 MiB
  BadBar1,     // no assigned memory BAR after BAR0
  BadBar2,     // no assigned memory BAR after BAR1
};
const char* nvmaxwell_pci_status_name(NvMaxwellPciStatus status);

// Memory BAR `index`: its register and its size (memory decoding off while all-ones is written; register and command put back). False for
// an I/O BAR, an index past 5 (past 4 for a 64-bit BAR), an unimplemented or unassigned BAR, or a dead function.
[[nodiscard]] bool nvmaxwell_pci_read_bar(const IPciBus& bus, PciAddress function, uint8_t index, NvMaxwellPciBar* out);
// BAR0 at index 0, BAR1 the first memory BAR after it, BAR2 the first memory BAR after BAR1 (each skipping the upper half of a 64-bit BAR).
[[nodiscard]] NvMaxwellPciStatus nvmaxwell_pci_find_bars(const IPciBus& bus, PciAddress function, NvMaxwellPciBars* out);

// Memory decoding and bus mastering on; `*previous` gets the command register as it was. False for a dead function or one that keeps either
// bit off (the register is then put back).
[[nodiscard]] bool nvmaxwell_pci_enable(const IPciBus& bus, PciAddress function, uint16_t* previous);
// Puts the two bits nvmaxwell_pci_enable sets back as they were in `previous`; the other bits stay as they are now.
void nvmaxwell_pci_restore(const IPciBus& bus, PciAddress function, uint16_t previous);

struct NvMaxwellPciSubsystem {
  uint16_t vendor = 0, device = 0;
};
NvMaxwellPciSubsystem nvmaxwell_pci_subsystem(const IPciBus& bus, PciAddress function);

// The x86 MSI address of a core's interrupt-message id: 0xfee00000 | id << 12. False above 255 (the 8-bit destination field).
[[nodiscard]] bool nvmaxwell_msi_address(uint64_t apic_id, uint64_t* address);

}  // namespace hardware::nv_maxwell
