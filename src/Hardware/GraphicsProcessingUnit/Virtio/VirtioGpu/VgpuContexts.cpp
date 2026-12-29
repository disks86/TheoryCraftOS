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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuContexts.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

static_assert(CtxCreate::kDebugNameBytes == VgpuContexts::kMaxNameBytes);
static_assert(CmdSubmit::kBytes + VgpuContexts::kInlineStream == VgpuControl::kRequestBytes);

int64_t VgpuContexts::find_locked(uint32_t ctx) {
  for (uint64_t i = 0; i < records_.count(); ++i)
    if (records_[i].id == ctx) return static_cast<int64_t>(i);
  return -1;
}

uint32_t VgpuContexts::count() {
  kernel::ScopedMutex guard(lock_);
  uint32_t n = 0;
  for (const Record& r : records_) n += !r.destroying;
  return n;
}

bool VgpuContexts::exists(uint32_t ctx) {
  kernel::ScopedMutex guard(lock_);
  const int64_t at = find_locked(ctx);
  return at >= 0 && !records_[static_cast<uint64_t>(at)].destroying;
}

uint32_t VgpuContexts::rings(uint32_t ctx) {
  kernel::ScopedMutex guard(lock_);
  const int64_t at = find_locked(ctx);
  return at < 0 ? 0 : records_[static_cast<uint64_t>(at)].rings;
}

uint32_t VgpuContexts::capset(uint32_t ctx) {
  kernel::ScopedMutex guard(lock_);
  const int64_t at = find_locked(ctx);
  return at < 0 ? 0 : records_[static_cast<uint64_t>(at)].capset;
}

VgpuStatus VgpuContexts::create(const VgpuContextParams& params, uint32_t* out_id) {
  *out_id = 0;
  if (!device_.running()) [[unlikely]] return VgpuStatus::NotRunning;
  // Section 9: contexts exist only with VIRGL. Section 17 CONTEXT_INIT: a capset of at most 63 that the device reported, CONTEXT_INIT for any
  // context type but the default, at most 64 rings, a name of at most 64 bytes.
  if (!device_.has(feature::kVirgl)) [[unlikely]] return VgpuStatus::BadRequest;
  if (params.capset_id > kMaxCapsetId || params.num_rings > kMaxRings || params.debug_name.size() > kMaxNameBytes) [[unlikely]]
    return VgpuStatus::BadRequest;
  if (params.capset_id != 0 && (!device_.has(feature::kContextInit) || (device_.capset_mask() & (uint64_t{1} << params.capset_id)) == 0))
      [[unlikely]]
    return VgpuStatus::BadRequest;
  if (params.num_rings != 0 && !device_.has(feature::kContextInit)) [[unlikely]] return VgpuStatus::BadRequest;   // rings are a context_init parameter
  const uint32_t id = device_.context_ids().allocate();
  if (id == 0) [[unlikely]] return VgpuStatus::QueueFull;   // every context ID in use
  {
    kernel::ScopedMutex guard(lock_);
    Record record;
    record.id = id;
    record.capset = params.capset_id;
    record.rings = params.num_rings;
    record.destroying = true;   // not usable until the device answered
    if (!records_.push_back(record)) [[unlikely]] {
      device_.context_ids().release(id);
      return VgpuStatus::OutOfMemory;
    }
  }
  VgpuCommandBuffer<CtxCreate::kBytes> command(kCmdCtxCreate, id);
  command.out().le32(static_cast<uint32_t>(params.debug_name.size()));
  // context_init: the capset in bits 7:0, only when CONTEXT_INIT was negotiated (QEMU answers ERR_UNSPEC otherwise, section 6).
  command.out().le32(device_.has(feature::kContextInit) ? (params.capset_id & kContextInitCapsetIdMask) : 0);
  command.out().bytes(params.debug_name.bytes());
  command.out().zeros(kMaxNameBytes - params.debug_name.size());
  VgpuRequest request;
  request.command = command.view();
  const VgpuResult result = device_.control().execute(request);
  kernel::ScopedMutex guard(lock_);
  const int64_t at = find_locked(id);
  if (result.status == VgpuStatus::Ok) {
    if (at >= 0) records_[static_cast<uint64_t>(at)].destroying = false;
    *out_id = id;
    return VgpuStatus::Ok;
  }
  // A context the device refused does not exist; one whose answer never came might: its ID stays reserved until the reset.
  if (result.status != VgpuStatus::Timeout && at >= 0) [[unlikely]] {
    (void)records_.remove_at(static_cast<uint64_t>(at));
    device_.context_ids().release(id);
  }
  return result.status;
}

