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

// Per-process GTTs (docs/Hardware/Intel/MemoryAndSubmission.md 9.3):
//
//  - IntelMemAliasingPpgtt, gen 6 and 7: one 2 GiB space of two levels with 32-bit entries in the GGTT's own format, whose 512 directory
//    entries live in GGTT entries (64 KiB aligned), the PP_DIR_BASE value, and the Sandy Bridge, Ivy Bridge/Valleyview and Haswell enable
//    sequences;
//  - IntelMemPpgtt, gen 8 and later: three, four or five levels of 64-bit entries with the entry bits of each generation (PAT index bits per
//    level, writable, local memory, 2 MiB and 1 GiB leaves, 64 KiB pages through IPS before 12.55 and PS64 from 12.55, xe null pages), and a
//    scratch table at every level so that an unmapped lookup is harmless.
//
// Both build their tables with driver::PageTableBuilder. Not synchronized: the address space's owner serializes map and unmap. TLB
// invalidation after a change of present entries is the caller's (IntelMemTlb::invalidate_ppgtt; gen 6/7: needs_reload()).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgttEntry.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_mem {

class IntelMemGgtt;
class IntelMemUncore;

// ---------------------------------------------------------------- gen 6 and 7

class IntelMemAliasingPpgtt {
 public:
  static constexpr uint32_t kDirectoryEntries = 512;
  static constexpr uint64_t kSpace = 2ull << 30;
  static constexpr uint32_t kGacEcoBits = 0x14090, kGabCtl = 0x24000, kGamEcochk = 0x4090, kGfxMode = 0x2520;
  static constexpr uint32_t kRingMode = 0x29c, kPpDirDclv = 0x220, kPpDirBase = 0x228;

  IntelMemAliasingPpgtt(IntelMemGgtt& ggtt, IntelMemUncore& uncore, allocators::IAllocator& allocator);
  IntelMemAliasingPpgtt(const IntelMemAliasingPpgtt&) = delete;
  IntelMemAliasingPpgtt& operator=(const IntelMemAliasingPpgtt&) = delete;

  // Allocates the scratch page and table, the directory's 512 GGTT entries (64 KiB aligned) and writes them. Unsupported outside gen 6/7.
  [[nodiscard]] MemStatus initialize();
  // 9.3.1 enable, once (and after reset and resume): the global bits of the platform, then per engine RING_MODE (gen 7), PP_DIR_DCLV and
  // PP_DIR_BASE. `engine_bases` are the bases of the engines (4.3).
  [[nodiscard]] MemStatus enable(ArrayView<const uint32_t> engine_bases);
  // The value of RING_PP_DIR_BASE: (first GGTT entry index x 4) << 10.
  uint32_t directory_base() const { return static_cast<uint32_t>((directory_index_ * 4) << 10); }
  uint64_t directory_ggtt_address() const { return directory_index_ * 4096; }

  [[nodiscard]] MemStatus map(uint64_t address, uint64_t physical, uint64_t bytes, CacheLevel cache);
  [[nodiscard]] MemStatus unmap(uint64_t address, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t address) const { return tables_.translate(address); }
  // Set by every change of the directory or of present entries: the next context switch must reload PP_DIR_BASE (9.6).
  bool needs_reload() const { return reload_; }
  void clear_reload() { reload_ = false; }

 private:
  class Format final : public driver::IPageTableFormat {
   public:
    IntelMemDevice device;
    uint64_t scratch_pde = 0, scratch_pte = 0;
    uint64_t table_entry(uint64_t table, uint32_t level) const override;
    uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
    bool present(uint64_t entry, uint32_t level) const override;
    bool is_block(uint64_t, uint32_t) const override { return false; }
    uint64_t table_address(uint64_t entry, uint32_t level) const override;
    uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
    uint64_t empty_entry(uint32_t level) const override { return level == 0 ? scratch_pde : scratch_pte; }
    void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }
  };
  MemStatus sync_directory();

  IntelMemGgtt& ggtt_;
  IntelMemUncore& uncore_;
  allocators::IAllocator& allocator_;
  Format format_;
  driver::PageTableBuilder tables_;
  driver::DmaBuffer scratch_page_, scratch_table_;
  uint64_t directory_index_ = 0;
  uint64_t mirrored_[kDirectoryEntries] = {};
  bool ready_ = false;
  bool reload_ = false;
};

// ---------------------------------------------------------------- gen 8 and later

enum class PageSize : uint8_t { Size4K, Size64K, Size2M, Size1G };
enum class ScratchKind : uint8_t {
  Page,   // a scratch page at the bottom of a scratch table at every level
  Null,   // xe: the leaf scratch is a null entry (bit 9: reads 0, writes dropped)
  None,   // unmapped entries are 0 and fault (xe fault-mode VMs)
};

