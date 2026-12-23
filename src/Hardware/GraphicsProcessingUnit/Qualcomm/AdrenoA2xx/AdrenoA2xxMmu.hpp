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

// The MH MMU of the A2xx (docs/Hardware/Qualcomm/AdrenoA2xx.md 5, 9): one flat table of 32-bit entries that translates the window
// 0x01000000-0x10feffff in 4 KiB pages, followed by the 32-byte area MH_MMU_TRAN_ERROR points at.
//
//   AdrenoA2xxPageTable     the table itself in device memory: map, unmap, translate (a flat array; PageTableBuilder's multi-level shape does not
//                           fit 65520 entries followed by the error area)
//   AdrenoA2xxAddressSpace  a table plus the allocator of GPU addresses in the window, locked; calls the invalidate hook after every change
//
// Physical addresses in the entries are 32 bits (bits 31:12), so every page the GPU reaches must lie below 4 GiB: buffers come from
// DmaZone::Below4G.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::adreno_a2xx {

// --- The window (MH_MMU_VA_RANGE = 0x01000fff) ---
inline constexpr uint32_t kVaBase = 0x01000000;
inline constexpr uint32_t kVaRegions = 0xFFF;                 // 64 KiB regions
inline constexpr uint32_t kVaBytes = kVaRegions * 64 * 1024;  // 0x0FFF0000
inline constexpr uint32_t kVaEnd = kVaBase + kVaBytes;        // 0x10FF0000 (exclusive)
inline constexpr uint32_t kMmuVaRange = (kVaBase & 0xFFFFF000u) | kVaRegions;   // 0x01000fff
static_assert(kMmuVaRange == 0x01000FFFu);
inline constexpr uint32_t kPageBytes = 4096;
inline constexpr uint32_t kPageEntries = kVaBytes / kPageBytes;   // 65520
inline constexpr uint32_t kTableBytes = kPageEntries * 4;          // 262080
inline constexpr uint32_t kTranErrorBytes = 32;
inline constexpr uint32_t kTableAllocationBytes = kTableBytes + kTranErrorBytes;
static_assert(kPageEntries == 65520 && kTableBytes == 262080 && kTableBytes % 32 == 0);

// --- Entries ---
inline constexpr uint32_t kPteWrite = 1u << 0, kPteRead = 1u << 1;
inline constexpr uint32_t kPteAddressMask = 0xFFFFF000u;
enum class Access : uint8_t { Read = 1, Write = 2, ReadWrite = 3 };
constexpr uint32_t page_entry(uint32_t physical_page, Access access) {
  const uint32_t bits = static_cast<uint32_t>(access);
  return (physical_page & kPteAddressMask) | ((bits & 2) ? kPteWrite : 0u) | ((bits & 1) ? kPteRead : 0u);
}
constexpr bool entry_valid(uint32_t entry) { return (entry & (kPteRead | kPteWrite)) != 0; }
constexpr bool in_window(uint64_t address) { return address >= kVaBase && address < kVaEnd; }
constexpr uint32_t page_index(uint32_t address) { return (address - kVaBase) / kPageBytes; }

// --- MH_MMU_CONFIG ---
// MMU_ENABLE and the same 2-bit behaviour for all eleven clients (RB_W, CP_W, CP_R0-R4, VGT_R0/R1, TC_R, PA_W at bits 5:4 to 25:24).
enum class ClientBehaviour : uint8_t { Never = 0, TranslateRange = 1, TranslateFault = 2 };
constexpr uint32_t mmu_config(ClientBehaviour behaviour) {
  uint32_t value = 1;   // MMU_ENABLE
  for (uint32_t shift = 4; shift <= 24; shift += 2) value |= static_cast<uint32_t>(behaviour) << shift;
  return value;
}
static_assert(mmu_config(ClientBehaviour::TranslateRange) == 0x01555551u);
inline constexpr uint32_t kMmuInvalidateAll = 1u << 0, kMmuInvalidateTc = 1u << 1;

