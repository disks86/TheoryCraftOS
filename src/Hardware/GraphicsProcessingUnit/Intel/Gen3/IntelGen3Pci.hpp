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

// PCI configuration spaces of the devices section 6 reaches ("configuration-space access": the host bridge 0:0.0, its function 1 on 85x,
// and the graphics device 0:2.0), as driver::IRegisterSpace so that the unit's logic is written against one interface and a test can put
// a register model in its place. Also the size of a memory BAR (4.1: the aperture size is the size of GMADR on Gen3), which IPciBus does
// not report.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::intel_gen3 {

// The 256-byte configuration space of one function through IPciBus's 32-bit accesses: a narrower read takes its bytes from the dword,
// a narrower write is a read-modify-write of the dword. Serialized by the owner (a space is not synchronized: RegisterSpace.hpp).
class IntelGen3PciConfig final : public driver::IRegisterSpace {
 public:
  IntelGen3PciConfig() = default;
  IntelGen3PciConfig(const IPciBus& bus, PciAddress address) : bus_(&bus), address_(address) {}
  bool valid() const { return bus_ != nullptr; }

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 256; }

 private:
  const IPciBus* bus_ = nullptr;
  PciAddress address_{};
};

inline constexpr uint32_t kPciCommand = 0x04;
inline constexpr uint16_t kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;
constexpr uint32_t pci_bar_offset(uint8_t index) { return 0x10 + 4u * index; }

// The size of memory BAR `index` of `config` (a 32-bit or 64-bit memory BAR): memory decoding is switched off, all-ones written, the
// size read from the bits that stuck, the BAR and the command register restored. False for an I/O BAR, an index out of range, an
// unimplemented BAR (reads 0 after the all-ones write) or a device that does not answer.
[[nodiscard]] bool pci_memory_bar_size(driver::IRegisterSpace& config, uint8_t index, uint64_t* bytes);

}  // namespace hardware::intel_gen3