VgpuStatus VgpuContexts::destroy(uint32_t ctx) {
  {
    kernel::ScopedMutex guard(lock_);
    const int64_t at = find_locked(ctx);
    if (at < 0 || records_[static_cast<uint64_t>(at)].destroying) [[unlikely]] return VgpuStatus::BadRequest;
    records_[static_cast<uint64_t>(at)].destroying = true;   // no new work for it from here on
  }
  VgpuCommandBuffer<CtxDestroy::kBytes> command(kCmdCtxDestroy, ctx);
  VgpuRequest request;
  request.command = command.view();
  const VgpuResult result = device_.control().execute(request);
  if (result.status == VgpuStatus::Timeout || result.status == VgpuStatus::QueueFull || result.status == VgpuStatus::NotRunning) [[unlikely]] {
    if (result.status == VgpuStatus::QueueFull) {   // never sent: the context is still there
      kernel::ScopedMutex guard(lock_);
      const int64_t at = find_locked(ctx);
      if (at >= 0) records_[static_cast<uint64_t>(at)].destroying = false;
    }
    return result.status;
  }
  // Answered (an error answer means the host had no such context: gone either way).
  kernel::ScopedMutex guard(lock_);
  const int64_t at = find_locked(ctx);
  if (at >= 0) (void)records_.remove_at(static_cast<uint64_t>(at));
  device_.context_ids().release(ctx);
  return result.status;
}

VgpuStatus VgpuContexts::check_submit(uint32_t ctx, int32_t ring) {
  kernel::ScopedMutex guard(lock_);
  const int64_t at = find_locked(ctx);
  if (at < 0 || records_[static_cast<uint64_t>(at)].destroying) [[unlikely]] return VgpuStatus::BadRequest;
  // Section 17 EXECBUFFER: the ring index must be below the context's number of rings.
  if (ring >= 0 && static_cast<uint32_t>(ring) >= records_[static_cast<uint64_t>(at)].rings) [[unlikely]] return VgpuStatus::BadRequest;
  if (ring < -1) [[unlikely]] return VgpuStatus::BadRequest;
  return VgpuStatus::Ok;
}

VgpuStatus VgpuContexts::resource_command(uint32_t type, uint32_t ctx, uint32_t resource) {
  if (resource == 0) [[unlikely]] return VgpuStatus::BadRequest;
  const VgpuStatus checked = check_submit(ctx, -1);
  if (checked != VgpuStatus::Ok) [[unlikely]] return checked;
  VgpuCommandBuffer<CtxResource::kBytes> command(type, ctx);
  command.out().le32(resource);
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  return device_.control().execute(request).status;
}

VgpuStatus VgpuContexts::attach_resource(uint32_t ctx, uint32_t resource) { return resource_command(kCmdCtxAttachResource, ctx, resource); }

VgpuStatus VgpuContexts::detach_resource(uint32_t ctx, uint32_t resource) { return resource_command(kCmdCtxDetachResource, ctx, resource); }

// The TRANSFER_TO/FROM_HOST_3D command of `t` (section 10), once its rules are checked.
static void write_transfer(VgpuCommandBuffer<TransferHost3d::kBytes>& command, const VgpuTransfer3d& t) {
  command.out().le32(t.box.x);
  command.out().le32(t.box.y);
  command.out().le32(t.box.z);
  command.out().le32(t.box.w);
  command.out().le32(t.box.h);
  command.out().le32(t.box.d);
  command.out().le64(t.offset);
  command.out().le32(t.resource);
  command.out().le32(t.level);
  command.out().le32(t.stride);
  command.out().le32(t.layer_stride);
}

