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
constexpr uint64_t kVtdInterruptTable = 0xB8;
constexpr uint32_t kVtdTranslation = 1u << 31, kVtdInterruptRemapping = 1u << 25, kVtdCompatibleMessages = 1u << 23;
constexpr uint32_t kVtdExtendedInterrupts = 1u << 11;   // (of the interrupt table's address register: x2APIC mode)
constexpr uint32_t kVtdOneShot = 0x96FFFFFF;       // the status without the bits of commands that act once (as the specification says to write it back)
constexpr uint32_t kVtdProtectedEnable = 1u << 31, kVtdProtectedStatus = 1u << 0;

// SMMUv3 (ARM IHI 0070, 6.3), SMMUv2 (ARM IHI 0062, 10.6.1).
constexpr uint64_t kSmmuControl = 0x20, kSmmuControlDone = 0x24, kSmmuBypass = 0x44;
constexpr uint32_t kSmmuEnable = 1u << 0, kSmmuBypassUpdate = 1u << 31, kSmmuBypassAbort = 1u << 20;
constexpr uint64_t kOldSmmuControl = 0x00;
constexpr uint32_t kOldSmmuClientsBypass = 1u << 0;
// RISC-V IOMMU (specification 1.0, 5.5): mode 0 stops everything, 1 passes everything, the others translate.
constexpr uint64_t kRiscvDirectory = 0x10;
constexpr uint32_t kRiscvMode = 0xF, kRiscvBare = 1, kRiscvBusy = 1u << 4;

constexpr uint32_t kAttempts = kDmaRemappingAttempts;

uint32_t add(ArrayView<DmaRemappingUnit> out, uint32_t count, DmaRemappingUnit::Kind kind, uint8_t flags, uint16_t segment, uint64_t base) {
  if (base == 0 || count >= out.size()) return count;
  for (uint32_t i = 0; i < count; ++i)
    if (out[i].base == base) return count;         // (IVRS describes one unit in up to three blocks, of types 10h, 11h and 40h)
  out[count] = DmaRemappingUnit{kind, flags, segment, base, 0, 0, false};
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
bool is_ivhd(uint32_t type) { return type == 0x10 || type == 0x11 || type == 0x40; }   // I/O virtualization hardware definition

// The device entries of an IVHD block (AMD I/O Virtualization Technology specification, 5.2.2.1).
void visit_ivhd_devices(uint16_t segment, ConstByteView entries, IDmaRemappingVisitor& visitor) {
  constexpr uint32_t kAll = 1, kSelect = 2, kRangeStart = 3, kRangeEnd = 4, kAliasSelect = 0x42, kAliasRange = 0x43, kExtendedSelect = 0x46,
                     kExtendedRange = 0x47, kSpecial = 0x48, kAcpiDevice = 0xF0;
  bool open = false, aliased = false;
  uint16_t first = 0, alias = 0;
  uint8_t settings = 0;
  while (entries.size() >= 4) {
    const uint32_t type = entries[0];
    uint64_t length = type < 0x40 ? 4 : type < 0x80 ? 8 : type < 0xC0 ? 16 : 32;
    if (type == kAcpiDevice) {
      if (entries.size() < 22) [[unlikely]] return;
      length = 22 + uint64_t{entries[21]};
    }
    if (length > entries.size()) [[unlikely]] return;
    const uint16_t device = ByteReader(entries.dropped(1)).le16();
    const uint16_t other = length >= 8 ? ByteReader(entries.dropped(5)).le16() : uint16_t{0};
    const uint8_t data = entries[3];
    switch (type) {
      case kAll: visitor.device_settings(segment, 0, 0xFFFF, data); break;
      case kAliasSelect: visitor.device_alias(segment, device, device, other); [[fallthrough]];
      case kSelect:
      case kExtendedSelect:
      case kAcpiDevice: visitor.device_settings(segment, device, device, data); break;
      case kSpecial: visitor.device_settings(segment, other, other, data); break;   // (an I/O APIC or HPET, and the id it uses)
      case kRangeStart:
      case kAliasRange:
      case kExtendedRange: open = true, aliased = type == kAliasRange, first = device, alias = other, settings = data; break;
      case kRangeEnd:
        if (open && device >= first) {
          visitor.device_settings(segment, first, device, settings);
          if (aliased) visitor.device_alias(segment, first, device, alias);
        }
        open = false;
        break;
      default: break;
    }
    entries = entries.dropped(length);
  }
}
}  // namespace

