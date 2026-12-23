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

// Radeon per-process address spaces (docs/Hardware/AMD/RadeonKmsCore.md 9.3, Cayman and later): the page directory and page table
// geometry, the entry flags of a mapping, the choice of update primitive (copy from the GART table, explicit entries, set-pages), the
// large-fragment split, the reserved first 8 MiB, the lazily allocated page tables, and the 16 hardware contexts (VM IDs) with reuse,
// stealing by oldest fence and the flush decision.
//
// The GPU fills the tables itself. This unit does not build the DMA-ring packets: an update is a list of operations (AmdRadeonVmUpdate)
// that the family unit turns into its three primitives in an IB. The tables live in VRAM buffers the family allocates
// (IAmdRadeonVmTables).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonFamily.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::amd_radeon {

namespace vm {
inline constexpr uint64_t kReservedBytes = 8ull << 20;   // the first 8 MiB of every VM; user mappings start here
inline constexpr uint64_t kIbPoolAddress = 1ull << 20;    // the kernel's IB pool, mapped in every VM
inline constexpr uint32_t kContexts = 16;                 // hardware VM IDs; 0 is the GART context
inline constexpr uint32_t kEntryBytes = 8;
// Mapping flags as user space passes them (GEM_VA) and as the common code keeps them.
inline constexpr uint32_t kPageValid = 1, kPageReadable = 2, kPageWritable = 4, kPageSystem = 8, kPageSnooped = 16;
}  // namespace vm

// 9.3: sizes of the two levels for a VM geometry (7.1 step 3).
struct VmTableGeometry {
  uint32_t block_size = 0;
  uint64_t max_pfn = 0;
  uint64_t directory_entries = 0;   // max_pfn >> block_size
  uint64_t directory_bytes = 0;     // directory_entries * 8 rounded up to a GPU page
  uint64_t table_entries = 0;       // 2^block_size
  uint64_t table_bytes = 0;         // table_entries * 8
  uint64_t alignment = 0;           // min(32768, table_bytes): of the directory and of every table
};
VmTableGeometry vm_table_geometry(const VmGeometry& geometry);
// A page-directory entry: the table's VRAM address with the valid bit.
inline uint64_t vm_directory_entry(uint64_t table_address) { return (table_address & pte::kAddressMask) | pte::kValid; }

// Where a buffer is now.
enum class VmDomain : uint8_t { Cpu, Gtt, Vram };
struct VmPlacement {
  VmDomain domain = VmDomain::Cpu;
  uint64_t offset = 0;          // byte offset inside VRAM or inside the GTT (page aligned)
  bool write_combined = false;
  bool uncached = false;
};
// 9.3 entry flags of a mapping (pte:: bits): readable and writable from the user's flags (vm::kPage*), writable dropped for a read-only
// user-pointer buffer; valid in VRAM or GTT; system in GTT; snooped in GTT unless write-combined or uncached.
uint64_t vm_entry_flags(uint32_t user_flags, bool read_only_user_pointer, const VmPlacement& placement);

// 9.3 update primitives.
enum class VmUpdateKind : uint8_t { CopyFromGart, Write, Set };
// Valid, system, readable and writable all set: copy from the GART table; else system pages or fewer than 3 entries: explicit entries;
// else set-pages.
VmUpdateKind vm_choose_update(uint64_t flags, uint32_t count);

// The GART as the VM update sees it: where the table is, and the entry it holds for a GTT offset.
class IAmdRadeonVmGart {
 public:
  virtual uint64_t gart_table_address() = 0;          // GPU address of the GART table (64-bit entries)
  virtual uint64_t gart_entry(uint64_t gtt_offset) = 0;   // the entry of the GTT page holding that offset

 protected:
  IAmdRadeonVmGart() = default;
  ~IAmdRadeonVmGart() = default;
};

// One operation of a table update. `pe` is the GPU address of the first entry written.
struct VmUpdateOp {
  VmUpdateKind kind = VmUpdateKind::Set;
  uint32_t count = 0;          // entries
  uint64_t pe = 0;
  uint64_t address = 0;        // Copy: GPU address of the first GART entry to copy; Set: address of the first entry's page
  uint64_t increment = 0;      // Set: address step per entry
  uint64_t flags = 0;          // Set: pte bits (with the fragment field) OR-ed into every entry
  uint64_t first_value = 0;    // Write: index of the first entry value in AmdRadeonVmUpdate::values()
};

// A list of operations for the family's IB. Write operations take their finished entries from values().
class AmdRadeonVmUpdate {
 public:
  explicit AmdRadeonVmUpdate(allocators::IAllocator& allocator) : ops_(allocator), values_(allocator) {}
  ArrayView<const VmUpdateOp> ops() const { return ops_.view(); }
  ArrayView<const uint64_t> values() const { return values_.view(); }
  void clear() {
    ops_.clear();
    values_.clear();
  }
  // Total entries written by all operations.
  uint64_t entries() const;

  // The "set pages" step of 9.3: `count` entries from `pe`, the first mapping `address` and each next one `increment` further, with
  // `flags`. Chooses the primitive; system addresses go through the GART (`gart` may be null only when flags has no system bit).
  [[nodiscard]] bool set_pages(uint64_t pe, uint64_t address, uint32_t count, uint64_t increment, uint64_t flags, IAmdRadeonVmGart* gart);
  // 9.3 large fragments: the entries from `pe_start` to `pe_end` (bytes, exclusive) map pages from `address` on, 4 KiB apart. For
  // valid, non-system runs the middle part aligned to the fragment size gets the fragment field (256 KiB on Cayman and Aruba, else 64
  // KiB); the unaligned head and tail are 4 KiB entries.
  [[nodiscard]] bool fragment_pages(const AmdRadeonChip& chip, uint64_t pe_start, uint64_t pe_end, uint64_t address, uint64_t flags,
                                    IAmdRadeonVmGart* gart);

