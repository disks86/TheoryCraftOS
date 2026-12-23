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

#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgSurface.hpp"

namespace hardware::intel_xehpg {

using surface_tables::LayoutBit;
using surface_tables::MipTailOffset;
using surface_tables::Tile64Layout;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;

// The column of the mip-tail tables and the bit of a layout's bpp mask: 8 -> 0 ... 128 -> 4; false for another size.
bool bpp_index(uint32_t bpp, uint32_t* index) {
  if (bpp < 8 || bpp > 128 || (bpp & (bpp - 1)) != 0) [[unlikely]] return false;
  *index = static_cast<uint32_t>(__builtin_ctz(bpp)) - 3u;
  return true;
}
bool sample_index(uint32_t samples, uint32_t* index) {
  if (samples == 0 || samples > 16 || (samples & (samples - 1)) != 0) [[unlikely]] return false;
  *index = static_cast<uint32_t>(__builtin_ctz(samples));
  return true;
}

template <uint32_t N>
uint32_t count_bits(const LayoutBit (&bits)[N], uint8_t coordinate) {
  uint32_t n = 0;
  for (const LayoutBit& b : bits) n += b.coordinate == coordinate;
  return n;
}

uint32_t level_size(uint32_t size, uint32_t level) {
  const uint32_t s = size >> level;
  return s != 0 ? s : 1u;
}

bool mul_add(uint64_t a, uint64_t b, uint64_t c, uint64_t* out) {
  uint64_t product = 0;
  if (__builtin_mul_overflow(a, b, &product)) [[unlikely]] return false;
  return !__builtin_add_overflow(product, c, out);
}

}  // namespace

// ---------------------------------------------------------------------------------------------------------------- Tile4

uint32_t tile4_offset(uint32_t u, uint32_t v) {
  const uint32_t coordinate[2] = {u & 0x7Fu, v & 0x1Fu};
  uint32_t offset = 0;
  for (uint32_t i = 0; i < 12; ++i) {
    const LayoutBit& b = surface_tables::kTile4[i];
    offset |= ((coordinate[b.coordinate] >> b.index) & 1u) << i;
  }
  return offset;
}

