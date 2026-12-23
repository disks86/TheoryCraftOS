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

// Tiling of a Mali Utgard frame (docs/Hardware/Arm/MaliUtgard.md 5.7, 9.5, 10.5 and 10.7): the frame geometry (16x16 tiles grouped into PLB blocks),
// the polygon list buffer (PLB) and its pointer array, the per-PP tile streams in Hilbert order, and the four DLBU words of a Mali-450 job.
//
//   FrameGeometry g;
//   if (!compute_geometry(width, height, max_blocks(model, Soc::Generic), &g)) ...      // 10.5 steps 1-4
//   write_pointer_array(pointers, plb_va, g.max_blocks);                                 // word j = PLB + 512 j
//   TileStreamLayout layout;
//   if (!plan_tile_streams(g, TileRect::whole(g), pp_count, &layout)) ...                // 10.7 offsets
//   if (!write_tile_streams(g, TileRect::whole(g), plb_va, layout, streams.view())) ... // the entries and the end entries
//   DlbuJob dlbu;  if (!dlbu_job_for(g, plb_va, &dlbu)) ...                              // 5.7
//
// Pure functions over caller-owned memory: no state, callable from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardBroadcast.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardLayout.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

inline constexpr uint32_t kTilePixels = 16;          // a tile is 16 x 16 pixels (10.5 step 1)
inline constexpr uint32_t kPlbBlockBytes = 512;      // one PLB block (9.5, 10.5)
inline constexpr uint32_t kPlbBlockSizeCode = 2;     // TLLIST_CONF bits 29:28 for 512-byte blocks (5.7)
inline constexpr uint32_t kMaxBlockSide = 255;       // BLOCK_STRIDE is 8 bits (16)
inline constexpr uint32_t kMaxTilesPerSide = 256;    // TILED_DIMENSIONS and FB_DIM hold tiles - 1 in 8 bits (10.4, 5.7)
inline constexpr uint32_t kMaxFrameSide = kMaxTilesPerSide * kTilePixels;   // 4096 pixels, also Mesa's texture and render-target limit (11.11)
inline constexpr uint32_t kPointerArrayAlignment = 64;   // GX525 erratum 475814 (9.5)
inline constexpr uint32_t kPlbAlignment = 4096;          // TLLIST_VBASEADDR holds bits 31:12 (9.5)
inline constexpr uint32_t kTileStreamAlignment = 0x20;   // per PP stream (9.5)
inline constexpr uint32_t kTileEntryBytes = 16;          // one tile-stream entry (10.7)

// The SoCs whose PLB size differs from the chip's (16: Mesa's per-SoC choice).
enum class Soc : uint8_t { Generic, AllwinnerH5 };
// max_blocks (10.5): Mali-400 512, Mali-450 4096, Allwinner H5 (Mali-450) 2048. Mali-470 is taken as Mali-450 (it uses the Mali-450 layout, 1.1; no
// source gives its value: an open gap).
uint32_t max_blocks(Model model, Soc soc);

// 10.5 steps 1-4. block_w x block_h <= max_blocks, both <= 255; a block covers 2^shift_w x 2^shift_h tiles.
struct FrameGeometry {
  uint32_t width = 0, height = 0;        // pixels
  uint32_t tiles_w = 0, tiles_h = 0;
  uint32_t block_w = 0, block_h = 0;
  uint32_t shift_w = 0, shift_h = 0, shift_min = 0;
  uint32_t max_blocks = 0;               // the PLB and pointer-array size the geometry was computed for
  uint32_t tiles() const { return tiles_w * tiles_h; }
  uint32_t blocks() const { return block_w * block_h; }
  // The PLB block a tile's polygons go to, row-major with block_w per row (10.7).
  uint32_t block_of(uint32_t tile_x, uint32_t tile_y) const { return (tile_y >> shift_h) * block_w + (tile_x >> shift_w); }
};
// False for a zero side, a side above 4096 pixels, or a zero max_blocks (any other value converges: the loop halves until one block covers the
// frame).
[[nodiscard]] bool compute_geometry(uint32_t width, uint32_t height, uint32_t max_blocks, FrameGeometry* out);

// --- The PLB and its pointer array (10.5, 9.5).
inline constexpr uint64_t plb_bytes(uint32_t max_blocks) { return uint64_t{max_blocks} * kPlbBlockBytes; }
inline constexpr uint64_t pointer_array_bytes(uint32_t max_blocks) { return uint64_t{max_blocks} * 4; }
// Word j = plb_va + 512 j, for every one of the `max_blocks` words (the PLBU may read one past block_w x block_h, 10.4 ARRAY_ADDRESS). False, writing
// nothing, when `out` holds fewer words, the PLB would pass 4 GiB, or `plb_va` is not 512-byte aligned.
[[nodiscard]] bool write_pointer_array(ArrayView<uint32_t> out, uint32_t plb_va, uint32_t max_blocks);

