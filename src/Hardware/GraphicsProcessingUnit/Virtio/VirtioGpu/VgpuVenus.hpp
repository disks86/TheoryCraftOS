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

// The Venus transport of a virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md section 10 "Venus (capset 4)", VirtioGpu.Venus.md "Ring checks and
// host error handling"): a capset-4 context, its shared-memory blobs, the CPU-fence ring 0, the queue rings 1..63, device-memory blobs, and
// the Venus rings in shared memory.
//
// VgpuVenusContext::open() follows steps 1-3: VIRGL, CONTEXT_INIT, RESOURCE_BLOB and the host-visible window (HOST_VISIBLE) are required;
// capset 4 version 0 must be usable (wire_format_version non-zero, supports_blob_id_0, allow_vk_wait_syncs, supports_multiple_timelines);
// the context is created with capset 4 and 64 rings (the poll-rings mask is a DRM uAPI matter: nothing reaches the device). Shared memory
// (step 4) is a HOST3D + MAPPABLE blob with blob_id 0, attached to the context and mapped for the CPU with the caching the device answered.
// Every SUBMIT_3D the unit sends for its own commands (ring creation, notification, ...) goes on virtio ring 0, the CPU-fence ring: its
// fence completes once the host consumed the stream. Queue rings 1..63 are handed out to VkQueues (bind_queue_ring); the 64th request fails.
//
// VgpuVenusRing is one Venus ring (the protocol's steps 1-9) in one shared-memory blob with Mesa's layout: head at 0x00, tail at 0x40,
// status at 0x80, the command buffer at 0xc0 and a 4-byte extra area after it.
//  - create(): head, tail, status and extra zeroed (check 5), vkCreateRingMESA sent on ring 0 and its fence waited for.
//  - submit(): waits for room (tail + size - head <= buffer_size), copies the commands at tail (wrapping), stores the new tail (the command's
//    seqno) with sequentially consistent order, then reads status: FATAL makes the whole context fatal (every later call answers Fatal);
//    IDLE sends vkNotifyRingMESA on ring 0, at most once per idle timeout (a wait that finds the ring idle notifies again once the period
//    has passed, so a skipped notification cannot stall the ring). A command larger than the direct limit (buffer_size >> direct_order) is
//    written into a shared-memory blob of its own and only vkExecuteCommandStreamsMESA naming it goes into the ring; the blob is freed once
//    head has passed it.
//  - The commands the host accepts only from SUBMIT_3D (vkCreateRingMESA, vkDestroyRingMESA, vkNotifyRingMESA, vkWriteRingExtraMESA,
//    vkSubmitVirtqueueSeqnoMESA) are refused as the first command of a ring submission (the context would become fatal).
//  - call(): vkSetReplyCommandStreamMESA naming the ring's reply blob, then the command (GENERATE_REPLY), in one submission; waits for head
//    to pass it and copies the reply out.
//  - wait(): head compared with wrap-around (a is at or after b when the current tail lies outside [b, a)); polls with a doubling sleep from
//    160 us. With a monitor (VkRingMonitorInfoMESA, cacheable mappings only) the wait clears ALIVE when it starts and at every warning point
//    (each 3.5 s of sleeping) gives up with Lost when FATAL is set or ALIVE is still clear; otherwise it clears ALIVE and keeps waiting until
//    the caller's timeout.
//  - Ordering (steps 7, 8): order_after_virtqueue() sends vkSubmitVirtqueueSeqnoMESA with the ring's next 64-bit roundtrip number on ring 0
//    and puts vkWaitVirtqueueSeqnoMESA in the ring; wait_stream() encodes vkWaitRingSeqnoMESA for a SUBMIT_3D stream unless head has passed
//    the seqno already. submit_to_queue() writes a vkQueueSubmit into the ring and then sends the wait on the queue's virtio ring: that
//    SUBMIT_3D's fence is the submission's out-fence.
//  - destroy(): vkDestroyRingMESA sent and its fence waited for before the ring's memory is released (step 9).
//
// Device memory: create_memory_blob() sends the allocation's command stream (the vkAllocateMemory, or a vkWaitRingSeqnoMESA when the
// allocation went through a ring) by SUBMIT_3D right before CREATE_BLOB HOST3D with blob_id = the memory's object ID, flags MAPPABLE /
// SHAREABLE / CROSS_DEVICE as the caller asks, the size rounded up to blob_alignment, and attaches the blob to the context.
//
// Locking: a ring's lock_ guards its positions and pending blobs; reply_lock_ lets one call() at a time use the reply blob (order reply_lock_,
// then lock_). The context's lock_ guards the queue-ring bitmap and the ring registry. Device commands are waited for under a ring's lock_
// only where the ring's order needs it (create, destroy); nothing else waits for that lock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsetLayouts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuHostMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuVenusEncoding.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuVenusStatus : uint8_t {
  Ok,
  Unsupported,   // a feature, the window, a usable capset 4, or a cacheable mapping (monitor) is missing
  BadRequest,    // malformed commands, a SUBMIT_3D-only command in a ring, a ring index that is not bound, sizes out of range
  NotOpen,
  OutOfMemory,
  DeviceError,   // a device command failed: device_status() says how
  Timeout,       // the host did not advance within the wait
  Fatal,         // the host set FATAL: the context is gone for good
  Lost,          // the ring monitor stopped reporting ALIVE
  Busy,          // every ring slot or queue ring is in use
};
const char* vgpu_venus_status_name(VgpuVenusStatus status);

