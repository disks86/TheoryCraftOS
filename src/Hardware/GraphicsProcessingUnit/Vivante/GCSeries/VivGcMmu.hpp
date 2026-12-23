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

// The memory management of the GC cores (GCSeries.md section 9):
//
//   VivGcBadPage       the 4 KiB scratch page filled with 0xDEAD55AA that backs every unmapped address (MMUv1 empty entries, MMUv2 safe
//                      address).
//   VivGcMmuv1Format   the MMUv1 table: one level of 512 Ki 32-bit entries, each the physical address of one 4 KiB page of GPU addresses
//                      0x80000000 + n * 4 KiB; empty entries hold the bad page.
//   VivGcMmuv2Format   the MMUv2 MTLB/STLB pair in 4K mode: 1024 + 1024 32-bit entries (PRESENT, EXCEPTION, WRITEABLE, physical bits 39:32
//                      in 11:4, 31:12 in 31:12); empty entries are EXCEPTION.
//   VivGcAddressSpace  one GPU address space on PageTableBuilder: the single MMUv1 space with its linear-window bypass, or one MMUv2 context
//                      with the kernel's range below 4 MiB (the command area is mapped there read-only) and the user range from 4 MiB.
//   VivGcPta           the secure page-table array: 512 64-bit entries, one per context index.
//   VivGcMmu           what a core does with them: the MMUv1 restore writes, the MMUv2 bootstrap restore (non-secure and secure) and the
//                      flush / context-switch blocks of the command stream.
//
// Not synchronized: the owner serializes. Mapping allocates tables, so never under a spin lock or in an interrupt routine.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/PageTableBuilder.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcHardware.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::viv_gc {

inline constexpr uint32_t kBadPagePattern = 0xDEAD55AA;
inline constexpr uint32_t kPageBytes = 4096;

class VivGcBadPage {
 public:
  // 4 KiB below 4 GiB, filled with the pattern and written back. False: no memory.
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator);
  void shutdown() { page_.release(); }
  bool ready() const { return page_.valid(); }
  uint64_t physical() const { return page_.bus(); }
  ByteView view() const { return page_.view(); }

 private:
  driver::DmaBuffer page_;
};

namespace mmuv2 {
inline constexpr uint32_t kPresent = 1u << 0;
inline constexpr uint32_t kException = 1u << 1;
inline constexpr uint32_t kWriteable = 1u << 2;
inline constexpr uint64_t kPhysicalLimit = uint64_t{1} << 40;
// An MTLB or STLB entry for a 4 KiB-aligned physical address below 2^40.
constexpr uint32_t entry(uint64_t physical, uint32_t flags) {
  return static_cast<uint32_t>(physical & 0xFFFFF000u) | (static_cast<uint32_t>((physical >> 32) & 0xFFu) << 4) | flags;
}
constexpr uint64_t entry_address(uint32_t value) { return (value & 0xFFFFF000u) | (uint64_t((value >> 4) & 0xFFu) << 32); }
}  // namespace mmuv2

class VivGcMmuv1Format final : public driver::IPageTableFormat {
 public:
  explicit VivGcMmuv1Format(uint32_t bad_page) : bad_page_(bad_page) {}
  void set_bad_page(uint32_t bad_page) { bad_page_ = bad_page; }
  uint64_t table_entry(uint64_t table, uint32_t) const override { return table; }   // (one level: never asked)
  uint64_t leaf_entry(uint64_t physical, uint64_t, uint32_t) const override { return physical & 0xFFFFF000u; }
  bool present(uint64_t entry, uint32_t) const override { return static_cast<uint32_t>(entry) != bad_page_; }
  bool is_block(uint64_t, uint32_t) const override { return false; }
  uint64_t table_address(uint64_t entry, uint32_t) const override { return entry & 0xFFFFF000u; }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return entry & 0xFFFFF000u; }
  uint64_t empty_entry(uint32_t) const override { return bad_page_; }
  void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }

 private:
  uint32_t bad_page_;
};

class VivGcMmuv2Format final : public driver::IPageTableFormat {
 public:
  uint64_t table_entry(uint64_t table, uint32_t) const override { return mmuv2::entry(table, mmuv2::kPresent); }
  uint64_t leaf_entry(uint64_t physical, uint64_t flags, uint32_t) const override {
    return mmuv2::entry(physical, mmuv2::kPresent | (static_cast<uint32_t>(flags) & mmuv2::kWriteable));
  }
  bool present(uint64_t entry, uint32_t) const override { return (entry & mmuv2::kPresent) != 0; }
  bool is_block(uint64_t, uint32_t) const override { return false; }   // 4K mode, 4 KiB pages only
  uint64_t table_address(uint64_t entry, uint32_t) const override { return mmuv2::entry_address(static_cast<uint32_t>(entry)); }
  uint64_t leaf_address(uint64_t entry, uint32_t) const override { return mmuv2::entry_address(static_cast<uint32_t>(entry)); }
  uint64_t empty_entry(uint32_t) const override { return mmuv2::kException; }
  void entries_written(ConstByteView entries, bool) const override { driver::dma_clean(entries); }
};

