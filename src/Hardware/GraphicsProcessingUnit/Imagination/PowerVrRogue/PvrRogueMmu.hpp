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

// The memory of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md sections 6, 8 and 9):
//
//   PvrRogueAddressSpace   one 40-bit GPU address space: a page catalogue of 1024 32-bit entries, page directories and page tables of 512 64-bit
//                          entries, 4 KiB pages. It records which levels a change touched, so that the caller sends the matching MMUCACHE flags.
//   PvrRogueMipsPageTable  the MIPS firmware processor's own page table (32-bit EntryLo entries, one per 4 KiB page of the firmware heap).
//   firmware addresses     the 32-bit address under which the firmware processor sees a heap offset (META, RISC-V, MIPS).
//
// The GPU address space is written by hand rather than with driver::PageTableBuilder: its root holds 32-bit entries and the levels below 64-bit ones,
// which PageTableShape (one entry width for every level) cannot describe (integration request R1 in the status file).
//
// Not synchronized: the owner serializes map / unmap (they allocate, so not under a spin lock or in an interrupt routine).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueDeviceInfo.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"

namespace hardware::pvr_rogue {

// --- Address-space layout (section 9).
inline constexpr uint32_t kGpuAddressBits = 40;
inline constexpr uint64_t kGpuAddressLimit = uint64_t{1} << kGpuAddressBits;
inline constexpr uint64_t kGpuPage = 4096;

enum class HeapId : uint8_t { General, PdsCodeData, UscCode, Rgnhdr, VisTest, TransferFrag, Count };
struct HeapRange {
  uint64_t base;
  uint64_t size;
};
inline constexpr HeapRange kHeaps[] = {
    {0x80'0000'0000, uint64_t{128} << 30},   // GENERAL
    {0xDA'0000'0000, uint64_t{4} << 30},     // PDS_CODE_DATA (pds_exec_base)
    {0xE0'0000'0000, uint64_t{4} << 30},     // USC_CODE (usc_exec_base)
    {0xDB'F000'0000, uint64_t{256} << 20},   // RGNHDR (only on BRN63142 cores)
    {0xF2'0000'0000, uint64_t{2} << 20},     // VIS_TEST
    {0xE4'0000'0000, uint64_t{16} << 30},    // TRANSFER_FRAG
};
static_assert(sizeof(kHeaps) / sizeof(kHeaps[0]) == static_cast<uint32_t>(HeapId::Count));
inline constexpr uint64_t kFirmwareHeapBase = 0xE1'C000'0000;
// The heap the range [address, address + bytes) lies in entirely, if any (the firmware heap is not a user heap).
Optional<HeapId> heap_of(uint64_t address, uint64_t bytes);

// --- Entries (section 9).
inline constexpr uint32_t kPcValid = 1u << 0, kPcPending = 1u << 1;
inline constexpr uint64_t kPdValid = 1u << 0, kPdPending = uint64_t{1} << 40;
inline constexpr uint64_t kPteValid = 1u << 0, kPteReadOnly = 1u << 1, kPteCacheCoherent = 1u << 2, kPteSlcBypass = 1u << 3, kPtePmSource = 1u << 4,
                          kPtePending = 1u << 5, kPtePmMetaProtect = uint64_t{1} << 62;
inline constexpr uint64_t kPhysicalPageMask = 0xFF'FFFF'F000;   // bits 39:12
enum class PageSize : uint8_t { Size4K = 0, Size16K = 1, Size64K = 2, Size256K = 3, Size1M = 4, Size2M = 5 };

constexpr uint32_t pc_entry(uint64_t directory) { return static_cast<uint32_t>(((directory & kPhysicalPageMask) >> 12) << 4) | kPcValid; }
constexpr uint64_t pc_entry_directory(uint32_t entry) { return uint64_t{entry >> 4} << 12; }
constexpr uint64_t pd_entry(uint64_t table, PageSize size = PageSize::Size4K) { return (table & kPhysicalPageMask) | (uint64_t{static_cast<uint8_t>(size)} << 1) | kPdValid; }
constexpr uint64_t pd_entry_table(uint64_t entry) { return entry & kPhysicalPageMask; }
// Volcanic (PowerVrRogue.Volcanic.md section 9): bit 3 (SLC bypass) is gone; bits 61:58 hold the AXI cache attribute and, on MH_PARITY cores, bit 63
// the parity of the entry.
inline constexpr uint32_t kPteAxCacheShift = 58;
inline constexpr uint64_t kPteAxCacheMask = uint64_t{0xF} << kPteAxCacheShift, kPteParity = uint64_t{1} << 63;
constexpr uint64_t pte_axcache(uint32_t code) { return (uint64_t{code} << kPteAxCacheShift) & kPteAxCacheMask; }
// The flags a leaf takes from the caller: read-only, cache-coherent, SLC bypass (Rogue), AXCACHE (Volcanic), PM/META protect.
inline constexpr uint64_t kPteCallerFlags = kPteReadOnly | kPteCacheCoherent | kPteSlcBypass | kPtePmMetaProtect | kPteAxCacheMask;
constexpr uint64_t pt_entry(uint64_t physical, uint64_t flags) { return (physical & kPhysicalPageMask) | (flags & kPteCallerFlags) | kPteValid; }
// The PT_PARITY bit of a Volcanic MH_PARITY core for the page at GPU virtual `address` mapped to `physical`: the parity of address ^ physical. The
// document names the bit but not what it covers; this is the DDK's rule (services/server/common/mmu_common.c, _SetupPTE; status file, open gaps).
// (Folded by hand: __builtin_parityll becomes a libgcc call on targets without a popcount instruction, which the kernel does not link.)
constexpr uint64_t pte_parity(uint64_t address, uint64_t physical) {
  uint64_t x = address ^ physical;
  x ^= x >> 32;
  x ^= x >> 16;
  x ^= x >> 8;
  x ^= x >> 4;
  x ^= x >> 2;
  x ^= x >> 1;
  return (x & 1) << 63;
}

// --- MMUCACHE flags (section 9, "MMU cache maintenance").
inline constexpr uint32_t kMmuCachePt = 0x1, kMmuCachePd = 0x2, kMmuCachePc = 0x4, kMmuCachePmTlb = 0x10, kMmuCacheTlb = 0x18, kMmuCacheContextAll = 0x800,
                          kMmuCacheInterrupt = 0x4000000;

class PvrRogueAddressSpace {
 public:
  enum class Result : uint8_t { Done, OutOfMemory, BadRange, AlreadyMapped, NotReady };

