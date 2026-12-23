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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreVm.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::amd_core {

// --- AmdCorePageFormat ---------------------------------------------------------------------------------------------------------------

bool AmdCorePageFormat::shape(driver::PageTableShape* out) const {
  const PageTableGeometry& g = geometry_;
  if (generation_ == GmcGeneration::kUnknown || g.levels < 2 || g.levels > driver::PageTableShape::kMaxLevels) [[unlikely]] return false;
  driver::PageTableShape s;
  s.levels = g.levels;
  s.index_bits[0] = g.root_index_bits;
  for (uint32_t i = 1; i + 1 < g.levels; ++i) s.index_bits[i] = 9;
  s.index_bits[g.levels - 1] = g.block_size;
  s.page_shift = 12;
  s.entry_bytes = 8;
  if (!s.valid() || s.address_bits() != g.va_bits) [[unlikely]] return false;
  *out = s;
  return true;
}

uint64_t AmdCorePageFormat::pde(uint64_t table, PtLevel holder) const {
  PdeRequest request;
  request.table_address = table;
  request.level = holder;
  request.system = tables_system_;
  request.snooped = tables_snooped_;
  uint64_t e = 0;
  // Tables come from the allocator, 4 KiB aligned and inside the device's DMA range; an address beyond the PDE field cannot be encoded
  // and gives an entry that is not present, so the walk faults instead of reaching a wrong table.
  if (!make_pde(generation_, profile_, geometry_, request, &e)) [[unlikely]] return 0;
  return e;
}

uint64_t AmdCorePageFormat::root_pde(uint64_t root) const {
  // The root PDE is held by no table: it is encoded as one held a level above the root, which carries no translate-further rule.
  return pde(root, static_cast<PtLevel>(geometry_.levels));
}

bool AmdCorePageFormat::leaf_allowed(uint32_t level) const {
  if (level + 1 == geometry_.levels) return true;
  return level + 2 == geometry_.levels && pde_pte_bit(generation_) != 0;
}

uint64_t AmdCorePageFormat::table_entry(uint64_t table_bus_address, uint32_t level) const { return pde(table_bus_address, pt_level(level)); }

uint64_t AmdCorePageFormat::leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const {
  uint64_t e = 0;
  if (pt_level(level) == PtLevel::kPtb) {
    if (!make_pte(profile_, physical, flags, &e)) [[unlikely]] return 0;
  } else if (!make_pdb0_large_pte(generation_, profile_, geometry_, physical, flags, &e)) [[unlikely]] {
    return 0;
  }
  return e;
}

bool AmdCorePageFormat::present(uint64_t entry, uint32_t level) const {
  (void)level;
  return entry != 0;   // PRT and no-retry leaves carry meaning without VALID; a cleared entry is 0
}

bool AmdCorePageFormat::is_block(uint64_t entry, uint32_t level) const {
  if (pt_level(level) != PtLevel::kPdb0) return false;
  // Under translate-further on GC 9 a large page has PDE_PTE clear and is told apart from a PTB pointer by the TF bit the pointer carries.
  if (geometry_.translate_further && generation_ == GmcGeneration::kGc9) return (entry & pte::kTranslateFurther) == 0;
  const uint64_t marker = pde_pte_bit(generation_);
  return marker != 0 && (entry & marker) != 0;
}

uint64_t AmdCorePageFormat::table_address(uint64_t entry, uint32_t level) const {
  (void)level;
  return entry & (generation_ == GmcGeneration::kGc12_1 ? profile_.pte_address_mask : pte::kPdeAddressMask) & ~uint64_t{0xFFF};
}

uint64_t AmdCorePageFormat::leaf_address(uint64_t entry, uint32_t level) const {
  uint64_t address = entry & profile_.pte_address_mask;
  // A translate-further large page that is not VALID has bit 12 of its address set (9.5); the mapped address is aligned to the span.
  if (pt_level(level) != PtLevel::kPtb) address &= ~((uint64_t{1} << geometry_.entry_shift(PtLevel::kPdb0)) - 1);
  return address;
}

void AmdCorePageFormat::entries_written(ConstByteView entries, bool fresh) const {
  (void)fresh;
  // Tables in system memory that the GPU does not snoop must reach memory before the GPU walks them.
  if (tables_system_ && !tables_snooped_) driver::dma_clean(entries);
}

// --- AmdCoreVm -----------------------------------------------------------------------------------------------------------------------

VmError AmdCoreVm::initialize(bool below_4g) {
  if (builder_.ready()) return VmError::kNone;
  driver::PageTableShape shape;
  if (!format_.shape(&shape)) [[unlikely]] return VmError::kBadShape;
  if (!builder_.initialize(shape, below_4g)) [[unlikely]] return VmError::kOutOfMemory;
  return VmError::kNone;
}

bool AmdCoreVm::fold(uint64_t va, uint64_t bytes, uint64_t* folded) const {
  const uint8_t hole_bits = format_.profile().va_bits;
  const uint8_t table_bits = format_.geometry().va_bits;
  if (bytes == 0 || ((va | bytes) & 0xFFF) != 0 || hole_bits < 2 || hole_bits > 63 || table_bits > 63) [[unlikely]] return false;
  if (va > ~uint64_t{0} - (bytes - 1)) [[unlikely]] return false;
  const Optional<uint64_t> first = va_fold(va, hole_bits);
  const Optional<uint64_t> last = va_fold(va + bytes - 1, hole_bits);
  // Both ends valid and the range contiguous after folding: it does not run into the hole.
  if (!first.has_value() || !last.has_value() || last.value() - first.value() != bytes - 1) [[unlikely]] return false;
  if (last.value() >= (uint64_t{1} << table_bits)) [[unlikely]] return false;
  *folded = first.value();
  return true;
}

VmError AmdCoreVm::map(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags, bool large) {
  if (!builder_.ready()) [[unlikely]] return VmError::kNotReady;
  uint64_t folded = 0;
  if (!fold(va, bytes, &folded)) [[unlikely]] return VmError::kBadAddress;
  const uint64_t mask = format_.profile().pte_address_mask;
  if (physical > ~uint64_t{0} - (bytes - 1) || ((physical + bytes - 1) & ~mask & ~uint64_t{0xFFF}) != 0 || (physical & 0xFFF) != 0)
      [[unlikely]] {
    return VmError::kBadAddress;
  }
  if ((flags & mask) != 0) [[unlikely]] return VmError::kBadFlags;
  const uint32_t leaf = large ? format_.geometry().levels - 2u : format_.geometry().levels - 1u;
  if (!format_.leaf_allowed(leaf)) [[unlikely]] return VmError::kBadFlags;
  switch (builder_.map(folded, physical, bytes, flags, leaf)) {
    case driver::PageTableBuilder::Result::Done:
      return VmError::kNone;
    case driver::PageTableBuilder::Result::OutOfMemory:
      return VmError::kOutOfMemory;
    case driver::PageTableBuilder::Result::AlreadyMapped:
      return VmError::kAlreadyMapped;
    case driver::PageTableBuilder::Result::NotReady:
      return VmError::kNotReady;
    case driver::PageTableBuilder::Result::BadRange:
      break;
  }
  return VmError::kBadAddress;
}

bool AmdCoreVm::unmap(uint64_t va, uint64_t bytes) {
  uint64_t folded = 0;
  if (!builder_.ready() || !fold(va, bytes, &folded)) [[unlikely]] return false;
  return builder_.unmap(folded, bytes);
}

Optional<uint64_t> AmdCoreVm::translate(uint64_t va) const {
  uint64_t folded = 0;
  if (!builder_.ready() || !fold(va & ~uint64_t{0xFFF}, 4096, &folded)) return {};
  return builder_.translate(folded | (va & 0xFFF));
}

bool AmdCoreVm::entry_for(uint64_t va, uint64_t* entry, uint32_t* level) const {
  uint64_t folded = 0;
  if (!builder_.ready() || !fold(va & ~uint64_t{0xFFF}, 4096, &folded)) [[unlikely]] return false;
  return builder_.entry_for(folded, entry, level);
}

// --- AmdCoreGart ---------------------------------------------------------------------------------------------------------------------

void AmdCoreGart::store(uint64_t index, uint64_t value) {
  ByteView slot = table_.subview(index * 8, 8);
  for (uint32_t i = 0; i < 8; ++i) slot[i] = static_cast<uint8_t>(value >> (8 * i));
}

uint64_t AmdCoreGart::entry(uint64_t index) const {
  if (index >= pages()) return 0;
  const ByteView slot = table_.subview(index * 8, 8);
  uint64_t value = 0;
  for (uint32_t i = 0; i < 8; ++i) value |= uint64_t{slot[i]} << (8 * i);
  return value;
}

bool AmdCoreGart::bind(uint64_t first, ArrayView<const uint64_t> list, uint64_t flags) {
  if (first > pages() || list.size() > pages() - first || (flags & profile_.pte_address_mask) != 0) [[unlikely]] return false;
  for (const uint64_t page : list) {
    if ((page & ~profile_.pte_address_mask) != 0) [[unlikely]] return false;
  }
  for (uint64_t i = 0; i < list.size(); ++i) store(first + i, list[i] | flags);
  return true;
}

bool AmdCoreGart::unbind(uint64_t first, uint64_t count) {
  if (first > pages() || count > pages() - first) [[unlikely]] return false;
  for (uint64_t i = 0; i < count; ++i) store(first + i, 0);
  return true;
}

}  // namespace hardware::amd_core
