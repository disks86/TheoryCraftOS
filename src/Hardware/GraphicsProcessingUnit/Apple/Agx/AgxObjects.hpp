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

// Buffer objects and firmware-visible objects (Agx.md 17.3, 17.5 items 4 and 5).
//
// AgxGemObject is a GEM_CREATE buffer: its size rounded up to 16 KiB pages, each page a separate zeroed DMA allocation (so a large object
// never needs contiguous memory), the WRITEBACK and VM_PRIVATE flags, and the VM a private object belongs to. A VM_PRIVATE object can be
// bound only in that VM and is never exported.
//
// AgxTimestampObject is a GEM_BIND_OBJECT with usage TIMESTAMPS: part of a buffer mapped into the firmware's timestamp window (9.1.5) so the
// firmware can write command timestamps there. It keeps the buffer alive and unmaps the window when the last reference goes: commands in
// flight hold references, so the firmware never writes into memory that was unmapped under it (8.2).
#pragma once
#include <stdint.h>
#include "AgxFirmwareSpace.hpp"
#include "AgxStatus.hpp"
#include "AgxUapi.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::agx {

class AgxGemObject {
 public:
  explicit AgxGemObject(allocators::IAllocator& allocator) : allocator_(allocator), pages_(allocator), bus_(allocator) {}
  AgxGemObject(const AgxGemObject&) = delete;
  AgxGemObject& operator=(const AgxGemObject&) = delete;

  // Allocates the pages. Invalid for a size of 0 or one that cannot be rounded, unknown flags; OutOfMemory leaves nothing allocated.
  [[nodiscard]] Status create(uint64_t size, uint32_t flags, uint32_t vm_id);

  uint64_t size() const { return pages_.count() * uapi::kPageBytes; }
  uint32_t flags() const { return flags_; }
  uint32_t vm_id() const { return vm_id_; }
  bool writeback() const { return (flags_ & uapi::kGemWriteback) != 0; }
  bool vm_private() const { return (flags_ & uapi::kGemVmPrivate) != 0; }
  // 17.5 item 4: dma-buf export is refused for VM-private objects.
  bool exportable() const { return !vm_private(); }
  // May this object be bound in VM `vm_id`?
  bool bindable_in(uint32_t vm_id) const { return !vm_private() || vm_id_ == vm_id; }
  // The pages' bus addresses, in order (what AgxVm::bind and the timestamp window map).
  ArrayView<const uint64_t> pages() const { return bus_.view(); }
  // The CPU view of page `index` (the mapping a process gets through the mmap offset, write-combined unless WRITEBACK). Empty past the end.
  ByteView page(uint64_t index) const;

 private:
  allocators::IAllocator& allocator_;
  List<driver::DmaBuffer> pages_;
  List<uint64_t> bus_;
  uint32_t flags_ = 0, vm_id_ = 0;
};

class AgxTimestampObject {
 public:
  AgxTimestampObject(AgxFirmwareSpace& space, const SharedPointer<AgxGemObject>& gem) : space_(space), gem_(gem) {}
  ~AgxTimestampObject();
  AgxTimestampObject(const AgxTimestampObject&) = delete;
  AgxTimestampObject& operator=(const AgxTimestampObject&) = delete;

  // Maps [offset, offset + range) of the buffer (16 KiB aligned, inside it: Invalid otherwise). OutOfMemory when the window is full.
  [[nodiscard]] Status map(uint64_t offset, uint64_t range);
  uint64_t firmware_address() const { return va_; }
  uint64_t bytes() const { return bytes_; }
  // The firmware address of the timestamp at `offset`: Range when offset + 8 lies beyond the object (17.1).
  [[nodiscard]] Status address_of(uint64_t offset, uint64_t* out) const;

 private:
  AgxFirmwareSpace& space_;
  SharedPointer<AgxGemObject> gem_;
  uint64_t va_ = 0, bytes_ = 0;
};

}  // namespace hardware::agx
