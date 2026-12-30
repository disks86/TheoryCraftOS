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

// The memory side of the i915 interface on a Gen4/G4X/Ironlake device (docs/Hardware/Intel/Gen4Gen5.md 17 and 9): the storage of GEM
// objects, their entries in the GGTT, and the address-space backend, for MemoryAndSubmission's IntelMemI915Gem and IntelMemI915Bindings.
//
//  - Storage (IIntelMemI915GemBackend): an object's pages are device-reachable system memory below 4 GiB (9.1: the GTT takes 32-bit
//    page addresses on the 965 and 36-bit ones on G4X/ILK; below 4 GiB suits every part, as for the unit's own buffers), taken at first
//    use in blocks of up to 2 MiB (halved down to one page when memory is fragmented) and zeroed. There is no swap: pages put back with
//    "keep" stay where they are and are handed out again at the next get_pages; "discard" (purging, truncation) frees them.
//  - CPU caches: clflush writes every line of the object back (section 6: the GPU does not snoop the 965's pages, nor uncached ones on
//    G4X/ILK); GEM's domain tracking decides when.
//  - GGTT entries (IIntelMemI915BindBackend): the GGTT is the only address space (no PPGTT before gen 6), so every binding is global, in
//    the user range the core reserved (IntelGen4Core::reserve_user_range). Entries are snooped (9.1) for objects whose cache level is
//    not None on G4X/ILK, uncached otherwise; a cache-level change rewrites the object's binding. Removing entries waits for the GPU to
//    idle on Ironlake mobile with VT-d (16, quirk 23, in the core).
//  - Tiling needs nothing of the GGTT on gen 4 and later: the GPU takes the tiling from the surface state, fences only serve CPU access
//    through the aperture (5.2), which the driver services cannot offer (R6). Fence registers are never pinned through this path
//    (I915BindRequest::fence is gen 2/3 only).
//  - Address spaces (IIntelMemI915VmBackend): none beyond the GGTT (17: HAS_ALIASING_PPGTT 0), so VM_CREATE fails with ENODEV.
//  - CPU mappings of objects (GEM_MMAP) and user pages (GEM_USERPTR) need the kernel to map pages into, or pin pages of, the calling
//    process. The driver services have no such call (integration request R8): `IIntelGen4UserMapper` is the interface the integration
//    provides; without it GEM_MMAP fails with ENODEV and userptr objects are refused (has_mmu_notifier false, as a kernel without MMU
//    notifiers does).
//  - PRIME import of another driver's buffer needs the dma-buf layer (R8 too): imported objects fail with ENODEV.
//
// Locks: one mutex guards the storage and binding tables; it is taken inside the GEM device's and the address space's mutexes and is
// held while the core writes GTT entries (the core's mutex comes after it and never calls back).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Core.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Bind.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemI915Gem.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::intel_gen4 {

// What the kernel must offer for CPU mappings of objects (integration request R8). Called without any of this unit's locks.
class IIntelGen4UserMapper {
 public:
  // Maps `pages` (bus addresses of kernel memory, in order) into the calling process, write-combined with `wc` (else write-back): 0 with
  // the user address of the first page, or a negated errno (ENOMEM, EINVAL).
  [[nodiscard]] virtual int32_t map_pages(ArrayView<const uint64_t> pages, bool wc, uint64_t* address) = 0;

 protected:
  ~IIntelGen4UserMapper() = default;
};

