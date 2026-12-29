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

// The 3D contexts of a virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md sections 6 "Fences", 9, 10 "3D commands", 17 CONTEXT_INIT/EXECBUFFER):
// CTX_CREATE with the context type (context_init) and a debug name, CTX_DESTROY, CTX_ATTACH/DETACH_RESOURCE, TRANSFER_TO_HOST_3D /
// TRANSFER_FROM_HOST_3D, and SUBMIT_3D with fences on the global timeline or on one of the context's rings.
//
// The rules the Linux layer enforces before anything is sent are checked here, so that a request the device would refuse (or that would
// break another context) never goes out: contexts exist only with VIRGL (section 9); a context type other than 0 (virgl) needs CONTEXT_INIT
// and a capset ID of at most 63 that the device reported; at most 64 rings; a debug name of at most 64 bytes; a ring index below the
// context's ring count; a stream of at most 4 MiB (section 6: more is ERR_INVALID_PARAMETER). An empty inline stream is a SUBMIT_3D of size 0:
// only its fence (the EXECBUFFER ioctl of section 17 sends one for size 0).
//
// SUBMIT_3D streams either travel inline in the request slot (up to kInlineStream bytes: copied, so the caller may reuse its buffer at
// once) or as device-readable DMA segments the caller owns and keeps until the fence is done (or the device was reset). QEMU answers
// SUBMIT_3D with OK_NODATA whatever the stream did (section 6, 16): an Ok here means "the host consumed it", never "it rendered"; the
// context type's own channels report errors.
//
// Thread-safe: the records are under lock_, which is never held while a command is waited for.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::virtio_gpu {

struct VgpuContextParams {
  uint32_t capset_id = 0;     // the context type (section 10: context_init bits 7:0); 0 is the default (virgl)
  uint32_t num_rings = 0;     // 0: no rings of its own (every fence on the global timeline); 1..64
  StringView debug_name;      // at most kMaxNameBytes, for host logs
};

// A box of a 3D transfer (section 10): x, y, z, width, height, depth.
struct VgpuBox {
  uint32_t x = 0, y = 0, z = 0, w = 0, h = 0, d = 0;
};

struct VgpuTransfer3d {
  uint32_t ctx = 0, resource = 0, level = 0;
  VgpuBox box;
  uint64_t offset = 0;           // byte in the backing of the box's first texel
  uint32_t stride = 0, layer_stride = 0;   // 0: the host derives them from the resource (section 9)
};

class VgpuContexts {
 public:
  static constexpr uint32_t kMaxNameBytes = 64;
  static constexpr uint32_t kMaxRings = 64;
  static constexpr uint32_t kMaxCapsetId = 63;
  static constexpr uint32_t kMaxSubmitBytes = 4u << 20;     // section 6: SUBMIT_3D above 4 MiB is ERR_INVALID_PARAMETER
  static constexpr uint32_t kInlineStream = VgpuControl::kRequestBytes - 32;   // the 32-byte SUBMIT_3D command plus the stream in one slot

  VgpuContexts(VgpuDevice& device, allocators::IAllocator& allocator) : device_(device), records_(allocator) {}
  ~VgpuContexts() = default;
  VgpuContexts(const VgpuContexts&) = delete;
  VgpuContexts& operator=(const VgpuContexts&) = delete;

  // CTX_CREATE. *out_id receives the new context's ID.
  [[nodiscard]] VgpuStatus create(const VgpuContextParams& params, uint32_t* out_id);
  // CTX_DESTROY. The ID is free again once the device answered (a timed-out destroy keeps it reserved until the device is reset).
  [[nodiscard]] VgpuStatus destroy(uint32_t ctx);
  [[nodiscard]] VgpuStatus attach_resource(uint32_t ctx, uint32_t resource);
  [[nodiscard]] VgpuStatus detach_resource(uint32_t ctx, uint32_t resource);

  // TRANSFER_TO_HOST_3D: `fenced` asks for the answer only once the host copy is complete (section 6). The caller cleans its backing first
  // (ACCESS_PLATFORM, section 9).
  [[nodiscard]] VgpuStatus transfer_to_host_3d(const VgpuTransfer3d& transfer, bool fenced = false);
  // TRANSFER_FROM_HOST_3D: always fenced and waited for; then `backing` (the bytes the device wrote) is invalidated for the CPU (section 9).
  [[nodiscard]] VgpuStatus transfer_from_host_3d(const VgpuTransfer3d& transfer, ConstByteView backing);
  // Either transfer, fenced, without waiting: the fence (0: not sent, *status says why). For a transfer from the host the caller invalidates
  // the backing for the CPU once the fence is done.
  uint64_t transfer_async(bool to_host, const VgpuTransfer3d& transfer, VgpuStatus* status);

  // SUBMIT_3D, fenced. `ring` -1: the global timeline; 0..num_rings-1: that ring of the context (FLAG_INFO_RING_IDX). Returns the fence (0:
  // not sent, *status says why). submit() copies a stream of up to kInlineStream bytes; submit_segments() chains the caller's DMA segments.
  uint64_t submit(uint32_t ctx, ConstByteView stream, int32_t ring, VgpuStatus* status);
  uint64_t submit_segments(uint32_t ctx, ArrayView<const VgpuVirtqueue::Segment> stream, int32_t ring, VgpuStatus* status);
  // Waits for a submission's fence (section 6: the host finished the work on that timeline).
  [[nodiscard]] VgpuStatus wait(uint64_t fence, uint64_t timeout_us) { return device_.control().wait_fence(fence, timeout_us); }
  bool done(uint64_t fence) { return device_.control().fence_done(fence); }

  // Contexts alive (on the host as far as the unit knows).
  uint32_t count();
  bool exists(uint32_t ctx);
  uint32_t rings(uint32_t ctx);
  uint32_t capset(uint32_t ctx);
  // After a device reset (stop, suspend): every host context is gone; the records and IDs are dropped.
  void device_reset();

 private:
  struct Record {
    uint32_t id = 0;
    uint32_t capset = 0;
    uint32_t rings = 0;
    bool destroying = false;   // a CTX_DESTROY timed out: the ID stays reserved
  };
  // (lock_ held) the index of context `ctx`, or -1.
  int64_t find_locked(uint32_t ctx);
  [[nodiscard]] VgpuStatus resource_command(uint32_t type, uint32_t ctx, uint32_t resource);
  [[nodiscard]] VgpuStatus transfer(uint32_t type, const VgpuTransfer3d& transfer, bool fenced);
  [[nodiscard]] VgpuStatus check_transfer(const VgpuTransfer3d& transfer);
  // Checks that the context exists and the ring is one of its rings.
  [[nodiscard]] VgpuStatus check_submit(uint32_t ctx, int32_t ring);

  VgpuDevice& device_;
  kernel::Mutex lock_;
  List<Record> records_;
};

}  // namespace hardware::virtio_gpu
