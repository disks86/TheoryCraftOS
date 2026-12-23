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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxMmu.hpp"

namespace hardware::adreno_a2xx {

const char* map_status_name(MapStatus status) {
  switch (status) {
    case MapStatus::Done: return "done";
    case MapStatus::NotReady: return "no page table";
    case MapStatus::BadRange: return "bad range";
    case MapStatus::AlreadyMapped: return "already mapped";
    case MapStatus::NotMapped: return "not mapped";
    case MapStatus::NoSpace: return "GPU address space full";
    case MapStatus::OutOfMemory: return "out of memory";
  }
  return "?";
}

// --- AdrenoA2xxPageTable ---

bool AdrenoA2xxPageTable::initialize(allocators::IAllocator& allocator) {
  mapped_ = 0;
  if (!table_.allocate(allocator, kTableAllocationBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] return false;
  // A table above 4 GiB cannot be named in MH_MMU_PT_BASE (a 32-bit register).
  if (table_.bus() > 0xFFFFFFFFull - kTableAllocationBytes) [[unlikely]] {
    table_.release();
    return false;
  }
  table_.clean();   // zeroed by allocate(): every entry invalid
  return true;
}

bool AdrenoA2xxPageTable::range_ok(uint32_t address, uint64_t bytes) {
  if (bytes == 0 || (address % kPageBytes) != 0 || (bytes % kPageBytes) != 0) [[unlikely]] return false;
  if (!in_window(address) || bytes > kVaEnd - address) [[unlikely]] return false;
  return true;
}

void AdrenoA2xxPageTable::store(uint32_t index, uint32_t value) {
  // Entries are little-endian 32-bit words; the GPU's walker does not see the CPU caches, so the dword is cleaned by the caller's range clean.
  const ByteView slot = table_.view().subview(uint64_t{index} * 4, 4);
  slot[0] = static_cast<uint8_t>(value);
  slot[1] = static_cast<uint8_t>(value >> 8);
  slot[2] = static_cast<uint8_t>(value >> 16);
  slot[3] = static_cast<uint8_t>(value >> 24);
}

uint32_t AdrenoA2xxPageTable::entry(uint32_t address) const {
  if (!ready() || !in_window(address)) return 0;
  const ConstByteView slot = ConstByteView(table_.view()).subview(uint64_t{page_index(address)} * 4, 4);
  return uint32_t{slot[0]} | uint32_t{slot[1]} << 8 | uint32_t{slot[2]} << 16 | uint32_t{slot[3]} << 24;
}

MapStatus AdrenoA2xxPageTable::map(uint32_t address, uint64_t physical, uint64_t bytes, Access access) {
  if (!ready()) [[unlikely]] return MapStatus::NotReady;
  if (!range_ok(address, bytes) || (physical % kPageBytes) != 0 || physical > 0x100000000ull || bytes > 0x100000000ull - physical) [[unlikely]]
    return MapStatus::BadRange;
  const uint32_t first = page_index(address);
  const uint32_t pages = static_cast<uint32_t>(bytes / kPageBytes);
  for (uint32_t i = 0; i < pages; ++i)
    if (entry_valid(entry(address + i * kPageBytes))) [[unlikely]] return MapStatus::AlreadyMapped;
  for (uint32_t i = 0; i < pages; ++i) store(first + i, page_entry(static_cast<uint32_t>(physical) + i * kPageBytes, access));
  driver::dma_clean(ConstByteView(table_.view()).subview(uint64_t{first} * 4, uint64_t{pages} * 4));
  mapped_ += pages;
  return MapStatus::Done;
}

MapStatus AdrenoA2xxPageTable::unmap(uint32_t address, uint64_t bytes) {
  if (!ready()) [[unlikely]] return MapStatus::NotReady;
  if (!range_ok(address, bytes)) [[unlikely]] return MapStatus::BadRange;
  const uint32_t first = page_index(address);
  const uint32_t pages = static_cast<uint32_t>(bytes / kPageBytes);
  for (uint32_t i = 0; i < pages; ++i)
    if (!entry_valid(entry(address + i * kPageBytes))) [[unlikely]] return MapStatus::NotMapped;
  // Mainline writes 0 (KGSL writes its DIRTY bit 2 alone; with read and write clear the entry is invalid either way).
  for (uint32_t i = 0; i < pages; ++i) store(first + i, 0);
  driver::dma_clean(ConstByteView(table_.view()).subview(uint64_t{first} * 4, uint64_t{pages} * 4));
  mapped_ -= pages;
  return MapStatus::Done;
}

Optional<uint64_t> AdrenoA2xxPageTable::translate(uint32_t address) const {
  const uint32_t value = entry(address);
  if (!entry_valid(value)) return Optional<uint64_t>();
  return uint64_t{value & kPteAddressMask} | (address & (kPageBytes - 1));
}

// --- AdrenoA2xxAddressSpace ---

bool AdrenoA2xxAddressSpace::initialize(allocators::IAllocator& allocator, IMmuInvalidate* invalidate) {
  shutdown();
  space_ = UniquePointer<Space>::make(allocator);
  if (!space_) [[unlikely]] return false;
  if (!space_->ranges.reset(kVaBase, kVaBytes) || !table_.initialize(allocator)) [[unlikely]] {
    space_ = UniquePointer<Space>();
    return false;
  }
  invalidate_ = invalidate;
  return true;
}

void AdrenoA2xxAddressSpace::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  table_.shutdown();
  space_ = UniquePointer<Space>();
}

MapStatus AdrenoA2xxAddressSpace::map(uint64_t physical, uint64_t bytes, Access access, uint32_t* out) {
  if (bytes == 0 || bytes > kVaBytes) [[unlikely]] return MapStatus::BadRange;
  const uint64_t rounded = (bytes + kPageBytes - 1) & ~uint64_t{kPageBytes - 1};
  kernel::ScopedMutex guard(mutex_);
  if (!space_ || !table_.ready()) [[unlikely]] return MapStatus::NotReady;
  const Optional<uint64_t> address = space_->ranges.allocate(rounded, kPageBytes);
  if (!address) return MapStatus::NoSpace;   // full: an ordinary outcome
  const MapStatus status = table_.map(static_cast<uint32_t>(*address), physical, rounded, access);
  if (status != MapStatus::Done) [[unlikely]] {
    (void)space_->ranges.release(*address);
    return status;
  }
  if (invalidate_) invalidate_->invalidate_tlb();
  *out = static_cast<uint32_t>(*address);
  return MapStatus::Done;
}

MapStatus AdrenoA2xxAddressSpace::map_at(uint32_t address, uint64_t physical, uint64_t bytes, Access access) {
  if (bytes == 0 || bytes > kVaBytes || (address & (kPageBytes - 1)) != 0 || !in_window(address)) [[unlikely]] return MapStatus::BadRange;
  const uint64_t rounded = (bytes + kPageBytes - 1) & ~uint64_t{kPageBytes - 1};
  kernel::ScopedMutex guard(mutex_);
  if (!space_ || !table_.ready()) [[unlikely]] return MapStatus::NotReady;
  // Check the table first: reserve() cannot be undone, so it runs only once the pages are known to map.
  for (uint64_t offset = 0; offset < rounded; offset += kPageBytes)
    if (address + offset >= kVaEnd || entry_valid(table_.entry(static_cast<uint32_t>(address + offset)))) [[unlikely]] return MapStatus::AlreadyMapped;
  const MapStatus status = table_.map(address, physical, rounded, access);
  if (status != MapStatus::Done) [[unlikely]] return status;
  if (!space_->ranges.reserve(address, rounded)) [[unlikely]] {
    (void)table_.unmap(address, rounded);
    return MapStatus::AlreadyMapped;   // the allocator handed part of it out already
  }
  if (invalidate_) invalidate_->invalidate_tlb();
  return MapStatus::Done;
}

MapStatus AdrenoA2xxAddressSpace::unmap(uint32_t address) {
  kernel::ScopedMutex guard(mutex_);
  if (!space_ || !table_.ready()) [[unlikely]] return MapStatus::NotReady;
  const Optional<RangeAllocator<kRanges>::Range> range = space_->ranges.allocation_containing(address);
  if (!range || range->start != address) [[unlikely]] return MapStatus::NotMapped;
  const MapStatus status = table_.unmap(address, range->bytes);
  if (status != MapStatus::Done) [[unlikely]] return status;
  if (invalidate_) invalidate_->invalidate_tlb();
  // The address is handed out again only after the TLB was invalidated.
  if (!space_->ranges.release(address)) [[unlikely]] return MapStatus::OutOfMemory;   // the free table is full: the range stays reserved
  return MapStatus::Done;
}

Optional<uint64_t> AdrenoA2xxAddressSpace::translate(uint32_t address) const {
  kernel::ScopedMutex guard(mutex_);
  return table_.translate(address);
}

}  // namespace hardware::adreno_a2xx