VgpuStatus VgpuContexts::check_transfer(const VgpuTransfer3d& t) {
  if (t.resource == 0 || t.box.w == 0 || t.box.h == 0 || t.box.d == 0) [[unlikely]] return VgpuStatus::BadRequest;
  return check_submit(t.ctx, -1);
}

VgpuStatus VgpuContexts::transfer(uint32_t type, const VgpuTransfer3d& t, bool fenced) {
  const VgpuStatus checked = check_transfer(t);
  if (checked != VgpuStatus::Ok) [[unlikely]] return checked;
  VgpuCommandBuffer<TransferHost3d::kBytes> command(type, t.ctx);
  write_transfer(command, t);
  VgpuRequest request;
  request.command = command.view();
  request.fence = fenced;
  return device_.control().execute(request).status;
}

uint64_t VgpuContexts::transfer_async(bool to_host, const VgpuTransfer3d& t, VgpuStatus* status) {
  VgpuStatus local = VgpuStatus::Ok;
  VgpuStatus& out = status ? *status : local;
  out = check_transfer(t);
  if (out != VgpuStatus::Ok) [[unlikely]] return 0;
  VgpuCommandBuffer<TransferHost3d::kBytes> command(to_host ? kCmdTransferToHost3d : kCmdTransferFromHost3d, t.ctx);
  write_transfer(command, t);
  VgpuRequest request;
  request.command = command.view();
  request.fence = true;
  return device_.control().submit_async(request, &out);
}

VgpuStatus VgpuContexts::transfer_to_host_3d(const VgpuTransfer3d& t, bool fenced) { return transfer(kCmdTransferToHost3d, t, fenced); }

VgpuStatus VgpuContexts::transfer_from_host_3d(const VgpuTransfer3d& t, ConstByteView backing) {
  const VgpuStatus status = transfer(kCmdTransferFromHost3d, t, true);
  // Section 9 (ACCESS_PLATFORM): the device's writes made visible to the CPU before anyone reads them.
  if (status == VgpuStatus::Ok && !backing.empty()) driver::dma_invalidate(backing);
  return status;
}

uint64_t VgpuContexts::submit(uint32_t ctx, ConstByteView stream, int32_t ring, VgpuStatus* status) {
  VgpuStatus local = VgpuStatus::Ok;
  VgpuStatus& out = status ? *status : local;
  if (stream.size() > kInlineStream) [[unlikely]] {
    out = VgpuStatus::BadRequest;
    return 0;
  }
  out = check_submit(ctx, ring);
  if (out != VgpuStatus::Ok) [[unlikely]] return 0;
  VgpuCommandBuffer<CmdSubmit::kBytes> command(kCmdSubmit3d, ctx);
  command.out().le32(static_cast<uint32_t>(stream.size()));
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  request.inline_data = stream;
  request.fence = true;
  request.ring = static_cast<int16_t>(ring);
  return device_.control().submit_async(request, &out);
}

uint64_t VgpuContexts::submit_segments(uint32_t ctx, ArrayView<const VgpuVirtqueue::Segment> stream, int32_t ring, VgpuStatus* status) {
  VgpuStatus local = VgpuStatus::Ok;
  VgpuStatus& out = status ? *status : local;
  uint64_t bytes = 0;
  bool shape_ok = !stream.empty();
  for (const VgpuVirtqueue::Segment& s : stream) {
    shape_ok &= s.bytes != 0 && !s.device_writes;
    bytes += s.bytes;
  }
  if (!shape_ok || bytes > kMaxSubmitBytes) [[unlikely]] {
    out = VgpuStatus::BadRequest;
    return 0;
  }
  out = check_submit(ctx, ring);
  if (out != VgpuStatus::Ok) [[unlikely]] return 0;
  VgpuCommandBuffer<CmdSubmit::kBytes> command(kCmdSubmit3d, ctx);
  command.out().le32(static_cast<uint32_t>(bytes));
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  request.data = stream;
  request.fence = true;
  request.ring = static_cast<int16_t>(ring);
  return device_.control().submit_async(request, &out);
}

void VgpuContexts::device_reset() {
  kernel::ScopedMutex guard(lock_);
  for (const Record& r : records_) device_.context_ids().release(r.id);
  records_.clear();
}

}  // namespace hardware::virtio_gpu
