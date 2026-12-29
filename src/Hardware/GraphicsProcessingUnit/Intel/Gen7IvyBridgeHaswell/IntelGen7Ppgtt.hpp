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

// The Gen7 PPGTTs of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 9 ("Aliasing PPGTT"): a two-level table covering 2 GiB whose 512
// page-directory entries live in 512 consecutive GGTT slots (the first a multiple of 16), page tables of 1024 entries, the chip's PTE format
// (Haswell's 0x7f0 address form with cache values below 8, Bay Trail's writable bit), the 40-bit PDE form on every chip, and one shared
// scratch page table whose 1024 entries map the scratch page (uncached, read-only on Bay Trail) behind every directory entry without a
// table of its own.
//
// The same class is the aliasing PPGTT (the kernel's own address space, which every engine loads at bring-up) and each per-process PPGTT
// ("one address space per process": each takes its own 512 slots); IntelGen7Requests switches between them from the ring. Changing a
// directory entry follows the procedure of section 9: the entries written through BAR 0, the last one read back, GFX_FLSH_CNTL_GEN6. Each
// change of the directory or of a present entry advances generation(): an engine that loaded an older generation of this space must reload
// it (section 10 "Switching address spaces") before its next request.
//
// The GGTT slots come through IIntelGen7DirectorySlots; IntelGen7GgttDirectorySlots implements it over the MemoryAndSubmission unit's
// GGTT (whose shadow keeps the entries for resume). The wave 1 IntelMemAliasingPpgtt is not used on Gen7: its scratch table is writable on
// Bay Trail and its Haswell eDRAM entries carry cache value 8 (integration requests R2, R3).
//
// Threading: one mutex per PPGTT around map, unmap and the directory writes; translate() takes it too.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Workarounds.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_mem {
class IntelMemGgtt;
}

namespace hardware::intel_gen7 {

// Where a directory's 512 entries go.
class IIntelGen7DirectorySlots {
 public:
  // Reserves 512 consecutive GGTT slots starting at a multiple of 16 (2 MiB of GGTT space that then maps nothing else). NoSpace when the
  // GGTT has no such range.
  [[nodiscard]] virtual intel_mem::MemStatus allocate_directory(uint64_t* first_slot) = 0;
  // Section 9 "Procedure to change PDEs": `entries` written at the slots from `first_slot`, the last one read back, then the GGTT flush.
  [[nodiscard]] virtual intel_mem::MemStatus write_directory(uint64_t first_slot, ArrayView<const uint32_t> entries) = 0;
  virtual void release_directory(uint64_t first_slot) = 0;

 protected:
  ~IIntelGen7DirectorySlots() = default;
};

// Over the MemoryAndSubmission unit's GGTT: a 2 MiB allocation aligned to 64 KiB (slot = address / 4 KiB), entries through bind_raw (which
// reads the last back and flushes, and keeps them in its shadow so that the GGTT restore after resume writes them again).
class IntelGen7GgttDirectorySlots final : public IIntelGen7DirectorySlots {
 public:
  explicit IntelGen7GgttDirectorySlots(intel_mem::IntelMemGgtt& ggtt) : ggtt_(ggtt) {}
  intel_mem::MemStatus allocate_directory(uint64_t* first_slot) override;
  intel_mem::MemStatus write_directory(uint64_t first_slot, ArrayView<const uint32_t> entries) override;
  void release_directory(uint64_t first_slot) override;

 private:
  intel_mem::IntelMemGgtt& ggtt_;
};

// The scratch page and the scratch page table every PPGTT of the device shares (section 9 "Scratch").
class IntelGen7PpgttScratch {
 public:
  IntelGen7PpgttScratch() = default;
  IntelGen7PpgttScratch(const IntelGen7PpgttScratch&) = delete;
  IntelGen7PpgttScratch& operator=(const IntelGen7PpgttScratch&) = delete;

  // Allocates the page (zeroed) and the table (1024 scratch entries) below 4 GiB. OutOfMemory leaves nothing allocated.
  [[nodiscard]] intel_mem::MemStatus initialize(const Gen7Variant& variant, allocators::IAllocator& allocator);
  void release();
  bool ready() const { return ready_; }
  uint64_t page() const { return page_.bus(); }
  uint64_t table() const { return table_.bus(); }
  uint32_t pte() const { return pte_; }   // the scratch page's PPGTT entry
  uint32_t pde() const { return pde_; }   // a directory entry pointing at the scratch table

