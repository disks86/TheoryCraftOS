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

// Nv30DeviceBufferBackend: the buffer manager's GPU work on the device's parts (see Nv30Buffer.hpp).
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Buffer.hpp"

namespace hardware::nv_nv30 {

Nv30Status Nv30DeviceBufferBackend::set_tile_region(uint32_t index, const Nv30TileRequest& request) {
  return graph_.set_tile_region(index, request, big_endian_, fifo_, time_);
}

Optional<uint64_t> Nv30DeviceBufferBackend::gart_map(ArrayView<const uint64_t> pages) { return gart_.map(pages); }

Nv30Status Nv30DeviceBufferBackend::gart_unmap(uint64_t offset) { return gart_.unmap(offset); }

Nv30Status Nv30DeviceBufferBackend::copy(bool src_vram, uint64_t src, bool dst_vram, uint64_t dst, uint64_t bytes) {
  if (!dst_vram || !src_vram) {
    if (!channel_.has_gart()) [[unlikely]] return Nv30Status::Unsupported;
  }
  const Optional<Nv30Copy> c = nv30_page_copy(src_vram, src, dst_vram, dst, bytes);
  if (!c.has_value()) [[unlikely]] return Nv30Status::BadArgument;
  return channel_.copy(c.value());
}

Nv30Status Nv30DeviceBufferBackend::fence(uint32_t* sequence) { return channel_.fence(sequence); }

bool Nv30DeviceBufferBackend::fence_done(uint32_t sequence) { return channel_.fence_done(sequence); }

Nv30Status Nv30DeviceBufferBackend::wait(uint32_t sequence) { return channel_.wait(sequence); }

}  // namespace hardware::nv_nv30
