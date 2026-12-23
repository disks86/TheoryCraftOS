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

// Surfaces of docs/Hardware/Intel/XeHPG.md section 11.6 (and the aux rules of 11.1): the Tile4 and Tile64 address swizzles, the Tile64
// tile shapes, the mip tail (slot offsets and the start level), the RENDER_SURFACE_STATE encodings this family changed (tile mode,
// alignments, the scratch pitch), the allowed aux usages, the buffer alignments and which surfaces the copy engine may copy.
//
// The swizzle and mip-tail tables are generated from the document (generate_surfaces.py, IntelXeHpgSurfaceTables.hpp). Everything is
// arithmetic on values the caller gives: no state, no locking; every function checks its arguments and refuses what the document does not
// define (a coordinate outside the tile, a format size the tables do not have) instead of guessing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSurfaceTables.hpp"

namespace hardware::intel_xehpg {

// RENDER_SURFACE_STATE Tile Mode.
enum class TileMode : uint8_t { Linear = 0, Tile64 = 1, XMajor = 2, Tile4 = 3 };

// --- Tile4: 4 KiB, 128 bytes by 32 rows.
inline constexpr uint32_t kTile4WidthBytes = 128, kTile4Height = 32, kTile4Bytes = 4096;
// The offset of byte column u (0..127) of row v (0..31) inside a tile. Only the low 7 / 5 bits of u / v are used.
uint32_t tile4_offset(uint32_t u, uint32_t v);
// The offset of byte (x, y) of a Tile4 surface whose row pitch is `pitch` bytes (a multiple of 128): tiles row-major. False for a pitch
// that is 0 or not a multiple of 128, x at or beyond the pitch, or a result above 2^48.
[[nodiscard]] bool tile4_address(uint64_t x_bytes, uint64_t y, uint64_t pitch, uint64_t* offset);

// --- Tile64: 64 KiB.
inline constexpr uint32_t kTile64Bytes = 65536;
struct Tile64Shape {
  const surface_tables::Tile64Layout* layout = nullptr;
  uint32_t bytes_per_element = 0;
  uint32_t width_bytes = 0;         // 2^(u bits)
  uint32_t width_elements = 0;      // width_bytes / bytes_per_element
  uint32_t height = 0;              // 2^(v bits)
  uint32_t depth = 1;               // 2^(r bits), 3D only
  uint32_t samples_in_tile = 1;     // 2^(s bits): 1, 2 or 4
};
// The layout of a `dimensions` (2 or 3) surface with `bpp` bits per element (8, 16, 32, 64, 128) and `samples` (1, 2, 4, 8, 16; 3D: 1).
// `interleaved_depth`: a multisampled depth or stencil surface, which uses the single-sampled layout (11.6). False for anything else.
[[nodiscard]] bool tile64_shape(uint32_t dimensions, uint32_t bpp, uint32_t samples, bool interleaved_depth, Tile64Shape* out);
// The offset inside a tile of byte column u, row v, sample s and slice r (each below the tile's extent: the bits of 11.6 are taken; a
// coordinate with a bit above them is refused). False also for a shape that is not set.
[[nodiscard]] bool tile64_offset(const Tile64Shape& shape, uint32_t u_bytes, uint32_t v, uint32_t s, uint32_t r, uint32_t* offset);
// The offset of element (x, y, z) sample `s` of a Tile64 surface: `pitch` bytes per row of tiles' rows (a multiple of the tile width),
// `height` rows per slice (for 3D: the rows a z-slab of tiles spans, rounded up to the tile height). Tiles go row-major within a slab, slabs
// one after the other. Samples that do not fit in a tile (8x and 16x MSAA) are refused: 11.6 does not say which further tile holds them.
[[nodiscard]] bool tile64_address(const Tile64Shape& shape, uint64_t pitch, uint64_t height, uint32_t x, uint32_t y, uint32_t z, uint32_t s,
                                  uint64_t* offset);

// --- Tile64 mip tail.
inline constexpr uint32_t kMipTailSlots = 15;
inline constexpr uint32_t kNoMipTail = 15;   // the Mip Tail Start LOD value without a tail
// The offset of `slot` (0..14) from the tail tile's origin, in elements, for a 2D or 3D surface of `bpp` bits per element.
[[nodiscard]] bool mip_tail_slot_offset(uint32_t dimensions, uint32_t bpp, uint32_t slot, surface_tables::MipTailOffset* out);

struct MipTailRequest {
  uint32_t dimensions = 2;          // 1, 2 or 3
  uint32_t bpp = 32;
  uint32_t samples = 1;
  uint32_t levels = 1;              // 1 to 15
  uint32_t width = 1, height = 1, depth = 1;   // level 0 in elements
  bool compressible = false;        // lossless compression possible (2D: at most 11 levels in the tail)
  bool planar_or_yuv = false;
  bool software_detile = false;     // software must de-tile it
  bool shared_compressed = false;   // compressible and used by several engines in parallel (Wa_22015614752: every part of the family)
};
// The Mip Tail Start LOD field (11.6, as Mesa chooses it): 15 for 1D, multisampled, planar/YUV, software-detiled and shared compressed
// surfaces; otherwise the first level from max(0, levels - limit) on (limit 15, or 11 for a compressible 2D surface) whose size fits the
// area of slot 0 (tile extent minus the slot-0 offset), or `levels` when none does. False for arguments outside the tables (bpp, a zero
// size, levels outside 1..15, more levels than the size has).
[[nodiscard]] bool mip_tail_start_lod(const MipTailRequest& request, uint32_t* lod);

// --- RENDER_SURFACE_STATE encodings of this family.
// Horizontal alignment 16, 32, 64, 128 elements (codes 0..3; buffers use 128); vertical 4, 8, 16 rows (codes 1..3).
[[nodiscard]] bool surface_halign_code(uint32_t elements, uint32_t* code);
[[nodiscard]] bool surface_valign_code(uint32_t rows, uint32_t* code);
// A scratch surface's pitch field: the per-thread size, a multiple of 64 bytes from 64 up to 256 KiB, minus one.
[[nodiscard]] bool scratch_surface_pitch(uint32_t per_thread_bytes, uint32_t* field);

// --- Aux usages (11.1, 11.6).
enum class AuxUsage : uint8_t {
  None,
  CcsE,          // lossless colour compression
  Mcs,           // multisample control surface
  McsCcs,
  HizCcs,        // depth with HiZ and CCS
  HizCcsWt,      // the same in write-through mode
  StencilCcs,
  DepthZcs,      // depth sampled while compressed
  Media,         // media compression
  CcsD,          // fast-clear only CCS: not on this family
  Hiz,           // HiZ without CCS: not on this family
};
// Whether the family allows the usage: never CCS_D or HiZ without CCS; HiZ+CCS only in write-through mode when the depth buffer is also
// sampled.
bool aux_usage_allowed(AuxUsage usage, bool depth_sampled);
// Whether the surface state carries an aux surface address: with flat CCS (DG2, ATS-M) only MCS and HiZ have one (CCS lives in the flat
// CCS region); on the aux-map parts the CCS is reached through the aux table (9.9), so again only MCS and HiZ.
bool aux_needs_surface_address(AuxUsage usage);

// --- Buffer alignment (11.6, 9.1, 9.9).
struct BufferPlacement {
  bool local_memory = false;
  bool tile64 = false;
  bool image_shared_by_engines = false;   // Wa_22015614752 (every part of the family)
  bool compressed = false;
};
// 4 KiB at least; 64 KiB for local memory, Tile64 images and images shared by engines; 1 MiB for a compressed surface on the aux-map parts.
uint64_t buffer_alignment(const XeHpgIdentity& identity, const BufferPlacement& placement);

// Which surfaces the copy engine may copy (Wa_22019225126 and DG2 by observation): never compressed depth, stencil or HiZ.
enum class SurfaceKind : uint8_t { Color, Depth, Stencil, Hiz };
bool copy_engine_may_copy(SurfaceKind kind, bool compressed);

}  // namespace hardware::intel_xehpg
