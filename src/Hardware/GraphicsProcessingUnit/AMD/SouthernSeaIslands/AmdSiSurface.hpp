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

// Surface layout and tiled addressing of docs/Hardware/AMD/SouthernSeaIslands.md sections 9.8 to 9.10:
//   - the fields of a tile-mode word (GFX6, GFX7) and of a GFX7 macro-tile word, the array-mode classes, GB_ADDR_CONFIG;
//   - the tile parameters of an entry (pipes, banks, bank width and height, macro aspect, tile split; the GFX7 macro-tile index);
//   - the layout of a surface and its mip levels for every array mode (linear general and aligned, 1D, 2D, 3D, PRT), with the
//     parameter adjustments, the DRAM row limit, the mip degrade rules, power-of-two padding, PRT 64 KiB alignment and 96-bit elements;
//   - the element address of 9.9 (linear, micro tiles of every type, tile split, macro tiles, pipe and bank functions, swizzles);
//   - the HTILE, CMASK and FMASK sizes of 9.10, the FMASK formats and tile modes, the metadata element address;
//   - the PRT tile shapes, the PRT tile-mode indices of GFX6 and Mesa's default tile indices.
//
// Everything here is arithmetic on the tables programmed at init (AmdSiGfx); nothing touches the hardware. Every function refuses
// (an empty Optional) what the document does not define: element sizes other than 1 to 128 bits in powers of two (and 96-bit linear),
// micro-tile types without an index table for the element size, pipe configurations that are not listed, coordinates outside the surface.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_si {

// 9.8 ARRAY_MODE.
enum class ArrayMode : uint8_t {
  LinearGeneral = 0, LinearAligned = 1, Tiled1DThin1 = 2, Tiled1DThick = 3, Tiled2DThin1 = 4, PrtTiledThin1 = 5, Prt2DTiledThin1 = 6,
  Tiled2DThick = 7, Tiled2DXThick = 8, PrtTiledThick = 9, Prt2DTiledThick = 10, Prt3DTiledThin1 = 11, Tiled3DThin1 = 12,
  Tiled3DThick = 13, Tiled3DXThick = 14, Prt3DTiledThick = 15,
};
// 9.8 MICRO_TILE_MODE (GFX6, 0-3) and MICRO_TILE_MODE_NEW (GFX7, 0-4).
enum class MicroTileType : uint8_t { Display = 0, Thin = 1, Depth = 2, Rotated = 3, Thick = 4 };
// 9.8 PIPE_CONFIG register values.
enum class PipeConfig : uint8_t {
  P2 = 0, P4_8x16 = 4, P4_16x16 = 5, P4_16x32 = 6, P4_32x32 = 7, P8_16x16_8x16 = 8, P8_16x32_8x16 = 9, P8_32x32_8x16 = 10,
  P8_16x32_16x16 = 11, P8_32x32_16x16 = 12, P8_32x32_16x32 = 13, P8_32x64_32x32 = 14, P16_32x32_8x16 = 16, P16_32x32_16x16 = 17,
};

inline constexpr uint32_t kPipeInterleaveBytes = 256;  // 9.9: I on every chip of these families
inline constexpr uint32_t kPrtTileBytes = 65536;
inline constexpr uint32_t kMaxSurfaceDimension = 16384;
inline constexpr uint32_t kMaxSurfaceSlices = 8192;
inline constexpr uint32_t kMaxMipLevels = 15;
// The pseudo-index "linear general" of 9.8 (2 banks, bank width and height 1, aspect 1, tile split 64, P2).
inline constexpr uint32_t kLinearGeneralIndex = 0xFFFFFFFFu;