uint32_t find_dma_remapping_units(ConstByteView ivrs, ConstByteView dmar, ArrayView<DmaRemappingUnit> out) {
  uint32_t count = 0;
  for_each_block(ivrs, 1, [&](uint32_t type, ConstByteView block) {
    if (!is_ivhd(type) || block.size() < 24) return;
    ByteReader r(block.dropped(8));
    const uint64_t base = r.le64();
    count = add(out, count, DmaRemappingUnit::Kind::AmdVi, block[1], r.le16(), base);
  });
  for_each_block(dmar, 2, [&](uint32_t type, ConstByteView block) {
    if (type != 0 || block.size() < 16) return;   // DMA remapping hardware unit definition
    ByteReader r(block.dropped(6));
    const uint16_t segment = r.le16();
    count = add(out, count, DmaRemappingUnit::Kind::VtD, 0, segment, r.le64());
  });
  return count;
}

bool dma_remapping_on(DmaRemappingUnit::Kind kind, const MmioRegion& registers) {
  switch (kind) {
    case DmaRemappingUnit::Kind::AmdVi: return registers.read32(kAmdControl) & kAmdEnable;
    case DmaRemappingUnit::Kind::SmmuV3: return (registers.read32(kSmmuControl) & kSmmuEnable) || (registers.read32(kSmmuBypass) & kSmmuBypassAbort);
    case DmaRemappingUnit::Kind::SmmuV2: return !(registers.read32(kOldSmmuControl) & kOldSmmuClientsBypass);
    case DmaRemappingUnit::Kind::RiscV: return (registers.read32(kRiscvDirectory) & kRiscvMode) != kRiscvBare;
    case DmaRemappingUnit::Kind::VtD: break;
  }
  return (registers.read32(kVtdGlobalStatus) & kVtdTranslation) || (registers.read32(kVtdProtectedMemory) & kVtdProtectedEnable);
}

void visit_dma_remapping_tables(ConstByteView ivrs, ConstByteView dmar, IDmaRemappingVisitor& visitor) {
  for_each_block(ivrs, 1, [&](uint32_t type, ConstByteView block) {
    if (is_ivhd(type) && block.size() >= 24) {
      const uint16_t segment = ByteReader(block.dropped(16)).le16();
      const uint64_t header = type == 0x10 ? 24 : 40;
      if (block.size() > header) visit_ivhd_devices(segment, block.dropped(header), visitor);
    } else if (type >= 0x20 && type <= 0x22 && block.size() >= 32) {   // I/O virtualization memory definition
      // (An exclusion range, which devices reach untranslated, comes to the same as a range mapped 1:1. One for a single device is opened to all.)
      ByteReader r(block.dropped(8));
      const uint16_t segment = r.le16();   // (reserved, and 0, before revision 3 of the specification)
      r.skip(6);
      const uint64_t base = r.le64(), bytes = r.le64();
      if (bytes != 0 && bytes <= ~uint64_t{0} - base) visitor.reserved_memory(segment, base, bytes);
    }
  });
  for_each_block(dmar, 2, [&](uint32_t type, ConstByteView block) {
    if (type != 1 || block.size() < 24) return;   // reserved memory region reporting
    ByteReader r(block.dropped(6));
    const uint16_t segment = r.le16();
    const uint64_t base = r.le64(), last = r.le64();
    if (last > base && last != ~uint64_t{0}) visitor.reserved_memory(segment, base, last - base + 1);
  });
}

