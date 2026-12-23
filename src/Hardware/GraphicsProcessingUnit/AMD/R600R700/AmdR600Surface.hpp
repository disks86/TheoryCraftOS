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

// Surface layout of an R600/R700 (docs/Hardware/AMD/R600R700.md sections 9.4 and 9.5): the pitch, height and base alignment of each
// array mode, the element (block) sizes, the mipmap chain with its per-level offsets and the register encodings of pitch, slice and
// base, the check the command checker makes against a bound surface, and the sizes of the colour (CMASK, FMASK) and depth (HTILE)
// metadata.
//
// Everything here is arithmetic on the tiling facts the engine set-up recorded (AmdR600EngineConfig: banks, tile pipes, group size);
// nothing touches the chip. All sizes are checked against overflow and the hardware limits below.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Engine.hpp"

namespace hardware::amd_r600 {

// ARRAY_MODE values (9.4). 3 and 5 and up are not used on these chips and are refused.
enum class AmdR600ArrayMode : uint8_t { LinearGeneral = 0, LinearAligned = 1, Tiled1DThin = 2, Tiled2DThin = 4 };
[[nodiscard]] bool array_mode_from_field(uint32_t field, AmdR600ArrayMode* mode);

// The banks, pipes and group size the alignment rules use (from the engine set-up, 7.5 / 7.6).
struct AmdR600Tiling {
  uint32_t banks = 4;          // B: 4 or 8
  uint32_t pipes = 1;          // P: 1, 2, 4 or 8
  uint32_t group_bytes = 256;  // G
  static AmdR600Tiling from(const AmdR600EngineConfig& config) { return {config.banks, config.tile_pipes, config.group_bytes}; }
  bool valid() const;
};

// An element: `width` x `height` pixels stored in `bytes` (1 x 1 for plain formats, 2 x 1 for GB_GR/BG_RG, 4 x 4 for BC1 to BC5).
struct AmdR600Block {
  uint8_t width = 1;
  uint8_t height = 1;
  uint8_t bytes = 4;   // bpe: 1, 2, 4, 8, 12 or 16
  bool valid() const;
};
// 9.4 element sizes: the bpe of a plain format of `bits` bits per pixel (8 -> 1, 16 -> 2, 24 and 32 -> 4, 48 and 64 -> 8, 96 -> 12,
// 128 -> 16). False for any other size.
[[nodiscard]] bool element_bytes_for_bits(uint32_t bits, uint32_t* bytes);
inline constexpr AmdR600Block kBlockSubsampled{2, 1, 4};   // GB_GR, BG_RG
inline constexpr AmdR600Block kBlockBc1Bc4{4, 4, 8};
inline constexpr AmdR600Block kBlockBc2Bc3Bc5{4, 4, 16};

// 9.4 alignment table: pitch and height in elements, base in bytes.
struct AmdR600Alignment {
  uint32_t pitch = 1;
  uint32_t height = 1;
  uint64_t base = 1;
};
// `samples` 1, 2, 4 or 8. False for an invalid mode, tiling, bpe or sample count.
[[nodiscard]] bool surface_alignment(AmdR600ArrayMode mode, const AmdR600Tiling& tiling, uint32_t bpe, uint32_t samples,
                                     AmdR600Alignment* out);

enum class AmdR600SurfaceKind : uint8_t { Plain2D, Array, Cube, Volume };

struct AmdR600SurfaceDesc {
  AmdR600ArrayMode mode = AmdR600ArrayMode::LinearAligned;
  AmdR600SurfaceKind kind = AmdR600SurfaceKind::Plain2D;
  AmdR600Block block;
  uint32_t width = 1;     // pixels of level 0
  uint32_t height = 1;
  uint32_t depth = 1;     // Volume: depth of level 0; Array: layers; Cube and Plain2D: 1
  uint32_t levels = 1;
  uint32_t samples = 1;
};

// The hardware limits these checks enforce (the 3D engine's 8192 x 8192 textures, 2048 array layers, 14 mip levels).
inline constexpr uint32_t kMaxSurfaceDimension = 8192;
inline constexpr uint32_t kMaxSurfaceLayers = 8192;
inline constexpr uint32_t kMaxSurfaceLevels = 14;

struct AmdR600Level {
  uint64_t offset = 0;       // bytes from the base of the surface (level 0 at 0; level 1 at the next base-aligned offset)
  uint64_t bytes = 0;        // the whole level: every slice, face or layer, every sample
  uint32_t width = 1;        // pixels (max(1, w >> level), a power of two above level 0)
  uint32_t height = 1;
  uint32_t depth = 1;        // slices of this level (faces 6 for cubes, layers for arrays, minified depth for volumes)
  uint32_t pitch = 1;        // elements per row, aligned
  uint32_t aligned_height = 1;   // element rows, aligned
};

struct AmdR600SurfaceLayout {
  AmdR600Alignment align;
  AmdR600Level levels[kMaxSurfaceLevels];
  uint32_t level_count = 0;
  uint64_t base_bytes = 0;   // level 0
  uint64_t mip_bytes = 0;    // levels 1 and up (from levels[1].offset; 0 with one level)
  uint64_t total_bytes = 0;  // everything, from the base
  // Register fields of level 0 (9.4 "Register encodings"). Pitch and slice are in pixels for element sizes of one pixel; for block
  // formats they count blocks, as the texture unit addresses them.
  uint32_t pitch_field() const { return levels[0].pitch / 8 - 1; }
  uint32_t slice_field() const {
    return static_cast<uint32_t>(uint64_t{levels[0].pitch} * levels[0].aligned_height / 64 - 1);
  }
};

enum class AmdR600SurfaceStatus : uint8_t { Ok, BadMode, BadTiling, BadBlock, BadSamples, BadSize, TooLarge };
const char* surface_status_name(AmdR600SurfaceStatus status);

// 9.4 mipmaps: lays out every level. Samples above 1 are allowed only for Plain2D and Array with one level.
[[nodiscard]] AmdR600SurfaceStatus surface_layout(const AmdR600SurfaceDesc& desc, const AmdR600Tiling& tiling, AmdR600SurfaceLayout* out);

// Base address field (address >> 8) and the reverse.
constexpr uint32_t base_field(uint64_t address) { return static_cast<uint32_t>(address >> 8); }

// The checker's test of a bound surface (9.4 / 10.9): `pitch` (elements) and `height` (element rows) as programmed must be multiples
// of the alignment, `offset` (bytes inside the buffer) a multiple of the base alignment, and `slices` slices of pitch * height * bpe *
// samples bytes must fit in `buffer_bytes` from `offset`.
struct AmdR600SurfaceCheck {
  AmdR600ArrayMode mode = AmdR600ArrayMode::LinearAligned;
  uint32_t bpe = 4;
  uint32_t samples = 1;
  uint32_t pitch = 0;
  uint32_t height = 0;
  uint32_t slices = 1;
  uint64_t offset = 0;
  uint64_t buffer_bytes = 0;
};
[[nodiscard]] AmdR600SurfaceStatus check_surface(const AmdR600SurfaceCheck& check, const AmdR600Tiling& tiling);

// 9.5 metadata.
inline constexpr uint32_t kPipeInterleaveBytes = 256;   // I
inline constexpr uint8_t kClearedCmaskByte = 0xCC;      // a dummy CMASK is filled with this

struct AmdR600Cmask {
  uint32_t macro_width = 0;    // pixels
  uint32_t macro_height = 0;
  uint32_t width = 0;          // the surface rounded up to the macro tile
  uint32_t height = 0;
  uint64_t slice_bytes = 0;
  uint64_t bytes = 0;          // all slices
  uint32_t alignment = 0;
  uint32_t block_max = 0;      // CMASK_BLOCK_MAX
};
[[nodiscard]] bool cmask_layout(uint32_t width, uint32_t height, uint32_t slices, const AmdR600Tiling& tiling, AmdR600Cmask* out);

struct AmdR600Fmask {
  uint32_t bpe = 0;            // the doubled element size (2 for 2 and 4 samples, 8 for 8 samples)
  uint32_t pitch = 0;          // elements, 2D-tiled alignment
  uint32_t aligned_height = 0;
  uint64_t slice_bytes = 0;
  uint64_t bytes = 0;
  uint64_t alignment = 0;
  uint32_t tile_max = 0;       // FMASK_TILE_MAX
};
// `samples` 2, 4 or 8 (FMASK exists only for MSAA surfaces).
[[nodiscard]] bool fmask_layout(uint32_t width, uint32_t height, uint32_t slices, uint32_t samples, const AmdR600Tiling& tiling,
                                AmdR600Fmask* out);

struct AmdR600Htile {
  uint32_t cache_width = 0;    // tiles of 8 x 8 pixels per HTILE cache line
  uint32_t cache_height = 0;
  uint32_t width = 0;          // pixels, rounded up
  uint32_t height = 0;
  uint64_t slice_bytes = 0;
  uint64_t bytes = 0;
};
// False when the surface may not have HTILE (R6xx above 7680 pixels in either dimension, quirk of section 16) or for bad input.
[[nodiscard]] bool htile_layout(uint32_t width, uint32_t height, uint32_t slices, bool r6xx, const AmdR600Tiling& tiling, AmdR600Htile* out);

}  // namespace hardware::amd_r600
