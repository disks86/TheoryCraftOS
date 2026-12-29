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
// Per-process page tables of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 9.3), with the page-reclaim list of 9.4.1 built while
// unmapping and the cached page-table choice of 9.4.2.
//
// Five levels of 512 eight-byte entries (level 4 is the root; 48 address bits, 57 on Crescent Island). Leaves are 4 KiB entries at
// level 0, 2 MiB at level 1 and 1 GiB at level 2 (the huge bit 7). 64 KiB pages take one of two forms:
//   - a compact table: a level-1 entry with bit 6 points at a table of 32 entries of 64 KiB each. It covers a whole 2 MiB range and
//     cannot be mixed with 4 KiB pages; it is used for local memory when one mapping covers the whole 2 MiB range with 64 KiB aligned
//     memory;
//   - otherwise sixteen 4 KiB entries with bit 8 (the 64 KiB group hint) wherever an aligned 64 KiB block of the mapping is backed by
//     aligned memory.
// Unmapped entries are null entries (bit 9, with the huge bit at levels 1 and 2) and the levels above point at scratch tables full of
// such entries; without scratch they are 0 and an access faults.
//
// This walker is the unit's own: driver::PageTableBuilder has one table size per level and cannot hold the 32-entry compact tables.
//
// Rules of the interface: a failed map or unmap changes nothing (map checks the range first and takes out what it wrote when memory
// runs out; unmap refuses to cut a huge page, a compact table or a 64 KiB group). Emptied tables are freed at once. TLB invalidation
// after a change is the caller's (9.4). Not synchronized: the VM's owner serialises; map allocates, so not under a spin lock or in an
// interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageReclaim.hpp"
#include "ObjectContainer/Hive.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::intel_xe2 {

namespace pte {
inline constexpr uint64_t kPresent = 1u << 0;
inline constexpr uint64_t kWritable = 1u << 1;
inline constexpr uint64_t kPat0 = 1u << 3;
inline constexpr uint64_t kPat1 = 1u << 4;
inline constexpr uint64_t kCompactTable = 1u << 6;   // a level-1 table entry: the table below is a compact 64 KiB table
inline constexpr uint64_t kPat2Level0 = 1u << 7;     // PAT bit 2 of a level-0 entry
inline constexpr uint64_t kHuge = 1u << 7;           // a level-1 or level-2 leaf
inline constexpr uint64_t kGroup64K = 1u << 8;       // a level-0 entry of a 64 KiB group
inline constexpr uint64_t kNull = 1u << 9;
inline constexpr uint64_t kAtomic = 1u << 10;
inline constexpr uint64_t kDevice = 1u << 11;        // local memory
inline constexpr uint64_t kPat2Huge = 1u << 12;      // PAT bit 2 of a huge entry
inline constexpr uint64_t kPat4 = 1ull << 61;
inline constexpr uint64_t kPat3 = 1ull << 62;
inline constexpr uint64_t kAddressMask = 0x000FFFFFFFFFF000ull;   // bits 51:12
}  // namespace pte

inline constexpr uint32_t kPtLevels = 5;
inline constexpr uint32_t kPtEntries = 512;
inline constexpr uint32_t kPtCompactEntries = 32;
inline constexpr uint64_t kPage64K = 1u << 16;
constexpr uint32_t pt_shift(uint32_t level) { return 12 + 9 * level; }

enum class Xe2PageSize : uint8_t { Size4K, Size64K, Size2M, Size1G };

struct Xe2PteFlags {
  uint8_t pat_index = 0;        // 0 to 31 (9.5)
  bool writable = true;
  bool device_memory = false;   // local memory (bit 11)
  bool atomic = false;          // atomics do not fault (bit 10, page-fault mode)
};

// The encoders of 9.3. `level` is 0 for a 4 KiB (or 64 KiB group) entry, 1 for 2 MiB, 2 for 1 GiB.
uint64_t pte_leaf(uint64_t address, uint32_t level, const Xe2PteFlags& flags);
// A table entry: bits 0 and 1, the address, PAT bits 0 and 1 only; `compact` sets bit 6 (only meaningful at level 1).
uint64_t pte_table(uint64_t table_address, uint8_t pat_index, bool compact);
// A null entry of level 0, 1 or 2 (present, writable, null, the huge bit above level 0, the PAT index given).
uint64_t pte_null(uint32_t level, uint8_t pat_index);
uint8_t pte_pat_index(uint64_t leaf, uint32_t level);
// The address a leaf maps (masked to its page size: 51:12, 51:21, 51:30).
uint64_t pte_address(uint64_t leaf, uint32_t level);

struct Xe2PtOptions {
  uint8_t va_bits = 48;               // 48, or 57 on Crescent Island (1.5)
  bool scratch = true;                // null entries and scratch tables for unmapped ranges
  uint8_t table_pat_index = 0;        // PAT index of table entries: the uncached index, write-back for tables in cached memory
  uint8_t null_pat_index = 0;         // PAT index of null entries (the write-back index)
  bool require_64k_device = false;    // local memory must be mapped in 64 KiB units (refuse anything else)
  bool coherent_walker = false;       // 9.4.2: the walker snoops the CPU caches, so written entries are not cleaned
  uint32_t reclaim_skip_pat_mask = 0; // PAT indices whose pages are left out of a reclaim list (transient display, 9.4.1 step 2)
  driver::DmaZone zone = driver::DmaZone::Anywhere;
};