class IntelGen4I915Memory final : public intel_mem::IIntelMemI915GemBackend,
                                  public intel_mem::IIntelMemI915BindBackend,
                                  public intel_mem::IIntelMemI915VmBackend {
 public:
  static constexpr uint64_t kPage = 4096;
  static constexpr uint64_t kBlockBytes = 2u << 20;           // the largest block of an object's storage
  static constexpr uint64_t kMaxObjectPages = 0x7fffffff;     // larger objects: E2BIG (the reference's page count is an int)

  // `mapper` may be null (R8): GEM_MMAP then answers ENODEV.
  IntelGen4I915Memory(IntelGen4Core& core, allocators::IAllocator& allocator, IIntelGen4UserMapper* mapper);
  ~IntelGen4I915Memory();
  IntelGen4I915Memory(const IntelGen4I915Memory&) = delete;
  IntelGen4I915Memory& operator=(const IntelGen4I915Memory&) = delete;

  // The user range of the GGTT (taken from the core by the i915 device, set once before any binding).
  void set_user_range(uint64_t start, uint64_t end) {
    user_start_ = start;
    user_end_ = end;
  }

  // IIntelMemI915GemBackend.
  [[nodiscard]] int32_t init_object(intel_mem::IntelMemI915Object& object) override;
  void release_object(intel_mem::IntelMemI915Object& object) override;
  [[nodiscard]] int32_t get_pages(intel_mem::IntelMemI915Object& object) override;
  void put_pages(intel_mem::IntelMemI915Object& object, bool discard) override;
  [[nodiscard]] int32_t read_object(intel_mem::IntelMemI915Object& object, uint64_t offset, ByteView out) override;
  [[nodiscard]] int32_t write_object(intel_mem::IntelMemI915Object& object, uint64_t offset, ConstByteView in) override;
  void clflush(intel_mem::IntelMemI915Object& object) override;
  void flush_ggtt_writes() override;
  void aperture(uint64_t* total, uint64_t* unavailable) override;
  [[nodiscard]] int32_t tiling_changed(intel_mem::IntelMemI915Object& object) override;
  [[nodiscard]] int32_t cache_level_changed(intel_mem::IntelMemI915Object& object) override;
  [[nodiscard]] int32_t map_shmem(intel_mem::IntelMemI915Object& object, uint64_t offset, uint64_t size, bool wc, uint64_t* address) override;
  // TASK_SIZE_MAX of x86-64 4-level paging: (1 << 47) less a page.
  static constexpr uint64_t kUserAddressLimit = (uint64_t{1} << 47) - 4096;
  bool user_range_ok(uint64_t address, uint64_t size) override;
  [[nodiscard]] int32_t userptr_probe(uint64_t address, uint64_t size) override;
  bool can_map_read_only() override { return false; }   // the GTT entry has no read-only bit (9.1)
  bool has_mmu_notifier() override { return false; }    // R8

  // IIntelMemI915BindBackend.
  [[nodiscard]] int32_t bind(uint64_t space, intel_mem::IntelMemI915Object& object, uint64_t address, uint8_t tables) override;
  void unbind(uint64_t space, uint64_t address, uint64_t bytes, uint8_t tables) override;
  [[nodiscard]] int32_t pin_fence(uint64_t owner, const intel_mem::FenceRegion& region) override;
  void unpin_fence(uint64_t owner) override;
  void release_fence(uint64_t owner) override;

  // IIntelMemI915VmBackend.
  [[nodiscard]] int32_t create_vm(uint64_t* token, uint64_t* total) override;
  void destroy_vm(uint64_t token) override;

  // For tests and diagnostics.
  uint64_t storage_count();
  uint64_t resident_bytes();          // bytes of storage allocated now
  uint64_t binding_count();
  // The bus address of byte `offset` of an object's storage (0: none there).
  uint64_t bus_address(const intel_mem::IntelMemI915Object& object, uint64_t offset);

 private:
  struct Storage {
    explicit Storage(allocators::IAllocator& allocator) : blocks(allocator) {}
    uint64_t token = 0;
    uint64_t size = 0;
    List<driver::DmaBuffer> blocks;   // in object order; empty: no storage
  };
  struct Binding {
    uint64_t object_id = 0;
    uint64_t token = 0;
    uint64_t address = 0;
    bool snooped = false;
  };

  Storage* storage_locked(uint64_t token);
  [[nodiscard]] int32_t allocate_locked(Storage& storage);
  [[nodiscard]] bool pages_locked(const Storage& storage, List<uint64_t>* out);
  template <class Step>
  [[nodiscard]] int32_t walk_locked(Storage& storage, uint64_t offset, uint64_t size, Step&& step);
  [[nodiscard]] bool snooped(const intel_mem::IntelMemI915Object& object) const;
  [[nodiscard]] int32_t write_entries_locked(const Storage& storage, uint64_t address, bool snoop);

  IntelGen4Core& core_;
  allocators::IAllocator& allocator_;
  IIntelGen4UserMapper* mapper_;
  kernel::Mutex mutex_;
  Hive<Storage> storages_;
  Dictionary<uint64_t, Storage*> by_token_;
  Dictionary<uint64_t, Binding> by_address_;    // GGTT address -> binding
  Dictionary<uint64_t, uint64_t> by_object_;    // object id -> GGTT address
  uint64_t next_token_ = 1;
  uint64_t user_start_ = 0, user_end_ = 0;
};

// The core's status as the errno an ioctl returns.
int32_t gen4_errno(MemStatus status);

}  // namespace hardware::intel_gen4
