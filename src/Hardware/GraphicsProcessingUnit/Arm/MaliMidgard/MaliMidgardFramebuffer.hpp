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

// The framebuffer descriptors (docs/Hardware/Arm/MaliMidgard.md 11.8; Descriptors companion "Framebuffer Parameters", "ZS CRC Extension",
// "RGB Render Target", "AFBC RGB Render Target", "Framebuffer Pointer"): the v4 single-target SFBD (320 bytes) and the v5 multiple-target MFBD
// with its tagged pointer, the tile-size selection of v5, the tile-enable map of v5 fragment jobs, and the reference's fixed choices (tie-break
// rule, dithering, clean-pixel write on cleared targets, raw formats for targets that are not blendable). Each descriptor embeds the Local
// Storage descriptor (MaliMidgardLocalStorage.hpp) and the tiler context (MaliMidgardTiler.hpp), which the caller passes in already planned.
//
// Pure encoders: every input is checked, the whole descriptor is written (zeroing the words not set), nothing is written on a refusal.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardLocalStorage.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardTiler.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_midgard::framebuffer {

inline constexpr uint32_t kSfbdWords = 80;                 // 320 bytes
inline constexpr uint32_t kMfbdBaseBytes = 128;            // LS, parameters, tiler context, weights
inline constexpr uint32_t kExtensionBytes = 64;
inline constexpr uint32_t kRenderTargetBytes = 64;
inline constexpr uint32_t kMaxRenderTargets = 8;
inline constexpr uint32_t kMaxTilePixels = 256;            // 16 x 16, the largest effective tile on Midgard
inline constexpr uint32_t kRawTileBytesUnit = 8;           // bits per byte (RAWn holds n bits)
inline constexpr uint32_t kAfbcChunkSize = 9;              // Mesa's constant (11.11; unit not described)

// Bytes of an MFBD with `targets` render targets, with or without the ZS/CRC extension.
constexpr uint32_t mfbd_bytes(uint32_t targets, bool extension) {
  return kMfbdBaseBytes + (extension ? kExtensionBytes : 0) + kRenderTargetBytes * targets;
}
// The tagged MFBD pointer (11.8): bit 0 = 1, bit 1 = extension present, bits [5:2] = targets - 1. Empty for a misaligned address or a bad count.
[[nodiscard]] Optional<uint64_t> mfbd_pointer(uint64_t mfbd, uint32_t targets, bool extension);

// The sample pattern / layout for a sample count (1, 4, 8, 16), the tie-break rule (16x: "minus 180 out, 0 in").
struct SampleSetup {
  uint32_t log2_samples = 0;
  uint32_t v5_pattern = 0;     // Sample Pattern (v5)
  uint32_t v4_layout = 0;      // Sample Layout (v4 SFBD)
  uint32_t tie_break = 0;      // Tie-Break Rule
};
[[nodiscard]] Optional<SampleSetup> sample_setup(uint32_t samples, uint8_t architecture);

// One colour target as the writeback sees it.
struct ColorTarget {
  bool present = false;            // false: a discarded or missing slot (RGBA8 internal, dithering on, writes off)
  uint32_t internal_format = 1;    // Color Buffer Internal Format (formats::find_blendable()->internal, or a raw_internal_format())
  uint32_t writeback_format = 0;   // Color Format of the architecture (writeback_v5/v4, or raw_writeback_v5/v4)
  uint32_t tile_bytes = 4;         // tile-buffer bytes per sample of the internal format: 4 for the blendable ones, n / 8 for RAWn
  uint32_t swizzle = 0;            // the render swizzle: formats::inverse_swizzle() of the format's texture swizzle
  bool srgb = false;
  uint32_t block_format = 2;       // Block Format: 0 u-interleaved, 2 linear, 3 AFBC (v5)
  uint32_t msaa = 0;               // MSAA: Single for one sample; Average (resolve on writeback) or Multiple otherwise
  uint64_t base = 0;               // writeback surface (AFBC: the header)
  uint32_t row_stride = 0;
  uint32_t surface_stride = 0;
  bool write = true;               // write the tile back
  bool preload = false;            // load the surface into the tile buffer first (not with clear, not with AFBC)
  bool clear = false;              // start from clear_words (which overlay the preload buffer)
  uint32_t clear_words[4] = {};
  bool dither = true;
  // AFBC (v5): body address and size (surface stride - body offset), the colour transform.
  uint64_t afbc_body = 0;
  uint32_t afbc_body_size = 0;
  bool afbc_ytr = false;
};

