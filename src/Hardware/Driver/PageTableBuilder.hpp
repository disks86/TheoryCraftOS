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

// Builds the page tables of a device's MMU, whatever their shape: the unit says how many levels there are, how many address bits each takes, how big a page
// and an entry are, and how an entry is encoded (an IPageTableFormat); the builder allocates the tables as device memory, fills and clears entries, frees
// tables, and tells the unit which entries changed so that it can clean caches and flush the device's TLB. It covers the formats of the documented GPUs and
// NPUs (Mali LPAE and AArch64 tables, Adreno ARM/IOMMU tables, V3D's flat table, Vivante MMUv1/v2, PowerVR's three levels, Rockchip's two levels of 32-bit
// entries, Intel GGTT/PPGTT, AMD GPUVM, NVIDIA's per-generation formats). The CPU-side IOMMU tables stay with Hardware/Iommu/IommuPageTable.
//
// Not synchronized: the address space that owns it serializes. map() allocates, so it must not run under a spin lock or in an interrupt handler.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::driver {

struct PageTableShape {
  static constexpr uint32_t kMaxLevels = 6;
  uint8_t levels = 2;                       // level 0 is the root
  uint8_t index_bits[kMaxLevels] = {};      // address bits each level takes, root first
  uint8_t page_shift = 12;                  // log2 of the smallest page
  uint8_t entry_bytes = 8;                  // 4 or 8
  bool big_endian = false;                  // entries are stored most significant byte first

  // False for a shape the builder cannot walk (no levels, an entry size other than 4 or 8, more than 64 address bits, a table over 2^20 entries).
  [[nodiscard]] bool valid() const;
  // The address bits below level `level`'s index: the size of what one entry of that level covers is 1 << span_shift(level).
  uint32_t span_shift(uint32_t level) const;
  uint32_t address_bits() const { return span_shift(0) + index_bits[0]; }
  uint64_t table_bytes(uint32_t level) const { return (uint64_t{1} << index_bits[level]) * entry_bytes; }
};

// How the device encodes entries. Implemented by the unit; pure functions of their arguments.
class IPageTableFormat {
 public:
  // An entry of `level` that points at the next level's table at `table_bus_address`.
  virtual uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const = 0;
  // An entry of `level` that maps a page (or a block, when `level` is not the last) at `physical` with the unit's own `flags` (read, write, cache mode...).
  virtual uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const = 0;
  virtual bool present(uint64_t entry, uint32_t level) const = 0;
  // For a present entry of a level that is not the last: does it map a block (true) or point at a table (false)?
  virtual bool is_block(uint64_t entry, uint32_t level) const = 0;
  // The inverses of the two encoders.
  virtual uint64_t table_address(uint64_t entry, uint32_t level) const = 0;
  virtual uint64_t leaf_address(uint64_t entry, uint32_t level) const = 0;
  // The value of an entry that maps nothing (0 for most; some formats point empty entries at a scratch page).
  virtual uint64_t empty_entry(uint32_t level) const { (void)level; return 0; }
  // Entries of a table were written: the unit cleans them to memory if the device's walker does not see the CPU's caches. `fresh` is true for a table that
  // has just been allocated and filled with empty entries, before anything points at it.
  virtual void entries_written(ConstByteView entries, bool fresh) const { (void)entries; (void)fresh; }

 protected:
  constexpr IPageTableFormat() = default;
  ~IPageTableFormat() = default;
};

class PageTableBuilder {
 public:
  enum class Result : uint8_t {
    Done,
    OutOfMemory,     // a table could not be allocated; what was mapped before the failure of this call has been taken out again
    BadRange,        // not page-aligned, empty, or beyond the address bits of the shape
    AlreadyMapped,   // part of the range is mapped; nothing was changed
    NotReady,
  };

  PageTableBuilder(allocators::IAllocator& allocator, const IPageTableFormat& format) : allocator_(allocator), format_(format), tables_(allocator) {}
  ~PageTableBuilder() { shutdown(); }
  PageTableBuilder(const PageTableBuilder&) = delete;
  PageTableBuilder& operator=(const PageTableBuilder&) = delete;

  // Allocates the root table. `below_4g`: tables come from allocate_dma (a device whose table pointers are 32 bits wide).
  [[nodiscard]] bool initialize(const PageTableShape& shape, bool below_4g = false);
  // Frees every table. The device must not walk them any more.
  void shutdown();
  bool ready() const { return root_ != 0; }
  const PageTableShape& shape() const { return shape_; }
  // The bus address of the root table, for the device's base register.
  uint64_t root() const { return root_; }
  uint32_t table_count() const { return static_cast<uint32_t>(tables_.count()); }

  // Maps [address, address + bytes) to [physical, ...) with pages of level `leaf_level` (the last level by default; a lower number maps blocks: `address`,
  // `physical` and `bytes` must then be multiples of that level's span).
  [[nodiscard]] Result map(uint64_t address, uint64_t physical, uint64_t bytes, uint64_t flags, uint32_t leaf_level = UINT32_MAX);
  // Takes [address, address + bytes) out; pages not mapped are passed over. False if the range is bad or cuts a block (which then stays). Tables that become
  // empty are kept for the next map (freed by shutdown()).
  [[nodiscard]] bool unmap(uint64_t address, uint64_t bytes);
  // The physical address `address` maps to, if it is mapped.
  Optional<uint64_t> translate(uint64_t address) const;
  // The entry that maps `address` and its level, for tests and fault reports. False if a table on the way is missing.
  [[nodiscard]] bool entry_for(uint64_t address, uint64_t* entry, uint32_t* level) const;

 private:
  uint64_t load(uint64_t table, uint64_t index) const;
  void store(uint64_t table, uint64_t index, uint64_t value) const;
  ByteView table_view(uint64_t table, uint32_t level) const;
  uint64_t index_of(uint64_t address, uint32_t level) const { return (address >> shape_.span_shift(level)) & ((uint64_t{1} << shape_.index_bits[level]) - 1); }
  // A new table of `level`, filled with empty entries; 0 when there is no memory.
  uint64_t new_table(uint32_t level);
  bool range_ok(uint64_t address, uint64_t bytes, uint32_t leaf_level) const;
  // Walks to the table of `leaf_level` for `address`, allocating the tables on the way when `create`. 0: missing (or no memory, or a block is in the way).
  uint64_t walk(uint64_t address, uint32_t leaf_level, bool create);

  allocators::IAllocator& allocator_;
  const IPageTableFormat& format_;
  PageTableShape shape_;
  List<uint64_t> tables_;     // the bus address of every table allocated (the root first)
  uint64_t root_ = 0;
  bool below_4g_ = false;
};

}  // namespace hardware::driver
