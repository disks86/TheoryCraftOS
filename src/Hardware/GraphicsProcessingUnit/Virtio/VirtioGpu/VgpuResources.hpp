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

// The 2D resource commands of virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md sections 6, 9 and 12): resource IDs, RESOURCE_CREATE_2D,
// ATTACH/DETACH_BACKING, TRANSFER_TO_HOST_2D, SET_SCANOUT, RESOURCE_FLUSH and RESOURCE_UNREF, each checked against the rules the device
// enforces before it is sent (a request the device would refuse is refused here as BadRequest, without a round trip).
//
// Policy of section 9 and 12 kept here so that every user follows it: creation queues RESOURCE_CREATE_2D and ATTACH_BACKING back to back
// without waiting between them; UNREF first turns off every scanout that still shows the resource (the all-zero SET_SCANOUT) and the caller
// frees the backing only once UNREF was answered (retire() keeps it for a device that never answers); DETACH_BACKING is fenced and waited.
//
// Not synchronized: one owner (the display layer) serializes the calls.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuIds.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::virtio_gpu {

struct VgpuRect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};

struct VgpuMemoryEntry {
  uint64_t address = 0;   // guest-physical (or DMA, with ACCESS_PLATFORM)
  uint32_t length = 0;
};

class VgpuResources {
 public:
  // QEMU's limit on the entries of one ATTACH_BACKING (section 6: more is ERR_UNSPEC).
  static constexpr uint32_t kMaxEntries = 16384;
  // QEMU refuses scanout rectangles smaller than this (section 12).
  static constexpr uint32_t kMinScanout = 16;
  static constexpr uint32_t kBytesPerPixel = 4;   // every 2D format of the protocol is 32 bits
  static constexpr uint32_t kMaxScanouts = 16;
  static constexpr uint32_t kInlineEntries = 32;  // up to this many entries travel in the request slot; more go in a DMA table

  // `ids`: the device's resource IDs (VgpuDevice::resource_ids()), shared with every other user of the device; null: a counter of this
  // object's own (tests that drive one VgpuResources alone).
  VgpuResources(VgpuControl& control, allocators::IAllocator& allocator, VgpuIdSource* ids = nullptr)
      : control_(control), allocator_(allocator), ids_(ids ? ids : &own_ids_) {}
  VgpuResources(const VgpuResources&) = delete;
  VgpuResources& operator=(const VgpuResources&) = delete;

  // A new resource ID: never 0 and never reused (section 9: older virglrenderer fails on reuse). 0 once the 32-bit space is spent.
  [[nodiscard]] uint32_t allocate_id();
  static bool format_known(uint32_t format);

  [[nodiscard]] VgpuStatus create_2d(uint32_t id, uint32_t format, uint32_t width, uint32_t height);
  // RESOURCE_CREATE_2D and ATTACH_BACKING queued back to back (both fenced, no wait between them), then both answers waited for. A failed
  // attach after a successful create unreferences the resource again, so that nothing is left on the host.
  [[nodiscard]] VgpuStatus create_2d_backed(uint32_t id, uint32_t format, uint32_t width, uint32_t height, ArrayView<const VgpuMemoryEntry> entries);
  // The entries go inline when they fit in the request slot, otherwise in a DMA buffer chained after the command.
  [[nodiscard]] VgpuStatus attach_backing(uint32_t id, ArrayView<const VgpuMemoryEntry> entries);
  // Fenced and waited for (section 9: the pages may be reused only after the answer).
  [[nodiscard]] VgpuStatus detach_backing(uint32_t id);
  // `offset`: the byte in the backing of the rectangle's first pixel; the device steps rows by width x 4 (section 9).
  // `fenced`: the answer comes only once the host copy is complete (section 6 "Ordering": a cursor image before UPDATE_CURSOR).
  [[nodiscard]] VgpuStatus transfer_to_host_2d(uint32_t id, const VgpuRect& rect, uint64_t offset, bool fenced = false);
  // The same, fenced, without waiting: the fence (0: not sent, *status says why). An empty rectangle is refused.
  uint64_t transfer_to_host_2d_async(uint32_t id, const VgpuRect& rect, uint64_t offset, VgpuStatus* status);
  // Shows `rect` of resource `id` on the scanout. id 0 is a configured scanout without a framebuffer: the rectangle then carries the mode's
  // size (section 12), and is sent as given.
  [[nodiscard]] VgpuStatus set_scanout(uint32_t scanout, uint32_t id, const VgpuRect& rect);
  // SET_SCANOUT_BLOB (section 10, 12): rectangle `rect` of a blob framebuffer of `width` x `height` in `format` (a 2D format), plane 0 at
  // `offset` with `stride` bytes per row (the protocol carries four planes; the device uses plane 0 only). Checked as the device does: a
  // known format, a stride of at least width x 4 and below 2^31, and plane 0 inside `blob_bytes`.
  struct ScanoutBlob {
    uint32_t scanout = 0, id = 0;
    VgpuRect rect;
    uint32_t width = 0, height = 0, format = 0;
    uint32_t strides[4] = {}, offsets[4] = {};
    uint64_t blob_bytes = 0;
  };
  [[nodiscard]] VgpuStatus set_scanout_blob(const ScanoutBlob& blob);
  // RESOURCE_ASSIGN_UUID (section 9): the 16-byte UUID another virtio device knows the resource by. A response other than OK_RESOURCE_UUID
  // is DeviceError (the UUID is marked failed).
  [[nodiscard]] VgpuStatus assign_uuid(uint32_t id, uint8_t (&uuid)[16]);
  // Disables a scanout: SET_SCANOUT with every field 0 (section 12).
  [[nodiscard]] VgpuStatus disable_scanout(uint32_t scanout);
  // The resource scanout `scanout` shows according to the answered SET_SCANOUT commands (0: none).
  uint32_t shown(uint32_t scanout) const { return scanout < kMaxScanouts ? shown_[scanout] : 0; }
  [[nodiscard]] VgpuStatus flush(uint32_t id, const VgpuRect& rect);
  // Disables every scanout that shows the resource, then RESOURCE_UNREF. Ok: the device has let go of the backing.
  [[nodiscard]] VgpuStatus unref(uint32_t id);
  // offset = y x pitch + x x 4 for a damage rectangle of a width-wide resource (section 9), then TRANSFER_TO_HOST_2D and RESOURCE_FLUSH.
  [[nodiscard]] VgpuStatus present(uint32_t id, uint32_t resource_width, const VgpuRect& damage);

