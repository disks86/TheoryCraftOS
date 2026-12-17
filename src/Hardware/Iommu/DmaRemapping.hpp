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

// The units that decide which memory a device may reach (AMD-Vi, VT-d). A firmware may leave them translating, to protect itself from devices during the
// start ("pre-boot DMA protection"): then only the memory its own drivers asked for is reachable, and every driver of ours fails in the same way (the
// device takes its commands, and none of its data ever arrives). The kernel gives devices physical addresses, so translation has to be off.
struct DmaRemappingUnit {
  enum class Kind : uint8_t { AmdVi, VtD };
  Kind kind = Kind::AmdVi;
  uint64_t base = 0;   // of its registers
};

constexpr uint32_t kMaxDmaRemappingUnits = 16;
constexpr uint64_t kDmaRemappingRegisterBytes = 0x1000;   // the part used here

enum class DmaRemappingOutcome : uint8_t { WasOff, TurnedOff, Stuck };

// The units that the ACPI tables "IVRS" (AMD) and "DMAR" (Intel) list, each once; either table may be empty. Returns how many were written to `out`.
[[nodiscard]] uint32_t find_dma_remapping_units(ConstByteView ivrs, ConstByteView dmar, ArrayView<DmaRemappingUnit> out);

// Whether the unit translates, or protects memory ranges (VT-d), right now.
bool dma_remapping_on(DmaRemappingUnit::Kind kind, const MmioRegion& registers);

// Ends a unit's translation, and the protected memory ranges of VT-d. `registers` is its window, at least kDmaRemappingRegisterBytes long.
[[nodiscard]] DmaRemappingOutcome turn_off_dma_remapping(DmaRemappingUnit::Kind kind, const MmioRegion& registers);

}  // namespace hardware
