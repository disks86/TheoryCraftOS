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

// The PCI function of a Gen11 GPU (docs/Hardware/Intel/Gen11IceLake.md 4 and 7.1 step 1): its configuration space as an IRegisterSpace
// (so that the memory probe and the tests use one interface), the size of a memory BAR, memory decoding and bus mastering, and the one
// MSI vector of 14.1 (MSI-X is not offered).
//
// The MSI message (x86-64): address 0xFEE00000 | destination APIC id << 12 (the 8-bit physical destination form), data = the vector.
// A destination above 255 cannot be written in that form: the unit then polls.
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::intel_icl {

inline constexpr uint32_t kPciVendorDevice = 0x00;
inline constexpr uint32_t kPciCommand = 0x04;
inline constexpr uint32_t kPciRevisionClass = 0x08;
inline constexpr uint16_t kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;
constexpr uint32_t pci_bar_offset(uint8_t index) { return 0x10 + 4u * index; }
inline constexpr uint8_t kBarMmio = 0;       // GTTMMADR (4)
inline constexpr uint8_t kBarAperture = 2;   // GMADR (4)

// The 256-byte configuration space of the function through IPciBus's 32-bit accesses: a narrower read takes its bytes from the dword,
// a narrower write is a read-modify-write of the dword (the status register, the upper half of dword 1, is written as 0 then: its bits
// are cleared by writing ones). Not synchronized (the owner serializes, RegisterSpace.hpp).
class IntelIclPciConfig final : public driver::IRegisterSpace {
 public:
  IntelIclPciConfig() = default;
  IntelIclPciConfig(const IPciBus& bus, PciAddress address) : bus_(&bus), address_(address) {}
  bool valid() const { return bus_ != nullptr; }

  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 256; }

 private:
  const IPciBus* bus_ = nullptr;
  PciAddress address_{};
};

// The size of memory BAR `index` (32 or 64 bits): decoding off, all-ones written, the size read from the bits that stuck, the BAR and the
// command register restored. False for an I/O BAR, an index past 5 (or 4 for a 64-bit BAR), an unimplemented BAR or a dead function.
[[nodiscard]] bool pci_memory_bar_size(driver::IRegisterSpace& config, uint8_t index, uint64_t* bytes);

// The base of memory BAR `index` (the address bits of one or two BAR registers). False for an I/O or unimplemented BAR.
[[nodiscard]] bool pci_memory_bar_base(driver::IRegisterSpace& config, uint8_t index, uint64_t* base);

// 7.1 step 1: memory decoding and bus mastering on; `*previous` gets the command register as it was (to restore at stop).
[[nodiscard]] bool pci_enable_device(driver::IRegisterSpace& config, uint16_t* previous);
void pci_restore_command(driver::IRegisterSpace& config, uint16_t previous);

// Where the unit's interrupt message goes. The instance uses IntelIclMsi; tests may use a recorder.
class IIclMessageTarget {
 public:
  // Programs the message for `vector` and enables MSI. False: no usable MSI capability (the unit polls).
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  virtual void clear_message() = 0;

 protected:
  constexpr IIclMessageTarget() = default;
  ~IIclMessageTarget() = default;
};

// The x86 message address for an APIC id; false when it does not fit the 8-bit destination field.
[[nodiscard]] bool msi_address(uint64_t apic_id, uint64_t* address);

// The function's MSI capability through PciMsi (PCI Local Bus 3.0 6.8.1), the message aimed at core `destination` (its hardware id).
class IntelIclMsi final : public IIclMessageTarget {
 public:
  IntelIclMsi(const IPciBus& bus, PciAddress function, uint64_t destination) : msi_(bus), function_(function), destination_(destination) {}
  ~IntelIclMsi() { clear_message(); }
  IntelIclMsi(const IntelIclMsi&) = delete;
  IntelIclMsi& operator=(const IntelIclMsi&) = delete;

  [[nodiscard]] bool program_message(uint32_t vector) override;
  void clear_message() override { msi_.disable(); }
  bool enabled() const { return msi_.enabled(); }

 private:
  PciMsi msi_;
  PciAddress function_;
  uint64_t destination_;
};

}  // namespace hardware::intel_icl