// A blob_id-0 shared-memory blob (step 4), mapped for the CPU.
struct VgpuVenusShmem {
  uint32_t resource = 0;
  uint64_t size = 0;
  VgpuHostMemory memory;
};

struct VgpuVenusMemoryBlob {
  uint32_t resource = 0;
  uint64_t memory_id = 0;
  uint64_t size = 0;   // as created (rounded up to blob_alignment)
};

class VgpuVenusRing;

class VgpuVenusContext {
 public:
  static constexpr uint32_t kVirtioRings = 64;    // step 3
  static constexpr uint32_t kMaxVenusRings = 64;
  static constexpr uint64_t kWaitUs = 5'000'000;
  static constexpr uint32_t kMaxMemoryBlobs = 65536;

  // `render`: where a stream buffer the device never answered for is retired (freed at the next device reset).
  VgpuVenusContext(VgpuDevice& device, VgpuCapsets& capsets, VgpuContexts& contexts, VgpuBlobs& blobs, VgpuResources& render,
                   IRegisterMapper& mapper, allocators::IAllocator& allocator)
      : device_(device), capsets_(capsets), contexts_(contexts), blobs_(blobs), render_(render), mapper_(mapper), allocator_(allocator),
        memory_(allocator) {}
  ~VgpuVenusContext() { close(); }
  VgpuVenusContext(const VgpuVenusContext&) = delete;
  VgpuVenusContext& operator=(const VgpuVenusContext&) = delete;

  // Steps 1-3. Anything but Ok leaves nothing behind.
  [[nodiscard]] VgpuVenusStatus open(StringView debug_name);
  // Destroys every ring still created, the memory blobs and the context.
  void close();
  bool is_open() const { return open_; }
  bool fatal() const { return __atomic_load_n(&fatal_, __ATOMIC_ACQUIRE); }
  uint32_t context_id() const { return ctx_; }
  const VgpuVenusCapset& capset() const { return capset_; }
  VgpuVenusObjectIds& object_ids() { return ids_; }
  VgpuStatus device_status() const { return device_status_; }

  // Step 4: shared memory of at least `bytes` (rounded up to the window alignment).
  [[nodiscard]] VgpuVenusStatus create_shmem(uint64_t bytes, VgpuVenusShmem* out);
  void destroy_shmem(VgpuVenusShmem& shmem);

  // A SUBMIT_3D of the unit's own commands on ring 0 (CPU fences). *fence (optional): its fence. execute_cpu() also waits for it.
  [[nodiscard]] VgpuVenusStatus submit_cpu(ConstByteView stream, uint64_t* fence = nullptr);
  [[nodiscard]] VgpuVenusStatus execute_cpu(ConstByteView stream);
  // A SUBMIT_3D on virtio ring `ring` (-1: the global timeline; 1..63: a bound queue ring).
  [[nodiscard]] VgpuVenusStatus submit_stream(ConstByteView stream, int32_t ring, uint64_t* fence);
  [[nodiscard]] VgpuStatus wait_fence(uint64_t fence, uint64_t timeout_us) { return contexts_.wait(fence, timeout_us); }

