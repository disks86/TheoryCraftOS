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
#include "Hardware/Iommu/DmaRemapping.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// ARM and RISC-V: a machine has several units, and a unit knows devices by numbers of its own ("stream ids", "device ids"). The ACPI tables "IORT" (ARM)
// and "RIMT" (RISC-V) say which unit the requests of a device go through, and under which number.
struct IommuRoute {
  uint32_t first = 0, last = 0;   // PCI requester ids (bus << 8 | device << 3 | function), both included
  uint32_t stream = 0;            // what the unit calls `first`; the others follow
  uint16_t segment = 0;           // PCI segment
  uint8_t unit = 0;               // index in what find_stream_units() gave
  bool pci = true;                // false: a device of the platform, for which only stream .. stream + (last - first) count

  uint32_t last_stream() const { return stream + (last - first); }
};

class IIommuTopologyVisitor {
 public:
  virtual void route(const IommuRoute& route) = 0;
  // Memory that the firmware shares with devices: they must go on reaching it. [base, base + bytes).
  // `registers`: not ordinary memory, but registers of something.
  virtual void reserved_memory(uint64_t base, uint64_t bytes, bool registers) = 0;

 protected:
  constexpr IIommuTopologyVisitor() = default;
  ~IIommuTopologyVisitor() = default;
};

// The units the two tables list, each once; either may be empty. SMMUv2 units, which this kernel can only turn off, come last. Returns how many were
// written to `out`.
[[nodiscard]] uint32_t find_stream_units(ConstByteView iort, ConstByteView rimt, ArrayView<DmaRemappingUnit> out);
// The routes to `units` (what find_stream_units() gave), and the reserved memory. Devices whose requests go through no unit of `units` are left out.
void visit_stream_tables(ConstByteView iort, ConstByteView rimt, ArrayView<const DmaRemappingUnit> units, IIommuTopologyVisitor& visitor);

// Where devices write their interrupt messages (the GIC's ITS and v2m frames, the interrupt files of the RISC-V harts), from the ACPI table "APIC": on these
// machines such a write goes through the IOMMU like any other. `visit(base, bytes)`.
class IDoorbellVisitor {
 public:
  virtual void doorbell(uint64_t base, uint64_t bytes) = 0;

 protected:
  constexpr IDoorbellVisitor() = default;
  ~IDoorbellVisitor() = default;
};
void visit_interrupt_doorbells(ConstByteView madt, IDoorbellVisitor& visitor);

}  // namespace hardware