// The raw fields of a tile-mode word (9.8). GFX6 words have no micro_new / sample_split, GFX7 words no bank fields.
struct TileModeFields {
  uint8_t micro_tile_mode = 0;      // 1:0 (GFX6)
  uint8_t array_mode = 0;           // 5:2
  uint8_t pipe_config = 0;          // 10:6
  uint8_t tile_split = 0;           // 13:11
  uint8_t bank_width = 0;           // 15:14 (GFX6)
  uint8_t bank_height = 0;          // 17:16 (GFX6)
  uint8_t macro_tile_aspect = 0;    // 19:18 (GFX6)
  uint8_t num_banks = 0;            // 21:20 (GFX6)
  uint8_t micro_tile_mode_new = 0;  // 24:22 (GFX7)
  uint8_t sample_split = 0;         // 26:25 (GFX7)
};
TileModeFields decode_tile_mode(uint32_t word);
// GFX7 GB_MACROTILE_MODE: bank width 1:0, bank height 3:2, macro aspect 5:4, banks 7:6.
struct MacroTileFields {
  uint8_t bank_width = 0;
  uint8_t bank_height = 0;
  uint8_t macro_tile_aspect = 0;
  uint8_t num_banks = 0;
};
MacroTileFields decode_macro_tile_mode(uint32_t word);

// GB_ADDR_CONFIG (9.8).
struct AddrConfig {
  uint32_t pipes = 0;                 // NUM_PIPES 2:0, 1 << code
  uint32_t pipe_interleave_bytes = 0; // PIPE_INTERLEAVE_SIZE 6:4, 256 << code
  uint32_t bank_interleave = 0;       // BANK_INTERLEAVE_SIZE 10:8 (code)
  uint32_t shader_engines_code = 0;   // NUM_SHADER_ENGINES 13:12 (code; 9.8 gives no decoding)
  uint32_t shader_engine_tile_size = 0;  // 18:16 (code)
  uint32_t gpus = 0;                  // NUM_GPUS 22:20 (code)
  uint32_t multi_gpu_tile_size = 0;   // 25:24 (code)
  uint32_t row_size = 0;              // ROW_SIZE 29:28 (code)
  bool num_lower_pipes = false;       // 30
};
AddrConfig decode_addr_config(uint32_t gb_addr_config);

// Array-mode classes.
uint32_t array_mode_thickness(ArrayMode mode);  // 1, 4 (thick) or 8 (xthick)
bool array_mode_is_linear(ArrayMode mode);
bool array_mode_is_1d(ArrayMode mode);
bool array_mode_is_macro(ArrayMode mode);        // 2D, 3D and PRT modes (4 to 15)
bool array_mode_is_3d(ArrayMode mode);           // 11 to 15
bool array_mode_is_prt(ArrayMode mode);          // 5, 6, 9, 10, 11, 15
// Pipes of a PIPE_CONFIG value (P2 = 2 ... P16 = 16); empty for values 9.8 does not list.
[[nodiscard]] Optional<uint32_t> pipe_config_pipes(uint32_t pipe_config);

// The parameters of one tile-mode entry for one surface (9.8 "Tile parameters of an entry").
struct TileInfo {
  ArrayMode array_mode = ArrayMode::LinearGeneral;
  MicroTileType micro = MicroTileType::Display;
  uint8_t pipe_config = 0;
  uint32_t pipes = 2;
  uint32_t banks = 2;
  uint32_t bank_width = 1;
  uint32_t bank_height = 1;
  uint32_t macro_aspect = 1;
  uint32_t tile_split_bytes = 64;
  uint32_t macro_index = 0;  // GFX7 macro-tile index used (0 on GFX6 and for modes without macro tiles)
};

struct TileQuery {
  uint32_t index = 0;               // tile-mode index 0-31, or kLinearGeneralIndex
  uint32_t bits_per_element = 32;
  uint32_t samples = 1;
  bool prt = false;                 // GFX7: the PRT macro-tile entries (index + 8)
  uint32_t fmask_selection_bits = 0;  // GFX7 FMASK: the selection value of 9.10 step 1 (0 = not an FMASK)
};

// One mip level of a surface (9.8). Pitch and height are in elements; slices are aligned to the thickness.
struct LevelLayout {
  uint64_t offset = 0;          // from the surface base, aligned to base_alignment
  uint32_t width = 0;           // the level's size before alignment (after power-of-two padding)
  uint32_t height_unaligned = 0;
  uint32_t pitch = 0;
  uint32_t height = 0;
  uint32_t slices = 0;
  uint64_t slice_bytes = 0;     // pitch * height * bits * samples / 8
  uint64_t size = 0;            // slice_bytes * slices
  uint64_t base_alignment = 0;
  uint32_t macro_width = 0;     // macro-tiled modes: W and Hm of 9.9 step 3 (0 otherwise)
  uint32_t macro_height = 0;
  uint32_t tile_bytes = 0;      // macro-tiled modes: min(tile split, micro tile bytes)
  TileInfo tile;                // the parameters after the adjustments of 9.8 (array mode after the degrade rules)
};

