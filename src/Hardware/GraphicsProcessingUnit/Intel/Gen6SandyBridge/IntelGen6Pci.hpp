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

// The PCI side of the Sandy Bridge graphics function (docs/Hardware/Intel/Gen6SandyBridge.md sections 4 and 7.1):
//
//  - IntelGen6PciConfig: the configuration space as an IRegisterSpace (what IntelMemStolen reads GMCH control and BSM through), over
//    the bus's dword accesses: narrower reads take their bytes from the dword, narrower writes merge into it (read-modify-write);
//  - pci_bar_size(): BAR sizing as section 4 asks for BAR 2 ("never assume a value"): memory decoding off, ones written to the BAR (both
//    dwords of a 64-bit BAR), the size from the bits that stay 0, the BAR and the command register put back;
//  - the x86 MSI message (one vector, section 4 "Interrupt").
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::intel_gen6 {

inline constexpr uint16_t kPciVendorDevice = 0x00;
inline constexpr uint16_t kPciCommand = 0x04;
inline constexpr uint16_t kPciRevisionClass = 0x08;   // bits 7:0 revision, 15:8 programming interface, 23:16 subclass, 31:24 class
inline constexpr uint16_t kPciBar0 = 0x10;
inline constexpr uint16_t kPciBar2 = 0x18;
inline constexpr uint16_t kPciCommandMemory = 1u << 1;
inline constexpr uint16_t kPciCommandBusMaster = 1u << 2;
inline constexpr uint16_t kPciCommandIntxDisable = 1u << 10;
inline constexpr uint64_t kMsiBase = 0xFEE00000ull;   // x86: 0xFEE00000 | destination APIC ID << 12
inline constexpr uint64_t kMsiMaxDestination = 0xFF;

class IntelGen6PciConfig final : public driver::IRegisterSpace {
 public:
  static constexpr uint64_t kBytes = 256;

  IntelGen6PciConfig() = default;
  IntelGen6PciConfig(const IPciBus& bus, PciAddress function) : bus_(&bus), function_(function) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return bus_ ? kBytes : 0; }

  bool valid() const { return bus_ != nullptr; }
  PciAddress function() const { return function_; }

 private:
  const IPciBus* bus_ = nullptr;
  PciAddress function_{};
};

struct PciBar {
  bool memory = false, is64 = false, prefetchable = false;
  uint64_t base = 0;
  uint64_t bytes = 0;
};
// Sizes the memory BAR at `offset` (0x10 to 0x24). False for an I/O BAR, an unimplemented one, a 64-bit BAR in the last slot, or a size
// that is not a power of two. Decoding is switched off while the BAR holds ones; the command register and the BAR are restored.
[[nodiscard]] bool pci_bar_size(IntelGen6PciConfig& config, uint16_t offset, PciBar* out);

// The x86 MSI address for a destination APIC ID. False above 0xFF.
[[nodiscard]] bool msi_address(uint64_t apic_id, uint64_t* address);

}  // namespace hardware::intel_gen6
