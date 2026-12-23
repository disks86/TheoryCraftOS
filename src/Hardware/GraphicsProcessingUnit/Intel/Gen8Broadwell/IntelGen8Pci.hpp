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

// The PCI function of a Gen8 GPU (docs/Hardware/Intel/Gen8Broadwell.md 4.1, 4.2 and section 7 step 1):
//
//  - IntelGen8PciConfig: the 256-byte configuration space as an IRegisterSpace over IPciBus's dword accesses (the stolen-memory probe
//    reads GMCH control at 0x50 and BDSM at 0x5c through it);
//  - the memory BARs: BAR 0 (GTTMMADR, 16 MiB: registers below 8 MiB, the GGTT entries above) and BAR 2 (GMADR, the aperture), their
//    bases and sizes;
//  - memory decoding and bus mastering on (and the command register's two bits given back at stop);
//  - the one interrupt of 4.2 as MSI (the vector from allocate_message_line(), the x86 message address of the destination core);
//    without an MSI capability or a usable destination the unit polls (INTx is not delivered to units on x86-64).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"

namespace hardware::intel_gen8 {

inline constexpr uint32_t kPciVendorDevice = 0x00;
inline constexpr uint32_t kPciCommand = 0x04;
inline constexpr uint32_t kPciRevision = 0x08;
inline constexpr uint16_t kPciCommandIo = 1u << 0, kPciCommandMemory = 1u << 1, kPciCommandBusMaster = 1u << 2;
inline constexpr uint8_t kBarRegisters = 0;   // GTTMMADR
inline constexpr uint8_t kBarAperture = 2;    // GMADR
constexpr uint32_t gen8_bar_offset(uint8_t index) { return 0x10 + 4u * index; }

class IntelGen8PciConfig final : public driver::IRegisterSpace {
 public:
  IntelGen8PciConfig() = default;
  IntelGen8PciConfig(const IPciBus& bus, PciAddress address) : bus_(&bus), address_(address) {}
  bool valid() const { return bus_ != nullptr; }

  // 1, 2 or 4 bytes, naturally aligned, inside the 256 bytes: a narrower read takes its bytes from the dword; a narrower write is a
  // read-modify-write of the dword in which the status register (the upper half of dword 1, write-one-to-clear) is written as 0.
  // Anything else reads all-ones and writes nothing.
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return 256; }

 private:
  const IPciBus* bus_ = nullptr;
  PciAddress address_{};
};

struct Gen8Bar {
  uint64_t base = 0;
  uint64_t bytes = 0;
  bool prefetchable = false;
};

// Base and size of memory BAR `index` (32 or 64 bits): decoding off while all-ones is written, the size from the bits that stuck, the BAR
// and the command register restored. False for an I/O BAR, an index past 5 (4 for a 64-bit BAR), an unassigned or unimplemented BAR, or
// a function that does not answer.
[[nodiscard]] bool gen8_probe_bar(driver::IRegisterSpace& config, uint8_t index, Gen8Bar* out);

// Memory decoding and bus mastering on; `*previous` gets the command register as it was. False if the function does not answer or the
// bits do not stick.
[[nodiscard]] bool gen8_enable_function(driver::IRegisterSpace& config, uint16_t* previous);
// Gives back the two bits gen8_enable_function() set (the rest, INTx disable included, belongs to whoever changed it since).
void gen8_restore_function(driver::IRegisterSpace& config, uint16_t previous);

// The x86 MSI address of a core's hardware (APIC) id: 0xFEE00000 | id << 12. False above 255 (the 8-bit destination form).
[[nodiscard]] bool gen8_msi_address(uint64_t apic_id, uint64_t* address);

// The function's MSI capability (PciMsi) with one vector aimed at one core.
class IntelGen8Msi {
 public:
  IntelGen8Msi(const IPciBus& bus, PciAddress function) : msi_(bus), function_(function) {}
  IntelGen8Msi(const IntelGen8Msi&) = delete;
  IntelGen8Msi& operator=(const IntelGen8Msi&) = delete;

  // False (nothing enabled) without an MSI capability, for a vector above 255 or a destination that does not fit.
  [[nodiscard]] bool enable(uint32_t vector, uint64_t destination_apic_id);
  void disable() { msi_.disable(); }
  bool enabled() const { return msi_.enabled(); }

 private:
  PciMsi msi_;
  PciAddress function_;
};

}  // namespace hardware::intel_gen8
