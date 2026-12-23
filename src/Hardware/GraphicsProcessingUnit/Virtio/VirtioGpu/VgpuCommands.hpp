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

// Building commands of the device protocol (docs/Hardware/Virtual/VirtioGpu.md section 10) into a fixed buffer with ByteWriter, at the
// generated offsets of VgpuProtocol.hpp. The header's flags, fence_id and ring_idx are the engine's (VgpuControl fills them in); the builder
// writes the type and ctx_id.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Virtio/VirtioGpu/VgpuProtocol.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::virtio_gpu {

// A command of at most N bytes being built. `view()` is what was written; ok() is false if anything did not fit.
template <uint32_t N>
class VgpuCommandBuffer {
 public:
  explicit VgpuCommandBuffer(uint32_t type, uint32_t context = 0) : writer_(ByteView(bytes_, N)) {
    writer_.le32(type);
    writer_.le32(0);   // flags
    writer_.le64(0);   // fence_id
    writer_.le32(context);
    writer_.u8(0);     // ring_idx
    writer_.zeros(3);
  }
  VgpuCommandBuffer(const VgpuCommandBuffer&) = delete;              // the writer points into this object
  VgpuCommandBuffer& operator=(const VgpuCommandBuffer&) = delete;
  ByteWriter& out() { return writer_; }
  bool ok() const { return writer_.ok(); }
  ConstByteView view() const { return writer_.written(); }

 private:
  uint8_t bytes_[N] = {};
  ByteWriter writer_;
};

}  // namespace hardware::virtio_gpu