  explicit PvrRogueAddressSpace(allocators::IAllocator& allocator) : allocator_(allocator), tables_(allocator) {}
  ~PvrRogueAddressSpace() { shutdown(); }
  PvrRogueAddressSpace(const PvrRogueAddressSpace&) = delete;
  PvrRogueAddressSpace& operator=(const PvrRogueAddressSpace&) = delete;

  // Allocates the page catalogue. `below_4g`: tables in memory below 4 GiB (a core whose phys_bus_width is 32). `entry_parity`: every leaf carries
  // PT_PARITY (Volcanic MH_PARITY cores, pte_parity()).
  [[nodiscard]] bool initialize(bool below_4g, bool entry_parity = false);
  void shutdown();
  bool ready() const { return catalogue_.valid(); }
  uint64_t catalogue_physical() const { return catalogue_.bus(); }
  uint32_t table_count() const { return static_cast<uint32_t>(tables_.count()); }

  // Maps [address, address + bytes) to [physical, ...) with 4 KiB pages. A failure changes nothing (AlreadyMapped is checked before anything is
  // written; OutOfMemory takes out again what this call mapped).
  [[nodiscard]] Result map(uint64_t address, uint64_t physical, uint64_t bytes, uint64_t flags);
  // Unmaps whole pages; false (nothing changed) if any page of the range is not mapped. Emptied tables are kept until shutdown().
  [[nodiscard]] bool unmap(uint64_t address, uint64_t bytes);
  Optional<uint64_t> translate(uint64_t address) const;
  // The page-table entry of a mapped page (0 if none).
  uint64_t entry(uint64_t address) const;

  // The MMUCACHE flags the changes since the last call need (0: nothing changed): PT | TLB | INTERRUPT, plus PD and PC when those levels changed.
  uint32_t take_flush_flags();

 private:
  ByteView table(uint64_t physical) const;
  uint64_t directory_of(uint64_t address) const;            // 0 if none
  uint64_t table_of(uint64_t address) const;                // 0 if none
  uint64_t new_table();                                     // 0 when out of memory
  uint64_t ensure_table(uint64_t address);                  // the page table for the address, created with its directory if needed; 0: no memory
  void store_leaf(uint64_t address, uint64_t value);