  uint32_t last_response() const { return last_response_; }

  // The memory-entry part of a request (ATTACH_BACKING, CREATE_BLOB; section 9): inline after the command when it fits the request slot,
  // otherwise a DMA table chained after it. prepare_entries() fills `request`; after the command ran, settle_entries() keeps a table whose
  // command timed out (the device may still read it) until the next device reset.
  struct EntryTable {
    driver::DmaBuffer table;
    VgpuVirtqueue::Segment segment;
    int32_t orphan = -1;
    uint8_t inline_bytes[32 * 16] = {};   // kInlineEntries x MemEntry::kBytes
  };
  [[nodiscard]] VgpuStatus prepare_entries(ArrayView<const VgpuMemoryEntry> entries, EntryTable& storage, VgpuRequest& request);
  void settle_entries(EntryTable& storage, VgpuStatus status);
  // Entry tables of ATTACH_BACKING commands that timed out are kept (the device may still read them) until the device was reset.
  static constexpr uint32_t kOrphans = 16;
  // Keeps a backing whose resource's UNREF (or DETACH) timed out: the device may still read it. False if no place is free (the caller must then
  // leak it rather than free memory the device owns).
  [[nodiscard]] bool retire(driver::DmaBuffer&& backing);
  // Whether `count` more buffers could be retired (checked before an operation that may have to).
  bool can_retire(uint32_t count) const;
  // After a device reset: the device holds nothing any more; held tables and backings are freed and no scanout shows anything.
  void device_reset();
  uint32_t held_tables() const;

 private:
  VgpuStatus run(const VgpuRequest& request);
  int32_t free_orphan() const;
  // Queues the (fenced) create and the (fenced) ATTACH_BACKING back to back and waits for both (section 9).
  VgpuStatus create_then_attach(uint32_t id, const VgpuRequest& create_request, const VgpuRequest& attach_request, EntryTable& storage);
 public:
  // RESOURCE_CREATE_3D (section 10) then ATTACH_BACKING, queued back to back as for 2D (section 9). The fields go to the device unchanged
  // (Gallium target, virgl format and bind flags); `ctx` is the header's context.
  struct Create3d {
    uint32_t id = 0, ctx = 0;
    uint32_t target = 0, format = 0, bind = 0, width = 0, height = 0, depth = 0, array_size = 0, last_level = 0, nr_samples = 0, flags = 0;
  };
  [[nodiscard]] VgpuStatus create_3d(const Create3d& desc);
  [[nodiscard]] VgpuStatus create_3d_backed(const Create3d& desc, ArrayView<const VgpuMemoryEntry> entries);
 private:
  VgpuControl& control_;
  allocators::IAllocator& allocator_;
  VgpuIdSource own_ids_;
  VgpuIdSource* ids_;
  uint32_t last_response_ = 0;
  driver::DmaBuffer orphaned_[kOrphans];
  uint32_t shown_[kMaxScanouts] = {};
};

}  // namespace hardware::virtio_gpu