  // A virtio ring 1..63 for a VkQueue; 0 when all 63 are bound (queue creation fails).
  uint32_t bind_queue_ring();
  void release_queue_ring(uint32_t ring);
  bool queue_ring_bound(uint32_t ring);

  // Device memory (section 10 "Device memory"). `command_stream`: what the host runs before it creates the blob (empty: nothing sent).
  [[nodiscard]] VgpuVenusStatus create_memory_blob(uint64_t memory_id, ConstByteView command_stream, uint64_t size, uint32_t blob_flags,
                                                   VgpuVenusMemoryBlob* out);
  [[nodiscard]] VgpuVenusStatus destroy_memory_blob(uint32_t resource);
  [[nodiscard]] VgpuVenusStatus map_memory_blob(uint32_t resource, VgpuBlobMapping* out);
  uint32_t memory_blob_count();

  // The next 64-bit ring ID (rings are named by the guest).
  uint64_t next_ring_id() { return __atomic_add_fetch(&ring_ids_, 1, __ATOMIC_RELAXED); }
  void mark_fatal() { __atomic_store_n(&fatal_, true, __ATOMIC_RELEASE); }
  VgpuDevice& device() { return device_; }
  IRegisterMapper& mapper() { return mapper_; }
  allocators::IAllocator& allocator() { return allocator_; }

 private:
  friend class VgpuVenusRing;
  [[nodiscard]] bool register_ring(VgpuVenusRing* ring);
  void unregister_ring(VgpuVenusRing* ring);
  VgpuVenusStatus fail_device(VgpuStatus status);
  int64_t find_memory_locked(uint32_t resource) const;

  VgpuDevice& device_;
  VgpuCapsets& capsets_;
  VgpuContexts& contexts_;
  VgpuBlobs& blobs_;
  VgpuResources& render_;
  IRegisterMapper& mapper_;
  allocators::IAllocator& allocator_;
  kernel::Mutex lock_;
  bool open_ = false;
  bool fatal_ = false;
  uint32_t ctx_ = 0;
  VgpuVenusCapset capset_;
  VgpuVenusObjectIds ids_;
  uint64_t ring_ids_ = 0;
  uint64_t queue_rings_ = 0;   // bit i: virtio ring i bound (bit 0 is the CPU ring, never handed out)
  VgpuVenusRing* rings_[kMaxVenusRings] = {};
  List<VgpuVenusMemoryBlob> memory_;
  VgpuStatus device_status_ = VgpuStatus::Ok;
};

class VgpuVenusRing {
 public:
  struct Params {
    uint32_t buffer_size = 128u << 10;     // a power of two of at most 16 MiB (Mesa's instance ring)
    uint32_t direct_order = 4;             // commands above buffer_size >> direct_order go through a blob of their own
    uint64_t idle_timeout_ns = 1'000'000;  // Mesa: 1 ms
    uint32_t monitor_period_us = 0;        // 0: no monitor (Mesa asks for 3,000,000)
    bool has_priority = false;             // VkRingPriorityInfoMESA (needs spec version 2)
    int32_t priority = 0;
  };
  static constexpr uint32_t kExtraBytes = 4;
  static constexpr uint64_t kFirstSleepUs = 160;
  static constexpr uint64_t kMaxSleepUs = 10'000;
  static constexpr uint64_t kWarningUs = 3'500'000;
  static constexpr uint32_t kMaxPending = 64;

  explicit VgpuVenusRing(VgpuVenusContext& context) : context_(context), pending_(context.allocator()) {}
  ~VgpuVenusRing() { (void)destroy(); }
  VgpuVenusRing(const VgpuVenusRing&) = delete;
  VgpuVenusRing& operator=(const VgpuVenusRing&) = delete;

  [[nodiscard]] VgpuVenusStatus create(const Params& params);
  [[nodiscard]] VgpuVenusStatus destroy();
  bool created() const { return created_; }
  uint64_t id() const { return id_; }
  uint32_t buffer_size() const { return buffer_size_; }
  uint32_t direct_limit() const { return direct_limit_; }
  uint32_t resource() const { return shmem_.resource; }

