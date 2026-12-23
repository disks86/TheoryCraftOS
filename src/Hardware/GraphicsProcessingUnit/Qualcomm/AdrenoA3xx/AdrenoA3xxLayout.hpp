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

// The memory layout of A3xx textures and render targets (docs/Hardware/Qualcomm/AdrenoA3xx.md 9.3, 11.8 limits):
//
//   - pitch0 = align(width_in_blocks * cpp, 32 * cpp); level L pitch = align(max(pitch0 >> L, 1), 32 * cpp); PITCHALIGN = log2(32 * cpp) - 4;
//   - levels follow each other, level L after all layers of level L - 1; inside a level the layers are size0 ("layer size") apart;
//   - size0 = height_in_blocks * pitch, aligned to 4 KB for arrays (more than one layer, cubes included) and 3D textures; arrays keep the level-0
//     size0 on every level; 3D textures compute level 0 and 1, then keep the previous size0 unless it is above 0xf000 bytes;
//   - tiled (TILE_4X4) levels have their height aligned to 4 and, except for cubes, rounded up to a power of two.
//
// Limits: 8192 x 8192, 14 levels (11 for 3D), 256 layers, 3D depth 2047 (the DEPTH field, 11 bits).
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::adreno_a3xx {

enum class SurfaceType : uint8_t { Tex1D, Tex2D, Cube, Tex3D };   // the descriptor's TYPE values 0-3

inline constexpr uint32_t kMaxLevels = 14, kMaxLevels3D = 11;
inline constexpr uint32_t kMaxDimension = 8192, kMaxLayers = 256, kMaxDepth3D = 2047;
inline constexpr uint32_t kLayerAlignment = 4096;
inline constexpr uint32_t k3DLayerKeepLimit = 0xf000;

struct SurfaceDesc {
  SurfaceType type = SurfaceType::Tex2D;
  uint32_t width = 1, height = 1;
  uint32_t depth = 1;        // 3D only
  uint32_t layers = 1;       // array layers; a cube has 6 per cube (6 * cubes)
  uint32_t levels = 1;
  uint32_t cpp = 4;          // bytes per block
  uint32_t block_width = 1, block_height = 1;   // 4 x 4 for the compressed formats
  bool tiled = false;        // TILE_4X4
};

struct LevelLayout {
  uint64_t offset = 0;       // from the start of the surface
  uint32_t pitch = 0;        // bytes per row of blocks
  uint32_t size0 = 0;        // the layer size of this level
  uint32_t width = 0, height = 0, depth = 0;   // in pixels
  uint32_t height_blocks = 0;                  // rows of blocks (after the tiled rounding)
  uint32_t layer_count = 0;                    // layers (arrays) or slices (3D) in this level
};

struct SurfaceLayout {
  LevelLayout levels[kMaxLevels];
  uint32_t level_count = 0;
  uint64_t total_bytes = 0;
  bool array = false;            // more than one layer (or a cube): 4 KB layer alignment, level-0 layer size on every level
  // PITCHALIGN of the descriptor: log2(32 * cpp) - 4 (cpp a power of two, else empty).
  Optional<uint32_t> pitch_align;
  // LAYERSZ1 (size0 of the base level) and LAYERSZ2 (size0 of the last level), stored >> 12.
  uint32_t layer_size_1() const { return levels[0].size0 >> 12; }
  uint32_t layer_size_2() const { return level_count ? levels[level_count - 1].size0 >> 12 : 0; }
  // The GPU address of level `level`, layer `layer`, from the surface's base.
  uint64_t address(uint64_t base, uint32_t level, uint32_t layer) const {
    return base + levels[level].offset + uint64_t{levels[level].size0} * layer;
  }
};

enum class LayoutError : uint8_t { None, BadSize, TooManyLevels, TooManyLayers, BadBlock, Overflow };
const char* layout_error_name(LayoutError error);

// The layout of `desc`. BadSize: a dimension 0 or beyond the limits (1D with a height, a cube that is not square or whose layers are not a multiple
// of 6, a non-3D with a depth); TooManyLevels: more levels than the base size has or than the limit; BadBlock: cpp 0, a block of 0 or above 16, or
// a tiled compressed format; Overflow: a size above 4 GiB.
[[nodiscard]] LayoutError compute_layout(const SurfaceDesc& desc, SurfaceLayout* out);

// The size of level `level` of a dimension (max(1, size >> level)).
constexpr uint32_t level_size(uint32_t size, uint32_t level) { return (size >> level) ? (size >> level) : 1u; }

}  // namespace hardware::adreno_a3xx