// MH_MMU_PAGE_FAULT (KGSL): faulting page in bits 31:12, bit 1 = write, AXI ID in bits 7:4.
struct PageFault {
  uint32_t address = 0;
  bool write = false;
  uint8_t axi_id = 0;
};
constexpr PageFault decode_page_fault(uint32_t value) {
  PageFault fault;
  fault.address = value & 0xFFFFF000u;
  fault.write = (value & 2u) != 0;
  fault.axi_id = static_cast<uint8_t>((value >> 4) & 0xF);
  return fault;
}

enum class MapStatus : uint8_t {
  Done,
  NotReady,       // no table
  BadRange,       // not page aligned, empty, outside the window, or a physical page at or above 4 GiB
  AlreadyMapped,  // a page of the range is mapped already (nothing changed)
  NotMapped,      // unmap: a page of the range is not mapped (nothing changed)
  NoSpace,        // the window has no free range of that size
  OutOfMemory,
};
const char* map_status_name(MapStatus status);

class AdrenoA2xxPageTable {
 public:
  AdrenoA2xxPageTable() = default;
  // Allocates the zeroed table and error area below 4 GiB (page aligned, contiguous).
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator);
  void shutdown() { table_.release(); }
  bool ready() const { return table_.size() != 0; }
  // MH_MMU_PT_BASE and MH_MMU_TRAN_ERROR (the table's end, 32-byte aligned).
  uint32_t base() const { return static_cast<uint32_t>(table_.bus()); }
  uint32_t tran_error() const { return base() + kTableBytes; }

  // Maps [address, address + bytes) to [physical, physical + bytes) page by page. Checks the whole range first: a failure changes nothing.
  [[nodiscard]] MapStatus map(uint32_t address, uint64_t physical, uint64_t bytes, Access access);
  // Writes 0 to every entry of the range (all must be mapped).
  [[nodiscard]] MapStatus unmap(uint32_t address, uint64_t bytes);
  // The entry of the page that holds `address` (0 outside the window).
  uint32_t entry(uint32_t address) const;
  // The physical address `address` translates to, or empty (unmapped or outside the window).
  [[nodiscard]] Optional<uint64_t> translate(uint32_t address) const;
  uint32_t mapped_pages() const { return mapped_; }

 private:
  [[nodiscard]] static bool range_ok(uint32_t address, uint64_t bytes);
  void store(uint32_t index, uint32_t value);
  driver::DmaBuffer table_;
  uint32_t mapped_ = 0;
};

// Called after every change of the table: MH_MMU_INVALIDATE = 3 (mainline writes it by MMIO, with no wait, after every change).
class IMmuInvalidate {
 public:
  virtual void invalidate_tlb() = 0;

 protected:
  ~IMmuInvalidate() = default;
};

// One GPU address space: a page table and the allocator of its addresses. Locked; map/unmap from any thread (not from the interrupt routine).
class AdrenoA2xxAddressSpace {
 public:
  static constexpr uint32_t kRanges = 1024;
  AdrenoA2xxAddressSpace() = default;
  [[nodiscard]] bool initialize(allocators::IAllocator& allocator, IMmuInvalidate* invalidate);
  void shutdown();
  bool ready() const { return table_.ready(); }
  const AdrenoA2xxPageTable& table() const { return table_; }
  void set_invalidate(IMmuInvalidate* invalidate) { invalidate_ = invalidate; }

  // Maps `bytes` (rounded up to pages) of physically contiguous memory at a new GPU address; `out` gets it.
  [[nodiscard]] MapStatus map(uint64_t physical, uint64_t bytes, Access access, uint32_t* out);
  // Maps at a fixed GPU address (the globals every per-process table carries at the shared table's addresses: the ring, memptrs, the helper page).
  // The range is taken from the allocator for good: it is never unmapped, only dropped with the whole space.
  [[nodiscard]] MapStatus map_at(uint32_t address, uint64_t physical, uint64_t bytes, Access access);
  // Unmaps a range returned by map() and gives its address back.
  [[nodiscard]] MapStatus unmap(uint32_t address);
  [[nodiscard]] Optional<uint64_t> translate(uint32_t address) const;

 private:
  struct Space {
    RangeAllocator<kRanges> ranges;
  };
  mutable kernel::Mutex mutex_;
  AdrenoA2xxPageTable table_;
  UniquePointer<Space> space_;
  IMmuInvalidate* invalidate_ = nullptr;
};

}  // namespace hardware::adreno_a2xx
