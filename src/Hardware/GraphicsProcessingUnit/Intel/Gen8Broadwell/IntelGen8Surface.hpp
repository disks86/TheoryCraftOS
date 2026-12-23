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

// What docs/Hardware/Intel/Gen8Broadwell.md 9.6 and 9.7 say is specific to Gen8 surfaces (the shared "Gen4 2D" layout is the Gen7
// document's):
//
//  - the alignment table of 9.6 and its RENDER_SURFACE_STATE encoding (DW0 bits 15:14 HALIGN, 17:16 VALIGN: 1 = 4, 2 = 8, 3 = 16);
//  - the CCS alignment (256 / block width, 128 / block height in CCS elements);
//  - the X/Y offset fields of DW5 (X bits 31:25 in units of 4 pixels, Y bits 23:21 in units of 4 rows) and the conditions under which a
//    non-zero offset may be used (otherwise the caller copies);
//  - the tile geometry (X 512 bytes x 8 rows, Y 128 bytes x 32 rows, W for stencil);
//  - the 7-bit MOCS encodings of 9.7 and the values Mesa uses.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"

namespace hardware::intel_gen8 {

// ---------------------------------------------------------------- 9.6 alignment
enum class Gen8SurfaceKind : uint8_t {
  Depth16,        // D16
  Depth,          // every other depth format
  Stencil,        // 8-bit, W-tiled
  Compressed,     // a block-compressed colour format: alignment is one block
  ColorWithAux,   // colour that may get a CCS (fast clear) or an MCS
  Color,          // other colour
};

struct Gen8Alignment {
  uint32_t horizontal;   // samples (pixels)
  uint32_t vertical;     // rows
};

// The alignment of 9.6. `block_width` / `block_height` are the compressed format's block (4 for BC/ETC/EAC, 8 x 4 for FXT1); ignored for
// the other kinds. False for a compressed block the table does not list.
[[nodiscard]] bool gen8_surface_alignment(Gen8SurfaceKind kind, uint32_t block_width, uint32_t block_height, Gen8Alignment* out);

// RENDER_SURFACE_STATE DW0 fields: HALIGN (bits 15:14) and VALIGN (17:16) for an alignment of 4, 8 or 16. False for any other value.
// The alignment of a compressed surface is given in blocks, i.e. the hardware sees 4 (one block): the caller passes the value in
// surface elements.
[[nodiscard]] bool gen8_alignment_fields(uint32_t horizontal, uint32_t vertical, uint32_t* dw0_bits);

// The CCS surface's own alignment in CCS elements for a main surface of `block_width` x `block_height` (bytes per element times one of
// the CCS geometries): 256 / block width horizontally, 128 / block height vertically. False if either does not divide.
[[nodiscard]] bool gen8_ccs_alignment(uint32_t block_width, uint32_t block_height, Gen8Alignment* out);

// ---------------------------------------------------------------- 9.6 tiling
enum class Gen8Tiling : uint8_t { Linear, X, Y, W };
struct Gen8TileShape {
  uint32_t width_bytes, rows;   // 4 KiB tiles; linear: 1 x 1
};
Gen8TileShape gen8_tile_shape(Gen8Tiling tiling);

// ---------------------------------------------------------------- 9.6 X/Y offset of DW5
struct Gen8OffsetView {
  Gen8Tiling tiling = Gen8Tiling::Linear;
  bool is_2d = true;
  uint32_t levels = 1;
  uint32_t array_slices = 1;
  uint32_t samples = 1;
  uint32_t bits_per_element = 32;
  bool has_aux = false;
};
// The conditions of 9.6 for a non-zero X/Y offset (isl): tiled, 2D, one level, one slice, power-of-two bits per element, single-sampled,
// no auxiliary surface; X a multiple of 16 for 8-bit, 8 for 16-bit elements; X and Y in units the fields can carry (X a multiple of 4
// below 512, Y a multiple of 4 below 32). On success `*dw5_bits` holds the two fields (X offset / 4 in bits 31:25, Y offset / 4 in
// 23:21). False: the caller must copy instead.
[[nodiscard]] bool gen8_surface_offset(const Gen8OffsetView& view, uint32_t x, uint32_t y, uint32_t* dw5_bits);

// ---------------------------------------------------------------- 9.7 MOCS
enum class Gen8MocsUse : uint8_t {
  Default,   // ordinary buffers: write-back, L3 and LLC
  Shared,    // shared with the display or other processes: cacheability from the PTE, L3 allowed
  Uncached,
};
// The 7-bit MOCS value Mesa uses for `use` (Broadwell 0x78 / 0x18 / 0x20; Cherryview 0x78 / 0x18 / 0x00). The kernel programs no
// MOCS registers on Gen8: the value is a direct encoding.
constexpr uint32_t gen8_mocs(Gen8Platform platform, Gen8MocsUse use) {
  return use == Gen8MocsUse::Default ? 0x78u : use == Gen8MocsUse::Shared ? 0x18u : platform == Gen8Platform::Broadwell ? 0x20u : 0x00u;
}
// The fields of a MOCS value (9.7): memory type bits 6:5, target cache 4:3, age 1:0 (age is Broadwell only).
struct Gen8MocsFields {
  uint32_t memory_type, target_cache, age;
};
constexpr Gen8MocsFields gen8_mocs_fields(uint32_t mocs) { return {(mocs >> 5) & 3u, (mocs >> 3) & 3u, mocs & 3u}; }
constexpr uint32_t gen8_mocs_encode(uint32_t memory_type, uint32_t target_cache, uint32_t age) {
  return ((memory_type & 3u) << 5) | ((target_cache & 3u) << 3) | (age & 3u);
}

}  // namespace hardware::intel_gen8