struct SurfaceDesc {
  uint32_t width = 1;
  uint32_t height = 1;
  uint32_t depth = 1;           // 3D textures: depth, halved per level
  uint32_t array_layers = 1;    // arrays and cube faces: kept per level
  uint32_t levels = 1;
  uint32_t samples = 1;
  uint32_t bits_per_element = 32;  // 1, 2, 4, 8, 16, 32, 64, 128, or 96 (linear aligned only)
  uint32_t tile_index = 0;      // 0-31 or kLinearGeneralIndex
  bool is_depth = false;
  bool has_stencil = false;     // depth with stencil: 1D slices also aligned for the 8-bit stencil plane
  bool prt = false;
  uint32_t fmask_selection_bits = 0;  // GFX7 FMASK layouts only (fmask_layout() sets it)
};

struct SurfaceLayout {
  uint32_t level_count = 0;
  LevelLayout levels[kMaxMipLevels];
  uint64_t total_bytes = 0;
  uint64_t base_alignment = 0;  // the largest level alignment
  uint32_t bits_per_element = 0;  // as laid out: 96-bit surfaces are 32-bit elements three times as wide
  uint32_t width_multiplier = 1;  // 3 for 96-bit surfaces
};

// 9.9: the address of one element. Coordinates are in the level's elements (for 96-bit surfaces, 32-bit units).
struct ElementCoord {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t z = 0;       // slice
  uint32_t sample = 0;
};
struct Swizzle {
  uint32_t pipe = 0;
  uint32_t bank = 0;
};
// The bit address relative to the level's base (byte = bits / 8; below-8-bit formats use the remainder). Empty when the coordinate is
// outside the level or the micro-tile type has no index table for the element size.
[[nodiscard]] Optional<uint64_t> element_bit_address(const LevelLayout& level, uint32_t bits_per_element, uint32_t samples, const ElementCoord& coord,
                                       const Swizzle& swizzle = {});
// The parts of the computation on their own (tests and the DMA tiled copies use them).
[[nodiscard]] Optional<uint32_t> micro_tile_element_index(MicroTileType micro, uint32_t thickness, uint32_t bits_per_element, uint32_t x, uint32_t y,
                                            uint32_t z);
[[nodiscard]] Optional<uint32_t> pipe_from_coord(uint32_t pipe_config, uint32_t x, uint32_t y);
uint32_t bank_from_coord(uint32_t banks, uint32_t bank_width, uint32_t pipes, uint32_t bank_height, uint32_t pipe_config, uint32_t x,
                         uint32_t y);
// Base swizzle (9.9): pipe swizzle from the low log2 p bits of base / 256, bank swizzle from the next log2 b bits.
Swizzle base_swizzle(uint64_t base, uint32_t pipes, uint32_t banks);
// The swizzle of slice `slice` of a cube map or 3D texture addressed as separate surfaces (9.9).
Swizzle slice_swizzle(const TileInfo& tile, Swizzle base, uint32_t slice);

// 9.10 metadata.
struct MetadataLayout {
  uint32_t pitch = 0;          // aligned pitch and height (elements) of the surface the metadata covers
  uint32_t height = 0;
  uint32_t macro_width = 0;    // HTILE macro tile, or CMASK cache line, in pixels
  uint32_t macro_height = 0;
  uint64_t slice_bytes = 0;
  uint64_t size = 0;
  uint64_t base_alignment = 0;
  uint32_t slice_register = 0; // CMASK: CB_COLORn_CMASK_SLICE = slice bytes / 128 - 1 (0 for HTILE)
  uint8_t pipe_config = 0;
  uint32_t pipes = 0;
};
enum class MetadataKind : uint8_t { Htile, Cmask };

