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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardAddressSpace.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_utgard {

namespace {
constexpr uint64_t kFourGiB = uint64_t{1} << 32;
constexpr uint32_t kVaEndMali400 = 0xFFFFF000;   // (the last page is not handed out either: no range ends at 2^32)
constexpr uint32_t kEntriesPerTable = 1024;

uint64_t round_up_page(uint64_t bytes) { return (bytes + (kPageBytes - 1)) & ~uint64_t{kPageBytes - 1}; }

// A table of 1024 32-bit entries, all `entry`, cleaned to memory.
void fill_table(const driver::DmaBuffer& table, uint32_t entry) {
  ByteWriter writer(table.view());
  for (uint32_t i = 0; i < kEntriesPerTable; ++i) writer.le32(entry);
  table.clean();
}
}  // namespace

driver::PageTableShape MaliUtgardPageFormat::shape() {
  driver::PageTableShape s;
  s.levels = 2;
  s.index_bits[0] = 10;
  s.index_bits[1] = 10;
  s.page_shift = 12;
  s.entry_bytes = 4;
  return s;
}

void TouchedPages::add(uint32_t page) {
  page &= ~uint32_t{kPageBytes - 1};
  for (uint32_t i = 0; i < count; ++i)
    if (pages[i] == page) return;
  if (count == kMax) {
    many = true;
    return;
  }
  pages[count++] = page;
}

bool MaliUtgardAddressSpace::initialize(Model model, uint64_t dlbu_page) {
  kernel::ScopedMutex guard(mutex_);
  if (builder_.ready()) [[unlikely]] return false;
  const bool needs_dlbu = model != Model::Mali400;
  if (needs_dlbu && (dlbu_page == 0 || (dlbu_page & (kPageBytes - 1)) != 0 || dlbu_page >= kFourGiB)) [[unlikely]] return false;
  if (!builder_.initialize(MaliUtgardPageFormat::shape(), true)) [[unlikely]] return false;
  va_end_ = needs_dlbu ? kDlbuPageVa : kVaEndMali400;
  if (!ranges_.reset(kFirstVa, va_end_ - kFirstVa)) [[unlikely]] {
    builder_.shutdown();
    return false;
  }
  if (needs_dlbu) {
    if (builder_.map(kDlbuPageVa, dlbu_page, kPageBytes, kPageDefault) != driver::PageTableBuilder::Result::Done) [[unlikely]] {
      builder_.shutdown();
      return false;
    }
    dlbu_mapped_ = true;
  }
  return true;
}

void MaliUtgardAddressSpace::shutdown() {
  kernel::ScopedMutex guard(mutex_);
  builder_.shutdown();
  (void)ranges_.reset(kFirstVa, 1);
  va_end_ = 0;
  dlbu_mapped_ = false;
}

bool MaliUtgardAddressSpace::ready() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.ready();
}

uint32_t MaliUtgardAddressSpace::directory() const {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(builder_.root());
}

bool MaliUtgardAddressSpace::inside_reservation(uint32_t va, uint64_t bytes) const {
  const Optional<RangeAllocator<kMaxRanges>::Range> range = ranges_.allocation_containing(va);
  if (!range) return false;
  return bytes <= range->bytes - (va - range->start);
}

uint32_t MaliUtgardAddressSpace::directory_entry(uint32_t index) const {
  // The directory is device memory the builder allocated (DmaMemory.hpp: the bus address is the pointer); read as the MMU reads it.
  const ConstByteView directory(driver::dma_pointer(builder_.root()), kPageBytes);
  ByteReader reader(directory.subview(uint64_t{index & (kEntriesPerTable - 1)} * 4, 4));
  return reader.le32();
}

void MaliUtgardAddressSpace::touched_pages(uint32_t va, uint64_t bytes, bool directory_changed, TouchedPages* out) const {
  if (!out || bytes == 0) return;
  if (directory_changed) out->add(static_cast<uint32_t>(builder_.root()));
  const uint32_t first = va >> 22, last = static_cast<uint32_t>((uint64_t{va} + bytes - 1) >> 22);
  for (uint32_t index = first; index <= last && !out->many; ++index) {
    const uint32_t entry = directory_entry(index);
    if (entry & kPagePresent) out->add(entry & 0xFFFFF000u);
  }
}

