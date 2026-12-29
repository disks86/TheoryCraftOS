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

// Cross-domain contexts (capset 5) of a virtio-gpu: docs/Hardware/Virtual/VirtioGpu.md section 10 "cross-domain" and
// VirtioGpu.HostProtocols.md section 1 (rutabaga_gfx's protocol; crosvm hosts it, QEMU does not).
//
// open() follows the "Operation" steps 1-4: GET_CAPSET 5 version 0 (20 bytes, version at least 1, the channel's bit in supported_channels),
// CTX_CREATE with capset 5 and 2 rings (ring 0 the query ring's fences, ring 1 the channel's), the query ring and (with a channel) the
// channel ring as resources attached to the context, then INIT (the 36-byte form; the UUID only for INTERNAL_SOCKET) as a SUBMIT_3D whose
// fence is waited for (a ring that is not the context's or a channel the host has no socket for fails the submission). The rings are
// mailboxes holding one message at offset 0 of their first backing entry: each is one contiguous 4096-byte block, which holds the largest
// message the host writes (4096 bytes with the RECEIVE header). They are GUEST blobs over DMA memory, or, when the capset's
// use_shareable_ring_blob is 1 and the device has a host-visible window, HOST3D MAPPABLE blobs with blob_id 0 mapped with the caching
// MAP_BLOB answers.
//
// Image allocation (step 5): GET_IMAGE_REQUIREMENTS on ring 0, its fence waited for (the host writes the answer before it signals), the
// 64-byte answer read from the query ring and checked (a host item ID of at least 2, a non-zero size, map_info with a known caching and only
// the two access bits); create_blob() then makes a HOST3D blob with blob_id = the answer's item, size rounded up to blob_alignment, attached
// to the context so that it can travel in a SEND. Requests that use the query ring are serialized.
//
// Sending (steps 6, 8): SEND with at most 28 identifiers, each a blob of this context (VIRTGPU_BLOB), a virtio-fs item imported earlier
// (VIRTIO_FS_BLOB, consumed) or a new read pipe (READ_PIPE: the unit fills in the identifier the host will give it, the read-pipe counter
// that starts at 0x80000000 and is incremented before use, and hands it back); WRITE to a pipe or event identifier (hang_up closes it).
// cmd_size is 16 bits, so a command with its data is at most 65535 bytes. A command up to VgpuContexts::kInlineStream bytes travels inline;
// a larger one is sent from a DMA staging buffer, and the call waits for its fence before the buffer is used again.
//
// Receiving (step 7): poll() sends POLL on ring 1 with a fence; receive() waits for that fence (the host signals it after it wrote one
// RECEIVE or READ into the channel ring), reads and checks the message (command, counts and sizes against the ring and the 4096-byte limit)
// and copies it out; the caller polls again for the next. A wait that times out leaves the poll outstanding (NotReady). Host items that a
// RECEIVE names (received descriptors) become blobs through create_received_blob().
//
// SUBMIT_3D never carries in-fences here (step 9: the host refuses them), and every command is built whole, so the host never sees a short
// command or a cmd_size beyond the buffer.
//
// Locking: query_lock_ serializes the query ring (open, image requirements); lock_ guards the records, counters and the staging buffer.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuHostMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuHostProtocolTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuCrossStatus : uint8_t {
  Ok,
  Unsupported,    // VIRGL, CONTEXT_INIT, RESOURCE_BLOB or capset 5 missing, or a capset version below 1
  NoChannel,      // the host cannot connect to that channel type (supported_channels)
  BadRequest,     // a malformed request: too many identifiers, a blob not of this context, a message too large, a bad sentinel ID
  NotOpen,
  OutOfMemory,
  DeviceError,    // a device command failed, or the host refused a submission: device_status() says how
  BadHost,        // the host wrote something the protocol does not allow (a short capset, a bad answer or message)
  Timeout,        // a fence did not complete within the wait
  NotReady,       // receive(): no message within the wait; the poll stays outstanding
};
const char* vgpu_cross_status_name(VgpuCrossStatus status);

