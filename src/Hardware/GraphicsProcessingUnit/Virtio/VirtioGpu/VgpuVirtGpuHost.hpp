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

// The device side of the DRM uAPI of docs/Hardware/Virtual/VirtioGpu.md section 17 over this unit: graphics::virtgpu::IVirtGpuHost, which
// graphics::virtgpu::Session (the render node's ioctls: GETPARAM, GET_CAPS, CONTEXT_INIT with its EEXIST rule, RESOURCE_CREATE(_BLOB), MAP,
// EXECBUFFER, WAIT, TRANSFER_*) and the kernel's Vulkan (Mesa's Venus driver through a Session) call. The ioctl argument checks live in
// the Session; what lives here is what the device needs:
//   - GETPARAM's answers from the negotiated features (VIRGL, RESOURCE_BLOB, RESOURCE_UUID, CONTEXT_INIT), the host-visible window of the
//     blobs and the capset mask; GET_CAPS through VgpuCapsets (cached, 5 s, min(size, max_size) bytes).
//   - contexts of any context type the device reported (VgpuContexts: the capset and CONTEXT_INIT rules). The interface carries no ring
//     count, so a context made with CONTEXT_INIT negotiated may use all 64 rings (the Session checks NUM_RINGS itself; the count is not on
//     the wire: CTX_CREATE carries only the capset).
//   - RESOURCE_CREATE: with VIRGL, RESOURCE_CREATE_3D and ATTACH_BACKING back to back with every field passed through; without VIRGL only
//     target 2, depth, nr_samples, last_level and array_size at most 1, as RESOURCE_CREATE_2D (a known 2D format) with its backing.
//   - every resource made here, and every attach_resource(), is attached to the context (CTX_ATTACH_RESOURCE, section 10: Linux attaches on
//     each handle open) and detached from every context it was attached to before its UNREF (Linux detaches on handle close).
//   - blobs through VgpuBlobs (its rules, the window allocator, MAP_BLOB caching, UNMAP before UNREF).
//   - transfers fenced without waiting (TRANSFER_TO/FROM_HOST_3D; TRANSFER_TO_HOST_2D without VIRGL, from-host then refused); the backing
//     is cleaned for the device before a transfer to the host, and invalidated for the CPU once a transfer from the host is seen done.
//   - SUBMIT_3D with a fence on the global timeline (ring ~0u) or on ring n (FLAG_INFO_RING_IDX); up to VgpuContexts::kInlineStream bytes
//     travel in the request slot, larger streams (to 4 MiB) are copied into one of kSubmitBuffers DMA buffers kept until their fence is done
//     (or the device was reset). An empty stream is a SUBMIT_3D of size 0 (only the fence).
//   - fences: done when answered, also with an error answer (Linux signals the fence whatever the response; a failed SUBMIT_3D is the
//     context type's business, section 6).
//
// The guest memory the Session hands over (GuestRun) is the Session's: it frees it once the resource's UNREF returned. Addresses are device
// (bus) addresses; dma_pointer() gives the CPU's view for cache maintenance.
//
// Thread-safe: records under lock_, the unit's own VgpuResources (3D and 2D resources made here) under resources_lock_ (held across its
// commands: VgpuResources has one owner), submission buffers under buffers_lock_. No two of these locks are ever held together, and none
// is held while a fence is waited for.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Graphics/VirtGpu/IVirtGpuHost.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::virtio_gpu {

class VgpuVirtGpuHost final : public graphics::virtgpu::IVirtGpuHost {
 public:
  static constexpr uint32_t kSubmitBuffers = 32;
  static constexpr uint32_t kMaxReadbacks = 256;
  static constexpr uint64_t kBufferWaitUs = 5'000'000;   // section 6's command timeout: a submission buffer must come free within it
  static constexpr uint32_t kMaxNameBytes = VgpuContexts::kMaxNameBytes;

  // `contexts` and `blobs` may be null (a device without VIRGL and RESOURCE_BLOB: then nothing 3D is offered).
  VgpuVirtGpuHost(VgpuDevice& device, VgpuCapsets& capsets, VgpuContexts* contexts, VgpuBlobs* blobs, allocators::IAllocator& allocator);
  ~VgpuVirtGpuHost() = default;
  VgpuVirtGpuHost(const VgpuVirtGpuHost&) = delete;
  VgpuVirtGpuHost& operator=(const VgpuVirtGpuHost&) = delete;

  bool has_3d() const override;
  bool has_blob() const override;
  bool has_host_visible() const override;
  bool has_context_init() const override;
  bool has_resource_uuid() const override;
  uint64_t capset_mask() const override;
  bool capset_info(uint32_t id, uint32_t* max_version, uint32_t* max_size) const override;
  uint32_t read_capset(uint32_t id, uint32_t version, ByteView out) override;

