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

// A Gen9 per-process address space (docs/Hardware/Intel/Gen9Skylake.md 9.2) and the caching rules of 9.4 and 9.5, on the
// memory-and-submission unit's IntelMemPpgtt:
//
//  - four levels of 512 entries, 48-bit addresses, a scratch page or table behind every unused entry at every level; the PML4 goes in the
//    PDP0 slot of the context image;
//  - the page sizes Gen9 uses: 4 KiB, and 64 KiB through the directory entry's bit-11 hint (the walker then reads every 16th PTE; the
//    whole 2 MiB under that directory must be 64 KiB pages, the other 15 entries of each 16 point at scratch). 2 MiB and 1 GiB leaves
//    are refused (Unsupported): the GTT cache the unit enables (0x4024 = 0xF0007FFF, 9.2 step 2) does not understand them, and no
//    driver has run them on Gen9 (section 19, status file);
//  - the cache choice per object kind: the PTE's PAT index (9.3: 4 cached, 3 uncached and scanout, 2 display write-through), the MOCS
//    value user mode should put in its packets (9.4: 0x00 uncached, 0x02 external, 0x04 everything else), and whether the CPU must
//    flush its caches before the GPU reads (9.5: LP parts have no LLC).
//
// Not synchronized: the address space's owner serializes map and unmap; TLB invalidation after a change is the request's (10.5 step 3).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPpgtt.hpp"

namespace hardware::intel_skl {

enum class ObjectKind : uint8_t {
  Default,      // GPU-private or CPU-shared buffers
  External,     // shared with the display or another process: attributes from the page table
  Scanout,      // a buffer the display engine reads (it does not snoop the LLC)
  Uncached,     // explicitly uncached
};

struct CachePolicy {
  intel_mem::CacheLevel cache = intel_mem::CacheLevel::Cached;
  uint32_t pat_index = 4;    // the PTE's index into the private PAT (9.3)
  uint32_t mocs = 0x04;      // the 7-bit MOCS value for packets (index << 1, 9.4)
  bool cpu_flush = false;    // the CPU must clflush its writes before the GPU reads, and not trust cached copies after (9.5)
};
// The rules of 9.3 to 9.5 for an object of `kind`. `write_combined`: the CPU maps the object write-combined (no flush needed on LP).
CachePolicy cache_policy(const IntelSklIdentity& identity, ObjectKind kind, bool write_combined = false);

inline constexpr uint64_t k64KiB = 64ull << 10;

class IntelSklAddressSpace {
 public:
  // `allow_64k` false: 4 KiB pages only (a GVT-g vGPU without the huge-page capability, 15.8 rule 2); map() refuses 64 KiB.
  IntelSklAddressSpace(const IntelSklIdentity& identity, allocators::IAllocator& allocator, bool allow_64k = true);
  IntelSklAddressSpace(const IntelSklAddressSpace&) = delete;
  IntelSklAddressSpace& operator=(const IntelSklAddressSpace&) = delete;

  // The scratch structure and the PML4. Unsupported for a device that is not Gen9; OutOfMemory when an allocation fails (nothing kept).
  [[nodiscard]] intel_mem::MemStatus initialize();
  // Maps [address, address + bytes) to physical memory for an object of `kind`. `size` 4 KiB or 64 KiB (64 KiB: address, physical and
  // bytes 64 KiB aligned); 2 MiB and 1 GiB are Unsupported. `read_only` clears the writable bit (honoured by Gen9 for PPGTT mappings).
  [[nodiscard]] intel_mem::MemStatus map(uint64_t address, uint64_t physical, uint64_t bytes, ObjectKind kind,
                                         intel_mem::PageSize size = intel_mem::PageSize::Size4K, bool read_only = false);
  // The largest Gen9 page size for a mapping (64 KiB when all three are 64 KiB aligned).
  static intel_mem::PageSize best_page_size(uint64_t address, uint64_t physical, uint64_t bytes);
  // best_page_size() within what this address space allows.
  intel_mem::PageSize page_size_for(uint64_t address, uint64_t physical, uint64_t bytes) const;
  bool allows_64k() const { return allow_64k_; }
  [[nodiscard]] intel_mem::MemStatus unmap(uint64_t address, uint64_t bytes) { return ppgtt_.unmap(address, bytes); }

  // The PDP0 slot value of the context image (the PML4's physical address).
  uint64_t pml4() const { return ppgtt_.root(); }
  intel_mem::IntelMemPpgtt& ppgtt() { return ppgtt_; }
  const intel_mem::IntelMemPpgtt& ppgtt() const { return ppgtt_; }

 private:
  IntelSklIdentity identity_;
  intel_mem::IntelMemPpgtt ppgtt_;
  bool allow_64k_ = true;
};

}  // namespace hardware::intel_skl
