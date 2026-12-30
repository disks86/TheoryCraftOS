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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueMmu.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::pvr_rogue {
namespace {

constexpr uint64_t kTableBytes = 4096;
constexpr uint32_t pc_index(uint64_t address) { return static_cast<uint32_t>((address >> 30) & 0x3FF); }
constexpr uint32_t pd_index(uint64_t address) { return static_cast<uint32_t>((address >> 21) & 0x1FF); }
constexpr uint32_t pt_index(uint64_t address) { return static_cast<uint32_t>((address >> 12) & 0x1FF); }

uint64_t load64(ByteView table, uint32_t index) { return ByteReader(table.subview(uint64_t{index} * 8, 8)).le64(); }
uint32_t load32(ByteView table, uint32_t index) { return ByteReader(table.subview(uint64_t{index} * 4, 4)).le32(); }
// Stores an entry and cleans it to memory: the GPU's table walker need not see the CPU's caches.
void store64(ByteView table, uint32_t index, uint64_t value) {
  const ByteView slot = table.subview(uint64_t{index} * 8, 8);
  ByteWriter(slot).le64(value);
  driver::dma_clean(slot);
}
void store32(ByteView table, uint32_t index, uint32_t value) {
  const ByteView slot = table.subview(uint64_t{index} * 4, 4);
  ByteWriter(slot).le32(value);
  driver::dma_clean(slot);
}

}  // namespace

Optional<HeapId> heap_of(uint64_t address, uint64_t bytes) {
  for (uint32_t i = 0; i < static_cast<uint32_t>(HeapId::Count); ++i) {
    const HeapRange& heap = kHeaps[i];
    if (address >= heap.base && address - heap.base < heap.size && bytes <= heap.size - (address - heap.base)) return static_cast<HeapId>(i);
  }
  return {};
}

bool PvrRogueAddressSpace::initialize(bool below_4g, bool entry_parity) {
  shutdown();
  below_4g_ = below_4g;
  entry_parity_ = entry_parity;
  if (!catalogue_.allocate(allocator_, kTableBytes, kTableBytes, below_4g ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere)) [[unlikely]] return false;
  if (catalogue_.bus() >= kGpuAddressLimit) [[unlikely]] {
    catalogue_.release();
    return false;
  }
  catalogue_.clean();
  changed_ = 0;
  return true;
}

void PvrRogueAddressSpace::shutdown() {
  tables_.clear();
  tables_.shrink_to_fit();   // (an address space shut down gives its record memory back too)
  catalogue_.release();
  changed_ = 0;
}

ByteView PvrRogueAddressSpace::table(uint64_t physical) const {
  // Every directory and table address in an entry was written by this class from one of its own 4 KiB tables (the GPU does not write these tables).
  return ByteView(driver::dma_pointer(physical), kTableBytes);
}

uint64_t PvrRogueAddressSpace::directory_of(uint64_t address) const {
  const uint32_t entry = load32(catalogue_.view(), pc_index(address));
  return (entry & kPcValid) ? pc_entry_directory(entry) : 0;
}

uint64_t PvrRogueAddressSpace::table_of(uint64_t address) const {
  const uint64_t directory = directory_of(address);
  if (directory == 0) return 0;
  const uint64_t entry = load64(table(directory), pd_index(address));
  return (entry & kPdValid) ? pd_entry_table(entry) : 0;
}

uint64_t PvrRogueAddressSpace::new_table() {
  driver::DmaBuffer buffer;
  if (!buffer.allocate(allocator_, kTableBytes, kTableBytes, below_4g_ ? driver::DmaZone::Below4G : driver::DmaZone::Anywhere)) [[unlikely]] return 0;
  const uint64_t physical = buffer.bus();
  if (physical >= kGpuAddressLimit) [[unlikely]] return 0;
  buffer.clean();
  if (!tables_.push_back(static_cast<driver::DmaBuffer&&>(buffer))) [[unlikely]] return 0;
  return physical;
}

uint64_t PvrRogueAddressSpace::ensure_table(uint64_t address) {
  uint64_t directory = directory_of(address);
  if (directory == 0) {
    directory = new_table();
    if (directory == 0) [[unlikely]] return 0;
    store32(catalogue_.view(), pc_index(address), pc_entry(directory));
    changed_ |= kMmuCachePc;
  }
  const ByteView pd = table(directory);
  const uint64_t entry = load64(pd, pd_index(address));
  if (entry & kPdValid) return pd_entry_table(entry);
  const uint64_t page_table = new_table();
  if (page_table == 0) [[unlikely]] return 0;
  store64(pd, pd_index(address), pd_entry(page_table));
  changed_ |= kMmuCachePd;
  return page_table;
}

void PvrRogueAddressSpace::store_leaf(uint64_t address, uint64_t value) {
  const uint64_t page_table = table_of(address);
  if (page_table == 0) [[unlikely]] return;
  store64(table(page_table), pt_index(address), value);
  changed_ |= kMmuCachePt;
}

uint64_t PvrRogueAddressSpace::entry(uint64_t address) const {
  if (!ready() || address >= kGpuAddressLimit) return 0;
  const uint64_t page_table = table_of(address);
  return page_table ? load64(table(page_table), pt_index(address)) : 0;
}

Optional<uint64_t> PvrRogueAddressSpace::translate(uint64_t address) const {
  const uint64_t leaf = entry(address);
  if ((leaf & kPteValid) == 0) return {};
  return (leaf & kPhysicalPageMask) | (address & (kGpuPage - 1));
}

PvrRogueAddressSpace::Result PvrRogueAddressSpace::map(uint64_t address, uint64_t physical, uint64_t bytes, uint64_t flags) {
  if (!ready()) [[unlikely]] return Result::NotReady;
  if (bytes == 0 || ((address | physical | bytes) & (kGpuPage - 1)) != 0 || address >= kGpuAddressLimit || bytes > kGpuAddressLimit - address ||
      physical >= kGpuAddressLimit || bytes > kGpuAddressLimit - physical) [[unlikely]] {
    return Result::BadRange;
  }
  for (uint64_t done = 0; done < bytes; done += kGpuPage) {
    if (entry(address + done) & kPteValid) [[unlikely]] return Result::AlreadyMapped;
  }
  for (uint64_t done = 0; done < bytes; done += kGpuPage) {
    if (ensure_table(address + done) == 0) [[unlikely]] {
      // Take out what this call mapped; the tables it created stay (empty) until shutdown.
      for (uint64_t undo = 0; undo < done; undo += kGpuPage) store_leaf(address + undo, 0);
      return Result::OutOfMemory;
    }
    const uint64_t leaf = pt_entry(physical + done, flags);
    store_leaf(address + done, entry_parity_ ? (leaf | pte_parity(address + done, physical + done)) : leaf);
  }
  return Result::Done;
}

bool PvrRogueAddressSpace::unmap(uint64_t address, uint64_t bytes) {
  if (!ready() || bytes == 0 || ((address | bytes) & (kGpuPage - 1)) != 0 || address >= kGpuAddressLimit || bytes > kGpuAddressLimit - address) [[unlikely]] {
    return false;
  }
  for (uint64_t done = 0; done < bytes; done += kGpuPage) {
    if ((entry(address + done) & kPteValid) == 0) [[unlikely]] return false;
  }
  for (uint64_t done = 0; done < bytes; done += kGpuPage) store_leaf(address + done, 0);
  return true;
}

uint32_t PvrRogueAddressSpace::take_flush_flags() {
  const uint32_t changed = changed_;
  changed_ = 0;
  if (changed == 0) return 0;
  return kMmuCachePt | kMmuCacheTlb | kMmuCacheInterrupt | (changed & (kMmuCachePd | kMmuCachePc));
}

bool firmware_heap_layout(FirmwareProcessor processor, FirmwareHeapLayout* out, bool volcanic) {
  if (volcanic && processor == FirmwareProcessor::Mips) [[unlikely]] return false;
  FirmwareHeapLayout heap;
  heap.processor = processor;
  heap.volcanic = volcanic;
  switch (processor) {
    case FirmwareProcessor::Meta:
    case FirmwareProcessor::RiscV:
      heap.log2_size = 25;
      heap.reserved = 0;
      break;
    case FirmwareProcessor::Mips:
      heap.log2_size = 24;
      heap.reserved = 1u << 20;
      break;
    case FirmwareProcessor::None: return false;
  }
  heap.size = uint64_t{1} << heap.log2_size;
  heap.config_area = heap.size - kConfigAreaBytes;
  heap.general_end = heap.size - (heap.reserved > kConfigAreaBytes ? heap.reserved : kConfigAreaBytes);
  *out = heap;
  return true;
}

uint32_t firmware_address(const FirmwareHeapLayout& heap, uint64_t offset, bool cached) {
  switch (heap.processor) {
    case FirmwareProcessor::Meta: {
      const uint32_t address = static_cast<uint32_t>(offset + 0x10000000u);
      return cached ? address : (address | 0x80000000u | 0x60000000u);
    }
    case FirmwareProcessor::RiscV:
      if (heap.volcanic) return static_cast<uint32_t>(offset) | ((cached ? 12u : 4u) << 28);
      return static_cast<uint32_t>(offset) | ((cached ? 6u : 13u) << 28);
    case FirmwareProcessor::Mips: return static_cast<uint32_t>(offset & (heap.size - 1)) | kMipsHeapVirtual;
    case FirmwareProcessor::None: break;
  }
  return 0;
}

bool PvrRogueMipsPageTable::initialize(allocators::IAllocator& allocator, uint32_t heap_log2, uint32_t phys_bus_width) {
  shutdown();
  if (heap_log2 < 12 || heap_log2 > 24) [[unlikely]] return false;
  const uint64_t bytes = uint64_t{1} << (heap_log2 - 12 + 2);
  const uint32_t pages = static_cast<uint32_t>((bytes + 4095) / 4096);
  const driver::DmaZone zone = phys_bus_width > 32 ? driver::DmaZone::Anywhere : driver::DmaZone::Below4G;
  for (uint32_t i = 0; i < pages; ++i) {
    if (!pages_[i].allocate(allocator, 4096, 4096, zone)) [[unlikely]] {
      shutdown();
      return false;
    }
    pages_[i].clean();
  }
  page_count_ = pages;
  heap_mask_ = (uint64_t{1} << heap_log2) - 1;
  phys_bus_width_ = phys_bus_width;
  return true;
}

void PvrRogueMipsPageTable::shutdown() {
  for (driver::DmaBuffer& page : pages_) page.release();
  page_count_ = 0;
  heap_mask_ = 0;
}

bool PvrRogueMipsPageTable::slot(uint32_t fw_address, uint32_t* page, uint32_t* index) const {
  const uint64_t entry_index = (fw_address & heap_mask_) >> 12;
  *page = static_cast<uint32_t>(entry_index / 1024);
  *index = static_cast<uint32_t>(entry_index % 1024);
  return *page < page_count_;
}

bool PvrRogueMipsPageTable::map(uint32_t fw_address, uint64_t physical, uint64_t bytes, bool cached) {
  if (page_count_ == 0 || bytes == 0 || ((fw_address | physical | bytes) & 0xFFF) != 0 || bytes > heap_mask_ + 1 - (fw_address & heap_mask_)) [[unlikely]] {
    return false;
  }
  const uint64_t limit = phys_bus_width_ >= 64 ? UINT64_MAX : (uint64_t{1} << phys_bus_width_);
  if (physical == 0 || physical >= limit || bytes > limit - physical) [[unlikely]] return false;
  for (uint64_t done = 0; done < bytes; done += 4096) {
    uint32_t page, index;
    if (!slot(static_cast<uint32_t>(fw_address + done), &page, &index)) [[unlikely]] return false;
    store32(pages_[page].view(), index, mips_entry(physical + done, cached, phys_bus_width_));
  }
  return true;
}

bool PvrRogueMipsPageTable::unmap(uint32_t fw_address, uint64_t bytes) {
  if (page_count_ == 0 || bytes == 0 || ((fw_address | bytes) & 0xFFF) != 0 || bytes > heap_mask_ + 1 - (fw_address & heap_mask_)) [[unlikely]] return false;
  for (uint64_t done = 0; done < bytes; done += 4096) {
    uint32_t page, index;
    if (!slot(static_cast<uint32_t>(fw_address + done), &page, &index)) [[unlikely]] return false;
    store32(pages_[page].view(), index, 0);
  }
  return true;
}

uint32_t PvrRogueMipsPageTable::entry(uint32_t fw_address) const {
  uint32_t page, index;
  if (page_count_ == 0 || !slot(fw_address, &page, &index)) return 0;
  return load32(pages_[page].view(), index);
}

}  // namespace hardware::pvr_rogue
