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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

namespace {
static_assert(ResourceAttachBacking::kBytes + VgpuResources::kInlineEntries * MemEntry::kBytes <= VgpuControl::kRequestBytes);
static_assert(sizeof(VgpuResources::EntryTable::inline_bytes) == VgpuResources::kInlineEntries * MemEntry::kBytes);
// Room for command plus inline entries in one request slot.
constexpr uint64_t kRequestRoom = VgpuControl::kRequestBytes;
// x + width within limit, without wrapping.
constexpr bool span_ok(uint32_t start, uint32_t length, uint32_t limit) { return start <= limit && length <= limit - start; }
}  // namespace

uint32_t VgpuResources::allocate_id() { return ids_->allocate(); }

bool VgpuResources::format_known(uint32_t format) {
  switch (format) {
    case kFormatB8g8r8a8Unorm:
    case kFormatB8g8r8x8Unorm:
    case kFormatA8r8g8b8Unorm:
    case kFormatX8r8g8b8Unorm:
    case kFormatR8g8b8a8Unorm:
    case kFormatX8b8g8r8Unorm:
    case kFormatA8b8g8r8Unorm:
    case kFormatR8g8b8x8Unorm: return true;
  }
  return false;
}

VgpuStatus VgpuResources::run(const VgpuRequest& request) {
  const VgpuResult result = control_.execute(request);
  last_response_ = result.type;
  return result.status;
}

VgpuStatus VgpuResources::create_2d(uint32_t id, uint32_t format, uint32_t width, uint32_t height) {
  if (id == 0 || !format_known(format) || width == 0 || height == 0) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceCreate2d::kBytes> command(kCmdResourceCreate2d);
  command.out().le32(id);
  command.out().le32(format);
  command.out().le32(width);
  command.out().le32(height);
  VgpuRequest request;
  request.command = command.view();
  return run(request);
}

int32_t VgpuResources::free_orphan() const {
  for (uint32_t i = 0; i < kOrphans; ++i)
    if (!orphaned_[i].valid()) return static_cast<int32_t>(i);
  return -1;
}