enum class PtStatus : uint8_t {
  Ok,
  NotReady,        // initialize() has not succeeded
  BadRange,        // empty, beyond the address bits, or wrapping
  BadAlignment,    // not 4 KiB aligned, or local memory not in 64 KiB units where that is required
  AlreadyMapped,   // part of the range is mapped (map)
  WouldSplit,      // the range cuts a huge page, a compact table or a 64 KiB group (unmap)
  OutOfMemory,     // a table could not be allocated (map: nothing of this call is left mapped)
};
const char* pt_status_name(PtStatus status);

struct Xe2PtLookup {
  bool mapped = false;    // a mapping (a real page or a null mapping) covers the address
  bool null = false;      // a null mapping (or the scratch entry, when `mapped` is false)
  bool compact = false;   // the entry is in a compact 64 KiB table
  uint32_t level = 0;     // of the leaf
  uint64_t entry = 0;
};

class IntelXe2PageTable {
 public:
  explicit IntelXe2PageTable(allocators::IAllocator& allocator) : allocator_(allocator), nodes_(allocator) {}
  ~IntelXe2PageTable() { shutdown(); }
  IntelXe2PageTable(const IntelXe2PageTable&) = delete;
  IntelXe2PageTable& operator=(const IntelXe2PageTable&) = delete;

  // Allocates the root and, with scratch, the two scratch tables (levels 2 and 3). Again after shutdown().
  [[nodiscard]] PtStatus initialize(const Xe2PtOptions& options);
  void shutdown();
  bool ready() const { return root_ != nullptr; }
  // The root table's bus address for the context image (10.3).
  uint64_t root() const;

  // Maps [va, va + bytes) to the contiguous memory at `physical` with the largest pages allowed (no larger than `largest`).
  [[nodiscard]] PtStatus map(uint64_t va, uint64_t physical, uint64_t bytes, const Xe2PteFlags& flags,
                             Xe2PageSize largest = Xe2PageSize::Size1G);
  // A null (sparse) mapping: reads return 0, writes are dropped.
  [[nodiscard]] PtStatus map_null(uint64_t va, uint64_t bytes);
  // Removes every mapping in the range (unmapped parts are skipped). With `reclaim`, every page removed is listed by the rules of
  // 9.4.1 (null mappings and transient-display pages left out; the list is abandoned where a page cannot be listed).
  [[nodiscard]] PtStatus unmap(uint64_t va, uint64_t bytes, Xe2PageReclaimList* reclaim = nullptr);
  // Creates `count` level-0 tables covering [va, va + count x 2 MiB) (va 2 MiB aligned, the range unmapped), filled with the empty
  // entry, and pins them: map refuses the range (AlreadyMapped), unmap skips it, and they live until shutdown(). Their entries are
  // written by someone else (the GPU, through a batch: 9.8), so lookup() and translate() report the range as unmapped. Each table's
  // bus address goes to `tables` (at least `count` long). Nothing is left behind when it fails.
  [[nodiscard]] PtStatus reserve_tables(uint64_t va, uint32_t count, ArrayView<uint64_t> tables);

  // The physical address `va` reaches; empty when unmapped or null.
  Optional<uint64_t> translate(uint64_t va) const;
  Xe2PtLookup lookup(uint64_t va) const;
  // Tables in use: the root, every table below it, and the scratch tables.
  uint64_t table_count() const { return nodes_.count() + (scratch_[0].valid() ? 2u : 0u); }
  // The value an unmapped entry of `level` holds.
  uint64_t empty_entry(uint32_t level) const { return level < kPtLevels ? empty_[level] : 0; }

 private:
  struct Node;
  struct Children {
    Node* at[kPtEntries] = {};
  };
  struct Node {
    driver::DmaBuffer table;
    UniquePointer<Children> children;   // levels 1 to 4
    uint64_t live[kPtEntries / 64] = {};   // entries that hold a mapping or a table
    uint32_t live_count = 0;
    uint8_t level = 0;
    bool compact = false;
    bool pinned = false;   // a reserved table (reserve_tables)
    bool is_live(uint32_t i) const { return ((live[i / 64] >> (i % 64)) & 1u) != 0; }
    void set_live(uint32_t i);
    void clear_live(uint32_t i);
    uint32_t entries() const { return compact ? kPtCompactEntries : kPtEntries; }
  };
  struct MapCall;
  struct UnmapCall;

  static uint64_t load(const Node& node, uint32_t index);
  void store(Node& node, uint32_t index, uint64_t value) const;
  void clean(const Node& node, uint32_t first, uint32_t last) const;
  Node* create(uint8_t level, bool compact);
  void destroy(Node* node);
  [[nodiscard]] PtStatus check_range(uint64_t va, uint64_t bytes) const;
  bool any_live(const Node& node, uint64_t base, uint64_t va, uint64_t end) const;
  bool would_split(const Node& node, uint64_t base, uint64_t va, uint64_t end) const;
  [[nodiscard]] PtStatus map_node(Node& node, uint64_t base, MapCall& call);
  void unmap_node(Node& node, uint64_t base, UnmapCall& call);
  [[nodiscard]] PtStatus map_common(MapCall& call);
  void unpin(uint64_t va, uint64_t end);   // the reserved tables of [va, end), 2 MiB steps

  allocators::IAllocator& allocator_;
  Hive<Node> nodes_;
  Node* root_ = nullptr;
  driver::DmaBuffer scratch_[2];   // [0] level 2 (null 1 GiB entries), [1] level 3 (entries pointing at [0])
  uint64_t empty_[kPtLevels] = {};
  Xe2PtOptions options_;
};

}  // namespace hardware::intel_xe2
