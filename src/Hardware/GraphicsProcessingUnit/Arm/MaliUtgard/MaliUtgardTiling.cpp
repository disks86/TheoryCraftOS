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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardTiling.hpp"

namespace hardware::mali_utgard {

namespace {

constexpr uint32_t align_up(uint32_t value, uint32_t alignment) { return (value + alignment - 1) & ~(alignment - 1); }
constexpr uint32_t ceil_half(uint32_t value) { return (value + 1) >> 1; }

void store_le32(ByteView out, uint64_t at, uint32_t value) {
  ByteView b = out.subview(at, 4);
  b[0] = static_cast<uint8_t>(value);
  b[1] = static_cast<uint8_t>(value >> 8);
  b[2] = static_cast<uint8_t>(value >> 16);
  b[3] = static_cast<uint8_t>(value >> 24);
}

void store_entry(ByteView out, uint64_t at, const TileEntry& entry) {
  for (uint32_t k = 0; k < 4; ++k) store_le32(out, at + 4 * k, entry.word[k]);
}

}  // namespace

uint32_t max_blocks(Model model, Soc soc) {
  if (model == Model::Mali400) return 512;
  return soc == Soc::AllwinnerH5 ? 2048 : 4096;
}

bool compute_geometry(uint32_t width, uint32_t height, uint32_t max_blocks, FrameGeometry* out) {
  if (width == 0 || height == 0 || width > kMaxFrameSide || height > kMaxFrameSide || max_blocks == 0) [[unlikely]] return false;
  FrameGeometry g;
  g.width = width, g.height = height, g.max_blocks = max_blocks;
  g.tiles_w = (width + kTilePixels - 1) / kTilePixels;
  g.tiles_h = (height + kTilePixels - 1) / kTilePixels;
  g.block_w = g.tiles_w, g.block_h = g.tiles_h;
  // 10.5 step 3. The document's rule halves the width whenever width >= height (or block_w > 255); taken literally it never ends for a 4096 x 4096
  // frame (block_h stays 256) or when the side it halves is already one block. Those are the only cases where the two choices differ, so halving the
  // other side there gives the document's result wherever the document's loop ends.
  while (g.block_w * g.block_h > max_blocks || g.block_w > kMaxBlockSide || g.block_h > kMaxBlockSide) {
    const bool by_rule = width >= height || g.block_w > kMaxBlockSide;
    const bool width_stuck = g.block_w == 1 || (g.block_h > kMaxBlockSide && g.block_w <= kMaxBlockSide);
    const bool height_stuck = g.block_h == 1 || (g.block_w > kMaxBlockSide && g.block_h <= kMaxBlockSide);
    const bool halve_width = by_rule ? !width_stuck : height_stuck;
    if (halve_width) {
      g.block_w = ceil_half(g.block_w);
      ++g.shift_w;
    } else {
      g.block_h = ceil_half(g.block_h);
      ++g.shift_h;
    }
  }
  // 10.5 step 4.
  const uint32_t lower = g.shift_w < g.shift_h ? g.shift_w : g.shift_h;
  g.shift_min = lower < 2 ? lower : 2;
  *out = g;
  return true;
}

bool write_pointer_array(ArrayView<uint32_t> out, uint32_t plb_va, uint32_t max_blocks) {
  if (out.size() < max_blocks || (plb_va & (kPlbBlockBytes - 1)) != 0) [[unlikely]] return false;
  if (plb_bytes(max_blocks) > (uint64_t{1} << 32) - plb_va) [[unlikely]] return false;
  for (uint32_t j = 0; j < max_blocks; ++j) out[j] = plb_va + kPlbBlockBytes * j;
  return true;
}

TileRect TileRect::covering(const FrameGeometry& g, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1) {
  const uint32_t cx1 = x1 < g.width ? x1 : g.width, cy1 = y1 < g.height ? y1 : g.height;
  if (x0 >= cx1 || y0 >= cy1) return TileRect{};
  return TileRect{x0 / kTilePixels, y0 / kTilePixels, (cx1 + kTilePixels - 1) / kTilePixels, (cy1 + kTilePixels - 1) / kTilePixels};
}

bool plan_tile_streams(const FrameGeometry& g, const TileRect& rect, uint32_t pp_count, TileStreamLayout* out) {
  if (pp_count == 0 || pp_count > kMaxPp || rect.empty() || rect.x1 > g.tiles_w || rect.y1 > g.tiles_h) [[unlikely]] return false;
  TileStreamLayout layout;
  layout.pp_count = pp_count;
  const uint32_t n = rect.count(), per = n / pp_count, remainder = n % pp_count;
  uint32_t offset = 0;
  for (uint32_t i = 0; i < pp_count; ++i) {
    layout.offset[i] = offset;
    layout.entries[i] = per + (i < remainder);
    offset = align_up(offset + per * kTileEntryBytes + kTileEntryBytes + (i < remainder ? kTileEntryBytes : 0), kTileStreamAlignment);
  }
  layout.total_bytes = offset;
  *out = layout;
  return true;
}

void hilbert_point(uint32_t order, uint32_t d, uint32_t* x_out, uint32_t* y_out) {
  uint32_t x = 0, y = 0, t = d;
  for (uint32_t s = 1; s < (1u << order); s <<= 1) {
    const uint32_t rx = 1 & (t >> 1);
    const uint32_t ry = 1 & (t ^ rx);
    if (ry == 0) {   // rotate the quadrant
      if (rx == 1) {
        x = s - 1 - x;
        y = s - 1 - y;
      }
      const uint32_t swap = x;
      x = y;
      y = swap;
    }
    x += s * rx;
    y += s * ry;
    t >>= 2;
  }
  *x_out = x;
  *y_out = y;
}

uint32_t hilbert_order(const FrameGeometry& g) {
  const uint32_t side = g.tiles_w > g.tiles_h ? g.tiles_w : g.tiles_h;
  uint32_t order = 0;
  while ((1u << order) < side) ++order;
  return order;
}

TileEntry tile_entry(const FrameGeometry& g, uint32_t plb_va, uint32_t tile_x, uint32_t tile_y) {
  const uint32_t block_va = plb_va + g.block_of(tile_x, tile_y) * kPlbBlockBytes;
  return TileEntry{{0, 0xB8000000u | tile_x | tile_y << 8, 0xE0000002u | ((block_va >> 3) & ~0xE0000003u), 0xB0000000u}};
}

bool write_tile_streams(const FrameGeometry& g, const TileRect& rect, uint32_t plb_va, const TileStreamLayout& layout, ByteView out) {
  TileStreamLayout expected;
  if (!plan_tile_streams(g, rect, layout.pp_count, &expected)) [[unlikely]] return false;
  for (uint32_t i = 0; i < layout.pp_count; ++i)
    if (expected.offset[i] != layout.offset[i] || expected.entries[i] != layout.entries[i]) [[unlikely]] return false;
  if (expected.total_bytes != layout.total_bytes || out.size() < layout.total_bytes || (plb_va & (kPlbBlockBytes - 1)) != 0) [[unlikely]] return false;
  if (plb_bytes(g.blocks()) > (uint64_t{1} << 32) - plb_va) [[unlikely]] return false;

  out.first(layout.total_bytes).fill(0);
  uint32_t written[kMaxPp] = {};
  const uint32_t order = hilbert_order(g), points = 1u << (2 * order);
  uint32_t next_pp = 0;
  for (uint32_t d = 0; d < points; ++d) {
    uint32_t x, y;
    hilbert_point(order, d, &x, &y);
    if (!rect.contains(x, y)) continue;
    store_entry(out, uint64_t{layout.offset[next_pp]} + uint64_t{written[next_pp]} * kTileEntryBytes, tile_entry(g, plb_va, x, y));
    ++written[next_pp];
    next_pp = next_pp + 1 == layout.pp_count ? 0 : next_pp + 1;
  }
  for (uint32_t i = 0; i < layout.pp_count; ++i)
    store_entry(out, uint64_t{layout.offset[i]} + uint64_t{written[i]} * kTileEntryBytes, kTileStreamEnd);
  return true;
}

bool dlbu_job_for(const FrameGeometry& g, uint32_t plb_va, DlbuJob* out) {
  if ((plb_va & (kPlbAlignment - 1)) != 0 || g.tiles_w == 0 || g.tiles_h == 0) [[unlikely]] return false;
  out->plb_va = plb_va;
  out->fb_dim = (g.tiles_h - 1) << 16 | (g.tiles_w - 1);
  out->conf = kPlbBlockSizeCode << 28 | g.shift_h << 16 | g.shift_w;
  out->start_tiles = (g.tiles_h - 1) << 24 | (g.tiles_w - 1) << 16;
  return true;
}

}  // namespace hardware::mali_utgard
