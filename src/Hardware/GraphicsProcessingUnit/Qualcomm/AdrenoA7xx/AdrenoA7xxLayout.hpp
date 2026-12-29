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

// Memory layouts of the A7xx 3D path. docs/Hardware/Qualcomm/AdrenoA7xx.md section 11 takes the A6xx rules (AdrenoA6xx.md 9.4, 9.5, 11.3) and
// changes the CCU carve-outs (11.4, ccu_layout() in AdrenoA7xxCounters):
//
//   surface_layout()      9.4: linear and TILE6_3 surfaces with their mip levels: pitch alignment (pitchalign + 6), height alignment, the last
//                         level's 4-row alignment, the linear fallback of levels narrower than 16 texels unless the surface is "tile all"
//                         (depth/stencil), the base alignment (64 bytes linear, 4096 tiled).
//   tiled_offset()        9.4: the byte offset of a pixel inside a TILE6_3 level (256-byte blocks with interleaved pixel bits, 4 x 4 macrotiles,
//                         the 4/8-channel and bank swizzles); the CPU uses it to upload and read back tiled surfaces.
//   gmem_layout()         11.3 steps 1-3 and 9.5: the bin size and count of a render pass and where each attachment's bin buffer sits in GMEM
//                         (bases aligned to num_ccu * 4 KiB, colour buffers in order, then depth, then the separate stencil), below the GMEM-mode
//                         CCU carve-out of 11.4 (A7xx: "the space below is free for tiles").
//
//   ubwc_layout()         9.4 "UBWC": the compression block of a surface, the metadata ("flag") plane of every level (pitch aligned to 64 blocks,
//                         rows to 16, or 64 with mip levels after rounding the size to powers of two; each level's slice 4 KiB aligned), all
//                         layers' metadata before the pixel data, and the pixel planes tiled at every level. The 3D device does not use it for its
//                         own images (they are read and written by the CPU, and the compressed encoding is not documented: status file).
//
// Pure functions: no device access, usable from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCatalog.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a7xx {

enum class LayoutStatus : uint8_t {
  Ok,
  BadArgument,   // a zero size, an unsupported bytes-per-pixel, more levels than the size allows, a sample count other than 1, 2, 4, 8
  TooLarge,      // a size that overflows 32-bit pitches or the 64-bit total
  NoFit,         // gmem_layout: no bin size fits the usable GMEM within the chip's tile limits
  NoUbwc,        // ubwc_layout: the surface cannot be compressed (9.4: narrower than 16, a pixel size without a block, a volume with levels)
};
const char* layout_status_name(LayoutStatus status);

inline constexpr uint32_t kMaxSurfaceLevels = 15;   // the descriptor's MIPLVLS field holds levels - 1 in 4 bits
inline constexpr uint32_t kTiledBaseAlign = 4096, kLinearBaseAlign = 64;
inline constexpr uint32_t kLinearFallbackWidth = 16;   // a TILE6_3 level narrower than this is stored linear (unless tile all)

struct SurfaceInput {
  uint32_t width = 0, height = 0;
  uint32_t bytes_per_pixel = 0;   // of one sample: 1, 2, 4, 8, 16 (and the other sizes the 9.4 rules name: 3, 6, 12, 32, 64)
  uint32_t samples = 1;
  uint32_t levels = 1;
  bool tiled = false;             // TILE6_3 wanted (else linear throughout)
  bool depth_stencil = false;     // a depth or stencil surface: always tiled, every level ("tile all")
  bool r8g8 = false;              // the R8G8 class, which 9.4 aligns as one byte per pixel
};

struct SurfaceLevel {
  uint32_t width = 0, height = 0;   // pixels
  uint64_t offset = 0;              // from the surface base
  uint32_t pitch = 0;               // bytes per row
  uint32_t rows = 0;                // the rows the level holds (height aligned)
  uint64_t size = 0;                // pitch * rows
  uint8_t tile_mode = 0;            // kTile6_3 or kTile6Linear (the fallback)
};

struct SurfaceLayout {
  uint32_t cpp = 0;                 // bytes per pixel times samples
  uint32_t cpp_shift = 0;           // log2 of the next power of two of cpp
  uint32_t pitchalign = 0;          // the descriptor's PITCHALIGN: pitches are multiples of 2^(pitchalign + 6)
  uint32_t samples = 1;
  uint32_t levels = 0;
  bool tile_all = false;
  bool r8g8 = false;
  uint32_t base_align = kLinearBaseAlign;
  SurfaceLevel level[kMaxSurfaceLevels];
  uint64_t size = 0;                // every level
  uint8_t tile_mode() const { return level[0].tile_mode; }
};

[[nodiscard]] LayoutStatus surface_layout(const SurfaceInput& input, SurfaceLayout* out);

