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

// Image layouts and per-job buffer sizes of V3D (docs/Hardware/Broadcom/VideoCoreVIandVII.md sections 9.5 and 9.6): utiles, UIF blocks, the six
// memory formats and the address of a pixel in each, the UIF height padding, the mipmap chain as the TFU and the TMU expect it (smallest level at
// the lowest address, the level-1 page rule, level 0 moved to a 4 KiB boundary, array/cube and 3D strides), and the tile allocation, tile state and
// overflow sizes of a bin job.
//
// Pure functions on integers: no memory is touched, every size is checked against overflow and a shape the rules do not cover is refused.
#pragma once
#include <stdint.h>

namespace hardware::vc6_v3d {

// The "Memory Format" values of the load/store packets and the TFU (section 9.5).
enum class Tiling : uint8_t { Raster = 0, LinearTile = 1, UbLinear1 = 2, UbLinear2 = 3, UifNoXor = 4, UifXor = 5 };
const char* tiling_name(Tiling tiling);

inline constexpr uint32_t kUtileBytes = 64;
inline constexpr uint32_t kUifBlockBytes = 256;          // 2 x 2 utiles
inline constexpr uint32_t kUifBlockRowBlocks = 4;        // a UIF block row: 4 blocks, 1024 bytes
inline constexpr uint32_t kUifPageBytes = 4096;          // the UIF memory model: 8 banks of 4 KiB pages
inline constexpr uint32_t kPageCacheBlockRows = 32;      // its page cache: 8 x 4 KiB = 32 UIF block rows
inline constexpr uint32_t kUifXorBlockRows = 16;         // odd columns are moved half a page cache (mb_y ^ 16)
inline constexpr uint32_t kPadLowRows = 6;               // section 9.5 step 4: "r < 6: pad by 6 - r"
inline constexpr uint32_t kPadHighRows = 26;             // "r > 26: pad by 32 - r"
inline constexpr uint32_t kMaxLevels = 15;               // 16384 = 2^14 pixels at level 0
inline constexpr uint32_t kMaxImageDimension = 16384;

// Utile size in pixels for a block size in bytes (1, 2, 4, 8 or 16); false for any other size.
struct UtileSize {
  uint32_t width = 0, height = 0;
};
[[nodiscard]] bool utile_size(uint32_t cpp, UtileSize* out);

// One mipmap level as laid out.
struct LevelLayout {
  Tiling tiling = Tiling::Raster;
  uint64_t offset = 0;          // bytes from the start of the image (of layer 0)
  uint32_t width = 0;           // in format blocks, after alignment (the stride is width * cpp)
  uint32_t height = 0;          // in format blocks, after alignment and the UIF pad (the "padded height")
  uint32_t depth = 1;           // depth slices of a 3D image at this level (1 otherwise)
  uint32_t stride = 0;          // bytes per row of blocks
  uint64_t slice_bytes = 0;     // one depth slice: height * stride
  uint32_t ub_pad = 0;          // UIF block rows of padding added below the image (UIF only)
  uint32_t padded_height_ub = 0;  // the height in UIF blocks, what the packets and the TFU call the "padded height" (UIF; 0 otherwise)
};

struct ImageDescription {
  uint32_t width = 0, height = 0, depth = 1;   // pixels at level 0 (depth > 1: a 3D image)
  uint32_t layers = 1;                         // array layers or cube faces (1 for a 3D image)
  uint32_t levels = 1;                         // mipmap levels, 1 .. kMaxLevels
  uint32_t cpp = 4;                            // bytes per format block: 1, 2, 4, 8 or 16
  uint32_t block_width = 1, block_height = 1;  // format block in pixels (compressed formats), 1 for uncompressed
  bool tiled = true;                           // false: every level raster
  bool msaa = false;                           // 4x MSAA: twice as wide and high, always UIF
  bool shared = false;                         // scanned out or exported: level 0 is always UIF (section 12)
  bool one_dimensional = false;                // a 1D raster image: its stride is padded to 64 bytes
  bool three_dimensional = false;              // depth slices instead of layers
};

struct ImageLayout {
  LevelLayout levels[kMaxLevels];
  uint32_t level_count = 0;
  uint32_t cpp = 0;
  uint64_t layer_stride = 0;    // bytes between array layers or cube faces (3D: level 0's slice size)
  uint64_t bytes = 0;           // the whole image, every layer
  bool three_dimensional = false;
};

enum class LayoutError : uint8_t { None, BadSize, BadFormat, TooManyLevels, TooLarge };
const char* layout_error_name(LayoutError error);

// Section 9.5, "How Mesa lays out a mipmapped image", steps 1-8.
[[nodiscard]] LayoutError layout_image(const ImageDescription& image, ImageLayout* out);

// Section 9.5 step 4: the UIF block rows to add below a level `height_ub` UIF block rows high.
uint32_t uif_height_pad(uint32_t height_ub);

// The byte offset of pixel (x, y) (in format blocks) inside one level's slice, by the level's tiling (section 9.5, "Layouts"). False when (x, y) lies
// outside the level.
[[nodiscard]] bool block_offset(const LevelLayout& level, uint32_t cpp, uint32_t x, uint32_t y, uint64_t* out);
// The byte offset of (level, layer or depth slice) from the start of the image (Mesa's layer offset: 3D images step by the level's slice size, arrays
// and cubes by the layer stride). False outside the image.
[[nodiscard]] bool surface_offset(const ImageLayout& image, uint32_t level, uint32_t layer, uint64_t* out);

// --- 9.6 memory a bin job needs

inline constexpr uint32_t kTileStateBytesPerTile = 256;
inline constexpr uint32_t kTileListInitialBlockBytes = 128;   // enum 1 ("64 << enum")
inline constexpr uint32_t kTileListBlockBytes = 64;           // enum 0
inline constexpr uint32_t kTileListInitialBlockEnum = 1;
inline constexpr uint32_t kTileListBlockEnum = 0;
inline constexpr uint64_t kTileAllocPtbChunks = 8192;         // the PTB's first two 4 KiB chunks, taken without OUTOMEM
inline constexpr uint64_t kTileAllocPoolLimit = 512 * 1024;
inline constexpr uint64_t kOverflowBlockBytes = 256 * 1024;   // section 10.3

// layers * tiles_x * tiles_y * 256; 0 when it overflows 32 bits (the GPU address space).
uint64_t tile_state_bytes(uint32_t layers, uint32_t tiles_x, uint32_t tiles_y);
// align(s, 4096) + 8192 + min(s * draws / 2, 512 KiB), s = layers * tiles_x * tiles_y * 128, rounded up to `page_bytes` (a power of two, at least 4096);
// 0 when it overflows 32 bits.
uint64_t tile_alloc_bytes(uint32_t layers, uint32_t tiles_x, uint32_t tiles_y, uint32_t draws, uint64_t page_bytes);

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }
constexpr uint32_t ceil_div(uint32_t value, uint32_t divisor) { return value / divisor + (value % divisor != 0); }
constexpr uint32_t minify(uint32_t size, uint32_t level) {
  const uint32_t v = level >= 32 ? 0 : size >> level;
  return v ? v : 1;
}
constexpr uint32_t next_power_of_two(uint32_t v) {
  if (v <= 1) return 1;
  return v > 0x80000000u ? 0 : 1u << (32 - __builtin_clz(v - 1));
}

}  // namespace hardware::vc6_v3d