 private:
  driver::DmaBuffer page_, table_;
  uint32_t pte_ = 0, pde_ = 0;
  bool ready_ = false;
};

// What a mapping is: the usage (section 9's cache choice) and, on Bay Trail, read-only.
struct Gen7Mapping {
  Gen7Usage usage = Gen7Usage::Shared;
  bool read_only = false;   // Bay Trail only (the other chips' entries have no writable bit: BadArgument there)
};

class IntelGen7Ppgtt {
 public:
  static constexpr uint64_t kSpace = 2ull << 30;   // 31 address bits
  static constexpr uint64_t kPage = 4096;

  IntelGen7Ppgtt(const Gen7Variant& variant, allocators::IAllocator& allocator, IIntelGen7DirectorySlots& slots,
                 const IntelGen7PpgttScratch& scratch);
  ~IntelGen7Ppgtt() { shutdown(); }
  IntelGen7Ppgtt(const IntelGen7Ppgtt&) = delete;
  IntelGen7Ppgtt& operator=(const IntelGen7Ppgtt&) = delete;

  // Allocates the directory's GGTT slots and the root table, and writes the 512 entries (every one on the scratch table). NotReady without
  // a ready scratch; Busy when already initialized; OutOfMemory / NoSpace / the slot writer's status otherwise (nothing kept).
  [[nodiscard]] intel_mem::MemStatus initialize();
  // Gives the slots back and frees every table. No engine may have this space loaded any more.
  void shutdown();
  bool ready() const { return ready_; }

  // Maps [address, address + bytes) of the 2 GiB space to physically contiguous memory from `physical`. BadArgument for an unaligned or
  // empty range, one past 2 GiB, a physical range wider than the chip's PTE address bits (40, Haswell 39), or a mapping the chip cannot
  // express; AlreadyMapped (Busy) when part of it is mapped; OutOfMemory for a page table (what this call mapped is taken out again).
  [[nodiscard]] intel_mem::MemStatus map(uint64_t address, uint64_t physical, uint64_t bytes, const Gen7Mapping& mapping);
  // Back to scratch; pages not mapped are passed over. BadArgument for a bad range.
  [[nodiscard]] intel_mem::MemStatus unmap(uint64_t address, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t address) const;
  // The PTE that maps `address` (the scratch entry when nothing does), for tests and fault reports. False before initialize() or past 2 GiB.
  [[nodiscard]] bool entry(uint64_t address, uint32_t* pte) const;

  // RING_PP_DIR_BASE for this space ((first slot x 4) << 10).
  uint32_t pp_dir() const { return pp_dir_; }
  uint64_t first_slot() const { return first_slot_; }
  // Advanced by every directory write and every unmap (and by a map that replaced a scratch entry an engine may have cached).
  uint64_t generation() const { return __atomic_load_n(&generation_, __ATOMIC_ACQUIRE); }
  uint32_t page_tables() const;

 private:
  class Format final : public driver::IPageTableFormat {
   public:
    Gen7Variant variant;
    uint32_t scratch_pde = 0, scratch_pte = 0;
    uint64_t table_entry(uint64_t table, uint32_t level) const override;
    uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
    bool present(uint64_t entry, uint32_t level) const override;
    bool is_block(uint64_t, uint32_t) const override { return false; }
    uint64_t table_address(uint64_t entry, uint32_t level) const override;
    uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
    uint64_t empty_entry(uint32_t level) const override { return level == 0 ? scratch_pde : scratch_pte; }
    void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }
  };
  // Copies the root table's entries that changed into the GGTT slots. Called with the mutex held.
  [[nodiscard]] intel_mem::MemStatus sync_directory();
  void bump() { __atomic_add_fetch(&generation_, 1, __ATOMIC_ACQ_REL); }

  Gen7Variant variant_;
  IIntelGen7DirectorySlots& slots_;
  const IntelGen7PpgttScratch& scratch_;
  Format format_;
  driver::PageTableBuilder tables_;
  mutable kernel::Mutex mutex_;
  uint32_t mirror_[kPpgttDirectoryEntries] = {};   // what the GGTT slots hold
  uint64_t first_slot_ = 0;
  uint64_t generation_ = 0;
  uint32_t pp_dir_ = 0;
  bool slots_held_ = false;
  bool ready_ = false;
};

// Section 7 step 8: GAC_ECO_BITS bits 9:8 = 3; GAM_ECOCHK bits 4:3 = 3 on Haswell (write-back), bit 3 set and bit 4 clear on Ivy Bridge
// and Bay Trail. Read-modify-write.
RegisterOpList ppgtt_global_ops(const Gen7Variant& variant);
// The per-engine enable of section 9 (done in the ring bring-up): RING_PP_DIR_DCLV = 0xffffffff, RING_PP_DIR_BASE = pp_dir,
// RING_MODE_GEN7 masked-enable bit 9.
RegisterOpList ppgtt_engine_ops(uint32_t engine_base, uint32_t pp_dir);

}  // namespace hardware::intel_gen7
