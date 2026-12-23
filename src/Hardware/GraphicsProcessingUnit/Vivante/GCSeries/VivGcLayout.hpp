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

// Image layouts of the GC cores (GCSeries.md section 11 "Image layouts"): the five tilings and their padding, the address of a texel in
// each, the mipmap chain with its 64-byte aligned levels and array layers (and the two-plane storage of emulated 128-bit formats), the
// tiling a new image gets, the sampler's TEXTURE_HALIGN code, and the DRM format modifiers with their tile-status and compression bits and
// the selection order used when importing or exporting.
//
//   Tiled          4x4 pixel tiles, row-major; a row of tiles is 4 x the pixel-row stride.
//   Super-tiled    64x64 super-tiles, row-major; inside, 8x4 groups of 2x4 tiles of 4x4 pixels, row-major at each level.
//   Split          as tiled / super-tiled, every second 4x4 tile on the second pipe's base, the offsets from each base halved (2 pipes).
//
// All sizes are computed in 64-bit arithmetic with overflow checks; an image must stay below 4 GiB. Pure functions and plain data: safe from
// any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::viv_gc {

enum class Tiling : uint8_t { Linear, Tiled, SuperTiled, SplitTiled, SplitSuperTiled };
const char* tiling_name(Tiling tiling);
constexpr bool is_split(Tiling t) { return t == Tiling::SplitTiled || t == Tiling::SplitSuperTiled; }
constexpr bool is_super(Tiling t) { return t == Tiling::SuperTiled || t == Tiling::SplitSuperTiled; }

// The sampler's TEXTURE_HALIGN codes.
enum class Halign : uint8_t { Four = 0, Sixteen = 1, SuperTiled = 2, SplitTiled = 3, SplitSuperTiled = 4 };

// What of the core the layout rules look at.
struct LayoutCaps {
  bool blt = false;                  // chipMinorFeatures5.BLT_ENGINE: the BLT engine replaces the RS
  bool texture_halign = false;       // TEXTURE_HALIGN
  bool super_tiled = false;          // SUPER_TILED
  bool supertiled_texture = false;   // SUPERTILED_TEXTURE
  bool single_buffer = false;        // SINGLE_BUFFER
  bool fast_clear = false;           // FAST_CLEAR
  uint32_t pixel_pipes = 1;
};
// From the 3D view when the core has a vendor-database entry (what the 3D blocks use), else from the feature registers.
LayoutCaps layout_caps(const VivGcIdentity& identity);

inline constexpr uint32_t kTileSize = 4;          // pixels per side of a tile
inline constexpr uint32_t kTilePixels = 16;
inline constexpr uint32_t kSuperTileSize = 64;    // pixels per side of a super-tile
inline constexpr uint32_t kSuperTilePixels = 4096;
inline constexpr uint32_t kLevelAlignment = 64;
inline constexpr uint32_t kMaxLevels = 15;        // up to 16384 x 16384 (TEXTURE_8K / 16K limits)
inline constexpr uint32_t kSplitPipes = 2;        // the split layouts alternate tiles between two pipes

struct Padding {
  uint32_t x = 1, y = 1;   // pixels
};
// The RS alignment rule: the RS is used (no BLT) and the image is not only sampled, or the core has TEXTURE_HALIGN.
constexpr bool rs_align(const LayoutCaps& caps, bool sampler_only) { return !caps.blt && (!sampler_only || caps.texture_halign); }
// The padding of a level (section 11's table). `msaa_x`, `msaa_y` are the sample scale (1, or 2x1 for 2x, 2x2 for 4x). The split layouts
// multiply the height padding by the pipe count.
Padding layout_padding(Tiling tiling, const LayoutCaps& caps, bool sampler_only, uint32_t msaa_x = 1, uint32_t msaa_y = 1);
// The HALIGN code for a tiling with that padding.
Halign halign_code(Tiling tiling, const Padding& padding);

// --- Texel addresses (x, y within the padded level; `stride` is the bytes of one pixel row of the padded width; bpp 1..16).
// Linear: y * stride + x * bpp.
uint64_t linear_offset(uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride);
uint64_t tiled_offset(uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride);
// Section 11's formula: super-tile n = (y / 64) * (padded width / 64) + x / 64 at n * 4096 * bpp, then group, tile and pixel inside it.
uint64_t super_tiled_offset(uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride);
struct SplitAddress {
  uint32_t pipe = 0;     // 0: the first base, 1: the second
  uint64_t offset = 0;   // from that pipe's base
};
// The split layouts: the tile's number in the unsplit layout decides the pipe (even: 0, odd: 1) and the offset is halved.
SplitAddress split_offset(uint64_t unsplit_offset, uint32_t bpp);
// Any tiling: the pipe and the offset from its base (pipe 0 for the unsplit ones).
SplitAddress texel_address(Tiling tiling, uint32_t x, uint32_t y, uint32_t bpp, uint32_t stride);

