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

// Image layouts in GPU memory (docs/Hardware/Arm/MaliValhallJm.md 9.6): where each level, layer and texel of an image lives for the three
// layouts the plane descriptors describe (linear, 16x16 U-interleaved, AFBC), and the transaction-elimination CRC buffer. The texture and
// framebuffer descriptors are filled from these numbers (11.8, 11.11).
//
// Order in memory: layer by layer (array stride), inside a layer level by level, inside a level depth slice by depth slice and then sample by
// sample (surface stride), each surface row by row (row stride). The whole image is padded to 4 KiB.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormats.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::layout {

enum class Modifier : uint8_t { Linear, UInterleaved, Afbc };

inline constexpr uint32_t kMaxLevels = 16;
inline constexpr uint64_t kLinearAlign = 64, kImageAlign = 4096;
inline constexpr uint32_t kAfbcHeaderBytes = 16;     // per superblock
inline constexpr uint32_t kCrcTile = 16, kCrcRegion = 32, kCrcBytesPerTile = 8;

struct AfbcOptions {
  uint32_t superblock = 0;      // desc::AfbcSuperblockSize: 0 16x16, 1 32x8, 2 64x4
  bool tiled_headers = false;   // headers in tiles of 8x8 superblocks (up to 32 bits per pixel) or 4x4 (wider)
};

struct ImageDesc {
  formats::PixelFormat format = formats::PixelFormat::kR8G8B8A8_UNORM;
  Modifier modifier = Modifier::Linear;
  uint32_t width = 1, height = 1, depth = 1;   // texels; depth > 1 for 3D images only
  uint32_t layers = 1, levels = 1, samples = 1;
  AfbcOptions afbc{};
  bool crc = false;                            // a CRC buffer after level 0 (render targets with transaction elimination)
};

struct LevelLayout {
  uint64_t offset = 0;           // from the start of the layer
  uint64_t size = 0;             // bytes of the level (every depth slice and sample), the CRC buffer of level 0 excluded
  uint64_t row_stride = 0;       // bytes between rows of blocks (linear), of tiles (U-interleaved), of header tiles (AFBC: the descriptor's header row stride)
  uint64_t surface_stride = 0;   // bytes between depth slices and samples (AFBC: the slice stride)
  uint32_t width = 0, height = 0, depth = 0;   // texels of this level
  // AFBC: header bytes and the body's offset from the level's start (header and body aligned to 128 bytes, or 4096 with tiled headers).
  uint64_t afbc_header_bytes = 0, afbc_body_offset = 0, afbc_superblock_bytes = 0;
  uint32_t afbc_superblocks_x = 0, afbc_superblocks_y = 0;
  // CRC (level 0 only, when asked): offset from the start of the layer, row stride and size.
  uint64_t crc_offset = 0, crc_stride = 0, crc_size = 0;
};

struct ImageLayout {
  LevelLayout levels[kMaxLevels];
  uint32_t level_count = 0;
  uint64_t array_stride = 0;   // bytes between layers, aligned to 64 (to the AFBC header alignment for AFBC)
  uint64_t size = 0;           // bytes of the whole image, aligned to 4 KiB
};

enum class LayoutError : uint8_t { None, BadFormat, BadExtent, Unsupported, Overflow };

// The layout of `image`. BadFormat: a YUV or RenderOnly format (their planes are laid out by the texture code), or AFBC of a compressed format.
// BadExtent: a zero extent, more levels than the extent has or than kMaxLevels, depth and samples or layers together with 3D depth.
// Unsupported: an AFBC superblock value above 2. Overflow: a size that does not fit 64 bits.
[[nodiscard]] LayoutError compute(const ImageDesc& image, ImageLayout& out);

// The position of element (x, y) inside a 16x16 U-interleaved tile (index bits from most to least significant: y3, x3^y3, y2, x2^y2, y1, x1^y1,
// y0, x0^y0). x and y are taken modulo 16.
constexpr uint32_t u_interleaved_index(uint32_t x, uint32_t y) {
  uint32_t index = 0;
  for (uint32_t bit = 0; bit < 4; ++bit) {
    const uint32_t xb = (x >> bit) & 1u, yb = (y >> bit) & 1u;
    index |= ((xb ^ yb) << (2 * bit)) | (yb << (2 * bit + 1));
  }
  return index;
}

// The byte offset in the image of texel (x, y, z) of `level`, `layer`, `sample` (for a compressed format: of the block holding it). Linear and
// U-interleaved only; empty for AFBC (compressed in memory) and for coordinates outside the level.
Optional<uint64_t> texel_offset(const ImageDesc& image, const ImageLayout& layout, uint32_t level, uint32_t layer, uint32_t sample, uint32_t x,
                                uint32_t y, uint32_t z);

}  // namespace hardware::mali_valhall_jm::layout
