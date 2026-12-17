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

#pragma once
#include <stdint.h>
#include "Hardware/Mmio.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// How many reads of a register to wait for an answer of a unit: a read takes about a microsecond. (In host tests it takes a nanosecond, and the unit is a
// thread that has to get its turn first: tests/run_host_tests.sh says more.)
#ifndef TCOS_IOMMU_ATTEMPTS
#define TCOS_IOMMU_ATTEMPTS 1000000
#endif
inline constexpr uint32_t kDmaRemappingAttempts = TCOS_IOMMU_ATTEMPTS;

// What the ACPI tables say about the units that decide which memory a device may reach (AMD-Vi and VT-d here, the ARM and RISC-V ones in
// IommuTopology.hpp), and turning a unit off. A firmware may leave a unit translating, to protect itself from devices during the start ("pre-boot DMA
// protection"), and its interrupt remapping on: both have to be taken over (DmaProtection) or switched off before a driver of ours gets data or interrupts
// from a device.
struct DmaRemappingUnit {
  enum class Kind : uint8_t { AmdVi, VtD, SmmuV3, SmmuV2, RiscV };
  Kind kind = Kind::AmdVi;
  uint8_t flags = 0;       // AMD-Vi: the flags of its IVHD block; SMMUv3: kCoherentWalks, kOnePage
  uint16_t segment = 0;    // the PCI segment of its devices (AMD-Vi, VT-d), or the one it is in itself (`in_pci`)
  uint64_t base = 0;       // of its registers; 0 for `in_pci`: the function's first memory BAR says it
  uint32_t node = 0;       // ARM, RISC-V: where its node is in the table, which the routes refer to
  uint16_t function = 0;   // `in_pci`: its requester id
  bool in_pci = false;     // RISC-V: the unit is a PCI function

  static constexpr uint8_t kCoherentWalks = 1;   // the firmware says that its walks look into the CPU's caches, whatever the unit says
  static constexpr uint8_t kOnePage = 2;         // every register is in the first 64 KiB
};

constexpr uint32_t kMaxDmaRemappingUnits = 64;   // (large ARM servers have one for every few PCI Express ports)
constexpr uint64_t kDmaRemappingRegisterBytes = 0x1000;   // the part used here

enum class DmaRemappingOutcome : uint8_t { WasOff, TurnedOff, Stuck };

// The units that the ACPI tables "IVRS" (AMD) and "DMAR" (Intel) list, each once; either table may be empty. Returns how many were written to `out`.
[[nodiscard]] uint32_t find_dma_remapping_units(ConstByteView ivrs, ConstByteView dmar, ArrayView<DmaRemappingUnit> out);

// Whether the unit stands between devices and memory right now: it translates, protects memory ranges (VT-d) or stops every request.
bool dma_remapping_on(DmaRemappingUnit::Kind kind, const MmioRegion& registers);

// Device numbers are PCI requester ids: bus << 8 | device << 3 | function. Ranges include both ends.
class IDmaRemappingVisitor {
 public:
  // Memory the firmware (its system management mode, a graphics engine) shares with devices: they must go on reaching it. [base, base + bytes).
  virtual void reserved_memory(uint16_t segment, uint64_t base, uint64_t bytes) = 0;
  // AMD-Vi: which special messages the devices may send, as the "data setting" byte of an IVHD device entry.
  virtual void device_settings(uint16_t segment, uint16_t first, uint16_t last, uint8_t settings) = 0;
  // AMD-Vi: the requests of these devices carry the id `alias`.
  virtual void device_alias(uint16_t segment, uint16_t first, uint16_t last, uint16_t alias) = 0;

 protected:
  constexpr IDmaRemappingVisitor() = default;
  ~IDmaRemappingVisitor() = default;
};
void visit_dma_remapping_tables(ConstByteView ivrs, ConstByteView dmar, IDmaRemappingVisitor& visitor);

// Ends a unit's translation, and the protected memory ranges of VT-d: every request passes then, also where the unit stopped them all (an SMMU that
// aborts, a RISC-V unit that is "off"). `registers` is its window, at least kDmaRemappingRegisterBytes long.
[[nodiscard]] DmaRemappingOutcome turn_off_dma_remapping(DmaRemappingUnit::Kind kind, const MmioRegion& registers);

// VT-d with interrupt remapping left on: lets ordinary interrupt messages (what PciMsi writes) through, or ends the remapping where the unit's x2APIC
// mode rules them out. WasOff when nothing was in the way. (AMD-Vi remaps interrupts per device table entry, so it ends with the firmware's table.)
[[nodiscard]] DmaRemappingOutcome let_interrupt_messages_pass(DmaRemappingUnit::Kind kind, const MmioRegion& registers);

}  // namespace hardware
