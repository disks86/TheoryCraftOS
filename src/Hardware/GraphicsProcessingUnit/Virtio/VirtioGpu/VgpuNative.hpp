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

// The DRM native-context transport of a virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md section 10 "DRM native contexts", Mesa's vdrm): one
// host kernel driver's operations forwarded through a capset-6 context.
//
// open() follows steps 1-3: GET_CAPSET 6 version 0 and its context_type checked against the driver wanted (another type is OtherDriver, not an
// error), CTX_CREATE with capset 6 and 64 rings, and the shared control page: a HOST3D + MAPPABLE blob with blob_id 0 of 0x4000 bytes (rounded
// up to blob_alignment), attached to the context, mapped (MAP_BLOB) and mapped for the CPU with the caching the device answered
// (VgpuHostMemory). The page's first 8 bytes are the host's seqno and rsp_mem_offset; driver fields follow, each present only below
// rsp_mem_offset; the response area is [rsp_mem_offset, 0x4000).
//
// Requests (step 4): every request gets the next number of one 32-bit counter, and is appended to a 0x4000-byte buffer sent as one SUBMIT_3D
// on ring 0 when the next request would not fit, when a synchronous request needs it (execute()), and before a BO is created or closed and
// before a GPU submission (steps 7, 8). A request larger than the buffer is sent alone, after the buffer. Responses (step 5): sized up to 8,
// placed round-robin in the response area (wrapping to 0 when the end would be reached), `len` pre-written there; the one response a
// synchronous request is waiting to read is never handed out again until it was read. Synchronous requests (step 6): flush with a fence, wait
// for the fence, wait until the shared seqno is at or past the request's (signed 32-bit difference), copy the response out. A request the
// host refused never advances seqno (host check 6): that wait ends after kWaitUs with RequestFailed.
//
// BOs (step 7): the driver's "new BO" request (with a blob_id from next_blob_id()) goes as the blob's command stream (a SUBMIT_3D right before
// CREATE_BLOB, section 17), then CREATE_BLOB HOST3D with that blob_id, then CTX_ATTACH_RESOURCE (the Linux driver attaches a resource to the
// file's context when its handle opens). Closing flushes first, then detaches and destroys. GPU submissions (step 8) go on their own on the
// ring the caller names, after a flush; their fence is the out-fence. An increase of the shared async_error counter (where the driver has one)
// marks the context lost (section 10 "Notable rules").
//
// Staging: the buffered requests are copied into the SUBMIT_3D slot when they fit (VgpuContexts::kInlineStream) and sent from one of two DMA
// buffers otherwise; a buffer is written again only after its submission's fence (waited for, kWaitUs). A buffer whose fence never completes
// is retired into the render VgpuResources at close() (freed at the next device reset).
//
// Locking: lock_ guards the buffer, the counters and the response area; sync_lock_ lets one synchronous request at a time wait for its
// response (lock order sync_lock_, then lock_). Device commands are waited for under lock_ only where the order of the context's stream
// needs it (a flush waiting for its staging buffer); other threads of the same context then wait for it, nothing else does.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsetLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuHostMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuNativeRequests.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuNativeStatus : uint8_t {
  Ok,
  OtherDriver,     // capset 6 names another driver (step 1): not an error, another driver should claim the device
  Unsupported,     // VIRGL, CONTEXT_INIT, RESOURCE_BLOB, capset 6 or the host-visible window is missing
  BadRequest,      // an unbuilt or malformed request, a ring out of range, a response the area cannot hold, a BO that is not this context's
  NotOpen,
  OutOfMemory,
  DeviceError,     // a device command failed: device_status() says how
  BadHost,         // the control page is not what the protocol says (rsp_mem_offset out of range, short capset)
  Timeout,         // a fence did not complete within the wait
  RequestFailed,   // the fence completed but the shared seqno never reached the request's: the host refused it (host checks 1-6)
  Lost,            // async_error increased: the host lost the context
  Busy,            // a staging buffer is still the device's (its fence did not complete within the wait)
};
const char* vgpu_native_status_name(VgpuNativeStatus status);

