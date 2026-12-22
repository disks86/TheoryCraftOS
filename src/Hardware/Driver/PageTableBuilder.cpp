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

#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::driver {

bool PageTableShape::valid() const {
  if (levels == 0 || levels > kMaxLevels || (entry_bytes != 4 && entry_bytes != 8) || page_shift < 10 || page_shift > 30) return false;
  uint32_t bits = page_shift;
  for (uint32_t i = 0; i < levels; ++i) {
    if (index_bits[i] == 0 || index_bits[i] > 20) return false;
    bits += index_bits[i];
  }
  return bits <= 64;
}

uint32_t PageTableShape::span_shift(uint32_t level) const {
  uint32_t shift = page_shift;
  for (uint32_t i = level + 1; i < levels; ++i) shift += index_bits[i];
  return shift;
}

ByteView PageTableBuilder::table_view(uint64_t table, uint32_t level) const { return ByteView(dma_pointer(table), shape_.table_bytes(level)); }

uint64_t PageTableBuilder::load(uint64_t table, uint64_t index) const {
  // (the caller's index is below the table's entry count; the view checks it again)
  const ByteView bytes(dma_pointer(table) + index * shape_.entry_bytes, shape_.entry_bytes);
  uint64_t value = 0;
  for (uint32_t i = 0; i < shape_.entry_bytes; ++i) {
    const uint32_t at = shape_.big_endian ? shape_.entry_bytes - 1 - i : i;
    value |= uint64_t{bytes[at]} << (8 * i);
  }
  return value;
}

void PageTableBuilder::store(uint64_t table, uint64_t index, uint64_t value) const {
  const ByteView bytes(dma_pointer(table) + index * shape_.entry_bytes, shape_.entry_bytes);
  for (uint32_t i = 0; i < shape_.entry_bytes; ++i) {
    const uint32_t at = shape_.big_endian ? shape_.entry_bytes - 1 - i : i;
    bytes[at] = static_cast<uint8_t>(value >> (8 * i));
  }
}

uint64_t PageTableBuilder::new_table(uint32_t level) {
  const uint64_t bytes = shape_.table_bytes(level);
  // Aligned to its own size (devices take table addresses without the low bits), at least a cache line.
  uint64_t alignment = kCacheLineBytes;
  while (alignment < bytes && alignment < 4096) alignment <<= 1;
  if (bytes > 4096) alignment = 4096;
  if (!tables_.reserve(tables_.count() + 1)) [[unlikely]] return 0;
  void* memory = below_4g_ ? allocator_.allocate_dma(bytes, alignment) : allocator_.allocate_device(bytes, alignment);
  if (!memory) [[unlikely]] return 0;
  const uint64_t table = dma_bus_address(memory);
  const uint64_t empty = format_.empty_entry(level);
  const uint64_t count = uint64_t{1} << shape_.index_bits[level];
  for (uint64_t i = 0; i < count; ++i) store(table, i, empty);
  format_.entries_written(table_view(table, level), true);
  (void)tables_.push_back(table);   // (reserved above: cannot fail)
  return table;
}

bool PageTableBuilder::initialize(const PageTableShape& shape, bool below_4g) {
  shutdown();
  if (!shape.valid()) [[unlikely]] return false;
  shape_ = shape;
  below_4g_ = below_4g;
  root_ = new_table(0);
  return root_ != 0;
}

void PageTableBuilder::shutdown() {
  for (const uint64_t table : tables_.view()) allocator_.deallocate(dma_pointer(table));
  tables_.clear();
  root_ = 0;
}

bool PageTableBuilder::range_ok(uint64_t address, uint64_t bytes, uint32_t leaf_level) const {
  const uint64_t span = uint64_t{1} << shape_.span_shift(leaf_level);
  const uint32_t bits = shape_.address_bits();
  const uint64_t limit = bits >= 64 ? UINT64_MAX : (uint64_t{1} << bits) - 1;   // the last address there is
  if (bytes == 0 || (address & (span - 1)) != 0 || (bytes & (span - 1)) != 0) return false;
  return address <= limit && bytes - 1 <= limit - address;
}

uint64_t PageTableBuilder::walk(uint64_t address, uint32_t leaf_level, bool create) {
  uint64_t table = root_;
  for (uint32_t level = 0; level < leaf_level; ++level) {
    const uint64_t index = index_of(address, level);
    const uint64_t entry = load(table, index);
    if (format_.present(entry, level)) {
      if (format_.is_block(entry, level)) return 0;
      table = format_.table_address(entry, level);
      continue;
    }
    if (!create) return 0;
    const uint64_t next = new_table(level + 1);
    if (!next) [[unlikely]] return 0;
    store(table, index, format_.table_entry(next, level));
    format_.entries_written(ByteView(dma_pointer(table) + index * shape_.entry_bytes, shape_.entry_bytes), false);
    table = next;
  }
  return table;
}

