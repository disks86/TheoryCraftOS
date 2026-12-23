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

// Surface layouts of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 9.5, 9.6 and 16): linear, and 16x16 block u-interleaved (the Linux modifier
// DRM_FORMAT_MOD_ARM_16X16_BLOCK_U_INTERLEAVED), with Mesa's miptree layout.
//
//   SurfaceShape s{width, height, bytes_per_pixel, Layout::Tiled};
//   Miptree tree;  if (!plan_miptree(s, levels, layers, depth, samples, &tree)) ...
//   if (!tile_rows(s, linear, linear_stride, tiled)) ...                   // CPU upload into the tiled layout
//
// Pure functions over caller-owned memory.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

enum class Layout : uint8_t { Linear, Tiled };

inline constexpr uint32_t kSurfaceTile = 16;            // 16 x 16 pixels (or blocks for ETC1)
inline constexpr uint32_t kMaxMipLevels = 13;           // 4096 down to 1 (11.6: only 11 fit a texture descriptor)
inline constexpr uint32_t kLevelAlignment = 64;         // 9.6 step 2, and texture mip addresses (9.5)

// The index of pixel (x, y), 0..15 each, inside a 16x16 tile (9.6): interleave(y) XOR spread(x). Branch-free.
constexpr uint32_t u_interleave_index(uint32_t x, uint32_t y) {
  // spread: bit k of x to bit 2k; interleave: bit k of y to bits 2k and 2k+1.
  const uint32_t sx = (x & 1) | (x & 2) << 1 | (x & 4) << 2 | (x & 8) << 3;
  const uint32_t sy = (y & 1) | (y & 2) << 1 | (y & 4) << 2 | (y & 8) << 3;
  return (sy | sy << 1) ^ sx;
}

struct SurfaceShape {
  uint32_t width = 0, height = 0;   // pixels
  uint32_t bytes_per_pixel = 0;     // 1, 2, 3, 4, 8 or 16; for ETC1 the bytes per 4x4 block (8) with `compressed`
  Layout layout = Layout::Linear;
  bool compressed = false;          // ETC1: the scheme applies to 4x4 blocks (9.6)
};

// The row stride of one level: bytes per row of the 16-aligned width (of blocks when compressed). For a tiled surface that is the stride of one
// pixel row; tile rows are 16 x it apart (9.6).
uint64_t surface_stride(const SurfaceShape& s);
// The byte offset of pixel (block) (x, y) in a tiled surface of row stride `stride`.
inline uint64_t tiled_offset(uint32_t x, uint32_t y, uint64_t stride, uint32_t bytes_per_pixel) {
  const uint64_t tile_row = uint64_t{y / kSurfaceTile} * stride * kSurfaceTile;
  const uint64_t tile = uint64_t{x / kSurfaceTile} * kSurfaceTile * kSurfaceTile * bytes_per_pixel;
  return tile_row + tile + uint64_t{u_interleave_index(x % kSurfaceTile, y % kSurfaceTile)} * bytes_per_pixel;
}

// Mesa's miptree (9.6): sizes aligned to 16 when tiled or rendered to, level size = stride x rows x layers x depth aligned to 64, levels packed from
// offset 0, the layer stride per level, and with 4 samples the whole tree repeated per sample (mrt_pitch).
struct MiptreeLevel {
  uint32_t width = 0, height = 0, depth = 0;   // the level's real size
  uint64_t offset = 0;
  uint64_t stride = 0;         // bytes between rows (of blocks)
  uint64_t layer_stride = 0;   // bytes between array layers / cube faces / depth slices
  uint64_t size = 0;
};
struct Miptree {
  uint32_t levels = 0, layers = 0, samples = 1;
  MiptreeLevel level[kMaxMipLevels];
  uint64_t mrt_pitch = 0;       // bytes of one copy of the tree (per sample)
  uint64_t total_bytes = 0;     // samples x mrt_pitch
};
// `align16`: align sizes to 16 (tiled, or a render target). False for a zero size, a side above 4096, more levels than the size allows, samples not 1
// or 4, layers or depth zero, or a size past 4 GiB.
[[nodiscard]] bool plan_miptree(const SurfaceShape& s, uint32_t levels, uint32_t layers, uint32_t depth, uint32_t samples, bool align16,
                                Miptree* out);

// Copies a linear image (rows of `linear_stride` bytes) into the tiled surface `tiled` (row stride surface_stride(s)), and back. The tiled buffer
// must hold the 16-aligned height. False, copying nothing, for a shape that is not tiled or buffers that are too small.
[[nodiscard]] bool tile_rows(const SurfaceShape& s, ConstByteView linear, uint64_t linear_stride, ByteView tiled);
[[nodiscard]] bool untile_rows(const SurfaceShape& s, ConstByteView tiled, ByteView linear, uint64_t linear_stride);

// The import check of Mesa (16): a linear stride at least the stride of the 16-aligned width and a multiple of 8, a tiled stride exactly it, and an
// offset aligned to 64 (anything sampled or rendered).
[[nodiscard]] bool import_acceptable(const SurfaceShape& s, uint64_t stride, uint64_t offset);

}  // namespace hardware::mali_utgard