enum class MapStatus : uint8_t {
  Done,
  OutOfMemory,      // a page table could not be allocated (nothing changed)
  NoAddressSpace,   // no free GPU address range of that size (an ordinary outcome)
  BadRange,         // not page-aligned, empty, outside the allowed range, or a physical address the table cannot hold
  AlreadyMapped,    // part of the range is mapped (softpin over another buffer)
  ModeConflict,     // MMUv2: a softpin mapping in a context that has kernel-chosen user mappings, or the reverse
  NotReady,
};
const char* map_status_name(MapStatus status);

class VivGcAddressSpace {
 public:
  // MMUv1: GPU addresses 0x80000000 and up go through the table; below that is the linear window.
  static constexpr uint32_t kMmuv1Base = 0x80000000u;
  static constexpr uint64_t kMmuv1Bytes = 0x80000000u;
  // MMUv2: usable 4 KiB .. 4 GiB - 4 KiB; the kernel's range ends at 4 MiB, user space chooses from 4 MiB ("softpin").
  static constexpr uint32_t kKernelStart = 0x1000;
  static constexpr uint32_t kSoftpinStart = 4u << 20;
  static constexpr uint64_t kTop = (uint64_t{1} << 32) - 0x1000;
  // Where the command area is mapped in every MMUv2 context (a choice of this unit: any address below 4 MiB - 512 KiB works).
  static constexpr uint32_t kCommandAreaAddress = 0x00100000u;

  VivGcAddressSpace(allocators::IAllocator& allocator, MmuVersion version) : allocator_(allocator), version_(version) {}
  VivGcAddressSpace(const VivGcAddressSpace&) = delete;
  VivGcAddressSpace& operator=(const VivGcAddressSpace&) = delete;

  // The table (MMUv1, 2 MiB, every entry the bad page) or the MTLB (MMUv2), below 4 GiB. `memory_base` is the linear-window base (MMUv1).
  [[nodiscard]] bool initialize(uint64_t bad_page_physical, uint32_t memory_base);
  void shutdown();
  bool ready() const { return tables_.ready(); }
  MmuVersion version() const { return version_; }
  // The physical address of the MMUv1 table or the MMUv2 MTLB.
  uint64_t root() const { return tables_.root(); }
  // The CPU's view of the root table (the post-mortem dump's MMU object); empty before initialize().
  ConstByteView root_table() const;
  uint32_t memory_base() const { return memory_base_; }

  // One physically contiguous segment at an address this space chooses: on MMUv1 the linear window when the segment fits it
  // ((physical - memory_base) < 0x80000000 - bytes) and `force_mmu` is false, else the table; on MMUv2 the user range.
  [[nodiscard]] MapStatus map(uint64_t physical, uint64_t bytes, bool writeable, bool force_mmu, uint32_t* gpu_address);
  // MMUv2 softpin: at the address user space chose, at or above kSoftpinStart.
  [[nodiscard]] MapStatus map_at(uint32_t gpu_address, uint64_t physical, uint64_t bytes, bool writeable);
  // Pages that are not contiguous (pinned user memory, GEM_USERPTR): one 4 KiB page per entry of `pages`, mapped one after the other
  // through the table (never the MMUv1 linear window), at an address this space chooses (as map() with force_mmu) or, on MMUv2, at a
  // softpin address (as map_at()). Nothing changed unless Done. unmap() takes them out like any other mapping of that size.
  [[nodiscard]] MapStatus map_list(ArrayView<const uint64_t> pages, bool writeable, uint32_t* gpu_address);
  [[nodiscard]] MapStatus map_list_at(uint32_t gpu_address, ArrayView<const uint64_t> pages, bool writeable);
  // MMUv2 kernel range (below 4 MiB) at a fixed address: the command area, read-only.
  [[nodiscard]] MapStatus map_kernel_at(uint32_t gpu_address, uint64_t physical, uint64_t bytes, bool writeable);
  // Takes out what map/map_at/map_kernel_at returned. A linear-window address owns nothing and is accepted. False: not a mapping of this
  // space of that size.
  [[nodiscard]] bool unmap(uint32_t gpu_address, uint64_t bytes);
  // The physical address a GPU address reaches (linear window included on MMUv1).
  Optional<uint64_t> translate(uint32_t gpu_address) const;
  bool is_linear(uint32_t gpu_address) const { return version_ == MmuVersion::V1 && gpu_address < kMmuv1Base; }

  // Bumped whenever a mapping is removed: a core that last flushed at another generation (or another context) flushes before the next
  // submission (section 9).
  uint64_t generation() const { return generation_; }
  uint32_t user_mappings() const { return user_mappings_; }

 private:
  enum class UserMode : uint8_t { Unset, KernelChosen, Softpin };
  [[nodiscard]] MapStatus map_pages(uint64_t gpu_address, uint64_t physical, uint64_t bytes, bool writeable);
  // map_list: the pages' checks, then each physically contiguous run; on a failure the runs already mapped are taken out again.
  [[nodiscard]] bool pages_ok(ArrayView<const uint64_t> pages) const;
  [[nodiscard]] MapStatus map_page_list(uint64_t gpu_address, ArrayView<const uint64_t> pages, bool writeable);
  uint64_t table_address(uint64_t gpu_address) const { return version_ == MmuVersion::V1 ? gpu_address - kMmuv1Base : gpu_address; }
  [[nodiscard]] bool physical_ok(uint64_t physical, uint64_t bytes) const;

