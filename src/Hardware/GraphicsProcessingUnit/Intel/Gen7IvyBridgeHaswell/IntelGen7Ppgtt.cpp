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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Ppgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Registers.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint64_t kPage = 4096;
constexpr uint64_t kDirectoryBytes = uint64_t{kPpgttDirectoryEntries} * kPage;   // the GGTT space the 512 slots stand for
constexpr uint64_t kDirectoryAlignment = uint64_t{kPpgttSlotAlignment} * kPage;   // a slot index that is a multiple of 16

// The leaf flags carried through PageTableBuilder: the usage in bits 7:0, read-only in bit 8.
constexpr uint64_t leaf_flags(const Gen7Mapping& mapping) {
  return static_cast<uint64_t>(mapping.usage) | (uint64_t{mapping.read_only} << 8);
}

// The 32-bit entries of a table built by PageTableBuilder (4-byte entries), for the directory copy. A hardware boundary: the table is device
// memory the builder allocated, `entries` long; dma_pointer is the one place a bus address becomes a pointer again.
ArrayView<const uint32_t> table_entries(uint64_t bus, uint32_t entries) {
  return ArrayView<const uint32_t>(reinterpret_cast<const uint32_t*>(driver::dma_pointer(bus)), entries);
}

}  // namespace

// ---------------------------------------------------------------- GGTT slots

MemStatus IntelGen7GgttDirectorySlots::allocate_directory(uint64_t* first_slot) {
  intel_mem::GgttPlacement placement;
  placement.mappable = false;
  placement.cache = intel_mem::CacheLevel::Uncached;
  placement.alignment = kDirectoryAlignment;
  uint64_t address = 0;
  const MemStatus st = ggtt_.allocate(kDirectoryBytes, placement, &address);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if ((address % kDirectoryAlignment) != 0) [[unlikely]] {   // the GGTT broke its alignment promise
    (void)ggtt_.release(address);
    return MemStatus::Invalid;
  }
  *first_slot = address / kPage;
  return MemStatus::Ok;
}

MemStatus IntelGen7GgttDirectorySlots::write_directory(uint64_t first_slot, ArrayView<const uint32_t> entries) {
  if (entries.empty() || entries.size() > kPpgttDirectoryEntries) [[unlikely]] return MemStatus::BadArgument;
  uint64_t wide[kPpgttDirectoryEntries];
  uint32_t n = 0;
  for (const uint32_t e : entries) wide[n++] = e;
  return ggtt_.bind_raw(first_slot * kPage, ArrayView<const uint64_t>(wide, n));
}

void IntelGen7GgttDirectorySlots::release_directory(uint64_t first_slot) { (void)ggtt_.release(first_slot * kPage); }

// ---------------------------------------------------------------- scratch

MemStatus IntelGen7PpgttScratch::initialize(const Gen7Variant& variant, allocators::IAllocator& allocator) {
  release();
  if (!page_.allocate(allocator, kPage, kPage, driver::DmaZone::Below4G)) [[unlikely]] return MemStatus::OutOfMemory;
  if (!table_.allocate(allocator, kPpgttTableEntries * 4, kPage, driver::DmaZone::Below4G)) [[unlikely]] {
    page_.release();
    return MemStatus::OutOfMemory;
  }
  MemStatus st = scratch_ppgtt_entry(variant, page_.bus(), &pte_);
  if (st == MemStatus::Ok) st = encode_pde(table_.bus(), &pde_);
  if (st != MemStatus::Ok) [[unlikely]] {
    release();
    return st;
  }
  ByteWriter writer(table_.view());
  for (uint32_t i = 0; i < kPpgttTableEntries; ++i) writer.le32(pte_);
  page_.clean();
  table_.clean();
  ready_ = true;
  return MemStatus::Ok;
}

void IntelGen7PpgttScratch::release() {
  ready_ = false;
  table_.release();
  page_.release();
  pte_ = pde_ = 0;
}

// ---------------------------------------------------------------- the entry format

uint64_t IntelGen7Ppgtt::Format::table_entry(uint64_t table, uint32_t) const {
  uint32_t pde = 0;
  // Tables come from allocate_dma (below 4 GiB): always encodable.
  (void)encode_pde(table, &pde);
  return pde;
}

