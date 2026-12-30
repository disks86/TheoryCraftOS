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

// The firmware heap of a PowerVR Rogue core and the objects in it (docs/Hardware/Imagination/PowerVrRogue.md sections 6, 8 and 9):
//
//   PvrRogueFirmwareHeap  the heap at GPU virtual 0xE1C0000000 (32 MiB, 16 MiB on MIPS): a RangeAllocator over the general part below the config area,
//                         fixed placements (the code object at offset 0, the MIPS data object, the three config-area structures), and the address space
//                         the firmware reaches it through: the kernel VM context (a PvrRogueAddressSpace whose catalogue goes into BIF_CAT_BASE0) on META
//                         and RISC-V, the MIPS firmware page table on MIPS.
//   PvrRogueFwObject      one object: device memory of its own (physically contiguous, 4 KiB aligned), its heap offset, GPU virtual address and firmware
//                         address, mapped while it lives. Every page-table entry of a firmware object has PM/META protect; an uncached object (every
//                         interface object) is also mapped with SLC bypass, a cached one (free-list page backing) without.
//
// The firmware processor does not see the CPU's caches: every field write is cleaned to memory and every field read invalidated first.
//
// After a map or unmap the MMU caches must be flushed; the heap only records which levels changed (take_flush_flags(), MMUCACHE flags) and the owner sends
// the command once the firmware runs (section 9, "MMU cache maintenance"). On MIPS every change asks for the full flush.
//
// Locking: allocation, release and take_flush_flags() take the heap's mutex (contexts, VM contexts and free lists are created and destroyed from several
// threads); they allocate and map, so not in an interrupt routine or under a spin lock. initialize() and shutdown() are the device's, with no object
// alive. Field accesses of different objects need no lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwif.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueMmu.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::pvr_rogue {

class PvrRogueFirmwareHeap;

enum class FwMemoryError : uint8_t {
  None,
  NotReady,      // the heap was not initialized
  BadRange,      // zero bytes, a misaligned or out-of-heap fixed offset, or a range that overlaps another fixed object
  OutOfSpace,    // no free range of the general part fits (or its record table is full)
  OutOfMemory,   // the allocator gave no device memory, or a page table could not be allocated
  Unreachable,   // the memory lies above what the bus (phys_bus_width) or the GPU MMU (40 bits) can address
};
const char* fw_memory_error_name(FwMemoryError error);

class PvrRogueFwObject {
 public:
  PvrRogueFwObject() = default;
  ~PvrRogueFwObject() { release(); }
  PvrRogueFwObject(PvrRogueFwObject&& other) { take(other); }
  PvrRogueFwObject& operator=(PvrRogueFwObject&& other) {
    if (this != &other) {
      release();
      take(other);
    }
    return *this;
  }
  PvrRogueFwObject(const PvrRogueFwObject&) = delete;
  PvrRogueFwObject& operator=(const PvrRogueFwObject&) = delete;

  bool valid() const { return heap_ != nullptr; }
  uint64_t offset() const { return offset_; }
  uint64_t size() const { return bytes_; }
  bool cached() const { return cached_; }
  uint64_t gpu_address() const { return firmware_gpu_address(offset_); }
  uint32_t fw_address() const { return fw_address_; }
  // The firmware address of byte `within` of the object (within < size()).
  uint32_t fw_address_at(uint32_t within) const { return fw_address_ + within; }
  uint64_t physical() const { return memory_.bus(); }
  // The object's bytes (size() of them; the pages behind may be longer).
  ByteView view() const { return memory_.view().first(bytes_); }

  // Unmaps the object, gives its heap range back and frees its memory.
  void release();

  // Field access. Offsets come from fwif:: constants and are checked against the object's size (an access outside it stops, as every ArrayView does).
  void write8(uint32_t offset, uint8_t value) const;
  void write32(uint32_t offset, uint32_t value) const;
  void write64(uint32_t offset, uint64_t value) const;
  uint8_t read8(uint32_t offset) const;
  uint32_t read32(uint32_t offset) const;
  uint64_t read64(uint32_t offset) const;
  // A scalar member, little-endian: its low min(bytes, 8) bytes (members are u8, u16, u32, u64 or a 4-byte enum).
  void write(fwif::Member member, uint64_t value) const;
  uint64_t read(fwif::Member member) const;
  // Copies `bytes` in at `offset` and cleans them; false (nothing written) if they do not fit.
  [[nodiscard]] bool copy_in(uint64_t offset, ConstByteView bytes) const;
  // Invalidates and copies `out.size()` bytes out from `offset`; false if they do not lie inside.
  [[nodiscard]] bool copy_out(uint64_t offset, ByteView out) const;
  // Every byte 0 again (cleaned).
  void zero() const;
  // A whole range written by the CPU is cleaned (after a bulk write through view()).
  void clean() const { memory_.clean(); }
  void invalidate() const { memory_.invalidate(); }

 private:
  friend class PvrRogueFirmwareHeap;
  void take(PvrRogueFwObject& other);