// The 20-byte capset 5.
struct VgpuCrossCapset {
  uint32_t version = 0, supported_channels = 0, supports_dmabuf = 0, supports_external_gpu_memory = 0, use_shareable_ring_blob = 0;
  // False when fewer than 20 bytes came.
  [[nodiscard]] bool parse(ConstByteView data);
  // Whether the host can connect to channel `type` (bit N for type N; NONE needs no socket; an INTERNAL_SOCKET names a socket handed over
  // earlier by UUID and has no bit).
  bool channel(uint32_t type) const;
};

// GET_IMAGE_REQUIREMENTS' answer.
struct VgpuCrossImageRequirements {
  uint32_t strides[4] = {}, offsets[4] = {};
  uint64_t modifier = 0, size = 0;
  uint32_t blob_id = 0, map_info = 0;
  int32_t memory_idx = -1, physical_device_idx = -1;
};

struct VgpuCrossIdentifier {
  uint32_t type = 0;   // wire::cross_domain::kId*
  uint32_t id = 0;     // the blob resource ID, the virtio-fs item; READ_PIPE: filled in by send()
  uint32_t size = 0;   // RECEIVE: the size of a received blob
};

// One message the host wrote into the channel ring.
struct VgpuCrossMessage {
  explicit VgpuCrossMessage(allocators::IAllocator& allocator) : data(allocator) {}
  uint32_t command = 0;   // kCmdReceive or kCmdRead
  // RECEIVE
  uint32_t identifier_count = 0;
  VgpuCrossIdentifier identifiers[wire::cross_domain::kMaxIdentifiers];
  // READ
  uint32_t identifier = 0;
  bool hang_up = false;
  ByteBuffer data;        // the socket or pipe data
};

class VgpuCrossDomain {
 public:
  static constexpr uint32_t kRings = 2;
  static constexpr uint32_t kRingBytes = 4096;   // one contiguous block: the largest message the host writes
  static constexpr uint32_t kMaxCommandBytes = 65535;   // cmd_size is 16 bits
  static constexpr uint64_t kWaitUs = 5'000'000;
  static constexpr uint32_t kMaxBlobs = 4096;
  static constexpr uint32_t kMaxFsItems = 256;

  VgpuCrossDomain(VgpuDevice& device, VgpuCapsets& capsets, VgpuContexts& contexts, VgpuBlobs& blobs, VgpuResources& render,
                  IRegisterMapper& mapper, allocators::IAllocator& allocator)
      : device_(device), capsets_(capsets), contexts_(contexts), blobs_(blobs), render_(render), mapper_(mapper), allocator_(allocator),
        owned_(allocator), fs_items_(allocator) {}
  ~VgpuCrossDomain() { close(); }
  VgpuCrossDomain(const VgpuCrossDomain&) = delete;
  VgpuCrossDomain& operator=(const VgpuCrossDomain&) = delete;

  // Steps 1-4 for `channel_type` (kChannelNone: image queries only, no channel ring). `socket_uuid` only for kChannelInternalSocket.
  [[nodiscard]] VgpuCrossStatus open(uint32_t channel_type, StringView debug_name, const uint8_t* socket_uuid = nullptr);
  void close();
  bool is_open() const { return open_; }
  uint32_t context_id() const { return ctx_; }
  const VgpuCrossCapset& capset() const { return capset_; }
  uint32_t channel_type() const { return channel_; }
  uint32_t query_ring() const { return query_.resource; }
  uint32_t channel_ring() const { return channel_ring_.resource; }
  bool shareable_rings() const { return shareable_; }

  // Step 5.
  [[nodiscard]] VgpuCrossStatus image_requirements(uint32_t width, uint32_t height, uint32_t drm_format, uint32_t flags,
                                                   VgpuCrossImageRequirements* out);
  // A HOST3D blob of a requirements item (or of a received host item: create_received_blob), attached to the context. `blob_flags`:
  // wire::kBlobFlagUse*.
  [[nodiscard]] VgpuCrossStatus create_blob(const VgpuCrossImageRequirements& requirements, uint32_t blob_flags, uint32_t* resource);
  [[nodiscard]] VgpuCrossStatus create_received_blob(const VgpuCrossIdentifier& item, uint32_t blob_flags, uint32_t* resource);
  // Detaches and destroys a blob made by this context.
  [[nodiscard]] VgpuCrossStatus destroy_blob(uint32_t resource);