uint64_t IntelGen7Ppgtt::Format::leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const {
  uint32_t pte = 0;
  // map() checked the range and the mapping before anything was written, so the encoder accepts it.
  (void)encode_pte(variant, physical, static_cast<Gen7Usage>(flags & 0xFF), (flags & 0x100) != 0, true, &pte);
  return pte;
}

bool IntelGen7Ppgtt::Format::present(uint64_t entry, uint32_t level) const {
  // An entry on scratch maps nothing as far as the builder is concerned (it is the "empty" value). A caller mapping the scratch page
  // itself with the scratch entry's attributes would therefore see the page as unmapped, which is what it already reads.
  return (entry & 1u) != 0 && entry != empty_entry(level);
}

uint64_t IntelGen7Ppgtt::Format::table_address(uint64_t entry, uint32_t) const {
  return ((entry & 0xFF0u) << 28) | (entry & 0xFFFFF000u);
}

uint64_t IntelGen7Ppgtt::Format::leaf_address(uint64_t entry, uint32_t) const {
  return decode_pte(variant, static_cast<uint32_t>(entry)).address;
}

// ---------------------------------------------------------------- the address space

IntelGen7Ppgtt::IntelGen7Ppgtt(const Gen7Variant& variant, allocators::IAllocator& allocator, IIntelGen7DirectorySlots& slots,
                               const IntelGen7PpgttScratch& scratch)
    : variant_(variant), slots_(slots), scratch_(scratch), tables_(allocator, format_) {
  format_.variant = variant;
}

MemStatus IntelGen7Ppgtt::initialize() {
  kernel::ScopedMutex lock(mutex_);
  if (ready_) [[unlikely]] return MemStatus::Busy;
  if (!scratch_.ready()) [[unlikely]] return MemStatus::NotReady;
  format_.scratch_pde = scratch_.pde();
  format_.scratch_pte = scratch_.pte();
  driver::PageTableShape shape;
  shape.levels = 2;
  shape.index_bits[0] = 9;    // bits 30:22
  shape.index_bits[1] = 10;   // bits 21:12
  shape.page_shift = 12;
  shape.entry_bytes = 4;
  if (!tables_.initialize(shape, true)) [[unlikely]] return MemStatus::OutOfMemory;
  uint64_t slot = 0;
  MemStatus st = slots_.allocate_directory(&slot);
  if (st != MemStatus::Ok) [[unlikely]] {
    tables_.shutdown();
    return st;
  }
  uint32_t dir = 0;
  st = pp_dir_base(slot, &dir);
  if (st != MemStatus::Ok) [[unlikely]] {
    slots_.release_directory(slot);
    tables_.shutdown();
    return st;
  }
  first_slot_ = slot;
  pp_dir_ = dir;
  slots_held_ = true;
  // Every slot is written once: the GGTT held the scratch page's GGTT entry there.
  for (uint32_t& m : mirror_) m = ~scratch_.pde();
  st = sync_directory();
  if (st != MemStatus::Ok) [[unlikely]] {
    slots_.release_directory(first_slot_);
    slots_held_ = false;
    tables_.shutdown();
    return st;
  }
  ready_ = true;
  return MemStatus::Ok;
}

void IntelGen7Ppgtt::shutdown() {
  kernel::ScopedMutex lock(mutex_);
  if (slots_held_) slots_.release_directory(first_slot_);
  slots_held_ = false;
  tables_.shutdown();
  ready_ = false;
  bump();
}

MemStatus IntelGen7Ppgtt::sync_directory() {
  const ArrayView<const uint32_t> root = table_entries(tables_.root(), kPpgttDirectoryEntries);
  // The changed span only: one posting read and one flush per change.
  uint32_t first = kPpgttDirectoryEntries, last = 0;
  for (uint32_t i = 0; i < kPpgttDirectoryEntries; ++i) {
    if (root[i] != mirror_[i]) {
      first = first < i ? first : i;
      last = i;
    }
  }
  if (first == kPpgttDirectoryEntries) return MemStatus::Ok;
  const MemStatus st = slots_.write_directory(first_slot_ + first, root.subview(first, last - first + 1));
  if (st != MemStatus::Ok) [[unlikely]] return st;
  for (uint32_t i = first; i <= last; ++i) mirror_[i] = root[i];
  bump();
  return MemStatus::Ok;
}

