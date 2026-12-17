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

#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware {

// How the entries of a unit's tables look, and what every unit that walks them can do.
struct IommuPageFormat {
  enum class Entries : uint8_t { AmdVi, VtD };
  Entries entries = Entries::AmdVi;
  uint8_t levels = 4;         // 3 (39-bit addresses) or 4 (48)
  bool large_pages = true;    // 2 MiB
  bool coherent = true;       // the units' table walks look into the CPU's caches
};

// Writes the cache lines of a table that a unit reads past the CPU's caches back to memory; nothing when `coherent`.
void iommu_publish(const void* table, uint64_t bytes, bool coherent);

// The tables through which an IOMMU sends the addresses of devices: every address is mapped to itself, or to nothing. Not synchronized. Tables are
// never given back before shutdown(), and map() takes no memory by itself, so it can run under a spin lock that the allocator must not be
// called with: it says when it needs more tables, and add_table() hands them in.
class IommuPageTable {
 public:
  static constexpr uint64_t kPage = 4096, kLargePage = 2u << 20;
  enum class Result : uint8_t { Done, NeedsTables, BadRange };

  // `root` and every other table: kPage zeroed bytes, aligned to kPage, from allocate_table().
  void initialize(IommuPageFormat format, uint64_t* root);
  // Every table back to the allocator. The units must not use them any more.
  void shutdown(allocators::IAllocator& allocator);
  [[nodiscard]] static uint64_t* allocate_table(allocators::IAllocator& allocator);

  bool ready() const { return root_ != nullptr; }
  uint64_t root() const;                      // its physical address
  uint8_t levels() const { return format_.levels; }
  uint64_t limit() const { return uint64_t{1} << (12 + 9 * format_.levels); }

  void add_table(uint64_t* table);
  uint32_t spare_tables() const { return spare_count_; }
  // The most tables that mapping [base, base + bytes) can take.
  uint32_t tables_for(uint64_t base, uint64_t bytes) const;

  // Maps whole pages for reading and writing. What is mapped already stays. After NeedsTables a part may be mapped: call again, or unmap().
  [[nodiscard]] Result map(uint64_t base, uint64_t bytes);
  // Takes whole pages out; those not mapped are passed over. False if the range cuts a large page, which then stays mapped.
  [[nodiscard]] bool unmap(uint64_t base, uint64_t bytes);
  // Does a device reach this address?
  bool is_mapped(uint64_t address) const;

 private:
  uint64_t leaf(uint64_t address, bool large) const;
  uint64_t link(uint64_t table, uint32_t level) const;
  bool present(uint64_t entry) const;
  bool is_leaf(uint64_t entry, uint32_t level) const;
  void store(uint64_t* slot, uint64_t value) const;
  uint64_t* take_table();
  void release(allocators::IAllocator& allocator, uint64_t* table, uint32_t level);

  IommuPageFormat format_;
  uint64_t* root_ = nullptr;
  uint64_t* spare_ = nullptr;     // tables not used yet, linked through their first word
  uint32_t spare_count_ = 0;
};

}  // namespace hardware
