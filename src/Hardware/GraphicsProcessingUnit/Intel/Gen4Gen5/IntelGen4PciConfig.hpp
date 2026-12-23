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

// The PCI configuration spaces docs/Hardware/Intel/Gen4Gen5.md section 4 reads (the host bridge 00:00.0 and the graphics device 00:02.0)
// as register spaces, so that the MemoryAndSubmission library (stolen memory, the reset byte 0xC0, IFPADDR) and this unit's own code
// take them the same way in the kernel and in a host test.
//
// The bus offers 32-bit configuration cycles only (IPciBus). Narrower reads take their bytes out of the dword. Narrower writes read the
// dword, replace their bytes and write it back. That is correct for the registers this unit writes narrowly (GDRST 0xC0, whose other three
// bytes this document does not define, and the 16-bit command register, whose upper half is the status register: its write-one-to-clear
// bits are written as 0, as the PCI specification asks). A 64-bit access is two dword cycles, low first.
//
// Also here: the BAR size probe of section 4 ("write all ones, read back") with memory decoding off while it runs, and the aperture size
// from MSAC.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::intel_gen4 {

class IntelGen4PciConfigSpace final : public driver::IRegisterSpace {
 public:
  static constexpr uint64_t kBytes = 256;   // conventional configuration space (everything this document names lies below 0x100)
  static constexpr uint32_t kCommand = 0x04;

  IntelGen4PciConfigSpace(const IPciBus& bus, PciAddress function) : bus_(bus), function_(function) {}

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return kBytes; }

  PciAddress function() const { return function_; }

 private:
  [[nodiscard]] bool valid(uint64_t offset, uint8_t bytes) const;

  const IPciBus& bus_;
  PciAddress function_;
};

// PCI command register bits (memory decode, bus master).
inline constexpr uint16_t kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;

struct PciMemoryBar {
  uint64_t base = 0;     // as the firmware assigned it (flag bits removed)
  uint64_t bytes = 0;    // decoded size
  bool is64 = false;
  bool prefetchable = false;
};

// Sizes the memory BAR whose register is at `bar_offset` (0x10, 0x18, ...) the way section 4 asks: memory decoding off, all ones written
// (both dwords of a 64-bit BAR), the size from the bits that stay 0, the BAR and the command register put back. False for an I/O BAR, a
// BAR that decodes nothing, or a device that answers all-ones.
[[nodiscard]] bool probe_memory_bar(driver::IRegisterSpace& config, uint32_t bar_offset, PciMemoryBar* out);

}  // namespace hardware::intel_gen4
