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

// The amdgpu core's page tables (AmdgpuCore.md 9.1, 9.3 to 9.5, 9.11): the GPUVM entry format of a generation as an IPageTableFormat for
// the shared PageTableBuilder (the per-process tables of contexts 1 to 15), a per-process VM over that builder with the VA hole folded and
// physical addresses checked against the generation's PTE address mask, and the GART: context 0's single-level table of PTEs in VRAM,
// written through a CPU mapping of it.
//
// Not synchronized: the owner of a VM or of the GART serializes. AmdCoreVm::map() allocates tables, so it must not run under a spin lock.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreMemory.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_core {

// The entry format of one generation and geometry. The builder's level 0 is the root; level i is PtLevel(levels - 1 - i).
class AmdCorePageFormat final : public driver::IPageTableFormat {
 public:
  // `tables_system`/`tables_snooped`: the tables live in system memory (PDEs get SYSTEM, and SNOOPED when the CPU caches them).
  AmdCorePageFormat(GmcGeneration generation, const AddressingProfile& profile, const PageTableGeometry& geometry, bool tables_system,
                    bool tables_snooped)
      : generation_(generation), profile_(profile), geometry_(geometry), tables_system_(tables_system), tables_snooped_(tables_snooped) {}

  // False for a generation or geometry the builder cannot walk (unknown generation, no levels, more than 6 levels, a shape the builder
  // refuses); `shape` is the builder's shape of the geometry.
  [[nodiscard]] bool shape(driver::PageTableShape* shape) const;
  PtLevel pt_level(uint32_t builder_level) const { return static_cast<PtLevel>(geometry_.levels - 1 - builder_level); }
  GmcGeneration generation() const { return generation_; }
  const AddressingProfile& profile() const { return profile_; }
  const PageTableGeometry& geometry() const { return geometry_; }
  // The value of CONTEXTn_PAGE_TABLE_BASE_ADDR for a root table at `root` (9.7 ring flush step 2): a PDE of the root.
  uint64_t root_pde(uint64_t root) const;
  // Whether a leaf at builder level `level` can be encoded: the PTB always; PDB0 (large pages) where the generation has a PDE_PTE marker.
  bool leaf_allowed(uint32_t level) const;

  uint64_t table_entry(uint64_t table_bus_address, uint32_t level) const override;
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t level) const override;
  bool present(uint64_t entry, uint32_t level) const override;
  bool is_block(uint64_t entry, uint32_t level) const override;
  uint64_t table_address(uint64_t entry, uint32_t level) const override;
  uint64_t leaf_address(uint64_t entry, uint32_t level) const override;
  void entries_written(ConstByteView entries, bool fresh) const override;

 private:
  uint64_t pde(uint64_t table, PtLevel holder) const;

  GmcGeneration generation_;
  AddressingProfile profile_;
  PageTableGeometry geometry_;
  bool tables_system_;
  bool tables_snooped_;
};

enum class VmError : uint8_t {
  kNone,
  kNotReady,        // initialize() was not called or failed
  kBadShape,        // the format cannot be walked
  kBadAddress,      // a VA in the hole or beyond the space, not page-aligned, or a physical range beyond the PTE address mask
  kBadFlags,        // flags overlap the address bits, or a large page where the generation has none
  kAlreadyMapped,
  kOutOfMemory,
};

// A per-process GPU address space (contexts 1 to 15).
class AmdCoreVm {
 public:
  AmdCoreVm(allocators::IAllocator& allocator, const AmdCorePageFormat& format) : format_(format), builder_(allocator, format) {}
  AmdCoreVm(const AmdCoreVm&) = delete;
  AmdCoreVm& operator=(const AmdCoreVm&) = delete;

  [[nodiscard]] VmError initialize(bool below_4g = false);
  bool ready() const { return builder_.ready(); }
  // The root PDE for the context's base register; 0 before initialize().
  uint64_t root_pde() const { return builder_.ready() ? format_.root_pde(builder_.root()) : 0; }
  // Maps [va, va + bytes) (a canonical address, upper half allowed) to [physical, ...) with PTE `flags` (user_pte_flags/kernel_pte_flags).
  // `large`: PDB0 large pages (va, physical and bytes multiples of the PDB0 span).
  [[nodiscard]] VmError map(uint64_t va, uint64_t physical, uint64_t bytes, uint64_t flags, bool large = false);
  [[nodiscard]] bool unmap(uint64_t va, uint64_t bytes);
  [[nodiscard]] Optional<uint64_t> translate(uint64_t va) const;
  [[nodiscard]] bool entry_for(uint64_t va, uint64_t* entry, uint32_t* level) const;
  const driver::PageTableBuilder& builder() const { return builder_; }

 private:
  // The table index of a canonical VA: folded, page-aligned and inside the space; false otherwise.
  [[nodiscard]] bool fold(uint64_t va, uint64_t bytes, uint64_t* folded) const;

  const AmdCorePageFormat& format_;
  driver::PageTableBuilder builder_;
};

// The GART: context 0's flat table, one 8-byte PTE per 4 KiB page of [gart_start, gart_end], stored little-endian in VRAM. `table` is the
// CPU's mapping of the table (gart_bytes / 512 bytes); `table_mc` its MC address.
class AmdCoreGart {
 public:
  AmdCoreGart(const AddressingProfile& profile, ByteView table, uint64_t table_mc, uint64_t gart_start)
      : profile_(profile), table_(table), table_mc_(table_mc), gart_start_(gart_start) {}

  uint64_t pages() const { return table_.size() / 8; }
  uint64_t gart_start() const { return gart_start_; }
  // CONTEXT0_PAGE_TABLE_BASE_ADDR (9.6 step 2): the table's MC address with VALID.
  uint64_t base_pde() const { return table_mc_ | pte::kValid; }
  // Writes one PTE per page of `pages` (bus or VRAM-MC addresses, 4 KiB aligned) from GART page `first`. Nothing is written when a page
  // is beyond the address mask, the flags overlap it, or the range does not fit.
  [[nodiscard]] bool bind(uint64_t first, ArrayView<const uint64_t> pages, uint64_t flags);
  // Clears `count` entries from `first` (an access then faults to the dummy page, 9.6 step 3).
  [[nodiscard]] bool unbind(uint64_t first, uint64_t count);
  // The entry of page `index`, 0 when out of range.
  uint64_t entry(uint64_t index) const;
  // The GART (MC) address of page `index`.
  uint64_t address_of(uint64_t index) const { return gart_start_ + (index << 12); }
  // The first 64 bytes of the table: the "reset magic" (7.3, 15.4).
  ConstByteView reset_magic() const { return table_.size() >= 64 ? ConstByteView(table_).first(64) : ConstByteView(); }

 private:
  void store(uint64_t index, uint64_t value);

  AddressingProfile profile_;
  ByteView table_;
  uint64_t table_mc_;
  uint64_t gart_start_;
};

}  // namespace hardware::amd_core