  allocators::IAllocator& allocator_;
  MmuVersion version_;
  VivGcMmuv1Format v1_format_{0};
  VivGcMmuv2Format v2_format_;
  driver::PageTableBuilder tables_{allocator_, version_ == MmuVersion::V1 ? static_cast<const driver::IPageTableFormat&>(v1_format_)
                                                                          : static_cast<const driver::IPageTableFormat&>(v2_format_)};
  RangeAllocator<1024> user_;     // MMUv1: the mapped range; MMUv2: [4 MiB, 4 GiB - 4 KiB) for kernel-chosen user addresses
  uint32_t memory_base_ = 0;
  uint64_t generation_ = 0;
  uint32_t user_mappings_ = 0;
  UserMode user_mode_ = UserMode::Unset;
};

// The page-table array of kernel-secure mode (section 9): 512 64-bit entries; entry n = MTLB bits 31:0 | mode in the low word, MTLB bits
// 39:32 in bits 7:0 of the high word.
class VivGcPta {
 public:
  static constexpr uint32_t kEntries = 512;
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator);
  void shutdown();
  bool ready() const { return table_.valid(); }
  uint64_t physical() const { return table_.bus(); }
  // A free context index, or empty (all 512 taken).
  [[nodiscard]] Optional<uint32_t> allocate_index();
  void release_index(uint32_t index);
  // PTA[index] = MTLB | MODE4_K (written back to memory). False for an index out of range or an MTLB not 4 KiB aligned or above 2^40.
  [[nodiscard]] bool set(uint32_t index, uint64_t mtlb);
  uint64_t entry(uint32_t index) const;

 private:
  driver::DmaBuffer table_;
  uint64_t used_[kEntries / 64] = {};
};

class VivGcMmu {
 public:
  static constexpr uint64_t kIdleTimeoutUs = 100'000;   // the bootstrap must have run within 100 ms
  static constexpr uint64_t kIdlePollUs = 10;

  enum class Status : uint8_t {
    Done,
    AlreadyEnabled,   // MMUv2_CONTROL.ENABLE (or SEC_CONTROL) still reads 1: the state survived, nothing was done
    Timeout,          // the bootstrap stream did not finish within 100 ms
    NoRoom,           // the bootstrap view is too small for the stream
    BadAddress,       // a table, the bad page or the bootstrap is not below 4 GiB (or the PTA index is out of range)
  };

  explicit VivGcMmu(VivGcHardware& hardware) : hardware_(hardware) {}   // waits go through the hardware's time source

  // MMUv1 restore: memory_base to the five MC_MEMORY_BASE_ADDR registers, the table to the five MC_MMU_*_PAGE_TABLE registers.
  [[nodiscard]] Status restore_v1(uint32_t memory_base, uint64_t table);
  // MMUv2 non-secure restore. `bootstrap` is CPU-writable memory the FE can fetch at `bootstrap_physical` with the MMU off (the start of the
  // ring); the stream selects each pipe the core has, loads MMUv2_CONFIGURATION and MMUv2_SAFE_ADDRESS, SEM + STALL, END.
  [[nodiscard]] Status restore_v2(ArrayView<uint32_t> bootstrap, uint64_t bootstrap_physical, uint64_t mtlb, uint64_t bad_page);
  // MMUv2 secure restore through the PTA: PTA address and enable, the safe addresses, PTA[index], then the bootstrap MMUv2_PTA_CONFIG(index),
  // END, and MMUv2_SEC_CONTROL.
  [[nodiscard]] Status restore_v2_secure(VivGcPta& pta, uint32_t index, uint64_t mtlb, ArrayView<uint32_t> bootstrap, uint64_t bootstrap_physical,
                                         uint64_t bad_page);

  // --- Stream blocks (section 9 "TLB flush and context switch"); the sizes are what the ring reserves.
  static constexpr uint32_t kV1FlushUnits = 1;
  static constexpr uint32_t kV2FlushUnits = 3;
  static constexpr uint32_t kPtaLoadUnits = 1;
  // MMUv1: GL_FLUSH_MMU = FEMMU | UNK1 | UNK2 | PEMMU | UNK4.
  static void emit_v1_flush(VivGcCommandWriter& writer);
  // MMUv2: [kernel-secure context switch: MMUv2_PTA_CONFIG = INDEX(pta_index)]; MMUv2_CONFIGURATION = MODE_MASK | FLUSH (| MTLB address in
  // non-secure mode); SEM + STALL FE->PE.
  static void emit_v2_flush(VivGcCommandWriter& writer, SecurityMode security, bool switch_context, uint32_t pta_index, uint64_t mtlb);

 private:
  Status run_bootstrap(VivGcCommandWriter& writer, uint64_t bootstrap_physical, bool secure);

  VivGcHardware& hardware_;
};

}  // namespace hardware::viv_gc