// --- The mipmap chain.
struct ImageRequest {
  uint32_t width = 0, height = 0;
  uint32_t layers = 1;          // array layers (or the depth of a 3D image with `is_3d`)
  bool is_3d = false;           // the depth halves per level like width and height
  uint32_t levels = 1;          // 1 .. full chain
  uint32_t bpp = 4;             // bytes per pixel: 1, 2, 4, 8 or 16
  bool emulate_128bit = false;  // a 16-bpp format stored as two 8-bpp planes (section 11; the format table's As128Bit*)
  uint32_t samples = 1;         // 1, 2 or 4
  Tiling tiling = Tiling::Linear;
  bool sampler_only = false;    // only sampled (never rendered or resolved to)
};

struct LevelLayout {
  uint32_t width = 0, height = 0;   // the level's size in pixels (sample-scaled)
  uint32_t padded_width = 0, padded_height = 0;
  uint32_t layers = 1;
  uint32_t stride = 0;              // bytes of one pixel row of the padded width
  uint64_t offset = 0;              // from the image's start, 64-byte aligned
  uint64_t layer_stride = 0;        // stride * padded height (the size of one plane of one layer)
  uint64_t size = 0;                // all layers (both planes of an emulated 128-bit format)
  uint64_t second_plane = 0;        // emulated 128-bit: the offset of the second 64-bit plane from the image start; 0 otherwise
  // The stride the RS (or BLT) is given: a row of tiles (4 x stride) for the tiled layouts, the pixel row for linear.
  uint32_t rs_stride = 0;
};

enum class LayoutStatus : uint8_t { Done, BadSize, BadFormat, BadSamples, BadLevels, BadTiling, TooLarge };
const char* layout_status_name(LayoutStatus status);

struct ImageLayout {
  Tiling tiling = Tiling::Linear;
  Padding padding;
  Halign halign = Halign::Four;
  uint32_t bpp = 0;          // the stored bytes per pixel (8 for an emulated 128-bit format)
  uint32_t level_count = 0;
  LevelLayout levels[kMaxLevels];
  uint64_t size = 0;         // the whole image, below 4 GiB
};

// Lays out the image. Refused: a zero or too large size, a bpp other than 1/2/4/8/16 (or emulate_128bit without bpp 16), samples other
// than 1/2/4 (or samples with levels or 3D), more levels than the chain has, a split tiling on a single-pipe core, a total of 4 GiB or more.
[[nodiscard]] LayoutStatus compute_layout(const ImageRequest& request, const LayoutCaps& caps, ImageLayout* layout);

// --- Which tiling a new image gets (section 11).
struct ImageUse {
  bool depth_stencil = false;
  bool scanout = false;            // displayed: stays linear
  bool linear = false;             // asked to be linear (shared with the CPU or another device)
  bool compressed = false;         // a block-compressed format: stays linear
  bool rs_format = false;          // the format has an RS code
  bool blt_format = false;         // the format has a BLT code
  uint32_t bpp = 4;
};
// Whether the RS or the BLT can tile the format (the RS only 16- and 32-bit formats).
bool tileable(const ImageUse& use, const LayoutCaps& caps);
Tiling choose_tiling(const ImageUse& use, const LayoutCaps& caps);

// --- DRM format modifiers.
namespace modifier {
inline constexpr uint64_t kLinear = 0;                        // DRM_FORMAT_MOD_LINEAR
inline constexpr uint64_t kVendorVivante = 0x06;
inline constexpr uint64_t kInvalid = (uint64_t{1} << 56) - 1;  // DRM_FORMAT_MOD_INVALID (0x00FFFFFFFFFFFFFF)
enum class TileStatus : uint8_t { None = 0, Ts64x4 = 1, Ts64x2 = 2, Ts128x4 = 3, Ts256x4 = 4 };   // bytes covered x bits per entry
enum class Compression : uint8_t { None = 0, Dec400 = 1 };
}  // namespace modifier

struct ModifierInfo {
  Tiling tiling = Tiling::Linear;
  modifier::TileStatus ts = modifier::TileStatus::None;
  modifier::Compression compression = modifier::Compression::None;
};
// The modifier of a layout. Linear has no TS or compression bits: Linear with either gives kInvalid.
uint64_t make_modifier(const ModifierInfo& info);
// Decodes a modifier this driver knows; empty for another vendor, unknown bits or values, or TS/compression on linear.
Optional<ModifierInfo> decode_modifier(uint64_t value);

struct ModifierChoice {
  bool shared_ts = false;          // the tile status travels with the image (import/export with a TS plane)
  bool allow_compression = false;  // DEC400 is not described by any source (section 19): callers pass false
  bool tileable = true;            // the format can be super-tiled (tileable() above)
};
// The selection order of section 11: SUPER_TILED (not on split-pipe cores, format tileable) > TILED (not on split-pipe cores) >
// SPLIT_SUPER_TILED (2+ pipes) > SPLIT_TILED (2+ pipes) > LINEAR; among the candidates of that tiling, with FAST_CLEAR and a shared TS the
// highest TS bits, then the highest compression bits. Unknown modifiers in `candidates` are skipped; kInvalid when nothing fits.
uint64_t choose_modifier(ArrayView<const uint64_t> candidates, const LayoutCaps& caps, const ModifierChoice& choice);

}  // namespace hardware::viv_gc