struct PpgttOptions {
  ScratchKind scratch = ScratchKind::Page;
  bool legacy_32bit = false;   // gen 8 and 9: a context created with a 32-bit space (three levels, four PDPs)
  bool tables_below_4g = false;
};

struct PpgttMapping {
  CacheLevel cache = CacheLevel::Cached;
  int16_t pat_index = -1;   // -1: IntelMemPat::index_for(cache)
  bool read_only = false;   // gen 8 to 10 only (BadArgument from gen 11)
  bool local = false;       // device local memory (discrete)
};

class IntelMemPpgtt {
 public:
  IntelMemPpgtt(const IntelMemDevice& device, allocators::IAllocator& allocator);
  IntelMemPpgtt(const IntelMemPpgtt&) = delete;
  IntelMemPpgtt& operator=(const IntelMemPpgtt&) = delete;

  // Builds the scratch structure and the root. Unsupported before gen 8.
  [[nodiscard]] MemStatus initialize(const PpgttOptions& options = {});
  uint32_t levels() const { return levels_; }
  uint64_t address_bits() const;
  // The root for PDP0 / the context descriptor (PML4 or PML5); with three levels, the four directory addresses for PDP0 to PDP3.
  uint64_t root() const { return tables_.root(); }
  [[nodiscard]] bool pdp(uint32_t index, uint64_t* address) const;

  // Maps [address, address + bytes) to physical memory with pages of `size`. 64 KiB: the range and the memory are 64 KiB aligned and
  // contiguous per 64 KiB block; 2 MiB and 1 GiB leaves need that alignment (1 GiB from gen 12). Nothing is changed on failure.
  [[nodiscard]] MemStatus map(uint64_t address, uint64_t physical, uint64_t bytes, const PpgttMapping& mapping, PageSize size = PageSize::Size4K);
  // xe null pages (sparse binding): reads return 0, writes are dropped. 12.00 and later.
  [[nodiscard]] MemStatus map_null(uint64_t address, uint64_t bytes);
  [[nodiscard]] MemStatus unmap(uint64_t address, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t address) const { return tables_.translate(address); }
  [[nodiscard]] bool entry_for(uint64_t address, uint64_t* entry, uint32_t* builder_level) const { return tables_.entry_for(address, entry, builder_level); }
  // Before 12.55: whether the directory entry over `address` has IPS (64 KiB pages) set.
  bool ips(uint64_t address) const;
  uint64_t scratch_page() const { return scratch_[0].valid() ? scratch_[0].bus() : 0; }

  // The entry encoders, public for tests and for the context image (directory entries carry the directory PAT index).
  uint64_t leaf_bits(uint32_t doc_level, uint32_t pat_index, bool read_only, bool local) const;
  uint64_t directory_bits() const;

 private:
  static constexpr uint64_t kFlagPat = 0x1F, kFlagReadOnly = 1u << 5, kFlagLocal = 1u << 6, kFlagPs64 = 1u << 7, kFlagNull = 1u << 8;
  class Format final : public driver::IPageTableFormat {
   public:
    const IntelMemPpgtt* owner = nullptr;
    uint64_t empty[driver::PageTableShape::kMaxLevels] = {};
    uint64_t table_entry(uint64_t table, uint32_t level) const override;
    uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
    bool present(uint64_t entry, uint32_t level) const override;
    bool is_block(uint64_t entry, uint32_t level) const override;
    uint64_t table_address(uint64_t entry, uint32_t level) const override;
    uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
    uint64_t empty_entry(uint32_t level) const override { return empty[level]; }
    void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }
  };
  uint32_t doc_level(uint32_t builder_level) const { return levels_ - 1 - builder_level; }
  // The 8-byte slot of the directory entry (doc level 1) over `address`; null if that directory does not exist.
  ArrayView<uint64_t> pde_slot(uint64_t address) const;
  void set_ips_if_complete(uint64_t address_2m);
  void clear_ips(uint64_t address, uint64_t bytes);

  IntelMemDevice device_;
  allocators::IAllocator& allocator_;
  Format format_;
  driver::PageTableBuilder tables_;
  driver::DmaBuffer scratch_[driver::PageTableShape::kMaxLevels];   // [0] the page, [k] the table of doc level k - 1
  uint32_t levels_ = 0;
  ScratchKind scratch_kind_ = ScratchKind::Page;
  bool ready_ = false;
};

}  // namespace hardware::intel_mem
