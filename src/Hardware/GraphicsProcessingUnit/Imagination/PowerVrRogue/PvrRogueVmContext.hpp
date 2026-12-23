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

// User memory of a PowerVR Rogue core (docs/Hardware/Imagination/PowerVrRogue.md sections 9 and 17):
//
//   PvrRogueBuffer      a buffer object (CREATE_BO): page-rounded device memory in physically contiguous chunks, with the BO flags BYPASS_DEVICE_CACHE
//                       (PTE SLC bypass), PM_FW_PROTECT (PTE PM/META protect) and ALLOW_CPU_USERSPACE_ACCESS (only such a BO may be mapped by user space;
//                       it cannot be combined with PM_FW_PROTECT).
//   PvrRogueVmContext   one user address space (CREATE_VM_CONTEXT): its page catalogue, directories and tables (PvrRogueAddressSpace) and its firmware
//                       memory context (rogue_fwif_fwmemcontext in the firmware heap: pc_dev_paddr = the catalogue, page_cat_base_reg_set = 0xFFFFFFFF).
//                       VM_MAP checks flags 0, a page-aligned device address, offset and size, offset + size inside the BO, and the whole range inside
//                       one heap (RGNHDR only on BRN63142 cores); VM_UNMAP takes exactly one earlier mapping. Every page-table change is followed by the
//                       MMUCACHE flush with the flags the change needs; a mapping holds a reference to its BO until it is unmapped and flushed.
//
// Locking: each VM context has a mutex over its mappings and tables (map, unmap, find, destroy may come from several threads). The firmware heap the
// memory context lives in has its own lock. The flusher is called with the VM context's mutex held (it takes the runtime's KCCB mutex below it).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFirmwareMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFwRuntime.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueStatus.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::pvr_rogue {

// BO flags (section 17).
inline constexpr uint64_t kBoBypassDeviceCache = 1u << 0, kBoPmFwProtect = 1u << 1, kBoAllowCpuUserspaceAccess = 1u << 2;
inline constexpr uint64_t kBoFlagsMask = kBoBypassDeviceCache | kBoPmFwProtect | kBoAllowCpuUserspaceAccess;

// What sends the MMUCACHE command after a page-table change (PvrRogueDevice: a failure there makes a hard reset and a second flush).
class IMmuFlusher {
 public:
  [[nodiscard]] virtual FwStatus flush_mmu(uint32_t flags) = 0;

 protected:
  ~IMmuFlusher() = default;
};

class PvrRogueBuffer {
 public:
  static constexpr uint64_t kChunkBytes = 64 * 1024;   // the largest physically contiguous piece asked for

  explicit PvrRogueBuffer(allocators::IAllocator& allocator) : allocator_(allocator), chunks_(allocator) {}
  PvrRogueBuffer(const PvrRogueBuffer&) = delete;
  PvrRogueBuffer& operator=(const PvrRogueBuffer&) = delete;

  // CREATE_BO: `bytes` rounded up to 4 KiB pages; zero bytes, unknown flags and PM_FW_PROTECT with ALLOW_CPU_USERSPACE_ACCESS are Invalid. `below_4g`:
  // a core whose phys_bus_width is 32. The memory is zeroed and cleaned.
  [[nodiscard]] GpuStatus create(uint64_t bytes, uint64_t flags, bool below_4g);
  uint64_t size() const { return size_; }
  uint64_t flags() const { return flags_; }
  bool user_mappable() const { return (flags_ & kBoAllowCpuUserspaceAccess) != 0; }
  // The page-table flags its pages get (section 9).
  uint64_t pte_flags() const;

  // The physically contiguous piece that holds byte `offset`: its physical address at `offset` and the bytes left in it. False past the end.
  bool segment(uint64_t offset, uint64_t* physical, uint64_t* run) const;
  // The CPU's view of [offset, offset + bytes) when it lies inside one piece (else empty).
  ByteView piece(uint64_t offset, uint64_t bytes) const;
  // A little-endian word at `offset` (4-byte aligned, inside the buffer); written words are cleaned for the device.
  [[nodiscard]] bool write32(uint64_t offset, uint32_t value) const;
  [[nodiscard]] bool read32(uint64_t offset, uint32_t* value) const;

 private:
  allocators::IAllocator& allocator_;
  List<driver::DmaBuffer> chunks_;   // kChunkBytes each, the last one shorter
  uint64_t size_ = 0;
  uint64_t flags_ = 0;
};

class PvrRogueVmContext {
 public:
  explicit PvrRogueVmContext(allocators::IAllocator& allocator) : space_(allocator), mappings_(allocator) {}
  ~PvrRogueVmContext();
  PvrRogueVmContext(const PvrRogueVmContext&) = delete;
  PvrRogueVmContext& operator=(const PvrRogueVmContext&) = delete;

  // CREATE_VM_CONTEXT: the page catalogue and the firmware memory context in `heap`.
  [[nodiscard]] GpuStatus create(PvrRogueFirmwareHeap& heap);
  // DESTROY_VM_CONTEXT: every mapping taken out (one flush), the tables freed, the memory context released. The contexts using it must be gone.
  void destroy(IMmuFlusher& flusher);
  bool ready() const { return memory_context_.valid(); }

  // VM_MAP / VM_UNMAP (section 17). `info` supplies BRN63142 (the RGNHDR heap).
  [[nodiscard]] GpuStatus map(const SharedPointer<PvrRogueBuffer>& buffer, uint64_t offset, uint64_t device_address, uint64_t bytes, uint32_t flags,
                              const PvrRogueDeviceInfo& info, IMmuFlusher& flusher);
  [[nodiscard]] GpuStatus unmap(uint64_t device_address, uint64_t bytes, IMmuFlusher& flusher);

  // The mapping that holds all of [device_address, device_address + bytes): its buffer (a new reference) and the offset of device_address in it.
  [[nodiscard]] bool find(uint64_t device_address, uint64_t bytes, SharedPointer<PvrRogueBuffer>* buffer, uint64_t* offset);

  uint32_t memory_context_fw_address() const { return memory_context_.fw_address(); }
  const PvrRogueFwObject& memory_context() const { return memory_context_; }
  uint64_t catalogue_physical() const { return space_.catalogue_physical(); }
  uint32_t mapping_count();
  // For tests: the leaf entry of a device address.
  uint64_t entry(uint64_t device_address);

 private:
  struct Mapping {
    uint64_t address = 0;
    uint64_t bytes = 0;
    uint64_t offset = 0;
    SharedPointer<PvrRogueBuffer> buffer;
  };
  [[nodiscard]] PvrRogueAddressSpace::Result map_pages(const PvrRogueBuffer& buffer, uint64_t offset, uint64_t address, uint64_t bytes);
  void unmap_pages(uint64_t address, uint64_t bytes);

  kernel::Mutex mutex_;
  PvrRogueAddressSpace space_;
  PvrRogueFwObject memory_context_;
  List<Mapping> mappings_;
};

}  // namespace hardware::pvr_rogue
