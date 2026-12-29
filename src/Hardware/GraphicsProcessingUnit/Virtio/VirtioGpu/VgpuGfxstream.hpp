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

// One gfxstream stream over virtio-gpu: the address-space-graphics (ASG) transport of docs/Hardware/Virtual/VirtioGpu.HostProtocols.md
// section 2 (capset 3), carrying the packets of VgpuGfxstreamEncoding.
//
// open() follows "Creating a stream": the Vulkan capset (ringSize, bufferSize, blobAlignment; ringSize at least the three 4096-byte ring
// pages, bufferSize a power of two), a context with capset 3 and one ring, a HOST3D MAPPABLE blob with blob_id 0 of ringSize + bufferSize
// rounded up to max(blobAlignment, 4096, the device's blob_alignment), attached to the context, SUBMIT_3D CONTEXT_CREATE {0x1001, resource}
// on ring 0 waited for, MAP_BLOB, then transfer_mode 1, host_consumed_pos 0 and guest_write_pos 0 in the to_host ring's configuration.
// buffer_size and flush_interval are the host's: buffer_size a power of two inside the blob's data buffer, flush_interval a divisor of it
// giving at least two chunks; anything else is refused (BadHost).
//
// write(): data up to flush_interval bytes is a small transfer: copied into the next chunk of the data buffer (chunks cycle), then an
// 8-byte descriptor {offset, size} goes into the to_host ring, never more than chunks - 1 outstanding. Larger data is a large transfer: both
// to_host rings empty, transfer_size then transfer_mode 3, the data through the to_host_large_xfer view of the data buffer in pieces of a
// quarter of it, until the host has read all, then transfer_mode 1. Doorbell: CONTEXT_PING {0x1002, resource} on ring 0 before a write when
// the host state is neither CAN_CONSUME nor RENDERING, and after it unless RENDERING; also while a wait for space or for the host finds
// the host idle. read() waits until the host consumed everything written (the replies share the data buffer), then takes the bytes from the
// from_host_large_xfer view. Every wait is bounded (kWaitUs) and checks in_error, which ends the stream (Failed until close()).
//
// Positions are free-running 32-bit byte counters stored with release order and loaded with acquire order; an index is position & (S - 1).
// Host-written positions are only used masked, so a lying host can corrupt its own stream but not make the unit touch memory outside the
// blob.
//
// gl_call() and vk_call() send one encoded packet and, when the command has one, read its reply (GL: exactly reply_bytes(), with the
// checksum checked).
//
// Only the Vulkan capset (3) is documented with its ID; GLES, composer and magma capsets have layouts but no ID in the hardware document, so
// a stream always opens with capset 3 (the GLES and renderControl packets share the stream, section "Stream and dispatch").
//
// Not thread-safe: one stream per encoder thread, as gfxstream does.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuBlobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCapsets.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuGfxstreamEncoding.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuHostMemory.hpp"
#include "Hardware/RegisterMapper.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

enum class VgpuGfxStatus : uint8_t {
  Ok,
  Unsupported,    // VIRGL, CONTEXT_INIT, RESOURCE_BLOB, a host-visible window or capset 3 missing
  BadRequest,
  NotOpen,
  OutOfMemory,
  DeviceError,    // a device command failed: device_status() says how
  BadHost,        // a capset or configuration the protocol does not allow, a reply of the wrong size or checksum
  Timeout,        // the host did not make room, consume or answer in time
  Failed,         // the host set in_error: the stream is dead
};
const char* vgpu_gfx_status_name(VgpuGfxStatus status);

struct VgpuGfxCapset {
  uint32_t protocol_version = 0, ring_size = 0, buffer_size = 0, blob_alignment = 0;
  [[nodiscard]] bool parse(ConstByteView data);   // false when shorter than the four fields
};

class VgpuGfxstream {
 public:
  static constexpr uint64_t kWaitUs = 5'000'000;
  static constexpr uint64_t kPollUs = 50;
  static constexpr uint32_t kRingPages = 3 * 4096;   // to_host, to_host_large_xfer, from_host_large_xfer

  VgpuGfxstream(VgpuDevice& device, VgpuCapsets& capsets, VgpuContexts& contexts, VgpuBlobs& blobs, IRegisterMapper& mapper,
                allocators::IAllocator& allocator)
      : device_(device), capsets_(capsets), contexts_(contexts), blobs_(blobs), mapper_(mapper), allocator_(allocator), reply_(allocator) {}
  ~VgpuGfxstream() { close(); }
  VgpuGfxstream(const VgpuGfxstream&) = delete;
  VgpuGfxstream& operator=(const VgpuGfxstream&) = delete;

  [[nodiscard]] VgpuGfxStatus open(StringView debug_name);
  void close();
  bool is_open() const { return open_; }
  uint32_t context_id() const { return ctx_; }
  uint32_t resource() const { return resource_; }
  const VgpuGfxCapset& capset() const { return capset_; }
  uint32_t buffer_size() const { return buffer_size_; }
  uint32_t flush_interval() const { return flush_interval_; }
  uint32_t pings() const { return pings_; }

  [[nodiscard]] VgpuGfxStatus write(ConstByteView data);
  // Reads exactly out.size() bytes of replies.
  [[nodiscard]] VgpuGfxStatus read(ByteView out);
  // Waits until the host consumed everything written.
  [[nodiscard]] VgpuGfxStatus flush();

  // One GL / renderControl packet and its reply (into reply_view()).
  [[nodiscard]] VgpuGfxStatus gl_call(const VgpuGfxGlEncoder& encoder, VgpuGfxChecksum& checksum, VgpuGfxGlReply* reply);
  // One Vulkan packet; `reply_bytes` of reply (0: none) into reply_view().
  [[nodiscard]] VgpuGfxStatus vk_call(const VgpuGfxVkEncoder& encoder, uint32_t reply_bytes);
  ConstByteView reply_view() const { return reply_.view(); }

  VgpuStatus device_status() const { return device_status_; }

 private:
  ByteView memory() const { return shared_.view(); }
  uint32_t state() const;
  bool failed();
  [[nodiscard]] VgpuGfxStatus ping();
  [[nodiscard]] VgpuGfxStatus fail_device(VgpuStatus status);
  // Waits (pinging an idle host) until `ready` is true; Timeout or Failed otherwise.
  template <class Ready>
  [[nodiscard]] VgpuGfxStatus wait(Ready ready);
  [[nodiscard]] VgpuGfxStatus small(ConstByteView data);
  [[nodiscard]] VgpuGfxStatus large(ConstByteView data);
  void copy_in(uint32_t index, ConstByteView data);    // into the data buffer at `index`, wrapping
  void copy_out(uint32_t index, ByteView out) const;   // out of the data buffer at `index`, wrapping
  void teardown();

  VgpuDevice& device_;
  VgpuCapsets& capsets_;
  VgpuContexts& contexts_;
  VgpuBlobs& blobs_;
  IRegisterMapper& mapper_;
  allocators::IAllocator& allocator_;
  bool open_ = false, dead_ = false;
  VgpuGfxCapset capset_;
  uint32_t ctx_ = 0, resource_ = 0;
  VgpuHostMemory shared_;
  uint32_t buffer_size_ = 0, flush_interval_ = 0, chunks_ = 0, chunk_ = 0;
  uint32_t pings_ = 0;
  VgpuStatus device_status_ = VgpuStatus::Ok;
  ByteBuffer reply_;
};

}  // namespace hardware::virtio_gpu
