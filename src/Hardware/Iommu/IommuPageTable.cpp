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

#include "Hardware/Iommu/IommuPageTable.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware {

namespace {
constexpr uint64_t kAddressMask = 0x000FFFFFFFFFF000ull;
constexpr uint32_t kEntries = 512;
// AMD-Vi (2.2.3): present, the level of the table an entry leads to (0: it is a page), forced coherent, read, write.
constexpr uint64_t kAmdPresent = 1, kAmdReadWrite = uint64_t{3} << 61;
constexpr uint32_t kAmdNextLevelShift = 9;
// VT-d second-level entries (9.8): read, write, a page at a level above the lowest.
constexpr uint64_t kVtdReadWrite = 3, kVtdLarge = 1u << 7;
// ARM (ARM DDI 0487, D8.3), both stages: valid, a table or (at the lowest level) a page rather than a block, accessed, inner and outer shareable.
constexpr uint64_t kArmValid = 1, kArmTable = 2, kArmAccessed = 1u << 10, kArmInner = 3u << 8, kArmOuter = 2u << 8, kArmNoExecute = uint64_t{1} << 54;
// Stage 1: read and write for unprivileged requests too, one address space's own; which of the context descriptor's memory types.
constexpr uint64_t kArmAllAccess = 1u << 6, kArmNotGlobal = 1u << 11, kArmRegistersIndex = 1u << 2;
// Stage 2: read and write; the memory type itself: write-back, or device (nGnRE).
constexpr uint64_t kArm2ReadWrite = 3u << 6, kArm2Ordinary = 0xFu << 2, kArm2Registers = 1u << 2;
// RISC-V (privileged architecture, 12.4): valid; read, write, for user mode (which requests of devices count as), accessed, dirty.
constexpr uint64_t kRiscvValid = 1, kRiscvLeaf = 0xE, kRiscvPage = 0xD7;
constexpr uint32_t kRiscvPageShift = 10;

// Memory is identity mapped, so a table's address for the CPU and for the unit are the same number. Every address that comes back here was put into an
// entry by link(), from a table of allocate_table(): aligned, and alive until shutdown().
uint64_t address_of(const uint64_t* table) { return reinterpret_cast<uint64_t>(table); }
uint64_t* pointer_to(uint64_t address) { return reinterpret_cast<uint64_t*>(address & kAddressMask); }

uint32_t index_at(uint64_t address, uint32_t level) { return static_cast<uint32_t>(address >> (12 + 9 * (level - 1))) & (kEntries - 1); }
uint64_t load(const uint64_t* slot) { return __atomic_load_n(slot, __ATOMIC_RELAXED); }
}  // namespace

void iommu_barrier() {
#if defined(__aarch64__)
  __asm__ volatile("dsb sy" ::: "memory");
#elif defined(__riscv)
  __asm__ volatile("fence iorw, iorw" ::: "memory");
#else
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
#endif
}

void iommu_publish(const void* table, uint64_t bytes, bool coherent) {
  iommu_barrier();
  if (coherent || bytes == 0) return;
#if defined(__x86_64__)
  const char* const start = static_cast<const char*>(table);
  for (uint64_t at = 0; at < bytes; at += kCacheLineBytes) __builtin_ia32_clflush(start + at);
  __builtin_ia32_clflush(start + bytes - 1);
  __builtin_ia32_mfence();
#elif defined(__aarch64__)
  uint64_t type;
  __asm__ volatile("mrs %0, ctr_el0" : "=r"(type));
  const uint64_t line = uint64_t{4} << ((type >> 16) & 0xF), end = reinterpret_cast<uint64_t>(table) + bytes;
  for (uint64_t at = reinterpret_cast<uint64_t>(table) & ~(line - 1); at < end; at += line) __asm__ volatile("dc civac, %0" :: "r"(at) : "memory");
  iommu_barrier();
#else
  (void)table;   // (RISC-V: the specification has the unit read the tables like a hart would, so nothing asks for this)
#endif
}

void IommuPageTable::initialize(IommuPageFormat format, uint64_t* root) {
  format_ = format;
  root_ = root;
}

