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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPageTables.hpp"

namespace hardware::amd_si {
namespace {

constexpr bool page_aligned(uint64_t value) { return (value & (kPageBytes - 1)) == 0; }
constexpr uint64_t kGartSystemFlags = kPteValid | kPteSystem | kPteReadable | kPteWriteable;

}  // namespace

const char* table_result_name(TableResult result) {
  switch (result) {
    case TableResult::Done: return "done";
    case TableResult::OutOfMemory: return "out of memory";
    case TableResult::BadRange: return "bad range";
    case TableResult::AlreadyMapped: return "already mapped";
    case TableResult::NotReady: return "not ready";
  }
  return "?";
}

// --- AmdSiGart ------------------------------------------------------------------------------------------------------------------------

bool AmdSiGart::create(uint64_t gart_start, uint64_t gart_bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (table_ != 0) [[unlikely]] return false;
  if (gart_bytes == 0 || !page_aligned(gart_start) || !page_aligned(gart_bytes) || gart_start >= kMcAddressLimit ||
      gart_bytes > kMcAddressLimit - gart_start) [[unlikely]] {
    return false;
  }
  const uint64_t table_bytes = (gart_bytes >> 12) * 8;
  const Optional<uint64_t> table = vram_.allocate((table_bytes + kPageBytes - 1) & ~(kPageBytes - 1), kPageBytes);
  if (!table.has_value()) [[unlikely]] return false;
  if (!addresses_.reset(gart_start, gart_bytes)) [[unlikely]] {
    (void)vram_.release(table.value());
    return false;
  }
  table_ = table.value();
  start_ = gart_start;
  bytes_ = gart_bytes;
  return true;
}

void AmdSiGart::destroy() {
  kernel::ScopedMutex lock(mutex_);
  if (table_ == 0) return;
  (void)vram_.release(table_);
  table_ = start_ = bytes_ = 0;
}

uint64_t AmdSiGart::free_bytes() {
  kernel::ScopedMutex lock(mutex_);
  return table_ != 0 ? addresses_.free_bytes() : 0;
}

bool AmdSiGart::in_range(uint64_t gpu, uint64_t bytes) const {
  return gpu >= start_ && gpu - start_ <= bytes_ && bytes <= bytes_ - (gpu - start_);
}

TableResult AmdSiGart::map_locked(uint64_t gpu, uint64_t bus, uint64_t bytes, bool snooped) {
  if (table_ == 0) [[unlikely]] return TableResult::NotReady;
  if (bytes == 0 || !page_aligned(gpu) || !page_aligned(bus) || !page_aligned(bytes) || !in_range(gpu, bytes) || bus >= kMcAddressLimit ||
      bytes > kMcAddressLimit - bus) [[unlikely]] {
    return TableResult::BadRange;
  }
  for (uint64_t at = 0; at < bytes; at += kPageBytes) {
    uint64_t old = 0;
    if (!vram_.read64(entry_address(gpu + at), &old)) [[unlikely]] return TableResult::BadRange;
    if (old != 0) [[unlikely]] return TableResult::AlreadyMapped;
  }
  const uint64_t flags = kGartSystemFlags | (snooped ? kPteSnooped : 0);
  for (uint64_t at = 0; at < bytes; at += kPageBytes) (void)vram_.write64(entry_address(gpu + at), make_pte(bus + at, flags, 0));
  vm_.flush_tlb(1u << 0);
  return TableResult::Done;
}

TableResult AmdSiGart::unmap_locked(uint64_t gpu, uint64_t bytes) {
  if (table_ == 0) [[unlikely]] return TableResult::NotReady;
  if (bytes == 0 || !page_aligned(gpu) || !page_aligned(bytes) || !in_range(gpu, bytes)) [[unlikely]] return TableResult::BadRange;
  for (uint64_t at = 0; at < bytes; at += kPageBytes) (void)vram_.write64(entry_address(gpu + at), 0);
  vm_.flush_tlb(1u << 0);
  return TableResult::Done;
}

TableResult AmdSiGart::map(uint64_t gpu, uint64_t bus, uint64_t bytes, bool snooped) {
  kernel::ScopedMutex lock(mutex_);
  return map_locked(gpu, bus, bytes, snooped);
}

TableResult AmdSiGart::unmap(uint64_t gpu, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  return unmap_locked(gpu, bytes);
}

Optional<uint64_t> AmdSiGart::map_buffer(uint64_t bus, uint64_t bytes, bool snooped, uint64_t alignment) {
  if (bytes == 0 || bytes > kMcAddressLimit) [[unlikely]] return {};
  if (alignment < kPageBytes || (alignment & (alignment - 1)) != 0) [[unlikely]] return {};
  const uint64_t pages = (bytes + kPageBytes - 1) & ~(kPageBytes - 1);
  kernel::ScopedMutex lock(mutex_);
  if (table_ == 0) [[unlikely]] return {};
  const Optional<uint64_t> gpu = addresses_.allocate(pages, alignment);
  if (!gpu.has_value()) return {};
  if (map_locked(gpu.value(), bus, pages, snooped) != TableResult::Done) [[unlikely]] {
    (void)addresses_.release(gpu.value());
    return {};
  }
  return gpu;
}

bool AmdSiGart::unmap_buffer(uint64_t gpu) {
  kernel::ScopedMutex lock(mutex_);
  if (table_ == 0) [[unlikely]] return false;
  const Optional<RangeAllocator<1024>::Range> range = addresses_.allocation_containing(gpu);
  if (!range.has_value() || range.value().start != gpu) [[unlikely]] return false;
  if (unmap_locked(gpu, range.value().bytes) != TableResult::Done) [[unlikely]] return false;
  return addresses_.release(gpu);
}

bool AmdSiGart::entry(uint64_t gpu, uint64_t* value) {
  kernel::ScopedMutex lock(mutex_);
  if (table_ == 0 || !in_range(gpu & ~(kPageBytes - 1), kPageBytes)) [[unlikely]] return false;
  return vram_.read64(entry_address(gpu & ~(kPageBytes - 1)), value);
}

// --- AmdSiAddressSpace ----------------------------------------------------------------------------------------------------------------

bool AmdSiAddressSpace::create() {
  kernel::ScopedMutex lock(mutex_);
  if (directory_ != 0 || layout_.directory_entries == 0 || layout_.block_size < 9) [[unlikely]] return false;
  if (!tables_.resize(layout_.directory_entries)) [[unlikely]] return false;
  for (uint64_t& table : tables_.view()) table = 0;
  const uint64_t bytes = (uint64_t{layout_.directory_entries} * 8 + kPageBytes - 1) & ~(kPageBytes - 1);
  const Optional<uint64_t> directory = vram_.allocate(bytes, kPageBytes);
  if (!directory.has_value()) [[unlikely]] {
    (void)tables_.resize(0);
    return false;
  }
  directory_ = directory.value();
  return true;
}

void AmdSiAddressSpace::destroy() {
  kernel::ScopedMutex lock(mutex_);
  for (uint64_t& table : tables_.view()) {
    if (table != 0) (void)vram_.release(table);
    table = 0;
  }
  (void)tables_.resize(0);
  if (directory_ != 0) (void)vram_.release(directory_);
  directory_ = 0;
}

uint32_t AmdSiAddressSpace::table_count() const {
  uint32_t count = 0;
  for (const uint64_t table : tables_.view()) count += table != 0;
  return count;
}

bool AmdSiAddressSpace::range_ok(uint64_t va, uint64_t bytes) const {
  const uint64_t size = layout_.pages * kPageBytes;
  return bytes != 0 && page_aligned(va) && page_aligned(bytes) && va < size && bytes <= size - va;
}

bool AmdSiAddressSpace::read_pte(uint64_t page, uint64_t* value) {
  const uint64_t table = tables_[page >> layout_.block_size];
  if (table == 0) {
    *value = 0;
    return true;
  }
  return vram_.read64(table + (page & (layout_.table_entries - 1)) * 8, value);
}

void AmdSiAddressSpace::release_fresh() {
  for (const uint32_t index : fresh_.view()) {
    (void)vram_.release(tables_[index]);
    tables_[index] = 0;
  }
  (void)fresh_.resize(0);
}

TableResult AmdSiAddressSpace::map(uint64_t va, uint64_t address, uint64_t bytes, uint64_t flags) {
  kernel::ScopedMutex lock(mutex_);
  if (directory_ == 0) [[unlikely]] return TableResult::NotReady;
  if (!range_ok(va, bytes) || !page_aligned(address) || address >= kMcAddressLimit || bytes > kMcAddressLimit - address) [[unlikely]] {
    return TableResult::BadRange;
  }
  const uint64_t first_page = va >> 12, pages = bytes >> 12;
  // Nothing of the range may be mapped already.
  for (uint64_t page = first_page; page < first_page + pages; ++page) {
    uint64_t old = 0;
    if (!read_pte(page, &old)) [[unlikely]] return TableResult::BadRange;
    if (old != 0) [[unlikely]] return TableResult::AlreadyMapped;
  }
  // Every missing table first, so that running out of memory changes nothing.
  (void)fresh_.resize(0);
  const uint32_t first_table = static_cast<uint32_t>(first_page >> layout_.block_size);
  const uint32_t last_table = static_cast<uint32_t>((first_page + pages - 1) >> layout_.block_size);
  for (uint32_t index = first_table; index <= last_table; ++index) {
    if (tables_[index] != 0) continue;
    const Optional<uint64_t> table = vram_.allocate(table_bytes(), kPageBytes);
    if (!table.has_value() || !fresh_.push_back(index)) [[unlikely]] {
      if (table.has_value()) (void)vram_.release(table.value());
      release_fresh();
      return TableResult::OutOfMemory;
    }
    tables_[index] = table.value();
  }
  // The entries, run by run with the largest fragment each aligned block allows.
  const uint64_t pte_flags = (flags & (kPteSystem | kPteSnooped | kPteReadable | kPteWriteable)) | kPteValid;
  uint64_t done = 0;
  while (done < bytes) {
    const uint32_t fragment = fragment_for(va + done, address + done, bytes - done, fragment_limit_);
    const uint64_t block = kPageBytes << fragment;
    for (uint64_t at = done; at < done + block; at += kPageBytes) {
      const uint64_t page = (va + at) >> 12;
      (void)vram_.write64(tables_[page >> layout_.block_size] + (page & (layout_.table_entries - 1)) * 8,
                          make_pte(address + at, pte_flags, fragment));
    }
    done += block;
  }
  // Then the directory entries of the new tables, so that the walker never sees a table before its entries are written.
  for (const uint32_t index : fresh_.view()) (void)vram_.write64(directory_ + uint64_t{index} * 8, make_pte(tables_[index], kPteValid, 0));
  (void)fresh_.resize(0);
  return TableResult::Done;
}

TableResult AmdSiAddressSpace::unmap(uint64_t va, uint64_t bytes) {
  kernel::ScopedMutex lock(mutex_);
  if (directory_ == 0) [[unlikely]] return TableResult::NotReady;
  if (!range_ok(va, bytes)) [[unlikely]] return TableResult::BadRange;
  const uint64_t first_page = va >> 12, end_page = first_page + (bytes >> 12);
  // A fragment block must not be cut: the entry at each end, if mapped, must have its block start (or end) at the range's edge.
  uint64_t head = 0, tail = 0;
  if (!read_pte(first_page, &head) || !read_pte(end_page - 1, &tail)) [[unlikely]] return TableResult::BadRange;
  const uint64_t head_block = uint64_t{1} << pte_fragment(head), tail_block = uint64_t{1} << pte_fragment(tail);
  if ((head != 0 && (first_page & (head_block - 1)) != 0) || (tail != 0 && (end_page & (tail_block - 1)) != 0)) [[unlikely]] {
    return TableResult::BadRange;
  }
  for (uint64_t page = first_page; page < end_page; ++page) {
    const uint64_t table = tables_[page >> layout_.block_size];
    if (table != 0) (void)vram_.write64(table + (page & (layout_.table_entries - 1)) * 8, 0);
  }
  return TableResult::Done;
}

bool AmdSiAddressSpace::entry(uint64_t va, uint64_t* value) {
  kernel::ScopedMutex lock(mutex_);
  if (directory_ == 0 || !range_ok(va & ~(kPageBytes - 1), kPageBytes)) [[unlikely]] return false;
  return read_pte(va >> 12, value);
}

// --- AmdSiVmids -----------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> AmdSiVmids::acquire(VmidUse use) {
  const uint32_t first = use == VmidUse::Graphics ? kFirstGraphics : kFirstCompute;
  const uint32_t last = use == VmidUse::Graphics ? kLastGraphics : kLastCompute;
  const uint32_t range = ((1u << (last + 1)) - 1) & ~((1u << first) - 1);
  uint32_t seen = __atomic_load_n(&taken_, __ATOMIC_ACQUIRE);
  for (;;) {
    const uint32_t free = range & ~seen;
    if (free == 0) return {};
    const uint32_t vmid = static_cast<uint32_t>(__builtin_ctz(free));
    if (__atomic_compare_exchange_n(&taken_, &seen, seen | (1u << vmid), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) return vmid;
  }
}

bool AmdSiVmids::release(uint32_t vmid) {
  if (vmid == 0 || vmid > 15) [[unlikely]] return false;
  const uint32_t before = __atomic_fetch_and(&taken_, ~(1u << vmid), __ATOMIC_ACQ_REL);
  return (before & (1u << vmid)) != 0;
}

}  // namespace hardware::amd_si
