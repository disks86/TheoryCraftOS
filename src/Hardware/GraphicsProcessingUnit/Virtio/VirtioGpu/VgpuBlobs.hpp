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

// Blob resources of a virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md sections 9 "Blob resources", "Mapping host memory", "Resource UUIDs",
// 15, 16 and 17 RESOURCE_CREATE_BLOB): RESOURCE_CREATE_BLOB (GUEST, HOST3D, HOST3D_GUEST), the host-visible window (shared memory region 1)
// and its range allocator, RESOURCE_MAP_BLOB with the caching the device returns, RESOURCE_UNMAP_BLOB before UNREF, the UUID of a
// CROSS_DEVICE blob, and the re-creation of GUEST blobs after the device was reset (section 15).
//
// The rules of section 9 and 17 are checked before anything is sent: RESOURCE_BLOB negotiated; blob_mem 1-3; blob_flags within 0x7 and
// CROSS_DEVICE only with RESOURCE_UUID; a size that is a multiple of blob_alignment (when negotiated); GUEST blobs with blob_id 0 and entries
// that cover the size; host blobs only with VIRGL, on an existing context, without entries for HOST3D and with them for HOST3D_GUEST.
// Window ranges start at a multiple of max(4096, blob_alignment) (section 9 step 1: a new driver aligns the offset so) and their size is
// rounded up to that.
//
// The memory a GUEST or HOST3D_GUEST blob's entries name belongs to the caller; it may be reused only once destroy() returned Ok (the device
// answered UNREF). A blob whose UNMAP or UNREF was not answered keeps its window range until the device is reset.
//
// Thread-safe: the records and the window allocator are under lock_, never held while a command is waited for.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/RangeAllocator.hpp"

namespace hardware::virtio_gpu {

struct VgpuBlobDesc {
  uint32_t id = 0;          // a resource ID from VgpuDevice::resource_ids()
  uint32_t ctx = 0;         // HOST3D / HOST3D_GUEST: the context whose stream allocated blob_id (header ctx_id)
  uint32_t mem = 0;         // wire::kBlobMemGuest, kBlobMemHost3d, kBlobMemHost3dGuest
  uint32_t flags = 0;       // wire::kBlobFlagUse*
  uint64_t blob_id = 0;
  uint64_t size = 0;
  ArrayView<const VgpuMemoryEntry> entries;   // GUEST, HOST3D_GUEST
};

// How the guest must map a MAP_BLOB range (section 9 step 3; NONE is mapped cached, as the Linux driver does).
enum class VgpuCaching : uint8_t { Cached, Uncached, WriteCombined };

struct VgpuBlobMapping {
  uint64_t physical = 0;    // guest-physical address of the range (region base + offset)
  uint64_t bytes = 0;       // the range's size (the blob size rounded up to the window alignment)
  uint32_t map_info = 0;    // as the device answered
  VgpuCaching caching = VgpuCaching::Cached;
};

class VgpuBlobs {
 public:
  static constexpr uint32_t kMaxWindowRanges = 1024;
  static constexpr uint64_t kPageBytes = 4096;

  VgpuBlobs(VgpuDevice& device, VgpuResources& resources, VgpuContexts& contexts, allocators::IAllocator& allocator)
      : device_(device), resources_(resources), contexts_(contexts), allocator_(allocator), records_(allocator) {}
  ~VgpuBlobs() { clear(); }
  VgpuBlobs(const VgpuBlobs&) = delete;
  VgpuBlobs& operator=(const VgpuBlobs&) = delete;

  // Takes the window and the alignment from the running device (after every start or resume). False only if a window exists but cannot be
  // managed (an alignment that is not a power of two); blobs then work without MAP_BLOB.
  [[nodiscard]] bool initialize();
  bool has_window() const { return window_bytes_ != 0; }
  // The window alignment: max(4096, blob_alignment).
  uint64_t alignment() const { return alignment_; }

  // RESOURCE_CREATE_BLOB. A CROSS_DEVICE blob gets its UUID at once (section 9); a failure there destroys the blob again.
  [[nodiscard]] VgpuStatus create(const VgpuBlobDesc& desc);
  // RESOURCE_MAP_BLOB into a newly allocated window range (a MAPPABLE host blob).
  [[nodiscard]] VgpuStatus map(uint32_t id, VgpuBlobMapping* out);
  // RESOURCE_UNMAP_BLOB; the range is released once the device answered.
  [[nodiscard]] VgpuStatus unmap(uint32_t id);
  // UNMAP_BLOB if mapped, then RESOURCE_UNREF (scanouts that show it are turned off first), then the record is dropped.
  [[nodiscard]] VgpuStatus destroy(uint32_t id);
  // The UUID of a blob (CROSS_DEVICE blobs get one at creation; others when asked, section 9 "exporting any other blob gives no UUID":
  // refused for them).
  [[nodiscard]] VgpuStatus uuid(uint32_t id, uint8_t (&out)[16]);

  bool exists(uint32_t id);
  bool mapped(uint32_t id);
  uint32_t count();
  // Blobs whose memory is on the host (HOST3D, HOST3D_GUEST): they cannot be re-created after a reset (section 15).
  uint32_t host_blob_count();

  // After a device reset (suspend, stop): the host holds no blob any more and the window is empty. `keep_guest` keeps the records of GUEST
  // blobs for restore(); everything else is dropped.
  void device_reset(bool keep_guest);
  // Section 15 resume: every kept GUEST blob re-created with its ID, flags, size and entries (UUIDs asked for again). The first failure
  // is returned; the blobs that could not be re-created are dropped.
  [[nodiscard]] VgpuStatus restore();

 private:
  struct Record {
    explicit Record(allocators::IAllocator& allocator) : entries(allocator) {}
    uint32_t id = 0, ctx = 0, mem = 0, flags = 0;
    uint64_t blob_id = 0, size = 0;
    List<VgpuMemoryEntry> entries;   // GUEST blobs only (for restore)
    bool mapped = false, map_lost = false;   // map_lost: an UNMAP was not answered; the range stays reserved
    uint64_t offset = 0, range = 0;
    uint32_t map_info = 0;
    bool has_uuid = false;
    bool pending_restore = false;   // kept over a device reset, not yet re-created
    uint8_t uuid[16] = {};
  };
  Record* find_locked(uint32_t id);
  void erase_locked(Record* record);
  void clear();
  [[nodiscard]] VgpuStatus send_create(const VgpuBlobDesc& desc);
  [[nodiscard]] VgpuStatus check(const VgpuBlobDesc& desc);
  static VgpuCaching caching_of(uint32_t map_info);

  VgpuDevice& device_;
  VgpuResources& resources_;
  VgpuContexts& contexts_;
  allocators::IAllocator& allocator_;
  kernel::Mutex lock_;
  Hive<Record> records_;
  RangeAllocator<kMaxWindowRanges> window_;
  uint64_t window_base_ = 0, window_bytes_ = 0;
  uint64_t alignment_ = kPageBytes;
};

}  // namespace hardware::virtio_gpu