uint64_t* IommuPageTable::allocate_table(allocators::IAllocator& allocator) {
  uint64_t* table = static_cast<uint64_t*>(allocator.allocate_aligned(kPage, kPage));
  if (!table) [[unlikely]] return nullptr;
  ArrayView<uint64_t>(table, kEntries).fill(0);
  return table;
}

uint64_t* IommuPageTable::allocate_root(allocators::IAllocator& allocator, IommuPageFormat format) {
  if (!format.wide_root) return allocate_table(allocator);
  uint64_t* table = static_cast<uint64_t*>(allocator.allocate_aligned(4 * kPage, 4 * kPage));
  if (!table) [[unlikely]] return nullptr;
  ArrayView<uint64_t>(table, 4 * kEntries).fill(0);
  return table;
}

uint64_t* IommuPageTable::table_at(uint64_t entry) const {
  return pointer_to(format_.entries == IommuPageFormat::Entries::RiscV ? (entry >> kRiscvPageShift) << 12 : entry);
}

void IommuPageTable::release(allocators::IAllocator& allocator, uint64_t* table, uint32_t level) {
  if (level > 1)
    for (const uint64_t entry : ArrayView<uint64_t>(table, kEntries))
      if (present(entry) && !is_leaf(entry, level)) release(allocator, table_at(entry), level - 1);
  allocator.deallocate(table);
}

void IommuPageTable::shutdown(allocators::IAllocator& allocator) {
  if (root_) release(allocator, root_, format_.levels);
  root_ = nullptr;
  while (spare_) allocator.deallocate(take_table());
}

uint64_t IommuPageTable::root() const { return address_of(root_); }

void IommuPageTable::add_table(uint64_t* table) {
  table[0] = address_of(spare_);
  spare_ = table;
  ++spare_count_;
}

uint64_t* IommuPageTable::take_table() {
  uint64_t* table = spare_;
  if (!table) return nullptr;
  spare_ = pointer_to(table[0]);
  table[0] = 0;
  --spare_count_;
  return table;
}

uint32_t IommuPageTable::tables_for(uint64_t base, uint64_t bytes) const {
  if (bytes == 0) return 0;
  uint32_t count = 0;
  for (uint32_t level = 1; level < format_.levels; ++level) {
    const uint32_t shift = 12 + 9 * level;   // what one table of this level covers
    count += static_cast<uint32_t>(((base + bytes - 1) >> shift) - (base >> shift) + 1);
  }
  return count;
}

uint64_t IommuPageTable::leaf(uint64_t address, bool large, IommuMemory memory) const {
  using Entries = IommuPageFormat::Entries;
  const bool registers = memory == IommuMemory::Registers;
  const uint64_t arm = address | kArmValid | (large ? 0 : kArmTable) | kArmAccessed | (registers ? kArmOuter | kArmNoExecute : kArmInner);
  switch (format_.entries) {
    case Entries::AmdVi: return address | kAmdPresent | kAmdReadWrite;   // (next level 0: a page of the size of its level)
    case Entries::VtD: return address | kVtdReadWrite | (large ? kVtdLarge : 0);
    case Entries::ArmStage1: return arm | kArmAllAccess | kArmNotGlobal | (registers ? kArmRegistersIndex : 0);
    case Entries::ArmStage2: return arm | kArm2ReadWrite | (registers ? kArm2Registers : kArm2Ordinary);
    case Entries::RiscV: return ((address >> 12) << kRiscvPageShift) | kRiscvPage;
  }
  return 0;
}

uint64_t IommuPageTable::link(uint64_t table, uint32_t level) const {
  using Entries = IommuPageFormat::Entries;
  switch (format_.entries) {
    case Entries::AmdVi: return table | kAmdPresent | kAmdReadWrite | (uint64_t{level} << kAmdNextLevelShift);
    case Entries::VtD: return table | kVtdReadWrite;
    case Entries::ArmStage1:
    case Entries::ArmStage2: return table | kArmValid | kArmTable;
    case Entries::RiscV: return ((table >> 12) << kRiscvPageShift) | kRiscvValid;
  }
  return 0;
}

bool IommuPageTable::present(uint64_t entry) const {
  static_assert(kAmdPresent == 1 && kArmValid == 1 && kRiscvValid == 1);
  return entry & (format_.entries == IommuPageFormat::Entries::VtD ? kVtdReadWrite : 1);
}