// The tiled-address parameters of section 9.4 (from UbwcValues: macrotile, highest_bank_bit, swizzle).
struct TileSwizzle {
  bool eight_channel = false;     // the macrotile mode of section 9.4 (UBWC 3.1+); else 4-channel
  uint32_t highest_bank_bit = 0;  // HBB (13 .. 20); 0 disables the bank swizzle
  uint32_t levels = 0;            // enabled swizzle levels: bit 0 level 1, bit 1 level 2, bit 2 level 3
};

// The 256-byte block of a TILE6_3 surface for `cpp` bytes per pixel (R8G8: 16 x 8): width and height in pixels. False for a cpp 9.4 has no
// block for (above 64, or not a power of two).
[[nodiscard]] bool tile_block(uint32_t cpp, bool r8g8, uint32_t* width, uint32_t* height);

// The byte offset of pixel (x, y) from the start of level `level` (inside its pitch and rows). A linear level gives y * pitch + x * cpp. False
// for a pixel or level outside the surface.
[[nodiscard]] bool pixel_offset(const SurfaceLayout& layout, const TileSwizzle& swizzle, uint32_t level, uint32_t x, uint32_t y, uint64_t* offset);

// --- UBWC (9.4) ---------------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kUbwcMetaPitchAlign = 64;      // blocks
inline constexpr uint32_t kUbwcMetaRowAlign = 16;        // blocks, one level
inline constexpr uint32_t kUbwcMetaRowAlignMipped = 64;  // blocks, with mip levels
inline constexpr uint32_t kUbwcMetaSliceAlign = 4096;
inline constexpr uint32_t kMaxUbwcLayers = 2048;

// The compression block of a surface (one metadata byte each) for `bytes_per_pixel` of one sample: 1, 2, 4 -> 16 x 4, 8 -> 8 x 4, 16 -> 4 x 4,
// 32 -> 4 x 2; R8G8 16 x 8; multisampled with at most 2 bytes per sample 2x -> 8 x 4, 4x -> 4 x 4, 8x -> 4 x 2. False where 9.4 gives none (above
// 32 bytes, a size that is not a power of two, multisampled with more than 2 bytes per sample).
[[nodiscard]] bool ubwc_block(uint32_t bytes_per_pixel, uint32_t samples, bool r8g8, uint32_t* width, uint32_t* height);

struct UbwcInput {
  SurfaceInput surface;     // `tiled` and `depth_stencil` are implied: UBWC surfaces are TILE6_3 at every level on the A7xx (no GEN4 fallback)
  uint32_t layers = 1;      // array layers, or the depth of a volume
  bool volume = false;      // a 3D image: no UBWC with mip levels
};

struct UbwcLevel {
  uint32_t meta_pitch = 0;   // bytes per metadata row (one byte per block)
  uint32_t meta_rows = 0;
  uint64_t meta_offset = 0;  // from the start of the layer's metadata
  uint64_t meta_size = 0;    // the level's metadata slice, 4 KiB aligned
};

struct UbwcLayout {
  uint32_t block_w = 0, block_h = 0;
  uint32_t layers = 1;
  UbwcLevel level[kMaxSurfaceLevels];
  uint64_t meta_layer_size = 0;   // every level of one layer; layer n's metadata starts at n * meta_layer_size
  uint64_t meta_size = 0;         // every layer's metadata: the pixel data starts here
  SurfaceLayout pixels;           // one layer of pixels; layer n starts at meta_size + n * pixels.size
  uint64_t size = 0;              // metadata and pixels of every layer
};

[[nodiscard]] LayoutStatus ubwc_layout(const UbwcInput& input, UbwcLayout* out);

// --- GMEM bins (11.3, 9.5) ----------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kMaxGmemBuffers = 10;   // 8 colour, depth, stencil

struct GmemInput {
  uint32_t width = 0, height = 0;          // the render area: the whole framebuffer (11.3)
  uint32_t buffer_cpp[kMaxGmemBuffers] = {};   // bytes per pixel times samples of each attachment in GMEM order (colours, depth, stencil)
  uint32_t buffers = 0;
  uint32_t usable_bytes = 0;               // GMEM below the GMEM-mode CCU carve-out
};

struct GmemLayout {
  uint32_t bin_w = 0, bin_h = 0;
  uint32_t nbins_x = 0, nbins_y = 0;
  uint32_t base[kMaxGmemBuffers] = {};     // GMEM offset of each buffer's bin
  uint32_t end = 0;                        // first byte past the last buffer
  uint32_t page_align = 0;                 // num_ccu * 4 KiB
  uint32_t bins() const { return nbins_x * nbins_y; }
};

// The usable GMEM of a GMEM-mode render pass on `chip`: the offset of the lowest CCU (or attribute-buffer) carve-out of 11.4.
[[nodiscard]] bool gmem_usable_bytes(const ChipConfig& chip, uint32_t* bytes);

// Steps 1-3 of 11.3 with the chip's tile alignment and maxima and the page alignment num_ccu * 4 KiB.
[[nodiscard]] LayoutStatus gmem_layout(const ChipConfig& chip, const GmemInput& input, GmemLayout* out);

}  // namespace hardware::adreno_a7xx