// --- PP tile streams (10.7).
// A rectangle of tiles, [x0, x1) x [y0, y1).
struct TileRect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  static TileRect whole(const FrameGeometry& g) { return TileRect{0, 0, g.tiles_w, g.tiles_h}; }
  // The tiles a pixel rectangle [x0, x1) x [y0, y1) touches (a damage region), clipped to the frame. Empty when the rectangle is.
  static TileRect covering(const FrameGeometry& g, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1);
  uint32_t count() const { return (x1 - x0) * (y1 - y0); }
  bool empty() const { return x1 <= x0 || y1 <= y0; }
  bool contains(uint32_t x, uint32_t y) const { return (x - x0 < x1 - x0) & (y - y0 < y1 - y0); }   // unsigned: one compare per axis
};

struct TileStreamLayout {
  uint32_t pp_count = 0;
  uint32_t offset[kMaxPp] = {};     // byte offset of stream i (off[0] = 0, then 0x20-aligned)
  uint32_t entries[kMaxPp] = {};    // tiles given to PP i (without the end entry)
  uint32_t total_bytes = 0;         // the buffer the streams need
};
// 10.7 offsets: off[i+1] = align(off[i] + (n / pp) x 16 + 16 + (16 if i < n mod pp), 0x20), n the tiles of `rect`. False for a pp_count outside 1-8,
// an empty rect, or a rect outside the frame.
[[nodiscard]] bool plan_tile_streams(const FrameGeometry& g, const TileRect& rect, uint32_t pp_count, TileStreamLayout* out);
// Writes every stream at the offsets of `layout` into `out` (the bytes for stream i start at layout.offset[i]; the padding between streams is zeroed):
// the tiles of `rect` in Hilbert order over the square of side 2^ceil(log2(max(tiles_w, tiles_h))), the points outside `rect` skipped, handed to the PPs
// round-robin; each stream ends with {0, 0xBC000000, 0, 0}. `plb_va` 512-byte aligned. False, writing nothing, when `out` is smaller than
// layout.total_bytes, `layout` does not match the rect, or plb_va is misaligned.
[[nodiscard]] bool write_tile_streams(const FrameGeometry& g, const TileRect& rect, uint32_t plb_va, const TileStreamLayout& layout, ByteView out);

// One tile-stream entry (10.7).
struct TileEntry {
  uint32_t word[4] = {};
};
TileEntry tile_entry(const FrameGeometry& g, uint32_t plb_va, uint32_t tile_x, uint32_t tile_y);
inline constexpr TileEntry kTileStreamEnd = {{0, 0xBC000000, 0, 0}};
// Reads one stream back (a decoder for tests and for checking a stream user space built): every entry must be a tile entry inside the frame whose call
// address is the tile's block in the PLB at `plb_va`; the stream ends at the end entry. `on_tile` gets (x, y) per entry; false stops. Returns the entry
// count, or -1 for a malformed or truncated stream.
template <class OnTile>
int64_t read_tile_stream(const FrameGeometry& g, uint32_t plb_va, ConstByteView stream, OnTile on_tile);

// The standard Hilbert curve: the point at distance `d` along the curve over a 2^order x 2^order square (order <= 8).
void hilbert_point(uint32_t order, uint32_t d, uint32_t* x, uint32_t* y);
// ceil(log2(max(tiles_w, tiles_h))).
uint32_t hilbert_order(const FrameGeometry& g);

// --- The Mali-450 DLBU words (5.7, 10.6): TLLIST_VBASEADDR = the PLB, FB_DIM, TLLIST_CONF (512-byte blocks), START_TILE_POS as Mesa writes it (group 0
// at (0, 0), group 1 at the opposite corner). False for a PLB that is not 4 KiB aligned (the register holds bits 31:12 only).
[[nodiscard]] bool dlbu_job_for(const FrameGeometry& g, uint32_t plb_va, DlbuJob* out);

// --- template implementation
template <class OnTile>
int64_t read_tile_stream(const FrameGeometry& g, uint32_t plb_va, ConstByteView stream, OnTile on_tile) {
  int64_t count = 0;
  for (uint64_t at = 0;; at += kTileEntryBytes) {
    if (stream.size() < at + kTileEntryBytes) [[unlikely]] return -1;   // truncated: no end entry (at <= size: it grows by 16 from 0)
    uint32_t w[4];
    for (uint32_t k = 0; k < 4; ++k) {
      const ConstByteView b = stream.subview(at + 4 * k, 4);
      w[k] = uint32_t{b[0]} | uint32_t{b[1]} << 8 | uint32_t{b[2]} << 16 | uint32_t{b[3]} << 24;
    }
    if (w[0] == kTileStreamEnd.word[0] && w[1] == kTileStreamEnd.word[1] && w[2] == kTileStreamEnd.word[2] && w[3] == kTileStreamEnd.word[3])
      return count;
    if (w[0] != 0 || (w[1] & 0xFFFF0000u) != 0xB8000000u || w[3] != 0xB0000000u) [[unlikely]] return -1;
    const uint32_t x = w[1] & 0xFF, y = w[1] >> 8 & 0xFF;
    if (x >= g.tiles_w || y >= g.tiles_h) [[unlikely]] return -1;
    if (w[2] != tile_entry(g, plb_va, x, y).word[2]) [[unlikely]] return -1;
    ++count;
    if (!on_tile(x, y)) return count;
  }
}

}  // namespace hardware::mali_utgard