PageTableBuilder::Result PageTableBuilder::map(uint64_t address, uint64_t physical, uint64_t bytes, uint64_t flags, uint32_t leaf_level) {
  if (!ready()) [[unlikely]] return Result::NotReady;
  if (leaf_level == UINT32_MAX) leaf_level = shape_.levels - 1u;
  if (leaf_level >= shape_.levels || !range_ok(address, bytes, leaf_level)) [[unlikely]] return Result::BadRange;
  const uint64_t span = uint64_t{1} << shape_.span_shift(leaf_level);
  if ((physical & (span - 1)) != 0) [[unlikely]] return Result::BadRange;
  const uint64_t pages = bytes / span;
  // First pass: nothing of the range may be mapped (by a page here, or by a block or a table below a block-sized slot).
  for (uint64_t i = 0; i < pages; ++i) {
    uint64_t entry = 0;
    uint32_t level = 0;
    const uint64_t at = address + i * span;
    if (!entry_for(at, &entry, &level)) continue;
    if (level > leaf_level) return Result::AlreadyMapped;   // a table sits where the block would go (even an emptied one: it is kept for pages)
    if (format_.present(entry, level) && (level == leaf_level || format_.is_block(entry, level))) return Result::AlreadyMapped;
  }
  for (uint64_t i = 0; i < pages; ++i) {
    const uint64_t at = address + i * span;
    const uint64_t table = walk(at, leaf_level, true);
    if (!table) [[unlikely]] {
      if (i != 0) (void)unmap(address, i * span);
      return Result::OutOfMemory;
    }
    const uint64_t index = index_of(at, leaf_level);
    store(table, index, format_.leaf_entry(physical + i * span, flags, leaf_level));
    // Entries of one table are told in one call per run: here per entry keeps the code simple, and the unit's cache clean works on whole lines anyway.
    format_.entries_written(ByteView(dma_pointer(table) + index * shape_.entry_bytes, shape_.entry_bytes), false);
  }
  return Result::Done;
}

bool PageTableBuilder::unmap(uint64_t address, uint64_t bytes) {
  if (!ready() || !range_ok(address, bytes, shape_.levels - 1u)) [[unlikely]] return false;
  const uint64_t page = uint64_t{1} << shape_.page_shift;
  const uint64_t end_offset = bytes;   // (address + bytes may be exactly 2^64: count offsets instead)
  uint64_t offset = 0;
  // A block is taken out only when the range covers all of it: check before changing anything.
  while (offset < end_offset) {
    uint64_t entry = 0;
    uint32_t level = 0;
    const uint64_t at = address + offset;
    uint64_t step = page;
    if (entry_for(at, &entry, &level) && format_.present(entry, level) && level + 1u < shape_.levels) {
      const uint64_t span = uint64_t{1} << shape_.span_shift(level);
      if ((at & (span - 1)) != 0 || end_offset - offset < span) [[unlikely]] return false;
      step = span;
    } else if (level + 1u < shape_.levels) {
      // A missing table: everything it would cover is unmapped already.
      const uint64_t span = uint64_t{1} << shape_.span_shift(level);
      step = span - (at & (span - 1));
    }
    if (step > end_offset - offset) step = end_offset - offset;
    offset += step;
  }
  offset = 0;
  while (offset < end_offset) {
    const uint64_t at = address + offset;
    uint64_t table = root_;
    uint32_t level = 0;
    uint64_t step = page;
    for (;; ++level) {
      const uint64_t index = index_of(at, level);
      const uint64_t entry = load(table, index);
      const uint64_t span = uint64_t{1} << shape_.span_shift(level);
      if (!format_.present(entry, level)) {
        step = span - (at & (span - 1));
        break;
      }
      if (level + 1u == shape_.levels || format_.is_block(entry, level)) {
        store(table, index, format_.empty_entry(level));
        format_.entries_written(ByteView(dma_pointer(table) + index * shape_.entry_bytes, shape_.entry_bytes), false);
        step = span;
        break;
      }
      table = format_.table_address(entry, level);
    }
    if (step > end_offset - offset) step = end_offset - offset;
    offset += step;
  }
  return true;
}

bool PageTableBuilder::entry_for(uint64_t address, uint64_t* entry, uint32_t* level) const {
  *entry = 0;
  *level = 0;
  if (!ready()) return false;
  uint64_t table = root_;
  for (uint32_t l = 0; l < shape_.levels; ++l) {
    const uint64_t e = load(table, index_of(address, l));
    *entry = e;
    *level = l;
    if (l + 1u == shape_.levels || !format_.present(e, l) || format_.is_block(e, l)) return true;
    table = format_.table_address(e, l);
  }
  return true;
}

Optional<uint64_t> PageTableBuilder::translate(uint64_t address) const {
  uint64_t entry = 0;
  uint32_t level = 0;
  const uint32_t bits = shape_.address_bits();
  if (!ready() || (bits < 64 && (address >> bits) != 0)) return Optional<uint64_t>();
  if (!entry_for(address, &entry, &level) || !format_.present(entry, level)) return Optional<uint64_t>();   // (a miss is an ordinary answer)
  if (level + 1u < shape_.levels && !format_.is_block(entry, level)) return Optional<uint64_t>();
  const uint64_t span = uint64_t{1} << shape_.span_shift(level);
  return Optional<uint64_t>(format_.leaf_address(entry, level) + (address & (span - 1)));
}

}  // namespace hardware::driver