MemStatus IntelGen7Ppgtt::map(uint64_t address, uint64_t physical, uint64_t bytes, const Gen7Mapping& mapping) {
  if (bytes == 0 || ((address | physical | bytes) & (kPage - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (address >= kSpace || bytes > kSpace - address) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t bits = pte_address_bits(variant_);
  if ((physical >> bits) != 0 || bytes > (uint64_t{1} << bits) - physical) [[unlikely]] return MemStatus::BadArgument;
  if (static_cast<uint32_t>(mapping.usage) >= static_cast<uint32_t>(Gen7Usage::Count)) [[unlikely]] return MemStatus::BadArgument;
  if (mapping.read_only && !variant_.byt()) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  switch (tables_.map(address, physical, bytes, leaf_flags(mapping))) {
    case driver::PageTableBuilder::Result::Done: break;
    case driver::PageTableBuilder::Result::OutOfMemory: return MemStatus::OutOfMemory;
    case driver::PageTableBuilder::Result::AlreadyMapped: return MemStatus::Busy;
    case driver::PageTableBuilder::Result::NotReady: return MemStatus::NotReady;
    case driver::PageTableBuilder::Result::BadRange: return MemStatus::BadArgument;
  }
  // A scratch translation the engines may have cached is replaced: they must reload (section 9).
  bump();
  const MemStatus st = sync_directory();
  if (st != MemStatus::Ok) [[unlikely]] {
    (void)tables_.unmap(address, bytes);   // nothing of this call stays mapped
    return st;
  }
  return MemStatus::Ok;
}

MemStatus IntelGen7Ppgtt::unmap(uint64_t address, uint64_t bytes) {
  if (bytes == 0 || ((address | bytes) & (kPage - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (address >= kSpace || bytes > kSpace - address) [[unlikely]] return MemStatus::BadArgument;
  kernel::ScopedMutex lock(mutex_);
  if (!ready_) [[unlikely]] return MemStatus::NotReady;
  if (!tables_.unmap(address, bytes)) [[unlikely]] return MemStatus::BadArgument;
  bump();
  // Emptied tables stay in the directory (the builder keeps them until shutdown): no directory write is needed.
  return sync_directory();
}

Optional<uint64_t> IntelGen7Ppgtt::translate(uint64_t address) const {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_ || address >= kSpace) return Optional<uint64_t>();
  return tables_.translate(address);
}

bool IntelGen7Ppgtt::entry(uint64_t address, uint32_t* pte) const {
  kernel::ScopedMutex lock(mutex_);
  if (!ready_ || address >= kSpace) [[unlikely]] return false;
  uint64_t value = 0;
  uint32_t level = 0;
  if (!tables_.entry_for(address, &value, &level) || level != 1) {
    *pte = scratch_.pte();   // no table: the directory entry points at the scratch table
    return true;
  }
  *pte = static_cast<uint32_t>(value);
  return true;
}

uint32_t IntelGen7Ppgtt::page_tables() const {
  kernel::ScopedMutex lock(mutex_);
  const uint32_t count = tables_.table_count();
  return count > 0 ? count - 1 : 0;   // the root is not a page table
}

// ---------------------------------------------------------------- register programming

RegisterOpList ppgtt_global_ops(const Gen7Variant& variant) {
  RegisterOpList ops;
  (void)ops.add(field_op(reg::kGacEcoBits, 3u << 8, 3u << 8));
  if (variant.hsw()) {
    (void)ops.add(field_op(reg::kGamEcochk, 3u << 3, 3u << 3));
  } else {
    (void)ops.add(field_op(reg::kGamEcochk, 3u << 3, 1u << 3));
  }
  return ops;
}

RegisterOpList ppgtt_engine_ops(uint32_t engine_base, uint32_t pp_dir) {
  RegisterOpList ops;
  (void)ops.add(write_op(engine_base + reg::kRingPpDirDclv, 0xFFFFFFFFu));
  (void)ops.add(write_op(engine_base + reg::kRingPpDirBase, pp_dir));
  (void)ops.add(masked_enable(engine_base + reg::kRingModeGen7, 1u << 9));
  return ops;
}

}  // namespace hardware::intel_gen7
