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

// Surface memory of docs/Hardware/Intel/Gen4Gen5.md 9.2 and 9.3: the tiling rules of these chips and the mipmap/array layout the
// sampler and render targets use, so that the driver places every level and slice where the hardware expects it.
//
//  - Tiling (9.2): linear (any pitch), X (4 KiB tiles of 512 bytes x 8 rows, pitch a multiple of 512), Y (128 bytes x 32 rows, pitch a
//    multiple of 128). Depth buffers must be Y-tiled; scan-out buffers linear or X; 128-bit render targets not Y. Fence pitches are
//    multiples of 128 bytes up to 128 KiB.
//  - Layout (9.3): levels aligned to 4 x 2 texels (one block for compressed formats). The 2D layout (1D, 2D, arrays, Ironlake cube
//    maps): level 0 at (0, 0), level 1 below it, level 2 to the right of level 1, every later level under the one before; slices QPitch
//    = h(0) + h(1) + 22 rows apart (rounded up to the block height). The 3D layout (volumes; cube maps on 965 and G4X): each level a grid
//    min(slices, 2^l) slices wide, the levels one under the other.
//  - Limits: 2D up to 8192 x 8192 and 14 levels, 3D up to 2048 per side, 512 array layers.
//
// All arithmetic is in 64 bits and checked: a surface that does not fit 32-bit GGTT addressing is refused.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4DeviceTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen4 {

using intel_mem::MemStatus;

enum class Tiling : uint8_t { Linear, X, Y };
enum class SurfaceUse : uint8_t { Texture, RenderTarget, Depth, ScanOut };

struct TileShape {
  uint32_t width_bytes;   // 0 for linear
  uint32_t rows;
};
TileShape tile_shape(Tiling tiling);

// 9.2: whether `tiling` with `pitch` bytes may be used for `use` with `bytes_per_pixel` (render targets: 16 = 128 bits). BadArgument for
// a pitch against the tiling's rule, Unsupported for a tiling the use cannot have.
[[nodiscard]] MemStatus check_tiling(SurfaceUse use, Tiling tiling, uint32_t pitch, uint32_t bytes_per_pixel);
// What the reference picks (9.2): Y for depth, X for everything else (colour targets, textures and scan-out stay linear or X).
Tiling preferred_tiling(SurfaceUse use);
// A fence register can describe `pitch`: a multiple of 128 bytes, at most 0x3FF + 1 units (128 KiB).
bool fence_pitch_ok(uint32_t pitch);
inline constexpr uint32_t kFencePitchUnit = 128, kFencePitchMax = 128 * 1024;

enum class SurfaceKind : uint8_t { Surface1D, Surface2D, Surface3D, Cube };

struct SurfaceDesc {
  SurfaceKind kind = SurfaceKind::Surface2D;
  uint32_t width = 1, height = 1;
  uint32_t depth = 1;                 // 3D: depth; 1D/2D: array layers; cube: ignored (6 faces, times `depth` is not supported)
  uint32_t levels = 1;
  uint32_t block_width = 1, block_height = 1;   // 4 x 4 for compressed formats
  uint32_t bytes_per_block = 4;       // bytes per texel, or per compression block
};

struct LevelPlace {
  uint32_t x = 0, y = 0;              // texel position of slice 0 of the level
  uint32_t width = 0, height = 0;     // the aligned size w(l), h(l)
  uint32_t slices = 1;                // slices stored for this level (3D: max(D >> l, 1); cube: 6; 2D: the array layers)
};

struct SurfaceLayout {
  static constexpr uint32_t kMaxLevels = 14;
  bool three_d = false;               // 3D-style layout (volumes, 965/G4X cubes)
  uint32_t levels = 0;
  LevelPlace level[kMaxLevels];
  uint32_t slices = 1;                // array layers (2D layout) or cube faces on Ironlake
  uint32_t slice_width = 0, slice_height = 0;   // 2D layout: one slice
  uint32_t qpitch = 0;                // 2D layout: rows between slices
  uint32_t total_width = 0, total_height = 0;   // texels and rows of the whole surface
  uint32_t block_width = 1, block_height = 1, bytes_per_block = 4;
};

// 9.3. BadArgument for a surface the document's limits do not allow (sizes, levels beyond the chain, zero sizes, block sizes that are
// not 1 or a power of two up to 8).
[[nodiscard]] MemStatus layout_surface(Group group, const SurfaceDesc& desc, SurfaceLayout* out);
// The texel position of `slice` (array layer, cube face or volume slice) of `level`.
[[nodiscard]] MemStatus slice_position(const SurfaceLayout& layout, uint32_t level, uint32_t slice, uint32_t* x, uint32_t* y);
// The pitch and the byte size of the laid-out surface with `tiling` (the pitch rounded to the tile width, or to 4 bytes when linear;
// the height to the tile height). BadArgument when it does not fit 32-bit addressing.
[[nodiscard]] MemStatus surface_size(const SurfaceLayout& layout, Tiling tiling, uint32_t* pitch, uint64_t* bytes);
// The byte offset of a texel position inside the surface (linear: row * pitch + x * bytes; tiled: the tile and the offset in it).
[[nodiscard]] MemStatus texel_offset(const SurfaceLayout& layout, Tiling tiling, uint32_t pitch, uint32_t x, uint32_t y,
                                     uint64_t* offset);

}  // namespace hardware::intel_gen4
