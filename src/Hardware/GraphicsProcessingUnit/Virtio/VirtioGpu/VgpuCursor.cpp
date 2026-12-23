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

#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCursor.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::virtio_gpu {

using namespace wire;

VgpuStatus VgpuCursor::ensure_resource(uint32_t reuse) {
  if (id_ != 0) return VgpuStatus::Ok;
  if (wedged_) [[unlikely]] return VgpuStatus::NotRunning;
  if (!backing_.valid() && !backing_.allocate(allocator_, kBytes, 4096, driver::DmaZone::Anywhere)) [[unlikely]] return VgpuStatus::OutOfMemory;
  if (!resources_.can_retire(1)) [[unlikely]] return VgpuStatus::QueueFull;   // no place to keep the backing if the device stops answering
  const uint32_t id = reuse != 0 ? reuse : resources_.allocate_id();
  if (id == 0) [[unlikely]] return VgpuStatus::OutOfMemory;   // every resource ID was used once
  const VgpuMemoryEntry entry{backing_.bus(), kBytes};
  // Cursor plane: ARGB8888 only (section 12), which is B8G8R8A8 in memory on a little-endian guest.
  const VgpuStatus created = resources_.create_2d_backed(id, kFormatB8g8r8a8Unorm, kSize, kSize, ArrayView<const VgpuMemoryEntry>(&entry, 1));
  if (created != VgpuStatus::Ok) [[unlikely]] {
    // A timeout leaves the backing to the device: kept elsewhere, or (no place left) here, unused until the device is reset.
    if (created == VgpuStatus::Timeout) [[unlikely]] {
      if (resources_.retire(static_cast<driver::DmaBuffer&&>(backing_))) has_image_ = false;   // (the image went with it)
      else wedged_ = true;
    }
    return created;
  }
  id_ = id;
  return VgpuStatus::Ok;
}

VgpuStatus VgpuCursor::upload() {
  backing_.clean();   // the CPU wrote the image, the device reads it
  // Fenced and waited: the cursor queue does not wait for the control queue (section 6 "Ordering").
  return resources_.transfer_to_host_2d(id_, VgpuRect{0, 0, kSize, kSize}, 0, true);
}

VgpuStatus VgpuCursor::send(uint32_t type) {
  VgpuCommandBuffer<UpdateCursor::kBytes> command(type);
  command.out().le32(scanout_);
  command.out().le32(static_cast<uint32_t>(x_));   // signed positions in two's complement (section 10)
  command.out().le32(static_cast<uint32_t>(y_));
  command.out().le32(0);
  command.out().le32(visible_ ? id_ : 0);          // always the current resource (section 16)
  command.out().le32(hot_x_);
  command.out().le32(hot_y_);
  command.out().le32(0);
  if (!command.ok()) [[unlikely]] return VgpuStatus::BadRequest;
  VgpuRequest request;
  request.command = command.view();
  request.queue = VgpuControl::kCursorQueue;
  request.response_bytes = 0;
  return device_.control().execute(request).status;
}

VgpuStatus VgpuCursor::set_image(ArrayView<const uint32_t> pixels, uint32_t hot_x, uint32_t hot_y, uint32_t scanout, int32_t x, int32_t y) {
  if (pixels.size() != uint64_t{kSize} * kSize || hot_x >= kSize || hot_y >= kSize || scanout >= device_.scanout_count()) [[unlikely]]
    return VgpuStatus::BadRequest;
  const VgpuStatus ready = ensure_resource();
  if (ready != VgpuStatus::Ok) [[unlikely]] return ready;
  ByteWriter out(backing_.view().first(kBytes));
  for (uint32_t pixel : pixels) out.le32(pixel);   // 0xAARRGGBB little-endian: B, G, R, A in memory
  if (!out.ok()) [[unlikely]] return VgpuStatus::BadRequest;
  has_image_ = true;
  const VgpuStatus moved = upload();
  if (moved != VgpuStatus::Ok) [[unlikely]] return moved;
  hot_x_ = hot_x;
  hot_y_ = hot_y;
  scanout_ = scanout;
  x_ = x;
  y_ = y;
  visible_ = true;
  return send(kCmdUpdateCursor);
}

VgpuStatus VgpuCursor::move(uint32_t scanout, int32_t x, int32_t y) {
  if (scanout >= device_.scanout_count()) [[unlikely]] return VgpuStatus::BadRequest;
  if (scanout != scanout_ && visible_) {
    // To another output: UPDATE_CURSOR, as for a changed plane (the image is the same).
    scanout_ = scanout;
    x_ = x;
    y_ = y;
    return send(kCmdUpdateCursor);
  }
  scanout_ = scanout;
  x_ = x;
  y_ = y;
  return send(kCmdMoveCursor);
}

VgpuStatus VgpuCursor::hide() {
  if (!visible_) return VgpuStatus::Ok;
  visible_ = false;
  return send(kCmdUpdateCursor);
}

VgpuStatus VgpuCursor::show() {
  if (!has_image_ || id_ == 0) [[unlikely]] return VgpuStatus::BadRequest;
  if (visible_) return VgpuStatus::Ok;
  visible_ = true;
  return send(kCmdUpdateCursor);
}

VgpuStatus VgpuCursor::restore() {
  if (!has_image_) return VgpuStatus::Ok;   // nothing was ever shown
  id_ = 0;
  const VgpuStatus ready = ensure_resource(saved_id_);
  if (ready != VgpuStatus::Ok) [[unlikely]] return ready;
  saved_id_ = 0;
  const VgpuStatus moved = upload();
  if (moved != VgpuStatus::Ok) [[unlikely]] return moved;
  if (scanout_ >= device_.scanout_count()) [[unlikely]] scanout_ = 0;
  return visible_ ? send(kCmdUpdateCursor) : VgpuStatus::Ok;
}

void VgpuCursor::release() {
  if (id_ != 0 && device_.running()) {
    if (visible_) {
      visible_ = false;
      (void)send(kCmdUpdateCursor);
    }
    const VgpuStatus status = resources_.unref(id_);
    id_ = 0;
    has_image_ = false;
    // The backing may go only once UNREF was answered; after a timeout the device may still read it.
    if (status == VgpuStatus::Timeout && backing_.valid() && !resources_.retire(static_cast<driver::DmaBuffer&&>(backing_))) [[unlikely]] {
      wedged_ = true;   // kept here until the device is reset
      return;
    }
  }
  id_ = 0;
  visible_ = false;
  has_image_ = false;
  if (!wedged_) backing_.release();
}

}  // namespace hardware::virtio_gpu