bool tile4_address(uint64_t x_bytes, uint64_t y, uint64_t pitch, uint64_t* offset) {
  if (pitch == 0 || (pitch % kTile4WidthBytes) != 0 || x_bytes >= pitch) [[unlikely]] return false;
  const uint64_t tiles_per_row = pitch / kTile4WidthBytes;
  uint64_t tile = 0, bytes = 0;
  if (!mul_add(y / kTile4Height, tiles_per_row, x_bytes / kTile4WidthBytes, &tile)) [[unlikely]] return false;
  if (!mul_add(tile, kTile4Bytes, tile4_offset(static_cast<uint32_t>(x_bytes % kTile4WidthBytes), static_cast<uint32_t>(y % kTile4Height)),
               &bytes) ||
      bytes >= kAddressLimit) [[unlikely]]
    return false;
  *offset = bytes;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- Tile64

bool tile64_shape(uint32_t dimensions, uint32_t bpp, uint32_t samples, bool interleaved_depth, Tile64Shape* out) {
  *out = Tile64Shape{};
  uint32_t b = 0, s = 0;
  if ((dimensions != 2 && dimensions != 3) || !bpp_index(bpp, &b) || !sample_index(samples, &s)) [[unlikely]] return false;
  if (dimensions == 3 && samples != 1) [[unlikely]] return false;
  if (interleaved_depth) s = 0;   // multisampled depth / stencil: the 1x layout
  for (const Tile64Layout& layout : surface_tables::kTile64) {
    if (layout.dimensions != dimensions || ((layout.bpp_mask >> b) & 1u) == 0 || ((layout.sample_mask >> s) & 1u) == 0) continue;
    Tile64Shape shape;
    shape.layout = &layout;
    shape.bytes_per_element = bpp / 8u;
    shape.width_bytes = 1u << count_bits(layout.bits, surface_tables::kU);
    shape.width_elements = shape.width_bytes / shape.bytes_per_element;
    shape.height = 1u << count_bits(layout.bits, surface_tables::kV);
    shape.depth = 1u << count_bits(layout.bits, surface_tables::kR);
    shape.samples_in_tile = 1u << count_bits(layout.bits, surface_tables::kS);
    *out = shape;
    return true;
  }
  return false;
}

bool tile64_offset(const Tile64Shape& shape, uint32_t u_bytes, uint32_t v, uint32_t s, uint32_t r, uint32_t* offset) {
  if (!shape.layout) [[unlikely]] return false;
  if (u_bytes >= shape.width_bytes || v >= shape.height || s >= shape.samples_in_tile || r >= shape.depth) [[unlikely]] return false;
  const uint32_t coordinate[4] = {u_bytes, v, s, r};
  uint32_t value = 0;
  for (uint32_t i = 0; i < 16; ++i) {
    const LayoutBit& b = shape.layout->bits[i];
    value |= ((coordinate[b.coordinate] >> b.index) & 1u) << i;
  }
  *offset = value;
  return true;
}

bool tile64_address(const Tile64Shape& shape, uint64_t pitch, uint64_t height, uint32_t x, uint32_t y, uint32_t z, uint32_t s,
                    uint64_t* offset) {
  if (!shape.layout || pitch == 0 || (pitch % shape.width_bytes) != 0 || height == 0 || y >= height) [[unlikely]] return false;
  if (shape.layout->dimensions == 2 && z != 0) [[unlikely]] return false;
  if (s >= shape.samples_in_tile) [[unlikely]] return false;
  const uint64_t u = uint64_t{x} * shape.bytes_per_element;
  if (u >= pitch) [[unlikely]] return false;
  const uint64_t tiles_per_row = pitch / shape.width_bytes;
  const uint64_t tile_rows = (height + shape.height - 1u) / shape.height;
  uint64_t slab_row = 0, tile = 0, bytes = 0;
  uint32_t inside = 0;
  if (!mul_add(z / shape.depth, tile_rows, y / shape.height, &slab_row) || !mul_add(slab_row, tiles_per_row, u / shape.width_bytes, &tile))
      [[unlikely]]
    return false;
  if (!tile64_offset(shape, static_cast<uint32_t>(u % shape.width_bytes), y % shape.height, s, z % shape.depth, &inside)) [[unlikely]]
    return false;
  if (!mul_add(tile, kTile64Bytes, inside, &bytes) || bytes >= kAddressLimit) [[unlikely]] return false;
  *offset = bytes;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- mip tail

bool mip_tail_slot_offset(uint32_t dimensions, uint32_t bpp, uint32_t slot, MipTailOffset* out) {
  uint32_t b = 0;
  if ((dimensions != 2 && dimensions != 3) || !bpp_index(bpp, &b) || slot >= kMipTailSlots) [[unlikely]] return false;
  *out = dimensions == 2 ? surface_tables::kMipTail2d[slot][b] : surface_tables::kMipTail3d[slot][b];
  return true;
}

bool mip_tail_start_lod(const MipTailRequest& r, uint32_t* lod) {
  if (r.dimensions < 1 || r.dimensions > 3 || r.levels < 1 || r.levels > 15) [[unlikely]] return false;
  if (r.width == 0 || r.height == 0 || r.depth == 0) [[unlikely]] return false;
  uint32_t b = 0, s = 0;
  if (!bpp_index(r.bpp, &b) || !sample_index(r.samples, &s)) [[unlikely]] return false;
  uint32_t largest = r.width > r.height ? r.width : r.height;
  if (r.dimensions == 3 && r.depth > largest) largest = r.depth;
  const uint32_t possible = 32u - static_cast<uint32_t>(__builtin_clz(largest));   // floor(log2) + 1
  if (r.levels > possible) [[unlikely]] return false;
  if (r.dimensions == 1 || r.samples > 1 || r.planar_or_yuv || r.software_detile || r.shared_compressed) {
    *lod = kNoMipTail;
    return true;
  }
  Tile64Shape shape;
  MipTailOffset slot0;
  if (!tile64_shape(r.dimensions, r.bpp, 1, false, &shape) || !mip_tail_slot_offset(r.dimensions, r.bpp, 0, &slot0)) [[unlikely]] return false;
  const uint32_t area_w = shape.width_elements - slot0.x;
  const uint32_t area_h = shape.height - slot0.y;
  const uint32_t area_d = shape.depth - slot0.z;
  const uint32_t limit = r.compressible && r.dimensions == 2 ? 11u : 15u;
  const uint32_t first = r.levels > limit ? r.levels - limit : 0u;
  for (uint32_t level = first; level < r.levels; ++level) {
    const bool fits = level_size(r.width, level) <= area_w && level_size(r.height, level) <= area_h &&
                      (r.dimensions == 2 || level_size(r.depth, level) <= area_d);
    if (fits) {
      *lod = level;
      return true;
    }
  }
  *lod = r.levels;   // no level fits: no tail
  return true;
}

// ---------------------------------------------------------------------------------------------------------------- surface state

bool surface_halign_code(uint32_t elements, uint32_t* code) {
  switch (elements) {
    case 16: *code = 0; return true;
    case 32: *code = 1; return true;
    case 64: *code = 2; return true;
    case 128: *code = 3; return true;
    default: return false;
  }
}

bool surface_valign_code(uint32_t rows, uint32_t* code) {
  switch (rows) {
    case 4: *code = 1; return true;
    case 8: *code = 2; return true;
    case 16: *code = 3; return true;
    default: return false;
  }
}

bool scratch_surface_pitch(uint32_t per_thread_bytes, uint32_t* field) {
  if (per_thread_bytes == 0 || (per_thread_bytes & 63u) != 0 || per_thread_bytes > 256u * 1024u) [[unlikely]] return false;
  *field = per_thread_bytes - 1u;
  return true;
}

bool aux_usage_allowed(AuxUsage usage, bool depth_sampled) {
  switch (usage) {
    case AuxUsage::CcsD:
    case AuxUsage::Hiz: return false;
    case AuxUsage::HizCcs: return !depth_sampled;
    default: return true;
  }
}

bool aux_needs_surface_address(AuxUsage usage) {
  return usage == AuxUsage::Mcs || usage == AuxUsage::McsCcs || usage == AuxUsage::HizCcs || usage == AuxUsage::HizCcsWt;
}

uint64_t buffer_alignment(const XeHpgIdentity& identity, const BufferPlacement& p) {
  uint64_t alignment = 4096;
  if (p.local_memory || p.tile64 || p.image_shared_by_engines) alignment = 64 * 1024;
  if (p.compressed && identity.valid() && identity.mtl_class()) alignment = 1024 * 1024;
  return alignment;
}

bool copy_engine_may_copy(SurfaceKind kind, bool compressed) {
  return kind == SurfaceKind::Color || !compressed;
}

}  // namespace hardware::intel_xehpg