bool IommuPageTable::is_leaf(uint64_t entry, uint32_t level) const {
  using Entries = IommuPageFormat::Entries;
  if (level == 1) return true;
  switch (format_.entries) {
    case Entries::AmdVi: return ((entry >> kAmdNextLevelShift) & 7) == 0;
    case Entries::VtD: return (entry & kVtdLarge) != 0;
    case Entries::ArmStage1:
    case Entries::ArmStage2: return !(entry & kArmTable);
    case Entries::RiscV: return (entry & kRiscvLeaf) != 0;
  }
  return true;
}

void IommuPageTable::store(uint64_t* slot, uint64_t value) const {
  __atomic_store_n(slot, value, __ATOMIC_RELEASE);   // (a unit may be walking the table)
  if (!format_.coherent) iommu_publish(slot, sizeof(*slot), false);
}

IommuPageTable::Result IommuPageTable::map(uint64_t base, uint64_t bytes, IommuMemory memory) {
  if (!root_ || bytes == 0 || ((base | bytes) & (kPage - 1)) || base >= limit() || bytes > limit() - base) [[unlikely]] return Result::BadRange;
  const uint64_t end = base + bytes;
  while (base < end) {
    const bool want_large = format_.large_pages && (base & (kLargePage - 1)) == 0 && end - base >= kLargePage;
    uint64_t* table = root_;
    uint32_t level = format_.levels;
    bool covered = false;
    while (level > 1) {
      uint64_t* slot = &table[index_at(base, level)];
      const uint64_t entry = load(slot);
      if (present(entry)) {
        if (is_leaf(entry, level)) {
          covered = true;
          break;
        }
        table = table_at(entry);
      } else {
        if (level == 2 && want_large) {
          store(slot, leaf(base, true, memory));
          covered = true;
          break;
        }
        uint64_t* next = take_table();
        if (!next) return Result::NeedsTables;
        iommu_publish(next, kPage, format_.coherent);
        store(slot, link(address_of(next), level - 1));
        table = next;
      }
      --level;
    }
    if (covered) {   // a page of this level is there, or has just been made
      const uint64_t size = uint64_t{1} << (12 + 9 * (level - 1));
      base = (base & ~(size - 1)) + size;
      continue;
    }
    for (uint32_t i = index_at(base, 1); i < kEntries && base < end; ++i, base += kPage)
      if (!present(load(&table[i]))) __atomic_store_n(&table[i], leaf(base, false, memory), __ATOMIC_RELEASE);
    if (!format_.coherent) iommu_publish(table, kPage, false);
  }
  return Result::Done;
}

bool IommuPageTable::unmap(uint64_t base, uint64_t bytes) {
  if (!root_ || bytes == 0 || ((base | bytes) & (kPage - 1)) || base >= limit() || bytes > limit() - base) [[unlikely]] return false;
  const uint64_t end = base + bytes;
  bool whole = true;
  while (base < end) {
    uint64_t* table = root_;
    uint32_t level = format_.levels;
    for (; level > 1; --level) {
      uint64_t* slot = &table[index_at(base, level)];
      const uint64_t entry = load(slot), size = uint64_t{1} << (12 + 9 * (level - 1));
      if (present(entry) && !is_leaf(entry, level)) {
        table = table_at(entry);
        continue;
      }
      if (present(entry)) {
        if ((base & (size - 1)) == 0 && end - base >= size) store(slot, 0);
        else whole = false;
      }
      base = (base & ~(size - 1)) + size;   // (end is below limit(), so this does not wrap)
      break;
    }
    if (level > 1) continue;
    for (uint32_t i = index_at(base, 1); i < kEntries && base < end; ++i, base += kPage) __atomic_store_n(&table[i], uint64_t{0}, __ATOMIC_RELEASE);
    if (!format_.coherent) iommu_publish(table, kPage, false);
  }
  return whole;
}

bool IommuPageTable::is_mapped(uint64_t address) const {
  if (!root_ || address >= limit()) return false;
  const uint64_t* table = root_;
  for (uint32_t level = format_.levels;; --level) {
    const uint64_t entry = load(&table[index_at(address, level)]);
    if (!present(entry)) return false;
    if (is_leaf(entry, level)) return true;
    table = table_at(entry);
  }
}

}  // namespace hardware
