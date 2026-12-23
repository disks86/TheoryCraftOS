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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Surface.hpp"

namespace hardware::intel_gen8 {

namespace {

// 4 -> 1, 8 -> 2, 16 -> 3; 0 for anything else.
constexpr uint32_t alignment_code(uint32_t value) {
  return value == 4 ? 1u : value == 8 ? 2u : value == 16 ? 3u : 0u;
}

constexpr bool power_of_two(uint32_t value) { return value != 0 && (value & (value - 1)) == 0; }

}  // namespace

bool gen8_surface_alignment(Gen8SurfaceKind kind, uint32_t block_width, uint32_t block_height, Gen8Alignment* out) {
  switch (kind) {
    case Gen8SurfaceKind::Depth16: *out = {8, 4}; return true;
    case Gen8SurfaceKind::Depth: *out = {4, 4}; return true;
    case Gen8SurfaceKind::Stencil: *out = {8, 8}; return true;
    case Gen8SurfaceKind::ColorWithAux: *out = {16, 4}; return true;
    case Gen8SurfaceKind::Color: *out = {4, 4}; return true;
    case Gen8SurfaceKind::Compressed:
      // BC, ETC, EAC: 4 x 4 blocks; FXT1: 8 x 4.
      if (block_height != 4 || (block_width != 4 && block_width != 8)) [[unlikely]] return false;
      *out = {block_width, block_height};
      return true;
  }
  return false;
}

bool gen8_alignment_fields(uint32_t horizontal, uint32_t vertical, uint32_t* dw0_bits) {
  const uint32_t h = alignment_code(horizontal), v = alignment_code(vertical);
  if (h == 0 || v == 0) [[unlikely]] return false;
  *dw0_bits = (h << 14) | (v << 16);
  return true;
}

bool gen8_ccs_alignment(uint32_t block_width, uint32_t block_height, Gen8Alignment* out) {
  if (block_width == 0 || block_height == 0 || 256 % block_width != 0 || 128 % block_height != 0) [[unlikely]] return false;
  *out = {256 / block_width, 128 / block_height};
  return true;
}

Gen8TileShape gen8_tile_shape(Gen8Tiling tiling) {
  switch (tiling) {
    case Gen8Tiling::X: return {512, 8};
    case Gen8Tiling::Y: return {128, 32};
    case Gen8Tiling::W: return {64, 64};   // W tiles are 4 KiB as well: 64 bytes x 64 rows
    case Gen8Tiling::Linear: break;
  }
  return {1, 1};
}

bool gen8_surface_offset(const Gen8OffsetView& view, uint32_t x, uint32_t y, uint32_t* dw5_bits) {
  if (x == 0 && y == 0) {
    *dw5_bits = 0;
    return true;
  }
  const bool simple = view.tiling != Gen8Tiling::Linear && view.is_2d && view.levels == 1 && view.array_slices == 1 && view.samples == 1 &&
                      power_of_two(view.bits_per_element) && !view.has_aux;
  if (!simple) return false;
  if (view.bits_per_element == 8 && x % 16 != 0) return false;
  if (view.bits_per_element == 16 && x % 8 != 0) return false;
  // X Offset: 7 bits in units of 4 pixels; Y Offset: 3 bits in units of 4 rows (Gen8; 2 rows on Gen7).
  if (x % 4 != 0 || y % 4 != 0 || x / 4 > 0x7F || y / 4 > 0x7) return false;
  *dw5_bits = ((x / 4) << 25) | ((y / 4) << 21);
  return true;
}

}  // namespace hardware::intel_gen8
