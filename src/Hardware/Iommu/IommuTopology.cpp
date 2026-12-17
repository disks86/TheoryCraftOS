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

#include "Hardware/Iommu/IommuTopology.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware {

namespace {
constexpr uint64_t kAcpiHeader = 36, kMappingBytes = 20;
constexpr uint32_t kMostMappings = 65536;

// IORT (ARM DEN 0049): types of nodes.
constexpr uint8_t kNamedComponent = 1, kRootComplex = 2, kSmmuV2 = 3, kSmmuV3 = 4, kReservedMemory = 6;
constexpr uint8_t kArmUnits[] = {kSmmuV3, kSmmuV2};
constexpr uint32_t kCavium = 2;                    // a model whose second register page is the first
// RIMT (RISC-V IO Mapping Table).
constexpr uint8_t kRiscvUnit = 0, kRiscvRootComplex = 1, kRiscvPlatform = 2;

// Both tables: a count of nodes, and where the first is. Calls `visit(type, offset, node)`; ends at the first node that does not fit.
template <class Visit>
void for_each_node(ConstByteView table, bool arm, Visit visit) {
  if (table.size() < kAcpiHeader + 12) return;
  ByteReader head(table.dropped(kAcpiHeader));
  const uint32_t count = head.le32();
  uint64_t at = head.le32();
  for (uint32_t i = 0; i < count; ++i) {
    if (at < kAcpiHeader || at > table.size() || table.size() - at < 16) [[unlikely]] return;
    const ConstByteView rest = table.dropped(at);
    ByteReader r(rest);
    const uint8_t type = r.u8();
    if (!arm) (void)r.u8();                        // (IORT has the revision behind the length)
    const uint64_t length = r.le16();
    if (length < 16 || length > rest.size()) [[unlikely]] return;
    visit(type, static_cast<uint32_t>(at), rest.first(length));
    at += length;
  }
}

// The id mappings of a node: five 32-bit words, the same in both tables. (The count of ids is one less than there are, in both.)
template <class Visit>
void for_each_mapping(ConstByteView node, uint64_t offset, uint32_t count, Visit visit) {
  if (offset < 8 || offset > node.size()) return;
  ByteReader r(node.dropped(offset));
  for (uint32_t i = 0; i < count && i < kMostMappings && r.remaining() >= kMappingBytes; ++i) {
    const uint32_t input = r.le32(), more = r.le32(), output = r.le32(), target = r.le32(), flags = r.le32();
    visit(input, more, output, target, flags);
  }
}

uint32_t add(ArrayView<DmaRemappingUnit> out, uint32_t count, const DmaRemappingUnit& unit) {
  if ((unit.base == 0 && !unit.in_pci) || count >= out.size()) return count;
  out[count] = unit;
  return count + 1;
}

class Router {
 public:
  // (A node is known by its offset in its table, of which there are two.)
  Router(ArrayView<const DmaRemappingUnit> units, bool arm, IIommuTopologyVisitor& visitor) : units_(units), arm_(arm), visitor_(visitor) {}

  void add(bool pci, uint16_t segment, uint32_t input, uint32_t more, uint32_t output, uint32_t target, bool single) const {
    if (more > ~uint32_t{0} - output || more > ~uint32_t{0} - input) [[unlikely]] return;
    if (single) input = 0, more = 0;
    if (pci) {
      if (input > 0xFFFF) return;
      if (more > 0xFFFF - input) more = 0xFFFF - input;
    }
    for (uint64_t u = 0; u < units_.size(); ++u) {
      if (units_[u].node != target || units_[u].kind != (arm_ ? DmaRemappingUnit::Kind::SmmuV3 : DmaRemappingUnit::Kind::RiscV)) continue;
      visitor_.route(IommuRoute{input, input + more, output, segment, static_cast<uint8_t>(u), pci});
      return;
    }
  }

 private:
  ArrayView<const DmaRemappingUnit> units_;
  bool arm_;
  IIommuTopologyVisitor& visitor_;
};
}  // namespace

uint32_t find_stream_units(ConstByteView iort, ConstByteView rimt, ArrayView<DmaRemappingUnit> out) {
  uint32_t count = 0;
  for (const uint8_t wanted : kArmUnits) {
    for_each_node(iort, true, [&](uint8_t type, uint32_t offset, ConstByteView node) {
      if (type != wanted || node.size() < 44) return;
      DmaRemappingUnit unit;
      ByteReader r(node.dropped(16));
      unit.base = r.le64();
      unit.node = offset;
      if (type == kSmmuV3) {
        unit.kind = DmaRemappingUnit::Kind::SmmuV3;
        const uint32_t flags = r.le32();
        r.skip(12);                                // reserved, the address translation registers
        const uint32_t model = r.le32();
        unit.flags = static_cast<uint8_t>(((flags & 1) ? DmaRemappingUnit::kCoherentWalks : 0) | (model == kCavium ? DmaRemappingUnit::kOnePage : 0));
      } else {
        unit.kind = DmaRemappingUnit::Kind::SmmuV2;
      }
      count = add(out, count, unit);
    });
  }
  for_each_node(rimt, false, [&](uint8_t type, uint32_t offset, ConstByteView node) {
    if (type != kRiscvUnit || node.size() < 36) return;
    DmaRemappingUnit unit;
    unit.kind = DmaRemappingUnit::Kind::RiscV;
    unit.node = offset;
    ByteReader r(node.dropped(16));                // (behind the id of the hardware)
    unit.base = r.le64();
    unit.in_pci = r.le32() & 1;
    r.skip(4);                                     // proximity domain
    unit.segment = r.le16();
    unit.function = r.le16();
    if (unit.in_pci) unit.base = 0;
    count = add(out, count, unit);
  });
  return count;
}