  PvrRogueFirmwareHeap* heap_ = nullptr;
  driver::DmaBuffer memory_;
  uint64_t offset_ = 0;
  uint64_t bytes_ = 0;
  uint64_t mapped_ = 0;     // bytes mapped (bytes_ rounded up to pages)
  uint32_t fw_address_ = 0;
  bool cached_ = false;
  bool fixed_ = false;
};

// Volcanic section 8, "Firmware memory": the sub-heaps of the image (code 512 KiB at the heap base, private data 192 KiB, read-only data 128 KiB),
// as heap offsets. A Volcanic heap keeps them out of the general part (PvrRogueVolcanicFirmware.hpp vfwheap checks the values against its own).
struct VolcanicSubHeap {
  uint64_t offset;
  uint64_t bytes;
};
inline constexpr uint32_t kVolcanicPrivateSubHeaps = 3;
inline constexpr VolcanicSubHeap kVolcanicPrivateSubHeap[kVolcanicPrivateSubHeaps] = {{0, 512 * 1024}, {512 * 1024, 192 * 1024}, {704 * 1024, 128 * 1024}};

class PvrRogueFirmwareHeap {
 public:
  static constexpr uint32_t kMaxObjects = 256;   // general-part allocations at a time
  static constexpr uint32_t kMaxFixed = 16;      // fixed placements at a time

  explicit PvrRogueFirmwareHeap(allocators::IAllocator& allocator) : allocator_(allocator), kernel_vm_(allocator) {}
  ~PvrRogueFirmwareHeap() { shutdown(); }
  PvrRogueFirmwareHeap(const PvrRogueFirmwareHeap&) = delete;
  PvrRogueFirmwareHeap& operator=(const PvrRogueFirmwareHeap&) = delete;

  // Lays the heap out for the processor (section 9: 32 MiB for META and RISC-V, 16 MiB with 1 MiB reserved for MIPS) and creates the address space the
  // firmware reaches it through. `phys_bus_width` 32 (or less) keeps every object and table below 4 GiB.
  // `volcanic`: a Volcanic core (PowerVrRogue.Volcanic.md sections 8 and 9): its RISC-V firmware addresses, page-table entries without SLC bypass (bit 3
  // does not exist; every firmware page has AXCACHE 0, device non-bufferable), and with `entry_parity` (MH_PARITY cores) PT_PARITY in every leaf.
  [[nodiscard]] FwMemoryError initialize(FirmwareProcessor processor, uint32_t phys_bus_width, bool volcanic = false, bool entry_parity = false);
  // Every object must have been released first (an object still alive is left pointing at nothing: release them before).
  void shutdown();
  bool ready() const { return layout_.processor != FirmwareProcessor::None; }

  const FirmwareHeapLayout& layout() const { return layout_; }
  FirmwareProcessor processor() const { return layout_.processor; }
  uint32_t phys_bus_width() const { return phys_bus_width_; }
  // META, RISC-V: the kernel VM context (its catalogue goes into BIF_CAT_BASE0). Empty on MIPS.
  const PvrRogueAddressSpace& kernel_vm() const { return kernel_vm_; }
  uint64_t catalogue_physical() const { return kernel_vm_.ready() ? kernel_vm_.catalogue_physical() : 0; }
  // MIPS: the firmware page table (its pages go into the MIPS boot data).
  const PvrRogueMipsPageTable& mips_page_table() const { return mips_table_; }

  // An object of `bytes` in the general part, at a 4 KiB-aligned offset.
  [[nodiscard]] FwMemoryError allocate(uint64_t bytes, bool cached, PvrRogueFwObject& out);
  // An object at a fixed, 4 KiB-aligned heap offset: the code object at 0, the MIPS data object, the config-area structures. A fixed range in the general
  // part is taken out of it until shutdown() (a fixed object released before then can be placed there again).
  [[nodiscard]] FwMemoryError allocate_at(uint64_t offset, uint64_t bytes, bool cached, PvrRogueFwObject& out);

  // The MMUCACHE flags the page-table changes since the last call need (0: none). MIPS: PT | PD | PC | TLB | INTERRUPT after any change.
  uint32_t take_flush_flags();
  uint32_t object_count() const { return objects_; }
  uint64_t general_free_bytes() const { return general_.free_bytes(); }

 private:
  friend class PvrRogueFwObject;
  [[nodiscard]] FwMemoryError place(uint64_t offset, uint64_t bytes, bool cached, bool fixed, PvrRogueFwObject& out);
  void unplace(PvrRogueFwObject& object);
  bool overlaps_fixed(uint64_t offset, uint64_t bytes) const;

  struct FixedRange {
    uint64_t offset = 0;
    uint64_t bytes = 0;
    bool live = false;
    bool in_general = false;
  };

  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  FirmwareHeapLayout layout_;
  uint32_t phys_bus_width_ = 0;
  PvrRogueAddressSpace kernel_vm_;
  PvrRogueMipsPageTable mips_table_;
  RangeAllocator<kMaxObjects> general_;
  FixedRange fixed_[kMaxFixed];
  uint32_t objects_ = 0;
  bool mips_changed_ = false;
};

}  // namespace hardware::pvr_rogue
