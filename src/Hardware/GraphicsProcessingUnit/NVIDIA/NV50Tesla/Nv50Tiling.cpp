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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Tiling.hpp"

namespace hardware::nv_nv50 {

namespace {

// Rounds `value` up to a multiple of `align` (not necessarily a power of two); false on overflow.
[[nodiscard]] bool align_up(uint64_t value, uint64_t align, uint64_t* out) {
  if (align == 0) [[unlikely]] return false;
  const uint64_t rest = value % align;
  if (rest == 0) {
    *out = value;
    return true;
  }
  return !__builtin_add_overflow(value, align - rest, out);
}

[[nodiscard]] bool mul(uint64_t a, uint64_t b, uint64_t* out) { return !__builtin_mul_overflow(a, b, out); }

}  // namespace

bool nv50_tile_mode_valid(uint32_t mode) {
  return (mode & ~0xff0u) == 0 && nv50_tile_height_code(mode) <= kTileModeMaxLog && nv50_tile_depth_code(mode) <= kTileModeMaxLog;
}

uint32_t nv50_tile_rows(uint32_t mode) { return nv50_tile_mode_valid(mode) ? 4u << nv50_tile_height_code(mode) : 0; }

uint32_t nv50_tile_slices(uint32_t mode) { return nv50_tile_mode_valid(mode) ? 1u << nv50_tile_depth_code(mode) : 0; }

uint32_t nv50_tile_bytes(uint32_t mode) { return kTileWidthBytes * nv50_tile_rows(mode) * nv50_tile_slices(mode); }

uint32_t nv50_choose_tile_mode(uint32_t rows, uint32_t depth, bool three_d) {
  uint32_t height = rows > 32 ? 4 : rows > 16 ? 3 : rows > 8 ? 2 : rows > 4 ? 1 : 0;
  if (three_d && height > 2) height = 2;
  uint32_t slices = 0;
  if (three_d) {
    if (depth > 16 && height < 2) slices = 5;
    else slices = depth > 8 ? 4 : depth > 4 ? 3 : depth > 2 ? 2 : depth > 1 ? 1 : 0;
  }
  return (slices << 8) | (height << 4);
}

bool nv50_level_bytes(const Nv50Level& level, uint64_t* bytes) {
  if (!nv50_tile_mode_valid(level.tile_mode) || level.pitch % kTileWidthBytes != 0 || level.depth == 0) [[unlikely]] return false;
  uint64_t rows = 0, slices = 0, area = 0;
  if (!align_up(level.rows, nv50_tile_rows(level.tile_mode), &rows)) [[unlikely]] return false;
  if (!align_up(level.depth, nv50_tile_slices(level.tile_mode), &slices)) [[unlikely]] return false;
  if (!mul(level.pitch, rows, &area) || !mul(area, slices, bytes)) [[unlikely]] return false;
  return true;
}

bool nv50_layer_stride(const Nv50Level* levels, uint32_t count, uint64_t* stride) {
  if (levels == nullptr || count == 0) [[unlikely]] return false;
  uint64_t sum = 0;
  for (uint32_t i = 0; i < count; ++i) {
    uint64_t bytes = 0;
    if (!nv50_level_bytes(levels[i], &bytes) || __builtin_add_overflow(sum, bytes, &sum)) [[unlikely]] return false;
  }
  return align_up(sum, nv50_tile_bytes(levels[0].tile_mode), stride);
}

bool nv50_block_linear_offset(const Nv50Level& level, uint32_t x, uint32_t y, uint32_t z, uint64_t* offset) {
  uint64_t total = 0;
  if (!nv50_level_bytes(level, &total)) [[unlikely]] return false;
  if (x >= level.pitch || y >= level.rows || z >= level.depth) [[unlikely]] return false;
  const uint64_t th = nv50_tile_rows(level.tile_mode), td = nv50_tile_slices(level.tile_mode);
  const uint64_t tile = nv50_tile_bytes(level.tile_mode);
  const uint64_t tiles_per_row = level.pitch / kTileWidthBytes;
  const uint64_t tiles_per_slice = tiles_per_row * ((level.rows + th - 1) / th);   // bounded by total, which did not overflow
  const uint64_t tile_index = (z / td) * tiles_per_slice + (y / th) * tiles_per_row + x / kTileWidthBytes;
  *offset = tile_index * tile + (z % td) * kTileWidthBytes * th + (y % th) * kTileWidthBytes + (x % kTileWidthBytes);
  return true;
}

bool nv50_align_pitch(uint32_t bytes, uint32_t* pitch) {
  uint64_t aligned = 0;
  if (!align_up(bytes, kTileWidthBytes, &aligned) || aligned > UINT32_MAX) [[unlikely]] return false;
  *pitch = static_cast<uint32_t>(aligned);
  return true;
}

bool nv50_linear_allocation(uint32_t pitch, uint32_t rows, uint64_t* bytes) {
  if (pitch % kTileWidthBytes != 0 || rows == 0 || rows > (1u << 31)) [[unlikely]] return false;
  uint64_t lines = rows < 8 ? 8 : rows;
  lines = uint64_t{1} << (64 - __builtin_clzll(lines - 1));   // next power of two (lines >= 8, so lines - 1 > 0)
  return mul(pitch, lines, bytes);
}

bool nv50_video_surface(uint32_t width_bytes, uint32_t rows, Nv50VideoSurface* out) {
  Nv50VideoSurface s;
  uint64_t aligned_rows = 0, size = 0;
  if (width_bytes == 0 || rows == 0 || !nv50_align_pitch(width_bytes, &s.pitch)) [[unlikely]] return false;
  if (!align_up(rows, kVideoHeightAlign, &aligned_rows) || !mul(s.pitch, aligned_rows, &size)) [[unlikely]] return false;
  if (!align_up(size, kVideoLayerAlign, &s.layer_bytes)) [[unlikely]] return false;
  s.rows = static_cast<uint32_t>(aligned_rows);
  *out = s;
  return true;
}

bool nv50_msaa_factors(uint32_t samples, uint32_t* log2_x, uint32_t* log2_y) {
  switch (samples) {
    case 1: *log2_x = 0, *log2_y = 0; return true;
    case 2: *log2_x = 1, *log2_y = 0; return true;
    case 4: *log2_x = 1, *log2_y = 1; return true;
    case 8: *log2_x = 2, *log2_y = 1; return true;
    default: return false;
  }
}

bool nv50_vram_geometry(uint32_t cfg0, uint32_t cfg1, uint32_t bankcfg, uint32_t partitions, Nv50VramGeometry* out) {
  if (partitions == 0 || partitions > 8) [[unlikely]] return false;
  Nv50VramGeometry g;
  g.column_bits = (cfg1 >> 12) & 0xf;
  g.row_bits_a = ((cfg1 >> 16) & 0xf) + 8;
  g.row_bits_b = ((cfg1 >> 20) & 0xf) + 8;
  g.banks = 1u << (((cfg1 >> 24) & 3) + 2);
  g.two_ranks = (cfg0 & (1u << 2)) != 0;
  g.row_bytes = uint64_t{partitions} * g.banks * (uint64_t{1} << g.column_bits) * 8;   // at most 8 x 32 x 2^15 x 8
  g.expected_bytes = g.row_bytes << g.row_bits_a;                                       // row bits at most 23: below 2^47
  if (g.two_ranks) g.expected_bytes += g.row_bytes << g.row_bits_b;
  g.row_block = (bankcfg & 1) ? g.row_bytes * 3 : g.row_bytes;
  *out = g;
  return true;
}

}  // namespace hardware::nv_nv50