void visit_stream_tables(ConstByteView iort, ConstByteView rimt, ArrayView<const DmaRemappingUnit> units, IIommuTopologyVisitor& visitor) {
  const Router arm(units, true, visitor), riscv(units, false, visitor);
  for_each_node(iort, true, [&](uint8_t type, uint32_t, ConstByteView node) {
    ByteReader head(node.dropped(8));
    const uint32_t mappings = head.le32(), mapping_offset = head.le32();
    if ((type == kRootComplex && node.size() >= 32) || type == kNamedComponent) {
      const bool pci = type == kRootComplex;
      const uint32_t segment = pci ? ByteReader(node.dropped(28)).le32() : 0;
      if (segment > 0xFFFF) return;
      for_each_mapping(node, mapping_offset, mappings, [&](uint32_t input, uint32_t more, uint32_t output, uint32_t target, uint32_t flags) {
        arm.add(pci, static_cast<uint16_t>(segment), input, more, output, target, !pci && (flags & 1));
      });
    } else if (type == kReservedMemory && node.size() >= 28) {
      constexpr uint32_t kOrdinary = 4;            // the access attributes from here on mean memory, those below mean registers
      const bool registers = ((ByteReader(node.dropped(16)).le32() >> 2) & 0xFF) < kOrdinary;
      ByteReader r(node.dropped(20));
      const uint32_t count = r.le32(), offset = r.le32();
      if (offset < 16 || offset > node.size()) return;
      ByteReader ranges(node.dropped(offset));
      for (uint32_t i = 0; i < count && ranges.remaining() >= 20; ++i) {
        const uint64_t base = ranges.le64(), bytes = ranges.le64();
        ranges.skip(4);
        if (bytes != 0 && bytes <= ~uint64_t{0} - base) visitor.reserved_memory(base, bytes, registers);
      }
    }
  });
  for_each_node(rimt, false, [&](uint8_t type, uint32_t, ConstByteView node) {
    ByteReader r(node.dropped(8));
    uint16_t segment = 0;
    if (type == kRiscvRootComplex) {
      r.skip(6);                                   // flags, reserved
      segment = r.le16();
    } else if (type != kRiscvPlatform) {
      return;
    }
    const uint16_t offset = r.le16(), count = r.le16();
    if (!r.ok()) [[unlikely]] return;
    for_each_mapping(node, offset, count, [&](uint32_t input, uint32_t more, uint32_t output, uint32_t target, uint32_t) {
      riscv.add(type == kRiscvRootComplex, segment, input, more, output, target, false);
    });
  });
}

void visit_interrupt_doorbells(ConstByteView madt, IDoorbellVisitor& visitor) {
  constexpr uint64_t kFirst = 44;                  // behind the address of the local controllers and the flags
  constexpr uint8_t kMessageFrame = 0x0D, kTranslationService = 0x0F, kHart = 0x18;
  constexpr uint64_t kTranslationPage = 0x10000;   // the ITS: its second 64 KiB hold the register that devices write to
  if (madt.size() < kFirst) return;
  ConstByteView rest = madt.dropped(kFirst);
  while (rest.size() >= 2) {
    const uint8_t type = rest[0], length = rest[1];
    if (length < 2 || length > rest.size()) [[unlikely]] return;
    const ConstByteView entry = rest.first(length);
    rest = rest.dropped(length);
    if ((type == kMessageFrame || type == kTranslationService) && length >= 16) {
      const uint64_t base = ByteReader(entry.dropped(8)).le64();
      if (base == 0 || base > ~uint64_t{0} - 2 * kTranslationPage) continue;
      if (type == kMessageFrame) visitor.doorbell(base, 4096);
      else visitor.doorbell(base + kTranslationPage, kTranslationPage);
    } else if (type == kHart && length >= 36) {
      ByteReader r(entry.dropped(24));
      const uint64_t base = r.le64(), bytes = r.le32();
      if (base != 0 && bytes != 0 && bytes <= ~uint64_t{0} - base) visitor.doorbell(base, bytes);
    }
  }
}

}  // namespace hardware