struct DepthStencilTarget {
  bool depth = false, stencil = false;
  // Depth, or packed depth/stencil.
  uint32_t zs_format = 0;          // ZS Format
  uint32_t zs_block_format = 2;
  uint32_t zs_bytes = 4;           // tile-buffer bytes per sample (tile-size selection)
  uint64_t zs_base = 0;
  uint32_t zs_row_stride = 0, zs_surface_stride = 0;
  bool zs_write = true, zs_preload = false;
  bool z_clear = false;
  uint32_t z_clear_bits = 0x3F800000;   // IEEE binary32 (1.0)
  uint32_t v5_z_internal = 1;      // Z Internal Format (v5): 0 D16, 1 D24, 2 D32
  // AFBC depth (v5, zs_block_format 3): zs_base is the header; the body and its size (surface stride - body offset).
  uint64_t zs_afbc_body = 0;
  uint32_t zs_afbc_body_size = 0;
  // Separate stencil (S Target / S writeback); 0 base: stencil is part of the ZS surface.
  uint32_t s_format = 0;           // S Format
  uint32_t s_block_format = 2;
  uint64_t s_base = 0;
  uint32_t s_row_stride = 0, s_surface_stride = 0;
  bool s_write = true, s_preload = false;
  bool s_clear = false;
  uint8_t s_clear_value = 0;
};

struct Crc {
  bool enable = false;             // used only with 16 x 16 tiles and one render target (11.8)
  uint64_t base = 0;
  uint32_t row_stride = 0;
  bool read = true, write = true;
};

struct Pass {
  uint32_t width = 0, height = 0;  // pixels, 1 to 65536
  uint32_t samples = 1;
  ColorTarget color[kMaxRenderTargets];
  uint32_t color_count = 1;        // render-target slots (v4: exactly 1)
  DepthStencilTarget zs;
  Crc crc;
  local_storage::LocalStorage local_storage;
  tiler::Plan tiler;
  uint64_t polygon_list = 0, heap_start = 0, heap_end = 0;
};

// The v5 tile-size selection (11.8). `colour_budget`, `depth_budget`: half the model's tile buffers on v5.
struct TileSize {
  uint32_t tile_pixels = 0;        // 16 to 256, a power of two
  uint32_t bytes_per_pixel = 0;    // colour, all targets x samples
  uint32_t colour_allocation = 0;  // bytes per tile, 1 KiB multiple
  uint32_t offsets[kMaxRenderTargets] = {};   // internal buffer offset of each target
};
[[nodiscard]] Optional<TileSize> select_tile_size(const Pass& pass, uint32_t colour_budget, uint32_t depth_budget, bool downsampling = false);

// What the encoders decided, for the caller (fragment job, CRC buffer use).
struct Encoded {
  uint64_t pointer = 0;            // v4: the SFBD address; v5: the tagged MFBD pointer
  uint32_t bytes = 0;              // the descriptor's size
  bool crc_used = false;
  uint32_t tile_pixels = 256;
};

// v4: one colour target (color_count 1), tiles always 16 x 16. `sfbd` is the descriptor's GPU address (64-byte aligned).
[[nodiscard]] bool encode_sfbd(Words words, uint64_t sfbd, const Pass& pass, Encoded* out);
// v5: 1 to 8 targets; `colour_budget`/`depth_budget` from the product (half of its tile buffers).
[[nodiscard]] bool encode_mfbd(Words words, uint64_t mfbd, const Pass& pass, uint32_t colour_budget, uint32_t depth_budget, Encoded* out);

// --- The tile-enable map of v5 fragment jobs (11.8): one bit per 32 x 32 region, rows of align(ceil(width / 256), 64) bytes.
struct TileEnableMap {
  uint32_t row_stride = 0;         // bytes (fits the 8-bit payload field)
  uint32_t rows = 0;
  uint32_t bytes() const { return row_stride * rows; }
};
[[nodiscard]] Optional<TileEnableMap> tile_enable_map(uint32_t width, uint32_t height);
// Sets the bits of every region a rectangle [x0, x1) x [y0, y1) touches (clipped to the frame). False: the map view is too small.
[[nodiscard]] bool mark_damage(ArrayView<uint8_t> map, const TileEnableMap& layout, uint32_t width, uint32_t height, uint32_t x0, uint32_t y0,
                               uint32_t x1, uint32_t y1);

}  // namespace hardware::mali_midgard::framebuffer
