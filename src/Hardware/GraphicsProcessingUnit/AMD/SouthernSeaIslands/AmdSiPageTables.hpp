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

// The page tables of the GFX6 / GFX7 VM (docs/Hardware/AMD/SouthernSeaIslands.md sections 7.5, 9.1 to 9.3), kept in video memory:
//   - AmdSiGart: the flat table of context 0 (one 64-bit entry per 4 KiB page of the GART range), system pages entered as
//     address | VALID | SYSTEM | READABLE | WRITEABLE (+ SNOOPED), unmapped pages 0, and an allocator for GART addresses;
//   - AmdSiAddressSpace: the two-level tables of one process (contexts 1 to 15): a page directory of 9.1's size and page tables of 2^block
//     entries made on demand, with the fragment field of 9.2 for aligned runs;
//   - AmdSiVmids: VMID 0 for the kernel, 1 to 7 for graphics clients, 8 to 15 for compute (9.1).
//
// The tables are written by the CPU through the video-memory window (9.3's first way); the GPU-side updates (DMA / SDMA packets) are built
// with the rings. After a change the owner flushes the context's TLB (AmdSiVm::flush_tlb, or the ring form of 9.4): AmdSiGart does that for
// context 0 itself, AmdSiAddressSpace does not know its VMID and leaves it to the caller.
//
// Why not driver::PageTableBuilder: it allocates its tables as system memory, and the document puts these tables in video memory and gives no
// SYSTEM bit for a directory entry. (Integration request R2 in the status file asks for a table-allocator hook.)
//
// Locking: AmdSiGart and AmdSiAddressSpace each take their own kernel::Mutex in every call (map/unmap may allocate: never from an interrupt
// routine). AmdSiVmids is lock-free.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVm.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiVram.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::amd_si {

enum class TableResult : uint8_t {
  Done,
  OutOfMemory,     // video memory (or heap) for a table ran out; nothing changed
  BadRange,        // not page aligned, empty, outside the space, beyond 40 bits, or an unmap that would cut a fragment block
  AlreadyMapped,   // some page of the range is mapped; nothing changed
  NotReady,        // create() did not run (or failed)
};
const char* table_result_name(TableResult result);

class AmdSiGart {
 public:
  AmdSiGart(AmdSiVram& vram, AmdSiVm& vm) : vram_(vram), vm_(vm) {}
  ~AmdSiGart() { destroy(); }
  AmdSiGart(const AmdSiGart&) = delete;
  AmdSiGart& operator=(const AmdSiGart&) = delete;

  // The table for [gart_start, gart_start + gart_bytes) in video memory, all entries 0. False (nothing kept) for an unaligned or empty range
  // or one beyond 40 bits, or when video memory has no room.
  [[nodiscard]] bool create(uint64_t gart_start, uint64_t gart_bytes);
  // Gives the table back. The VM must be disabled first (the GPU would walk freed memory).
  void destroy();
  bool ready() const { return table_ != 0; }
  uint64_t table() const { return table_; }
  uint64_t start() const { return start_; }
  uint64_t bytes() const { return bytes_; }
  // What map_buffer() has not handed out (0 before create()): the GTT usage of the INFO query is bytes() minus this.
  uint64_t free_bytes();

  // Enters system memory at bus address `bus` for `bytes` at the GART address `gpu` (both page aligned), then flushes context 0. The bus
  // address must fit 40 bits (section 4). AlreadyMapped when an entry of the range is not 0.
  [[nodiscard]] TableResult map(uint64_t gpu, uint64_t bus, uint64_t bytes, bool snooped);
  // Writes 0 to the entries of the range, then flushes context 0.
  [[nodiscard]] TableResult unmap(uint64_t gpu, uint64_t bytes);
  // A GART address for `bytes` (rounded up to pages) taken from the range and mapped to `bus`; empty when the range is full or the map fails.
  // `alignment` (a power of two, at least a page) aligns the GART address: the UVD and VCE buffers use it to stay inside one 256 MiB segment
  // and to meet VCE 1.0's 32 KiB rule (VideoCodecs.md 9.1).
  [[nodiscard]] Optional<uint64_t> map_buffer(uint64_t bus, uint64_t bytes, bool snooped, uint64_t alignment = kPageBytes);
  // Unmaps and gives back what map_buffer() returned.
  [[nodiscard]] bool unmap_buffer(uint64_t gpu);
  // The entry of the page holding `gpu`.
  [[nodiscard]] bool entry(uint64_t gpu, uint64_t* value);

