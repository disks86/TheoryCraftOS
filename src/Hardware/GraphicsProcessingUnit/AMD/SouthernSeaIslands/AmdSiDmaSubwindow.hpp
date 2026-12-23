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

// The rectangle copies of the copy engines (docs/Hardware/AMD/SouthernSeaIslands.md sections 10.8 and 10.9):
//   - GFX6 DMA COPY sub-commands 0x41 (linear sub-rectangle), 0x49 (linear/tiled sub-rectangle) and 0x4D (tiled-to-tiled
//     sub-rectangle), with the width defect of the sub-rectangle copies (a width that is a multiple of 0x4000 >> log2(bytes per
//     element) is sent as two packets, the last 8 elements apart);
//   - GFX7 SDMA COPY sub-opcodes 4 (linear sub-window), 5 (tiled sub-window) and 6 (tile-to-tile), with the requirements of 10.9
//     (field limits, alignments, the Bonaire / Kaveri / Kabini edge rules, the linear-access granularity of the tiled sub-window).
//
// The 0x08 tiled copy of 10.8 is not emitted: 10.8 records random lock-ups with it and PAL uses 0x49 for every linear/tiled copy. The
// frame-to-field, broadcast and tile-unit sub-commands (0x48, 0x4B, 0x4C, 0x4F) and COPY_STRUCT are not emitted either: their tiling words
// have no source (10.8, 10.9), and 0x41, 0x49 and 0x4D cover every copy a driver makes.
//
// The tiled side is a mip level laid out by AmdSiSurfaceLayout (its TileInfo after the adjustments of 9.8 gives the tiling fields).
// Coordinates, pitches and sizes are in elements. A copy whose arguments the packet cannot carry or the document does not allow is not
// written and makes the writer fail; the packets of one copy are written all or none.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDmaPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiSurface.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_si {

// A linear surface: element (x, y, z) is at address + (z * slice_pitch + y * pitch + x) * bytes per element. `size` bytes from `address`
// are mapped; every byte a copy reads or writes must be inside them (for the GFX7 tiled sub-window, the granularity-widened range).
struct DmaLinearSurface {
  uint64_t address = 0;
  uint64_t size = 0;
  uint32_t pitch = 0;        // elements per row
  uint64_t slice_pitch = 0;  // elements per slice
};

// A tiled mip level: `address` is the level's base (256-byte aligned), `pitch` and `aligned_height` the level's aligned size, `width` and
// `height` its size before alignment (the tile-to-tile copy may round a rectangle that ends there up to 8), `slices` its slices.
struct DmaTiledSurface {
  uint64_t address = 0;
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t pitch = 0;
  uint32_t aligned_height = 0;
  uint32_t slices = 0;
  TileInfo tile;
};
// The level `level` of a surface placed at `surface_base`.
DmaTiledSurface dma_tiled_level(uint64_t surface_base, const LevelLayout& level);

struct DmaPoint {
  uint32_t x = 0;
  uint32_t y = 0;
  uint32_t z = 0;
};
struct DmaExtent {
  uint32_t width = 1;
  uint32_t height = 1;
  uint32_t depth = 1;
};
enum class DmaTiledDirection : uint8_t { LinearToTiled = 0, TiledToLinear = 1 };

// The tiling fields of a tile-mode entry in the encodings of the tile-mode and macro-tile registers (9.8), as the packets carry them.
struct DmaTilingCodes {
  uint8_t array_mode = 0;
  uint8_t micro = 0;          // GFX6 MICRO_TILE_MODE (0-3), GFX7 MICRO_TILE_MODE_NEW (0-4)
  uint8_t pipe_config = 0;
  uint8_t tile_split = 0;     // log2(tile split bytes / 64)
  uint8_t bank_width = 0;     // log2
  uint8_t bank_height = 0;    // log2
  uint8_t macro_aspect = 0;   // log2
  uint8_t num_banks = 0;      // log2(banks) - 1
};
// Empty for a linear array mode or a value without an encoding (a parameter that is not a power of two or beyond its field).
[[nodiscard]] Optional<DmaTilingCodes> dma_tiling_codes(Generation generation, const TileInfo& tile);

// 10.8: the widths of a GFX6 sub-rectangle copy that trip the width defect (multiples of 0x4000 >> log2(bytes per element)).
bool dma_gfx6_width_defect(uint32_t width, uint32_t bytes_per_element);

// 10.9: the granularity in elements in which the GFX7 tiled sub-window reads and writes the linear surface (0 for a micro mode the document
// gives none for: rotated and thick).
uint32_t sdma_linear_granularity(MicroTileType micro, uint32_t bytes_per_element);
// The byte range [first, end) of the linear surface a GFX7 tiled sub-window touches (10.9: from (tiled x mod g) elements before the linear
// start to the last access rounded up to g); empty when the range starts before the surface's address or is not defined.
struct DmaByteRange {
  uint64_t first = 0;
  uint64_t end = 0;
};
[[nodiscard]] Optional<DmaByteRange> sdma_tiled_linear_range(MicroTileType micro, uint32_t bytes_per_element, const DmaLinearSurface& linear,
                                               DmaPoint linear_at, uint32_t tiled_x, DmaExtent extent);

// The most words one copy below writes (two 0x4D packets on GFX6).
inline constexpr uint32_t kDmaSubwindowMaxWords = 26;

// 10.8 0x41 / 10.9 sub-opcode 4: a box of `extent` elements from `src` at `src_at` to `dst` at `dst_at`.
void dma_copy_linear_subwindow(AmdSiDmaWriter& writer, Chip chip, uint32_t bytes_per_element, const DmaLinearSurface& dst,
                               DmaPoint dst_at, const DmaLinearSurface& src, DmaPoint src_at, DmaExtent extent);
// 10.8 0x49 / 10.9 sub-opcode 5: between the tiled level at `tiled_at` and the linear surface at `linear_at`, in `direction`.
void dma_copy_tiled_subwindow(AmdSiDmaWriter& writer, Chip chip, uint32_t bytes_per_element, DmaTiledDirection direction,
                              const DmaTiledSurface& tiled, DmaPoint tiled_at, const DmaLinearSurface& linear, DmaPoint linear_at,
                              DmaExtent extent);
// 10.8 0x4D / 10.9 sub-opcode 6: between two tiled levels with the same element size (GFX6: the same tiling parameters; GFX7: the same
// micro tile mode).
void dma_copy_tiled_to_tiled(AmdSiDmaWriter& writer, Chip chip, uint32_t bytes_per_element, const DmaTiledSurface& dst, DmaPoint dst_at,
                             const DmaTiledSurface& src, DmaPoint src_at, DmaExtent extent);

}  // namespace hardware::amd_si
