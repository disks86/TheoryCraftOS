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

// The serialized layout of a guest-backed surface's backing (Svga.md 9.5): how many bytes a surface needs and where each (layer, mip) image starts,
// from the format's block size (Svga.SurfaceFormats.md, generated into VmwSvgaEnums.hpp). The device reads and writes the backing in this layout,
// so a wrong size here is a device reading past the MOB.
#pragma once
#include <stdint.h>

namespace hardware::vmw_svga {

struct SurfaceDescription {
  uint32_t format = 0;          // SVGA3dSurfaceFormat
  uint64_t flags = 0;           // SVGA3D_SURFACE_* (64-bit: MULTISAMPLE is bit 32)
  uint32_t width = 0, height = 0, depth = 1;
  uint32_t mip_levels = 1;
  uint32_t array_size = 0;      // 0: 6 with CUBEMAP, else 1
  uint32_t multisample_count = 0;
};

enum class SurfaceStatus : uint8_t {
  Ok,
  UnknownFormat,   // SVGA3D_FORMAT_INVALID, or a format without a block size
  BadSize,         // a zero dimension or mip count, more mips than the largest dimension allows, an index outside the surface
  TooLarge,        // the size does not fit 64 bits
};

struct SurfaceMipLayout {
  uint32_t width = 0, height = 0, depth = 0;   // pixels
  uint64_t row_pitch = 0;                       // bytes per row of blocks
  uint64_t image_bytes = 0;
};

// The size of mip `mip` (steps 2 to 4).
[[nodiscard]] SurfaceStatus surface_mip(const SurfaceDescription& surface, uint32_t mip, SurfaceMipLayout& out);
// The layers (step 6).
uint32_t surface_layers(const SurfaceDescription& surface);
// The whole backing in bytes, the stream-output state included (steps 5 to 7 and 9).
[[nodiscard]] SurfaceStatus surface_backing_bytes(const SurfaceDescription& surface, uint64_t& out);
// The byte offset of (layer, mip) in the backing (step 8).
[[nodiscard]] SurfaceStatus surface_image_offset(const SurfaceDescription& surface, uint32_t layer, uint32_t mip, uint64_t& out);

}  // namespace hardware::vmw_svga