namespace {
DmaRemappingOutcome turn_off_smmu(const MmioRegion& registers) {
  const uint32_t control = registers.read32(kSmmuControl), bypass = registers.read32(kSmmuBypass);
  if (!(control & kSmmuEnable) && !(bypass & kSmmuBypassAbort)) return DmaRemappingOutcome::WasOff;
  if (bypass & kSmmuBypassAbort) {                  // what happens to requests while it is off: they pass
    if (!registers.wait32(kSmmuBypass, kSmmuBypassUpdate, 0, kAttempts)) [[unlikely]] return DmaRemappingOutcome::Stuck;
    registers.write32(kSmmuBypass, (bypass & ~kSmmuBypassAbort) | kSmmuBypassUpdate);
    if (!registers.wait32(kSmmuBypass, kSmmuBypassUpdate, 0, kAttempts)) [[unlikely]] return DmaRemappingOutcome::Stuck;
  }
  registers.write32(kSmmuControl, control & ~kSmmuEnable);
  return registers.wait32(kSmmuControlDone, kSmmuEnable, 0, kAttempts) ? DmaRemappingOutcome::TurnedOff : DmaRemappingOutcome::Stuck;
}

DmaRemappingOutcome turn_off_riscv(const MmioRegion& registers) {
  if (!registers.wait32(kRiscvDirectory, kRiscvBusy, 0, kAttempts)) [[unlikely]] return DmaRemappingOutcome::Stuck;
  if ((registers.read32(kRiscvDirectory) & kRiscvMode) == kRiscvBare) return DmaRemappingOutcome::WasOff;
  registers.write64(kRiscvDirectory, kRiscvBare);
  return registers.wait32(kRiscvDirectory, kRiscvBusy | kRiscvMode, kRiscvBare, kAttempts) ? DmaRemappingOutcome::TurnedOff : DmaRemappingOutcome::Stuck;
}
}  // namespace

DmaRemappingOutcome turn_off_dma_remapping(DmaRemappingUnit::Kind kind, const MmioRegion& registers) {
  if (kind == DmaRemappingUnit::Kind::SmmuV3) return turn_off_smmu(registers);
  if (kind == DmaRemappingUnit::Kind::RiscV) return turn_off_riscv(registers);
  if (kind == DmaRemappingUnit::Kind::SmmuV2) {
    if (registers.read32(kOldSmmuControl) & kOldSmmuClientsBypass) return DmaRemappingOutcome::WasOff;
    registers.set_bits32(kOldSmmuControl, kOldSmmuClientsBypass);
    return registers.read32(kOldSmmuControl) & kOldSmmuClientsBypass ? DmaRemappingOutcome::TurnedOff : DmaRemappingOutcome::Stuck;
  }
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

DmaRemappingOutcome let_interrupt_messages_pass(DmaRemappingUnit::Kind kind, const MmioRegion& registers) {
  if (kind != DmaRemappingUnit::Kind::VtD) return DmaRemappingOutcome::WasOff;
  const uint32_t status = registers.read32(kVtdGlobalStatus);
  if (!(status & kVtdInterruptRemapping)) return DmaRemappingOutcome::WasOff;
  const bool extended = registers.read32(kVtdInterruptTable) & kVtdExtendedInterrupts;
  if (!extended && (status & kVtdCompatibleMessages)) return DmaRemappingOutcome::WasOff;
  const uint32_t bit = extended ? kVtdInterruptRemapping : kVtdCompatibleMessages, want = extended ? 0 : bit;
  registers.write32(kVtdGlobalCommand, (status & kVtdOneShot & ~bit) | want);
  return registers.wait32(kVtdGlobalStatus, bit, want, kAttempts) ? DmaRemappingOutcome::TurnedOff : DmaRemappingOutcome::Stuck;
}

}  // namespace hardware