struct VgpuNativeBo {
  uint32_t resource = 0;
  uint64_t blob_id = 0;
  uint64_t size = 0;   // as created (rounded up to blob_alignment)
};

class VgpuNativeContext {
 public:
  static constexpr uint32_t kSharedBytes = 0x4000;   // step 3
  static constexpr uint32_t kBufferBytes = 0x4000;   // step 4
  static constexpr uint32_t kRings = 64;             // step 2
  static constexpr uint32_t kStagingBuffers = 2;
  static constexpr uint64_t kWaitUs = 5'000'000;
  static constexpr uint64_t kPollUs = 50;
  static constexpr uint32_t kMaxBos = 65536;

  VgpuNativeContext(VgpuDevice& device, VgpuCapsets& capsets, VgpuContexts& contexts, VgpuBlobs& blobs, VgpuResources& render,
                    IRegisterMapper& mapper, allocators::IAllocator& allocator)
      : device_(device), capsets_(capsets), contexts_(contexts), blobs_(blobs), render_(render), mapper_(mapper), allocator_(allocator),
        bos_(allocator) {}
  ~VgpuNativeContext() { close(); }
  VgpuNativeContext(const VgpuNativeContext&) = delete;
  VgpuNativeContext& operator=(const VgpuNativeContext&) = delete;

  // Steps 1-3. Anything but Ok leaves nothing behind.
  [[nodiscard]] VgpuNativeStatus open(VgpuNativeDriver which, StringView debug_name);
  // Flushes what is buffered, destroys the BOs still open, the control page and the context.
  void close();
  bool is_open() const { return open_; }

  uint32_t context_id() const { return ctx_; }
  const VgpuDrmCapset& capset() const { return capset_; }
  const VgpuNativeDriverInfo& driver_info() const { return info_; }
  uint32_t shared_resource() const { return shared_id_; }
  uint32_t rsp_mem_offset() const { return rsp_mem_offset_; }
  // A driver field of the control page (msm_shmem, amdvgpu_shmem, ...) by its companion offset: empty when the host's rsp_mem_offset says
  // the field does not exist (step 3).
  Optional<uint32_t> shared_u32(uint32_t offset) const;
  Optional<uint64_t> shared_u64(uint32_t offset) const;
  // The last request number the host processed.
  uint32_t host_seqno() const;
  // async_error moved since open() (always false for a driver without the counter).
  bool lost() const;
  // A fresh blob_id for a "new BO" request (never 0: that is the control page's).
  uint32_t next_blob_id();

  // An asynchronous request: buffered (a response slot is reserved if it has one, but nothing reads it). Not for GPU submissions (submit()).
  [[nodiscard]] VgpuNativeStatus enqueue(VgpuNativeRequest& request);
  // A synchronous request: flushed with what is buffered, waited for, and its response (if any) copied into `response` (its first
  // min(response.size(), response_bytes) bytes; *copied says how many).
  [[nodiscard]] VgpuNativeStatus execute(VgpuNativeRequest& request, ByteView response, uint32_t* copied = nullptr);
  // Sends what is buffered. *fence (optional): the submission's fence, 0 when nothing was buffered.
  [[nodiscard]] VgpuNativeStatus flush(uint64_t* fence = nullptr);
  // Step 7: `new_bo` is the driver's request naming blob_id (msm/amdgpu/i915/asahi GEM_NEW or GEM_CREATE(_EXT)); `blob_flags` the blob's
  // (wire::kBlobFlagUse*). The BO is attached to the context.
  [[nodiscard]] VgpuNativeStatus create_bo(VgpuNativeRequest& new_bo, uint64_t size, uint32_t blob_flags, VgpuNativeBo* out);
  // Flushes, detaches the BO from the context and destroys it (UNMAP_BLOB first if mapped).
  [[nodiscard]] VgpuNativeStatus close_bo(uint32_t resource);
  // MAP_BLOB of a MAPPABLE BO of this context.
  [[nodiscard]] VgpuNativeStatus map_bo(uint32_t resource, VgpuBlobMapping* out);
  // Step 8: flush, then the submission alone as SUBMIT_3D on `ring` (0..63). *fence: the out-fence.
  [[nodiscard]] VgpuNativeStatus submit(VgpuNativeRequest& request, uint32_t ring, uint64_t* fence);
  [[nodiscard]] VgpuStatus wait(uint64_t fence, uint64_t timeout_us) { return contexts_.wait(fence, timeout_us); }