  // Step 6. READ_PIPE identifiers get their IDs written back into `identifiers`.
  [[nodiscard]] VgpuCrossStatus send(ConstByteView data, ArrayView<VgpuCrossIdentifier> identifiers);
  // Step 8.
  [[nodiscard]] VgpuCrossStatus write(uint32_t identifier, ConstByteView data, bool hang_up);
  // Step 7: POLL on ring 1 (nothing when one is outstanding).
  [[nodiscard]] VgpuCrossStatus poll();
  bool poll_outstanding() const { return poll_fence_ != 0; }
  // Waits up to timeout_us for the outstanding poll (sending one first if none is) and reads the message.
  [[nodiscard]] VgpuCrossStatus receive(uint64_t timeout_us, VgpuCrossMessage* out);

  // The remaining commands.
  [[nodiscard]] VgpuCrossStatus create_sentinel(uint64_t fs_id, uint64_t handle, uint32_t id);
  [[nodiscard]] VgpuCrossStatus signal_sentinel(uint32_t id);
  [[nodiscard]] VgpuCrossStatus destroy_sentinel(uint32_t id);
  [[nodiscard]] VgpuCrossStatus read_create_event(uint32_t id);
  // Imports a virtio-fs file as item `id`, which a later SEND may pass (once) as VIRTIO_FS_BLOB.
  [[nodiscard]] VgpuCrossStatus import_virtiofs_handle(uint64_t fs_id, uint64_t handle, uint32_t id);
  [[nodiscard]] VgpuCrossStatus assign_socket_uuid(const uint8_t (&uuid)[16], uint32_t id);

  VgpuStatus device_status() const { return device_status_; }
  uint32_t blob_count() const;
  uint32_t last_read_pipe() const { return read_pipes_; }

 private:
  struct Ring {
    uint32_t resource = 0;
    driver::DmaBuffer memory;   // GUEST ring
    VgpuHostMemory shared;      // HOST3D ring
  };
  [[nodiscard]] VgpuCrossStatus make_ring(Ring& ring);
  void drop_ring(Ring& ring, bool device_may_write);
  // Reads `out.size()` bytes at the start of the ring's memory.
  [[nodiscard]] bool read_ring(const Ring& ring, ByteView out) const;
  // One whole command (header filled in here: cmd, cmd_size) sent as SUBMIT_3D on `ring`; waited for when `wait`.
  [[nodiscard]] VgpuCrossStatus submit_locked(ByteView command, uint32_t cmd, int32_t ring, bool wait, uint64_t* fence);
  [[nodiscard]] VgpuCrossStatus simple(uint32_t cmd, uint32_t bytes, uint32_t id_offset, uint32_t id, uint64_t fs_id, uint64_t handle,
                                       const uint8_t* uuid);
  [[nodiscard]] VgpuCrossStatus make_blob(uint64_t blob_id, uint64_t size, uint32_t blob_flags, uint32_t* resource);
  VgpuCrossStatus fail_device(VgpuStatus status);
  bool owns_locked(uint32_t resource) const;
  void teardown();

  VgpuDevice& device_;
  VgpuCapsets& capsets_;
  VgpuContexts& contexts_;
  VgpuBlobs& blobs_;
  VgpuResources& render_;
  IRegisterMapper& mapper_;
  allocators::IAllocator& allocator_;
  kernel::Mutex query_lock_;
  kernel::Mutex lock_;
  bool open_ = false;
  VgpuCrossCapset capset_;
  uint32_t ctx_ = 0;
  uint32_t channel_ = 0;
  bool shareable_ = false;
  Ring query_;
  Ring channel_ring_;
  driver::DmaBuffer staging_;      // commands above kInlineStream bytes
  uint64_t poll_fence_ = 0;        // the outstanding POLL, 0 when none
  uint32_t read_pipes_ = 0x80000000u;   // the last read-pipe identifier given (the host's counter, incremented before use)
  VgpuStatus device_status_ = VgpuStatus::Ok;
  List<uint32_t> owned_;           // blob resources this context made and attached
  List<uint32_t> fs_items_;        // virtio-fs items imported and not yet sent
};

}  // namespace hardware::virtio_gpu