  allocators::IAllocator& allocator_;
  driver::DmaBuffer catalogue_;
  List<driver::DmaBuffer> tables_;   // directories and page tables
  bool below_4g_ = false;
  bool entry_parity_ = false;
  uint32_t changed_ = 0;             // kMmuCachePt / Pd / Pc bits
};

// --- The firmware heap (sections 6, 8, 9).
struct FirmwareHeapLayout {
  FirmwareProcessor processor = FirmwareProcessor::None;
  uint32_t log2_size = 0;          // 25 (32 MiB) for META and RISC-V, 24 (16 MiB) for MIPS
  uint64_t size = 0;
  uint64_t reserved = 0;           // MIPS: 1 MiB at the top (taken as the part above the general area; it holds the config area)
  uint64_t config_area = 0;        // heap offset of the 192 KiB config area at the top
  uint64_t general_end = 0;        // objects are allocated from [0, general_end)
  bool volcanic = false;           // a Volcanic core (PowerVrRogue.Volcanic.md): its RISC-V firmware addresses differ
};
inline constexpr uint64_t kConfigAreaBytes = 192 * 1024;
inline constexpr uint64_t kConfigConnectionOffset = 0, kConfigOsInitOffset = 64 * 1024, kConfigSysInitOffset = 128 * 1024;
// `volcanic`: the heap of a Volcanic core (Volcanic section 8, "Firmware memory": the same 32 MiB and config area; no Volcanic core has MIPS).
[[nodiscard]] bool firmware_heap_layout(FirmwareProcessor processor, FirmwareHeapLayout* out, bool volcanic = false);

// The firmware address of heap offset `offset` (section 6, "Firmware addresses"). Volcanic RISC-V: `off | (4 << 28)` for an uncached object (region
// SHARED_UNCACHED_DATA0), `off | (12 << 28)` for a cached one (SHARED_CACHED_DATA0) (Volcanic section 8, "RISC-V address regions").
uint32_t firmware_address(const FirmwareHeapLayout& heap, uint64_t offset, bool cached);
inline uint64_t firmware_gpu_address(uint64_t offset) { return kFirmwareHeapBase + offset; }

// --- MIPS firmware page table (section 8, "MIPS").
inline constexpr uint32_t kMipsPteGlobal = 1u << 0, kMipsPteValid = 1u << 1, kMipsPteDirty = 1u << 2;
inline constexpr uint32_t kMipsPteExecuteInhibit = 1u << 30, kMipsPteReadInhibit = 1u << 31;
inline constexpr uint32_t kMipsCacheUncached = 2, kMipsCacheWriteBack = 3, kMipsCacheWriteThrough = 1;
inline constexpr uint32_t kMipsHeapVirtual = 0xC0000000u, kMipsRegisterVirtual = 0xCF800000u, kMipsStackVirtual = 0xCF600000u,
                          kMipsPageTableVirtual = 0xCF000000u;
// One EntryLo: dirty | valid | global, the cache policy (2 uncached; cached 3, or write-through 1 on a bus wider than 32 bits) and the PFN masked to the
// bus width (0x03FFFFC0 for 32 bits, 0x3FFFFFC0 above).
constexpr uint32_t mips_entry(uint64_t physical, bool cached, uint32_t phys_bus_width) {
  const uint32_t pfn_mask = phys_bus_width > 32 ? 0x3FFFFFC0u : 0x03FFFFC0u;
  const uint32_t policy = !cached ? kMipsCacheUncached : (phys_bus_width > 32 ? kMipsCacheWriteThrough : kMipsCacheWriteBack);
  return (static_cast<uint32_t>((physical >> 12) << 6) & pfn_mask) | (policy << 3) | kMipsPteDirty | kMipsPteValid | kMipsPteGlobal;
}

class PvrRogueMipsPageTable {
 public:
  static constexpr uint32_t kMaxPages = 4;

  // `heap_log2` 24: 16 KiB of entries in four 4 KiB pages. Tables lie below 4 GiB unless the bus is wider than 32 bits.
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator, uint32_t heap_log2, uint32_t phys_bus_width);
  void shutdown();
  uint32_t page_count() const { return page_count_; }
  uint64_t page_physical(uint32_t index) const { return index < page_count_ ? pages_[index].bus() : 0; }
  // Maps whole 4 KiB pages of firmware addresses (masked with the heap size) to physical pages. Refuses physical page 0 (the DDK's rule for every MIPS
  // core: a stray access to firmware address 0 must not reach a real page) and physical addresses the bus cannot carry.
  [[nodiscard]] bool map(uint32_t fw_address, uint64_t physical, uint64_t bytes, bool cached);
  [[nodiscard]] bool unmap(uint32_t fw_address, uint64_t bytes);
  uint32_t entry(uint32_t fw_address) const;

 private:
  bool slot(uint32_t fw_address, uint32_t* page, uint32_t* index) const;
  driver::DmaBuffer pages_[kMaxPages];
  uint32_t page_count_ = 0;
  uint64_t heap_mask_ = 0;
  uint32_t phys_bus_width_ = 0;
};

}  // namespace hardware::pvr_rogue