 private:
  [[nodiscard]] TableResult map_locked(uint64_t gpu, uint64_t bus, uint64_t bytes, bool snooped);
  [[nodiscard]] TableResult unmap_locked(uint64_t gpu, uint64_t bytes);
  [[nodiscard]] bool in_range(uint64_t gpu, uint64_t bytes) const;
  uint64_t entry_address(uint64_t gpu) const { return table_ + ((gpu - start_) >> 12) * 8; }

  AmdSiVram& vram_;
  AmdSiVm& vm_;
  kernel::Mutex mutex_;
  uint64_t table_ = 0, start_ = 0, bytes_ = 0;
  RangeAllocator<1024> addresses_;
};

class AmdSiAddressSpace {
 public:
  // `fragment_limit`: the largest fragment entered (kVmFragmentLimit for the 7.5 set-up).
  AmdSiAddressSpace(allocators::IAllocator& allocator, AmdSiVram& vram, const VmSpaceLayout& layout, uint32_t fragment_limit = kVmFragmentLimit)
      : vram_(vram), layout_(layout), fragment_limit_(fragment_limit), tables_(allocator), fresh_(allocator) {}
  ~AmdSiAddressSpace() { destroy(); }
  AmdSiAddressSpace(const AmdSiAddressSpace&) = delete;
  AmdSiAddressSpace& operator=(const AmdSiAddressSpace&) = delete;

  // The directory (zeroed) in video memory. False when the layout is empty or memory ran out (nothing kept).
  [[nodiscard]] bool create();
  // Every table and the directory back to video memory. The context must not use them any more.
  void destroy();
  uint64_t directory() const { return directory_; }
  uint64_t size_bytes() const { return layout_.pages * kPageBytes; }
  uint32_t table_count() const;

  // Maps [va, va + bytes) to `address` (video memory, or system memory with kPteSystem in `flags`); `flags` takes kPteSystem, kPteSnooped,
  // kPteReadable, kPteWriteable (VALID is added). Page tables are made as needed; aligned runs get the largest fragment that fits.
  [[nodiscard]] TableResult map(uint64_t va, uint64_t address, uint64_t bytes, uint64_t flags);
  // Clears the entries of [va, va + bytes). BadRange when a mapped page at either end belongs to a fragment block the range cuts. Pages that
  // were never mapped are fine. Emptied tables are kept until destroy().
  [[nodiscard]] TableResult unmap(uint64_t va, uint64_t bytes);
  // The entry of the page holding `va` (0 when unmapped); false outside the space or before create().
  [[nodiscard]] bool entry(uint64_t va, uint64_t* value);

 private:
  [[nodiscard]] bool range_ok(uint64_t va, uint64_t bytes) const;
  [[nodiscard]] bool read_pte(uint64_t page, uint64_t* value);
  uint64_t table_bytes() const { return uint64_t{layout_.table_entries} * 8; }
  void release_fresh();

  AmdSiVram& vram_;
  VmSpaceLayout layout_;
  uint32_t fragment_limit_;
  kernel::Mutex mutex_;
  uint64_t directory_ = 0;
  List<uint64_t> tables_;   // MC address of the page table behind each directory entry; 0: none
  List<uint32_t> fresh_;    // directory entries whose table the current map() made (released again when it fails)
};

enum class VmidUse : uint8_t { Graphics, Compute };
class AmdSiVmids {
 public:
  static constexpr uint32_t kFirstGraphics = 1, kLastGraphics = 7, kFirstCompute = 8, kLastCompute = 15;
  // A free VMID of the class; empty when all are taken.
  [[nodiscard]] Optional<uint32_t> acquire(VmidUse use);
  // False for VMID 0, a VMID above 15 or one that is not taken.
  [[nodiscard]] bool release(uint32_t vmid);
  bool taken(uint32_t vmid) const { return vmid < 16 && (__atomic_load_n(&taken_, __ATOMIC_ACQUIRE) & (1u << vmid)) != 0; }

 private:
  uint32_t taken_ = 1u << 0;   // VMID 0 is the kernel's
};

}  // namespace hardware::amd_si