bool MaliUtgardAddressSpace::reserve(uint64_t bytes, uint64_t alignment, uint32_t* va) {
  if (bytes == 0 || bytes > kFourGiB || alignment < kPageBytes || (alignment & (alignment - 1)) != 0) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return false;
  const Optional<uint64_t> start = ranges_.allocate(round_up_page(bytes), alignment);
  if (!start) return false;   // full: an ordinary outcome
  *va = static_cast<uint32_t>(*start);
  return true;
}

bool MaliUtgardAddressSpace::map_at(uint32_t va, uint64_t physical, uint64_t bytes, uint32_t flags, TouchedPages* touched) {
  if (bytes == 0 || (va & (kPageBytes - 1)) != 0 || (physical & (kPageBytes - 1)) != 0) [[unlikely]] return false;
  const uint64_t rounded = round_up_page(bytes);
  if (physical >= kFourGiB || rounded > kFourGiB - physical) [[unlikely]] return false;   // the GPU masters the bus with 32-bit addresses (4.3)
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready() || !inside_reservation(va, rounded)) [[unlikely]] return false;
  const uint32_t tables_before = builder_.table_count();
  if (builder_.map(va, physical, rounded, flags & kPageFlagMask) != driver::PageTableBuilder::Result::Done) [[unlikely]] return false;
  touched_pages(va, rounded, builder_.table_count() != tables_before, touched);
  return true;
}

bool MaliUtgardAddressSpace::map(uint64_t physical, uint64_t bytes, uint32_t flags, uint32_t* va, TouchedPages* touched) {
  uint32_t start = 0;
  if (!reserve(bytes, kPageBytes, &start)) [[unlikely]] return false;
  if (!map_at(start, physical, bytes, flags, touched)) [[unlikely]] {
    kernel::ScopedMutex guard(mutex_);
    (void)ranges_.release(start);
    return false;
  }
  *va = start;
  return true;
}

bool MaliUtgardAddressSpace::unmap(uint32_t va, uint64_t bytes, TouchedPages* touched) {
  if (bytes == 0 || (va & (kPageBytes - 1)) != 0) [[unlikely]] return false;
  const uint64_t rounded = round_up_page(bytes);
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready() || !inside_reservation(va, rounded)) [[unlikely]] return false;
  if (!builder_.unmap(va, rounded)) [[unlikely]] return false;
  touched_pages(va, rounded, false, touched);
  return true;
}

bool MaliUtgardAddressSpace::release(uint32_t va, TouchedPages* touched) {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) [[unlikely]] return false;
  const Optional<RangeAllocator<kMaxRanges>::Range> range = ranges_.allocation_containing(va);
  if (!range || range->start != va) [[unlikely]] return false;
  if (!builder_.unmap(va, range->bytes)) [[unlikely]] return false;
  touched_pages(va, range->bytes, false, touched);
  return ranges_.release(va);
}

Optional<uint64_t> MaliUtgardAddressSpace::translate(uint32_t va) const {
  kernel::ScopedMutex guard(mutex_);
  if (!builder_.ready()) return {};
  const Optional<uint64_t> page = builder_.translate(va & ~uint32_t{kPageBytes - 1});
  if (!page) return {};
  return *page + (va & (kPageBytes - 1));
}

uint32_t MaliUtgardAddressSpace::entry(uint32_t va) const {
  kernel::ScopedMutex guard(mutex_);
  uint64_t value = 0;
  uint32_t level = 0;
  if (!builder_.ready() || !builder_.entry_for(va, &value, &level) || level != 1) return 0;
  return static_cast<uint32_t>(value);
}

uint32_t MaliUtgardAddressSpace::table_count() const {
  kernel::ScopedMutex guard(mutex_);
  return builder_.table_count();
}

uint32_t MaliUtgardAddressSpace::range_count() const {
  kernel::ScopedMutex guard(mutex_);
  return ranges_.allocation_count();
}

bool MaliUtgardFlushDirectory::initialize(allocators::IAllocator& allocator) {
  shutdown();
  if (!page_.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G) ||
      !table_.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G) ||
      !directory_.allocate(allocator, kPageBytes, kPageBytes, driver::DmaZone::Below4G)) [[unlikely]] {
    shutdown();
    return false;
  }
  page_.clean();
  fill_table(table_, (static_cast<uint32_t>(page_.bus()) & 0xFFFFF000u) | kPageUncached);
  fill_table(directory_, (static_cast<uint32_t>(table_.bus()) & 0xFFFFF000u) | kPagePresent);
  return true;
}

void MaliUtgardFlushDirectory::shutdown() {
  directory_.release();
  table_.release();
  page_.release();
}

}  // namespace hardware::mali_utgard