  VgpuStatus device_status() const { return device_status_; }
  uint32_t last_seqno() const { return seqno_; }
  uint32_t bo_count() const { return static_cast<uint32_t>(bos_.count()); }

 private:
  struct Inflight {
    driver::DmaBuffer memory;
    uint64_t fence = 0;
  };
  static constexpr uint32_t kMaxInflight = 32;
  struct Reserved {
    uint32_t offset = 0, bytes = 0;   // bytes 0: none
  };
  // (lock_ held) the request numbered and placed into the buffer, flushing first when it does not fit; oversized ones are sent alone.
  // *alone: the fence when it was sent on its own (0 when buffered).
  [[nodiscard]] VgpuNativeStatus queue_locked(VgpuNativeRequest& request, uint64_t* alone);
  [[nodiscard]] VgpuNativeStatus flush_locked(uint64_t* fence);
  // (lock_ held) a stream sent alone as SUBMIT_3D on `ring` (-1 the global timeline): inline when it fits the slot, else from a DMA buffer of
  // its own kept until its fence completed.
  [[nodiscard]] VgpuNativeStatus send_locked(ConstByteView stream, int32_t ring, uint64_t* fence);
  // (lock_ held) frees the one-off buffers whose fences completed; with `room`, waits for the oldest until there is a free place.
  [[nodiscard]] VgpuNativeStatus reap_inflight_locked(bool room);
  [[nodiscard]] VgpuNativeStatus take_staging_locked(uint32_t index);
  // (lock_ held) a response slot of `bytes` (pre-written len) for the request; false when the area cannot hold it.
  [[nodiscard]] bool place_response_locked(uint32_t bytes, uint32_t* rsp_off);
  [[nodiscard]] VgpuNativeStatus wait_seqno(uint32_t seqno);
  [[nodiscard]] VgpuNativeStatus check_request(const VgpuNativeRequest& request) const;
  VgpuNativeStatus fail_device(VgpuStatus status);
  int64_t find_bo_locked(uint32_t resource) const;
  void teardown();

  VgpuDevice& device_;
  VgpuCapsets& capsets_;
  VgpuContexts& contexts_;
  VgpuBlobs& blobs_;
  VgpuResources& render_;
  IRegisterMapper& mapper_;
  allocators::IAllocator& allocator_;
  kernel::Mutex lock_;
  kernel::Mutex sync_lock_;
  bool open_ = false;
  VgpuDrmCapset capset_;
  VgpuNativeDriverInfo info_;
  uint32_t ctx_ = 0;
  uint32_t shared_id_ = 0;
  VgpuHostMemory shared_;
  uint32_t rsp_mem_offset_ = 0;
  uint32_t async_error_at_open_ = 0;
  uint32_t seqno_ = 0;          // the last request number handed out
  uint32_t blob_ids_ = 0;       // the last blob_id handed out
  uint32_t rsp_next_ = 0;       // the next response offset (relative to rsp_mem_offset)
  Reserved reserved_;           // the response a synchronous request still has to read
  driver::DmaBuffer staging_[kStagingBuffers];
  uint64_t staging_fence_[kStagingBuffers] = {};
  uint32_t current_ = 0;
  uint32_t used_ = 0;           // bytes buffered in staging_[current_]
  VgpuStatus device_status_ = VgpuStatus::Ok;
  List<VgpuNativeBo> bos_;
  Inflight inflight_[kMaxInflight];
};

}  // namespace hardware::virtio_gpu