VgpuStatus VgpuResources::prepare_entries(ArrayView<const VgpuMemoryEntry> entries, EntryTable& storage, VgpuRequest& request) {
  storage.orphan = -1;
  if (entries.empty() || entries.size() > kMaxEntries) [[unlikely]] return VgpuStatus::BadRequest;
  for (const VgpuMemoryEntry& e : entries)
    if (e.length == 0) [[unlikely]] return VgpuStatus::BadRequest;
  const uint64_t bytes = uint64_t{entries.size()} * MemEntry::kBytes;
  const ByteView inline_storage(storage.inline_bytes, sizeof(storage.inline_bytes));
  const bool fits = bytes <= inline_storage.size() && bytes <= kRequestRoom - request.command.size();
  ByteView target;
  if (fits) {
    target = inline_storage.first(bytes);
  } else {
    storage.orphan = free_orphan();   // where the table goes if the device never answers
    if (storage.orphan < 0) [[unlikely]] return VgpuStatus::QueueFull;   // too many tables still held by a device that does not answer
    if (!storage.table.allocate(allocator_, bytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return VgpuStatus::OutOfMemory;
    target = storage.table.view().first(bytes);
  }
  ByteWriter out(target);
  for (const VgpuMemoryEntry& e : entries) {
    out.le64(e.address);
    out.le32(e.length);
    out.le32(0);
  }
  if (!out.ok()) [[unlikely]] return VgpuStatus::BadRequest;
  if (fits) {
    request.inline_data = ConstByteView(target);
  } else {
    storage.table.clean();   // the device reads the table (a no-op on coherent machines)
    storage.segment.bus = storage.table.bus();
    storage.segment.bytes = static_cast<uint32_t>(bytes);
    storage.segment.device_writes = false;
    request.data = ArrayView<const VgpuVirtqueue::Segment>(&storage.segment, 1);
  }
  return VgpuStatus::Ok;
}

void VgpuResources::settle_entries(EntryTable& storage, VgpuStatus status) {
  // A command that was not answered still owns the table: keep it until the device is reset rather than free memory the device may read.
  if ((status == VgpuStatus::Timeout || status == VgpuStatus::NotRunning) && storage.table.valid() && storage.orphan >= 0) [[unlikely]]
    orphaned_[storage.orphan] = static_cast<driver::DmaBuffer&&>(storage.table);
}

VgpuStatus VgpuResources::attach_backing(uint32_t id, ArrayView<const VgpuMemoryEntry> entries) {
  if (id == 0) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceAttachBacking::kBytes> command(kCmdResourceAttachBacking);
  command.out().le32(id);
  command.out().le32(static_cast<uint32_t>(entries.size()));
  VgpuRequest request;
  request.command = command.view();
  EntryTable storage;
  const VgpuStatus built = prepare_entries(entries, storage, request);
  if (built != VgpuStatus::Ok) [[unlikely]] return built;
  const VgpuStatus status = run(request);
  settle_entries(storage, status);
  return status;
}

VgpuStatus VgpuResources::create_2d_backed(uint32_t id, uint32_t format, uint32_t width, uint32_t height, ArrayView<const VgpuMemoryEntry> entries) {
  if (id == 0 || !format_known(format) || width == 0 || height == 0) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceAttachBacking::kBytes> attach(kCmdResourceAttachBacking);
  attach.out().le32(id);
  attach.out().le32(static_cast<uint32_t>(entries.size()));
  VgpuRequest attach_request;
  attach_request.command = attach.view();
  attach_request.fence = true;
  EntryTable storage;
  const VgpuStatus built = prepare_entries(entries, storage, attach_request);
  if (built != VgpuStatus::Ok) [[unlikely]] return built;

  VgpuCommandBuffer<ResourceCreate2d::kBytes> create(kCmdResourceCreate2d);
  create.out().le32(id);
  create.out().le32(format);
  create.out().le32(width);
  create.out().le32(height);
  VgpuRequest create_request;
  create_request.command = create.view();
  create_request.fence = true;
  return create_then_attach(id, create_request, attach_request, storage);
}

VgpuStatus VgpuResources::create_then_attach(uint32_t id, const VgpuRequest& create_request, const VgpuRequest& attach_request, EntryTable& storage) {
  VgpuStatus status = VgpuStatus::Ok;
  const uint64_t created = control_.submit_async(create_request, &status);
  if (created == 0) [[unlikely]] return status;
  const uint64_t attached = control_.submit_async(attach_request, &status);
  if (attached == 0) [[unlikely]] {
    // Only the create went out: wait for it, then take the resource away again.
    if (control_.wait_fence(created, VgpuControl::kDefaultTimeoutUs) == VgpuStatus::Ok) (void)unref(id);
    return status;
  }
  // The control queue is processed in order: the attach's answer comes after the create's.
  const VgpuStatus waited = control_.wait_fence(attached, VgpuControl::kDefaultTimeoutUs);
  if (waited == VgpuStatus::Timeout || waited == VgpuStatus::NotRunning) [[unlikely]] {
    settle_entries(storage, waited);   // the device may still read the table
    return waited;
  }
  const bool create_failed = control_.fence_failed(created);
  if (create_failed) [[unlikely]] return VgpuStatus::DeviceError;
  if (waited != VgpuStatus::Ok) [[unlikely]] {
    (void)unref(id);   // created but not backed: leave nothing on the host
    return waited;
  }
  return VgpuStatus::Ok;
}

namespace {
// Gallium's pipe_texture_target (section 10): 0 buffer .. 8 cube array.
constexpr uint32_t kMaxTarget = 8;
template <uint32_t N>
void write_create_3d(VgpuCommandBuffer<N>& command, const VgpuResources::Create3d& d) {
  command.out().le32(d.id);
  command.out().le32(d.target);
  command.out().le32(d.format);
  command.out().le32(d.bind);
  command.out().le32(d.width);
  command.out().le32(d.height);
  command.out().le32(d.depth);
  command.out().le32(d.array_size);
  command.out().le32(d.last_level);
  command.out().le32(d.nr_samples);
  command.out().le32(d.flags);
  command.out().le32(0);
}
bool create_3d_ok(const VgpuResources::Create3d& d) {
  return d.id != 0 && d.target <= kMaxTarget && d.width != 0 && d.height != 0 && d.depth != 0 && d.array_size != 0;
}
}  // namespace

VgpuStatus VgpuResources::create_3d(const Create3d& desc) {
  if (!create_3d_ok(desc)) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceCreate3d::kBytes> command(kCmdResourceCreate3d, desc.ctx);
  write_create_3d(command, desc);
  VgpuRequest request;
  request.command = command.view();
  return run(request);
}

VgpuStatus VgpuResources::create_3d_backed(const Create3d& desc, ArrayView<const VgpuMemoryEntry> entries) {
  if (!create_3d_ok(desc)) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceAttachBacking::kBytes> attach(kCmdResourceAttachBacking);
  attach.out().le32(desc.id);
  attach.out().le32(static_cast<uint32_t>(entries.size()));
  VgpuRequest attach_request;
  attach_request.command = attach.view();
  attach_request.fence = true;
  EntryTable storage;
  const VgpuStatus built = prepare_entries(entries, storage, attach_request);
  if (built != VgpuStatus::Ok) [[unlikely]] return built;
  VgpuCommandBuffer<ResourceCreate3d::kBytes> create(kCmdResourceCreate3d, desc.ctx);
  write_create_3d(create, desc);
  VgpuRequest create_request;
  create_request.command = create.view();
  create_request.fence = true;
  return create_then_attach(desc.id, create_request, attach_request, storage);
}

bool VgpuResources::can_retire(uint32_t count) const {
  uint32_t free = 0;
  for (const driver::DmaBuffer& b : orphaned_) free += !b.valid();
  return free >= count;
}

bool VgpuResources::retire(driver::DmaBuffer&& backing) {
  const int32_t slot = free_orphan();
  if (slot < 0) [[unlikely]] return false;
  orphaned_[slot] = static_cast<driver::DmaBuffer&&>(backing);
  return true;
}

void VgpuResources::device_reset() {
  for (driver::DmaBuffer& table : orphaned_) table.release();
  for (uint32_t& id : shown_) id = 0;
}

uint32_t VgpuResources::held_tables() const {
  uint32_t n = 0;
  for (const driver::DmaBuffer& table : orphaned_) n += table.valid();
  return n;
}

VgpuStatus VgpuResources::detach_backing(uint32_t id) {
  if (id == 0) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceDetachBacking::kBytes> command(kCmdResourceDetachBacking);
  command.out().le32(id);
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  request.fence = true;
  return run(request);
}

static void write_transfer_2d(VgpuCommandBuffer<TransferToHost2d::kBytes>& command, uint32_t id, const VgpuRect& rect, uint64_t offset) {
  command.out().le32(rect.x);
  command.out().le32(rect.y);
  command.out().le32(rect.width);
  command.out().le32(rect.height);
  command.out().le64(offset);
  command.out().le32(id);
  command.out().le32(0);
}

VgpuStatus VgpuResources::transfer_to_host_2d(uint32_t id, const VgpuRect& rect, uint64_t offset, bool fenced) {
  if (id == 0) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<TransferToHost2d::kBytes> command(kCmdTransferToHost2d);
  write_transfer_2d(command, id, rect, offset);
  VgpuRequest request;
  request.command = command.view();
  request.fence = fenced;
  return run(request);
}

uint64_t VgpuResources::transfer_to_host_2d_async(uint32_t id, const VgpuRect& rect, uint64_t offset, VgpuStatus* status) {
  VgpuStatus local = VgpuStatus::Ok;
  VgpuStatus& out = status ? *status : local;
  if (id == 0 || rect.width == 0 || rect.height == 0) [[unlikely]] {
    out = VgpuStatus::BadRequest;
    return 0;
  }
  VgpuCommandBuffer<TransferToHost2d::kBytes> command(kCmdTransferToHost2d);
  write_transfer_2d(command, id, rect, offset);
  VgpuRequest request;
  request.command = command.view();
  request.fence = true;
  return control_.submit_async(request, &out);
}

VgpuStatus VgpuResources::set_scanout(uint32_t scanout, uint32_t id, const VgpuRect& rect) {
  if (scanout >= kMaxScanouts) [[unlikely]] return VgpuStatus::BadRequest;
  if (id != 0 && (rect.width < kMinScanout || rect.height < kMinScanout)) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<SetScanout::kBytes> command(kCmdSetScanout);
  command.out().le32(rect.x);
  command.out().le32(rect.y);
  command.out().le32(rect.width);
  command.out().le32(rect.height);
  command.out().le32(scanout);
  command.out().le32(id);
  VgpuRequest request;
  request.command = command.view();
  const VgpuStatus status = run(request);
  if (status == VgpuStatus::Ok) shown_[scanout] = id;
  return status;
}

VgpuStatus VgpuResources::set_scanout_blob(const ScanoutBlob& blob) {
  if (blob.scanout >= kMaxScanouts || blob.id == 0 || !format_known(blob.format) || blob.width == 0 || blob.height == 0) [[unlikely]]
    return VgpuStatus::BadRequest;
  if (blob.rect.width < kMinScanout || blob.rect.height < kMinScanout || !span_ok(blob.rect.x, blob.rect.width, blob.width) ||
      !span_ok(blob.rect.y, blob.rect.height, blob.height)) [[unlikely]]
    return VgpuStatus::BadRequest;
  // Plane 0 (section 6: the only one the device uses): stride at least width x 4 and at most 2^31 - 1, the whole plane inside the blob.
  const uint64_t stride = blob.strides[0];
  if (stride < uint64_t{blob.width} * kBytesPerPixel || stride > 0x7FFF'FFFFu) [[unlikely]] return VgpuStatus::BadRequest;
  const uint64_t plane = stride * (blob.height - 1) + uint64_t{blob.width} * kBytesPerPixel;
  if (blob.offsets[0] > blob.blob_bytes || plane > blob.blob_bytes - blob.offsets[0]) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<SetScanoutBlob::kBytes> command(kCmdSetScanoutBlob);
  command.out().le32(blob.rect.x);
  command.out().le32(blob.rect.y);
  command.out().le32(blob.rect.width);
  command.out().le32(blob.rect.height);
  command.out().le32(blob.scanout);
  command.out().le32(blob.id);
  command.out().le32(blob.width);
  command.out().le32(blob.height);
  command.out().le32(blob.format);
  command.out().le32(0);
  for (const uint32_t s : blob.strides) command.out().le32(s);
  for (const uint32_t o : blob.offsets) command.out().le32(o);
  VgpuRequest request;
  request.command = command.view();
  const VgpuStatus status = run(request);
  if (status == VgpuStatus::Ok) shown_[blob.scanout] = blob.id;
  return status;
}

VgpuStatus VgpuResources::assign_uuid(uint32_t id, uint8_t (&uuid)[16]) {
  if (id == 0) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceAssignUuid::kBytes> command(kCmdResourceAssignUuid);
  command.out().le32(id);
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  request.response_bytes = RespResourceUuid::kBytes;
  request.expect = kRespOkResourceUuid;
  uint8_t response[RespResourceUuid::kBytes] = {};
  const VgpuResult result = control_.execute(request, ByteView(response, sizeof(response)));
  last_response_ = result.type;
  if (result.status != VgpuStatus::Ok) [[unlikely]] return result.status;
  ByteView(uuid, sizeof(uuid)).copy_from(ConstByteView(response + RespResourceUuid::kUuid, RespResourceUuid::kUuidBytes));
  return VgpuStatus::Ok;
}

VgpuStatus VgpuResources::disable_scanout(uint32_t scanout) {
  if (scanout >= kMaxScanouts) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<SetScanout::kBytes> command(kCmdSetScanout);
  // Every field 0 but the scanout it names: an empty rectangle and resource 0 (section 12, as the Linux driver disables a CRTC).
  command.out().zeros(Rect::kBytes);
  command.out().le32(scanout);
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  const VgpuStatus status = run(request);
  if (status == VgpuStatus::Ok) shown_[scanout] = 0;
  return status;
}

VgpuStatus VgpuResources::flush(uint32_t id, const VgpuRect& rect) {
  if (id == 0) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuCommandBuffer<ResourceFlush::kBytes> command(kCmdResourceFlush);
  command.out().le32(rect.x);
  command.out().le32(rect.y);
  command.out().le32(rect.width);
  command.out().le32(rect.height);
  command.out().le32(id);
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  return run(request);
}

VgpuStatus VgpuResources::unref(uint32_t id) {
  if (id == 0) [[unlikely]] return VgpuStatus::BadRequest;
  // Section 10 and 18 item 6: no scanout may still show it (QEMU would blank it; the specification leaves it open).
  for (uint32_t s = 0; s < kMaxScanouts; ++s) {
    if (shown_[s] != id) continue;
    const VgpuStatus off = disable_scanout(s);
    if (off != VgpuStatus::Ok) [[unlikely]] return off;
  }
  VgpuCommandBuffer<ResourceUnref::kBytes> command(kCmdResourceUnref);
  command.out().le32(id);
  command.out().le32(0);
  VgpuRequest request;
  request.command = command.view();
  return run(request);
}

VgpuStatus VgpuResources::present(uint32_t id, uint32_t resource_width, const VgpuRect& damage) {
  if (id == 0 || damage.width == 0 || damage.height == 0 || !span_ok(damage.x, damage.width, resource_width)) [[unlikely]]
    return VgpuStatus::BadRequest;
  const uint64_t pitch = uint64_t{resource_width} * kBytesPerPixel;
  const uint64_t offset = uint64_t{damage.y} * pitch + uint64_t{damage.x} * kBytesPerPixel;
  const VgpuStatus moved = transfer_to_host_2d(id, damage, offset);
  if (moved != VgpuStatus::Ok) [[unlikely]] return moved;
  return flush(id, damage);
}

}  // namespace hardware::virtio_gpu