// Bits and samples of the FMASK surface (9.10 step 1, GFX6 table, also used on GFX7).
struct FmaskFormat {
  uint32_t bits_per_element = 0;
  uint32_t samples = 0;
};
[[nodiscard]] Optional<FmaskFormat> fmask_format(uint32_t samples, uint32_t fragments, bool resolved);
// GFX7 macro-tile selection value of 9.10 step 1.
Optional<uint32_t> fmask_gfx7_selection_bits(uint32_t samples, uint32_t fragments);

struct FmaskLayout {
  SurfaceLayout surface;
  FmaskFormat format;
  uint32_t tile_index = 0;
  uint32_t slice_tile_max = 0;  // CB_COLORn_FMASK_SLICE.TILE_MAX = pitch * height / 64 - 1
  uint32_t pitch_tile_max = 0;  // GFX7 CB_COLORn_PITCH.FMASK_TILE_MAX = pitch / 8 - 1
  uint32_t bank_height_code = 0;  // GFX6 CB_COLORn_ATTRIB.FMASK_BANK_HEIGHT (log2 of the FMASK bank height)
};

// 9.10 metadata element address: pixel (x, y) of slice s.
[[nodiscard]] Optional<uint64_t> metadata_bit_address(MetadataKind kind, const MetadataLayout& layout, uint32_t x, uint32_t y, uint32_t slice);
// 9.10: the linear-layout metadata macro tile, 32 or 64 pixels square.
uint32_t metadata_linear_tile_size(Generation generation, uint32_t pipe_config);

// PRT tile shape in pixels (9.10 "Partially resident textures").
struct PrtShape {
  uint32_t width = 0;
  uint32_t height = 0;
};
[[nodiscard]] Optional<PrtShape> prt_tile_shape(uint32_t bits_per_element, bool block_compressed, uint32_t fragments, bool one_dimensional);
// GFX6 PRT tile-mode indices (depth 16 and 32 bits; colour 8 to 128 bits).
Optional<uint32_t> gfx6_prt_tile_index(bool depth, uint32_t bits_per_element);
// Mesa's tile index (9.8) for colour surfaces: 1D or 2D, display or thin.
uint32_t default_tile_index(Generation generation, bool tiled_2d, bool display, uint32_t bits_per_element);
// GFX6 FMASK tile index by the FMASK pixel size (bits * samples) of 9.10 step 2.
Optional<uint32_t> gfx6_fmask_tile_index(uint32_t pixel_bits);

class AmdSiSurfaceLayout {
 public:
  // The tables programmed by AmdSiGfx (ROW entries resolved), the DRAM row size in bytes (64 << row_tile_split_code) and the chip's
  // tile pipes (section 3).
  AmdSiSurfaceLayout(Generation generation, const TileModes& tiles, uint32_t row_bytes, uint32_t chip_pipes);

  Generation generation() const { return generation_; }
  uint32_t row_bytes() const { return row_bytes_; }

  [[nodiscard]] Optional<TileInfo> tile_info(const TileQuery& query) const;
  [[nodiscard]] Optional<SurfaceLayout> layout(const SurfaceDesc& desc) const;
  // The FMASK of a multisampled colour surface (`color` with its sample count and tile index) with `fragments` fragments.
  [[nodiscard]] Optional<FmaskLayout> fmask_layout(const SurfaceDesc& color, uint32_t fragments, bool resolved) const;
  // HTILE of a depth level, CMASK of a colour level, `slices` slices.
  [[nodiscard]] Optional<MetadataLayout> htile_layout(const LevelLayout& depth, uint32_t slices) const;
  [[nodiscard]] Optional<MetadataLayout> cmask_layout(const LevelLayout& color, uint32_t slices) const;

 private:
  [[nodiscard]] Optional<LevelLayout> layout_level(const SurfaceDesc& desc, const TileInfo& entry, uint32_t level, uint32_t width,
                                                   uint32_t height, uint32_t slices) const;

  Generation generation_;
  TileModes tiles_;
  uint32_t row_bytes_;
  uint32_t chip_pipes_;
};

}  // namespace hardware::amd_si