  uint32_t create_context(uint32_t capset_id, ConstByteView name) override;
  void destroy_context(uint32_t context) override;
  uint32_t create_blob(uint32_t context, uint32_t blob_mem, uint32_t flags, uint64_t blob_id, uint64_t size,
                       ArrayView<const graphics::virtgpu::GuestRun> pages) override;
  bool map_blob(uint32_t context, uint32_t resource, uint64_t size, uint64_t* physical, uint32_t* map_info) override;
  bool unmap_blob(uint32_t context, uint32_t resource, uint64_t physical) override;
  uint32_t create_resource_3d(uint32_t context, const graphics::virtgpu::Resource3d& description,
                              ArrayView<const graphics::virtgpu::GuestRun> pages) override;
  bool unref_resource(uint32_t resource) override;
  bool attach_resource(uint32_t context, uint32_t resource) override;
  uint64_t transfer(uint32_t context, uint32_t resource, bool to_host, const graphics::virtgpu::Box& box, uint32_t level, uint64_t offset,
                    uint32_t stride, uint32_t layer_stride) override;
  uint64_t submit(uint32_t context, ConstByteView commands, uint32_t ring) override;
  bool fence_signaled(uint64_t fence) override;
  bool wait_fence(uint64_t fence, uint64_t timeout_us) override;
  uint64_t max_submit_bytes() const override { return VgpuContexts::kMaxSubmitBytes; }
  // GETPARAM 9 BLOB_ALIGNMENT (section 17): the device's blob_alignment; false (the ioctl's ENOENT) when the feature was not negotiated.
  // IVirtGpuHost has no such call yet, so the Session answers parameter 9 with EINVAL: integration request R6 adds the virtual (this
  // method then overrides it) and the Session's case.
  [[nodiscard]] bool blob_alignment(uint32_t* alignment) const;

  // After the device was reset (stop, suspend): the host holds nothing. Records of 3D and 2D resources, attachments, pending readbacks and
  // submission buffers are dropped; `keep_guest_blobs` keeps the records of GUEST blobs, which VgpuBlobs re-creates with the same IDs.
  void device_reset(bool keep_guest_blobs);

  // For the tests and the status texts.
  uint32_t resource_count();
  uint32_t attachment_count();
  uint32_t buffers_in_flight();
  uint32_t pending_readbacks();

 private:
  enum class Kind : uint8_t { Blob, Resource3d, Resource2d };
  struct Record {
    explicit Record(allocators::IAllocator& allocator) : runs(allocator) {}
    uint32_t id = 0;
    Kind kind = Kind::Resource3d;
    uint32_t blob_mem = 0;
    uint64_t mapped_physical = 0;   // where MAP_BLOB put it (0: not mapped)
    List<VgpuMemoryEntry> runs;     // the guest backing (cache maintenance around transfers)
  };
  struct Attachment {
    uint32_t resource = 0, context = 0;
  };
  struct Readback {
    uint64_t fence = 0;
    uint32_t resource = 0;
  };
  enum class BufferState : uint8_t { Free, Reserved, InFlight };
  struct SubmitBuffer {
    driver::DmaBuffer memory;
    uint64_t fence = 0;
    BufferState state = BufferState::Free;
  };

  Record* find_locked(uint32_t id);
  // Adds a record for a resource just made; false (out of memory) leaves nothing.
  [[nodiscard]] bool add_record(uint32_t id, Kind kind, uint32_t blob_mem, ArrayView<const VgpuMemoryEntry> runs);
  void forget_record(uint32_t id);
  // CTX_ATTACH_RESOURCE and its record (one per context and resource).
  [[nodiscard]] bool attach(uint32_t context, uint32_t resource);
  // Detaches `resource` from every context it was attached to (records dropped whatever the answers).
  void detach_everywhere(uint32_t resource);
  // The entries of `pages` (false: empty, too many or a zero-length run).
  [[nodiscard]] static bool entries_of(ArrayView<const graphics::virtgpu::GuestRun> pages, List<VgpuMemoryEntry>& out);
  // Cache maintenance over a record's backing: clean before the device reads, invalidate after it wrote.
  void clean_backing(uint32_t resource);
  void invalidate_backing(uint32_t resource);
  // Readbacks whose fence is done have their backing invalidated and go.
  void settle_readbacks();
  // A free submission buffer of at least `bytes`, reserved; -1 if none came free within kBufferWaitUs or memory ran out.
  [[nodiscard]] int32_t reserve_buffer(uint64_t bytes);
  void reap_buffers_locked();
  // Destroys a resource the host has after a later step failed (detach, unref or blob destroy).
  void undo_create(uint32_t id, Kind kind);

  VgpuDevice& device_;
  VgpuCapsets& capsets_;
  VgpuContexts* contexts_;
  VgpuBlobs* blobs_;
  allocators::IAllocator& allocator_;
  kernel::Mutex lock_;              // records_, attachments_, readbacks_
  Hive<Record> records_;
  List<Attachment> attachments_;
  List<Readback> readbacks_;
  kernel::Mutex resources_lock_;    // resources_
  VgpuResources resources_;
  kernel::Mutex buffers_lock_;      // buffers_
  SubmitBuffer buffers_[kSubmitBuffers];
};

}  // namespace hardware::virtio_gpu
