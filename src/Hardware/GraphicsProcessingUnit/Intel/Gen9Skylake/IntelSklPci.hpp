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

// The PCI function 0:2.0 of a Gen9 GPU (docs/Hardware/Intel/Gen9Skylake.md section 4, bring-up steps 1, 2 and 5):
//
//  - IntelSklConfigSpace: the configuration space as an IRegisterSpace (byte, word and dword reads; dword writes, and narrower writes
//    as a read-modify-write of their dword that writes zeros into the write-one-to-clear status word), so that IntelMemStolen reads the
//    GMCH control word (0x50) and the stolen base (0x5C) as on any other register space.
//  - read_memory_bar(): a memory BAR's base and size, sized the PCI way (decoding off, all-ones written, read back, restored). BAR 0
//    (GTTMMADR) must be a 64-bit memory BAR of 16 MiB; BAR 2 (GMADR, the aperture) may be absent.
//  - IntelSklPciFunction: step 1, memory decoding and bus mastering switched on (and read back), the command word restored on stop.
//  - The DMA mask of step 1: every buffer the GPU is given must lie below 2^39 (1.3). The kernel allocator has no mask, so the unit checks
//    each buffer (dma_reachable) and refuses one above.
//  - IntelSklMsi: step 5, the one MSI vector through PciMsi (PCI Local Bus 3.0 6.8.1), aimed at one core (x86: 0xFEE00000 | APIC id
//    << 12, data the vector).
#pragma once
#include <stdint.h>
#include "Hardware/Bus/Pci/IPciBus.hpp"
#include "Hardware/Bus/Pci/PciMsi.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklInterrupts.hpp"

namespace hardware::intel_skl {

namespace pci {
inline constexpr uint16_t kVendorDevice = 0x00, kCommand = 0x04, kRevisionClass = 0x08, kBar0 = 0x10;
inline constexpr uint16_t kCommandMemory = 1u << 1, kCommandBusMaster = 1u << 2, kCommandIo = 1u << 0;
inline constexpr uint16_t kVendorIntel = 0x8086;
inline constexpr uint8_t kBarMmio = 0, kBarAperture = 2;
inline constexpr uint64_t kConfigBytes = 256;
inline constexpr uint32_t kDmaAddressBits = 39;
}  // namespace pci

class IntelSklConfigSpace final : public driver::IRegisterSpace {
 public:
  IntelSklConfigSpace(const IPciBus& bus, PciAddress function) : bus_(&bus), function_(function) {}
  uint64_t read(uint64_t offset, uint8_t bytes) override;
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override;
  uint64_t length() const override { return pci::kConfigBytes; }

 private:
  const IPciBus* bus_;
  PciAddress function_;
};

struct IntelSklBar {
  uint64_t base = 0;
  uint64_t bytes = 0;
  bool is64 = false;
  bool prefetchable = false;
};

// Base and size of memory BAR `index` (0 to 5). False for an I/O BAR, an unimplemented or unassigned one, a 64-bit BAR in slot 5, or a
// function that reads all-ones. The BAR and the command word read back as they were before.
[[nodiscard]] bool read_memory_bar(const IPciBus& bus, PciAddress function, uint8_t index, IntelSklBar* out);

// The 39-bit DMA mask of section 4 step 1.
constexpr bool dma_reachable(uint64_t bus_address, uint64_t bytes) {
  constexpr uint64_t kLimit = 1ull << pci::kDmaAddressBits;
  return bytes <= kLimit && bus_address <= kLimit - bytes;
}

class IntelSklPciFunction {
 public:
  IntelSklPciFunction(const IPciBus& bus, PciAddress function) : bus_(bus), function_(function) {}
  ~IntelSklPciFunction() { restore(); }
  IntelSklPciFunction(const IntelSklPciFunction&) = delete;
  IntelSklPciFunction& operator=(const IntelSklPciFunction&) = delete;

  // Step 1: memory decoding and bus mastering on, read back. False (the command word restored) when the bits do not stick or the
  // function reads all-ones.
  [[nodiscard]] bool enable();
  // The command word as it was before enable(). Safe to call twice.
  void restore();
  bool enabled() const { return changed_; }
  uint16_t saved_command() const { return saved_; }

 private:
  const IPciBus& bus_;
  PciAddress function_;
  uint16_t saved_ = 0;
  bool changed_ = false;
};

// The x86 MSI address for an APIC id (the 8-bit physical destination form); false when it does not fit.
[[nodiscard]] bool msi_address(uint64_t apic_id, uint64_t* address);

class IntelSklMsi final : public IIntelSklMessageTarget {
 public:
  IntelSklMsi(const IPciBus& bus, PciAddress function, uint64_t destination) : msi_(bus), function_(function), destination_(destination) {}
  ~IntelSklMsi() { clear_message(); }
  IntelSklMsi(const IntelSklMsi&) = delete;
  IntelSklMsi& operator=(const IntelSklMsi&) = delete;

  // False when the destination has no message address, the vector does not fit the data word or the function has no usable MSI.
  [[nodiscard]] bool program_message(uint32_t vector) override;
  void clear_message() override { msi_.disable(); }
  bool enabled() const { return msi_.enabled(); }

 private:
  PciMsi msi_;
  PciAddress function_;
  uint64_t destination_;
};

}  // namespace hardware::intel_skl
