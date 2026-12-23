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

// The hardware cursor of a virtio-gpu (docs/Hardware/Virtual/VirtioGpu.md sections 6, 10 and 12, checklist item 5):
//
//  - one 64x64 resource in B8G8R8A8 (ARGB8888 on a little-endian guest, the only cursor format), backed by one DMA block of guest memory;
//  - a new image is copied into the backing, sent with a fenced TRANSFER_TO_HOST_2D of the whole 64x64 at offset 0, and that transfer is
//    waited for before UPDATE_CURSOR, because the cursor queue does not wait for the control queue;
//  - UPDATE_CURSOR (image, hotspot, position) when the image changed, MOVE_CURSOR otherwise; both on queue 1 and both always carry the
//    current resource ID (0 while hidden), so that QEMU's reading (resource_id decides visibility) and the specification's (MOVE_CURSOR
//    ignores it) agree;
//  - positions are signed: a cursor partly off the left or top edge is sent as a negative value in two's complement.
//
// The image is kept in the backing, so resume() can re-create the resource and show the cursor again after the device was reset.
// Not synchronized: the display serializes the calls.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuResources.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::virtio_gpu {

class VgpuCursor {
 public:
  static constexpr uint32_t kSize = 64;   // the specification's required cursor size; QEMU ignores other sizes
  static constexpr uint32_t kBytes = kSize * kSize * 4;

  VgpuCursor(VgpuDevice& device, VgpuResources& resources, allocators::IAllocator& allocator)
      : device_(device), resources_(resources), allocator_(allocator) {}
  VgpuCursor(const VgpuCursor&) = delete;
  VgpuCursor& operator=(const VgpuCursor&) = delete;

  // A new image: kSize x kSize pixels 0xAARRGGBB, row by row, with its hotspot; shown on `scanout` with the hotspot at (x, y).
  [[nodiscard]] VgpuStatus set_image(ArrayView<const uint32_t> pixels, uint32_t hot_x, uint32_t hot_y, uint32_t scanout, int32_t x, int32_t y);
  // Moves the cursor (it stays hidden if it is hidden).
  [[nodiscard]] VgpuStatus move(uint32_t scanout, int32_t x, int32_t y);
  // Hides it: UPDATE_CURSOR with resource 0 (the image is kept and shown again by show()).
  [[nodiscard]] VgpuStatus hide();
  [[nodiscard]] VgpuStatus show();

  // The device was reset: its resource is gone (the image stays in the backing).
  void device_reset() {
    if (id_ != 0) saved_id_ = id_;
    id_ = 0;
    wedged_ = false;
  }
  // After the reset of a resume: the resource again with its old ID (section 15), the image transferred, and the cursor sent again if it
  // is visible.
  [[nodiscard]] VgpuStatus restore();
  // Hides the cursor and gives its resource and memory back (UNREF answered; otherwise the backing is retired).
  void release();

  bool visible() const { return visible_; }
  bool has_image() const { return has_image_; }
  uint32_t resource() const { return id_; }
  uint32_t scanout() const { return scanout_; }
  int32_t x() const { return x_; }
  int32_t y() const { return y_; }

 private:
  VgpuStatus ensure_resource(uint32_t reuse = 0);
  VgpuStatus upload();
  VgpuStatus send(uint32_t type);

  VgpuDevice& device_;
  VgpuResources& resources_;
  allocators::IAllocator& allocator_;
  driver::DmaBuffer backing_;
  uint32_t id_ = 0;
  uint32_t saved_id_ = 0;   // the ID before a device reset, re-used by restore()
  bool has_image_ = false;
  bool visible_ = false;
  bool wedged_ = false;   // a backing the device never let go of is still in backing_: no new resource until the device is reset
  uint32_t hot_x_ = 0, hot_y_ = 0, scanout_ = 0;
  int32_t x_ = 0, y_ = 0;
};

}  // namespace hardware::virtio_gpu