 private:
  List<VmUpdateOp> ops_;
  List<uint64_t> values_;
};

// The family's VRAM buffers for page tables.
class IAmdRadeonVmTables {
 public:
  // A zeroed-or-not buffer of `bytes` at `alignment` in VRAM (pinned while the VM lives); false when VRAM is full.
  [[nodiscard]] virtual bool allocate_table(uint64_t bytes, uint64_t alignment, uint64_t* gpu_address) = 0;
  virtual void free_table(uint64_t gpu_address) = 0;

 protected:
  IAmdRadeonVmTables() = default;
  ~IAmdRadeonVmTables() = default;
};

enum class VmStatus : uint8_t { Ok, OutOfMemory, BadRange, NotReady };

// One per-process address space.
class AmdRadeonVm {
 public:
  AmdRadeonVm(allocators::IAllocator& allocator, const AmdRadeonChip& chip, IAmdRadeonVmTables& tables)
      : chip_(chip), tables_(tables), directory_(allocator) {}
  ~AmdRadeonVm() { shutdown(); }
  AmdRadeonVm(const AmdRadeonVm&) = delete;
  AmdRadeonVm& operator=(const AmdRadeonVm&) = delete;

  // Allocates the page directory. `vram_base_offset` is added to VRAM offsets to make entry addresses.
  [[nodiscard]] VmStatus init(const VmGeometry& geometry, uint64_t vram_base_offset);
  // Frees every table and the directory.
  void shutdown();
  bool ready() const { return directory_address_ != 0; }
  const VmTableGeometry& geometry() const { return geometry_; }
  uint64_t directory_address() const { return directory_address_; }
  // The family moved the directory (it is an evictable buffer): the address the next flush must use (9.3).
  void set_directory_address(uint64_t address) { directory_address_ = address; }
  // The VRAM address of page table `index`, or 0 while it does not exist.
  uint64_t table_address(uint64_t index) const;
  uint64_t table_count() const { return table_count_; }
  // Counts every update that changed entries; the VM ID's flush decision compares it (9.3).
  uint64_t generation() const { return generation_; }

  // Maps [va, va + bytes) (GPU pages) to a buffer at `placement` with the user's flags; allocates and clears missing page tables and
  // writes the directory entries for them. The operations go to `update` (cleared first). BadRange: unaligned, empty, or beyond the VM.
  // OutOfMemory: a table or the list could not be allocated; nothing changed then (tables allocated by this call are freed).
  [[nodiscard]] VmStatus map(uint64_t va, uint64_t bytes, const VmPlacement& placement, uint32_t user_flags, bool read_only_user_pointer,
                             IAmdRadeonVmGart* gart, AmdRadeonVmUpdate& update);
  // Clears the entries of [va, va + bytes): written as invalid entries (no tables are allocated for it).
  [[nodiscard]] VmStatus unmap(uint64_t va, uint64_t bytes, AmdRadeonVmUpdate& update);

 private:
  [[nodiscard]] VmStatus check_range(uint64_t va, uint64_t bytes) const;
  void settle_tables(uint64_t first_pde, uint64_t last_pde, bool keep);
  [[nodiscard]] VmStatus ensure_tables(uint64_t first_pde, uint64_t last_pde, AmdRadeonVmUpdate& update);
  [[nodiscard]] bool write_ptes(uint64_t first_pfn, uint64_t end_pfn, uint64_t address, uint64_t increment, uint64_t flags,
                                IAmdRadeonVmGart* gart, AmdRadeonVmUpdate& update);

  AmdRadeonChip chip_;
  IAmdRadeonVmTables& tables_;
  VmTableGeometry geometry_;
  List<uint64_t> directory_;      // shadow: the table address of each directory entry (0: none)
  uint64_t directory_address_ = 0;
  uint64_t vram_base_offset_ = 0;
  uint64_t table_count_ = 0;
  uint64_t generation_ = 0;
};

// The per-ring state of one client's VM for ID assignment.
struct VmIdState {
  uint32_t id = 0;                  // 0: none yet
  RingFence last_use;               // the fence of the last submission that used the ID for this VM
  uint64_t flushed_directory = ~0ull;
  uint64_t flushed_generation = 0;
  bool flushed = false;
};
struct VmClient {
  VmIdState rings[kRingCount];
};

// 9.3: the 16 hardware contexts of one device.
class AmdRadeonVmIds {
 public:
  struct Grab {
    uint32_t id = 0;
    RingFence wait;     // a stolen ID: the caller syncs to this fence before using the ID (invalid: nothing to wait for)
    bool changed = false;
  };
  // An ID for `client` on `ring`: the old one if this client was its last user, else a free one, else the one whose last use is the
  // oldest fence (one last used on the same ring first).
  Grab grab(VmClient& client, RingIndex ring);
  // After the submission: `fence` is the last use of the client's ID.
  void used(VmClient& client, RingIndex ring, const RingFence& fence);
  // Whether the family "VM flush" packet is needed before the submission (ID changed, directory moved, tables changed since the last
  // flush); records the flush when it answers true.
  bool needs_flush(VmClient& client, RingIndex ring, uint64_t directory_address, uint64_t generation);
  // A client goes away: its IDs stay assigned to their last fences (they are taken again by age).
  void forget(VmClient& client);
  // After a GPU reset every ID is free again.
  void reset();
  RingFence active(uint32_t id) const;

 private:
  mutable kernel::Mutex lock_;
  RingFence active_[vm::kContexts];
};

}  // namespace hardware::amd_radeon
