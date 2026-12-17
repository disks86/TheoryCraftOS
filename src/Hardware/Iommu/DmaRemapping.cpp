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

#include "Hardware/Iommu/DmaRemapping.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware {

namespace {
constexpr uint64_t kTableHeaderBytes = 48;   // both tables: the ACPI header (36), then 12 bytes of their own before the first block

// AMD-Vi (AMD I/O Virtualization Technology specification, 3.4 and 5.2.2).
constexpr uint64_t kAmdControl = 0x18;
constexpr uint32_t kAmdEnable = 1u << 0;

// VT-d (Intel Virtualization Technology for Directed I/O, 10.4 and 8.3).
constexpr uint64_t kVtdGlobalCommand = 0x18, kVtdGlobalStatus = 0x1C, kVtdProtectedMemory = 0x64;
constexpr uint32_t kVtdTranslation = 1u << 31;
constexpr uint32_t kVtdOneShot = 0x96FFFFFF;       // the status without the bits of commands that act once (as the specification says to write it back)
constexpr uint32_t kVtdProtectedEnable = 1u << 31, kVtdProtectedStatus = 1u << 0;

constexpr uint32_t kAttempts = 1000000;            // (a read of a register takes about a microsecond)

uint32_t add(ArrayView<DmaRemappingUnit> out, uint32_t count, DmaRemappingUnit::Kind kind, uint64_t base) {
  if (base == 0 || count >= out.size()) return count;
  for (uint32_t i = 0; i < count; ++i)
    if (out[i].base == base) return count;         // (IVRS describes one unit in up to three blocks, of types 10h, 11h and 40h)
  out[count] = DmaRemappingUnit{kind, base};
  return count + 1;
}

// Calls `visit(type, block)` for the blocks of a table, whose lengths are checked: it ends at the first that does not fit.
template <class Visit>
void for_each_block(ConstByteView table, uint64_t type_bytes, Visit visit) {
  if (table.size() < kTableHeaderBytes) return;
  ConstByteView rest = table.dropped(kTableHeaderBytes);
  while (rest.size() >= 4) {
    ByteReader head(rest);
    uint32_t type;
    if (type_bytes == 2) {
      type = head.le16();
    } else {
      type = head.u8();
      (void)head.u8();   // flags
    }
    const uint64_t length = head.le16();
    if (length < 4 || length > rest.size()) [[unlikely]] return;
    visit(type, rest.first(length));
    rest = rest.dropped(length);
  }
}
}  // namespace

uint32_t find_dma_remapping_units(ConstByteView ivrs, ConstByteView dmar, ArrayView<DmaRemappingUnit> out) {
  uint32_t count = 0;
  for_each_block(ivrs, 1, [&](uint32_t type, ConstByteView block) {
    if ((type == 0x10 || type == 0x11 || type == 0x40) && block.size() >= 16)   // I/O virtualization hardware definition
      count = add(out, count, DmaRemappingUnit::Kind::AmdVi, ByteReader(block.dropped(8)).le64());
  });
  for_each_block(dmar, 2, [&](uint32_t type, ConstByteView block) {
    if (type == 0 && block.size() >= 16)   // DMA remapping hardware unit definition
      count = add(out, count, DmaRemappingUnit::Kind::VtD, ByteReader(block.dropped(8)).le64());
  });
  return count;
}

bool dma_remapping_on(DmaRemappingUnit::Kind kind, const MmioRegion& registers) {
  if (kind == DmaRemappingUnit::Kind::AmdVi) return registers.read32(kAmdControl) & kAmdEnable;
  return (registers.read32(kVtdGlobalStatus) & kVtdTranslation) || (registers.read32(kVtdProtectedMemory) & kVtdProtectedEnable);
}

DmaRemappingOutcome turn_off_dma_remapping(DmaRemappingUnit::Kind kind, const MmioRegion& registers) {
  if (kind == DmaRemappingUnit::Kind::AmdVi) {
    if (!(registers.read32(kAmdControl) & kAmdEnable)) return DmaRemappingOutcome::WasOff;
    registers.clear_bits32(kAmdControl, kAmdEnable);
    return registers.wait32(kAmdControl, kAmdEnable, 0, kAttempts) ? DmaRemappingOutcome::TurnedOff : DmaRemappingOutcome::Stuck;
  }
  DmaRemappingOutcome outcome = DmaRemappingOutcome::WasOff;
  const uint32_t status = registers.read32(kVtdGlobalStatus);
  if (status & kVtdTranslation) {
    registers.write32(kVtdGlobalCommand, status & kVtdOneShot & ~kVtdTranslation);
    if (!registers.wait32(kVtdGlobalStatus, kVtdTranslation, 0, kAttempts)) [[unlikely]] return DmaRemappingOutcome::Stuck;
    outcome = DmaRemappingOutcome::TurnedOff;
  }
  if (registers.read32(kVtdProtectedMemory) & kVtdProtectedEnable) {
    registers.clear_bits32(kVtdProtectedMemory, kVtdProtectedEnable);
    if (!registers.wait32(kVtdProtectedMemory, kVtdProtectedStatus, 0, kAttempts)) [[unlikely]] return DmaRemappingOutcome::Stuck;
    outcome = DmaRemappingOutcome::TurnedOff;
  }
  return outcome;
}

}  // namespace hardware