  // Steps 2-5. *seqno: the command's sequence number (the tail after it).
  [[nodiscard]] VgpuVenusStatus submit(ConstByteView commands, uint32_t* seqno);
  // Step 6. `reply`: the reply buffer's size and where the reply is copied.
  [[nodiscard]] VgpuVenusStatus call(ConstByteView command, ByteView reply);
  // Step 4: head has passed `seqno`.
  bool done(uint32_t seqno) const;
  [[nodiscard]] VgpuVenusStatus wait(uint32_t seqno, uint64_t timeout_us = VgpuVenusContext::kWaitUs);
  // Step 7: the ring's next work runs only after the virtqueue work sent before. *seqno: the wait's position in the ring.
  [[nodiscard]] VgpuVenusStatus order_after_virtqueue(uint32_t* seqno = nullptr);
  // Step 8: vkWaitRingSeqnoMESA(ring, seqno) into `out` for a SUBMIT_3D stream; *bytes 0 when head has passed seqno already.
  [[nodiscard]] VgpuVenusStatus wait_stream(uint32_t seqno, ByteView out, uint64_t* bytes) const;
  // Section 10 queue submissions: `queue_submit` (a vkQueueSubmit / vkQueueSubmit2 command) into the ring, then the wait on `virtio_ring`
  // (a bound queue ring). *fence: the out-fence.
  [[nodiscard]] VgpuVenusStatus submit_to_queue(ConstByteView queue_submit, uint32_t virtio_ring, uint64_t* fence);
  // vkWriteRingExtraMESA (by SUBMIT_3D) and the extra area as the host wrote it.
  [[nodiscard]] VgpuVenusStatus write_extra(uint32_t offset, uint32_t value);
  Optional<uint32_t> read_extra(uint32_t offset) const;

  uint32_t head() const;
  uint32_t tail() const { return __atomic_load_n(&tail_, __ATOMIC_RELAXED); }
  uint32_t status() const;
  uint32_t pending_blobs();
  uint64_t notifications() const { return notifications_; }

 private:
  struct Pending {
    uint32_t seqno = 0;
    VgpuVenusShmem shmem;
  };
  // (lock_ held) writes `a` then `b` contiguously at tail (directly, or through a blob when larger than the direct limit).
  [[nodiscard]] VgpuVenusStatus submit_locked(ConstByteView a, ConstByteView b, uint32_t* seqno);
  [[nodiscard]] VgpuVenusStatus write_locked(ConstByteView a, ConstByteView b, uint32_t* seqno);
  [[nodiscard]] VgpuVenusStatus wait_room_locked(uint32_t bytes);
  // (lock_ held) a notification when the host sleeps and the period since the last one has passed.
  [[nodiscard]] VgpuVenusStatus notify_if_idle_locked(uint32_t status);
  // Frees the indirect blobs head has passed.
  void reap_locked();
  [[nodiscard]] VgpuVenusStatus ensure_reply_locked(uint64_t bytes);
  [[nodiscard]] VgpuVenusStatus sleep_step(uint64_t* sleep_us, uint64_t* slept_us, uint64_t* since_warning_us);
  // Step 4: position a is at or after b when the current tail lies outside [b, a).
  bool at_or_after(uint32_t a, uint32_t b) const { return static_cast<uint32_t>(tail() - b) >= static_cast<uint32_t>(a - b); }

  VgpuVenusContext& context_;
  kernel::Mutex lock_;
  kernel::Mutex reply_lock_;
  bool created_ = false;
  bool monitor_ = false;
  uint64_t id_ = 0;
  VgpuVenusShmem shmem_;
  VgpuVenusShmem reply_;
  uint32_t buffer_size_ = 0;
  uint32_t direct_limit_ = 0;
  uint64_t idle_timeout_us_ = 0;
  uint32_t tail_ = 0;   // written under lock_, read atomically (done() runs without it)
  uint64_t roundtrip_ = 0;
  uint32_t reply_seqno_ = 0;   // the last call's position (its reply blob is the host's until head passes it)
  bool notified_ = false;
  uint64_t last_notify_us_ = 0;
  uint64_t notifications_ = 0;
  List<Pending> pending_;
};

}  // namespace hardware::virtio_gpu
