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

#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Surface.hpp"

namespace hardware::intel_xe2 {

namespace {

using surface_tables::Swizzle;
using surface_tables::TailOffset;

constexpr uint32_t kMaxDimension = 1u << 16;   // RENDER_SURFACE_STATE: 14-bit width and height fields (+1), depth 11 bits; kept generous
constexpr uint32_t kMaxLevels = 15;
constexpr uint32_t kMaxLayers = 2048;
constexpr uint32_t kQpitchMax = 0x7FFF;          // 15-bit field
constexpr uint32_t kHizPitchMax = 1u << 17;      // 3DSTATE_HIER_DEPTH_BUFFER DW1 bits 16:0 hold pitch - 1

constexpr uint32_t max32(uint32_t a, uint32_t b) { return a > b ? a : b; }
constexpr uint32_t min32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t div_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
constexpr uint32_t align_up(uint32_t a, uint32_t b) { return div_up(a, b) * b; }
constexpr bool power_of_two(uint32_t v) { return v != 0 && (v & (v - 1)) == 0; }

uint32_t bpp_bit(uint32_t bpb) {
  switch (bpb) {
    case 8: return 1;
    case 16: return 2;
    case 32: return 4;
    case 64: return 8;
    case 128: return 16;
    default: return 0;
  }
}

// The mip-tail table's bpp column: 0 for 128, 1 for 64, 2 for 32, 3 for 16, 4 for 8.
Optional<uint32_t> tail_column(uint32_t bpb) {
  switch (bpb) {
    case 128: return 0u;
    case 64: return 1u;
    case 32: return 2u;
    case 16: return 3u;
    case 8: return 4u;
    default: return {};
  }
}

bool has(const SurfaceDesc& d, uint32_t usage) { return (d.usage & usage) != 0; }
bool depth_or_stencil(const SurfaceDesc& d) { return has(d, surface_usage::kDepth | surface_usage::kStencil); }

uint32_t level_px(uint32_t size, uint32_t level) { return max32(1, size >> level); }

struct LevelSize {
  uint32_t w, h, d;   // elements, unaligned
};
LevelSize level_size(const SurfaceDesc& d, uint32_t level) {
  const SampleGrid g = msaa_layout(d) == MsaaLayout::Interleaved ? interleaved_grid(d.samples) : SampleGrid{1, 1};
  LevelSize s;
  s.w = div_up(level_px(d.width, level) * g.width, d.block_width);
  s.h = div_up(level_px(d.height, level) * g.height, d.block_height);
  s.d = d.dim == SurfaceDim::D3 ? level_px(d.depth, level) : 1;
  return s;
}

uint8_t halign_code(uint32_t value) {
  switch (value) {
    case 16: return 0;
    case 32: return 1;
    case 64: return 2;
    case 128: return 3;
    default: return 0xFF;
  }
}

uint8_t valign_code(uint32_t rows) {
  switch (rows) {
    case 4: return 1;
    case 8: return 2;
    case 16: return 3;
    default: return 0xFF;
  }
}

}  // namespace

bool surface_desc_valid(const SurfaceDesc& d) {
  const bool sizes = d.width >= 1 && d.height >= 1 && d.depth >= 1 && d.width <= kMaxDimension && d.height <= kMaxDimension &&
                     d.depth <= kMaxDimension && d.array_layers >= 1 && d.array_layers <= kMaxLayers;
  const bool format = d.bpb >= 8 && d.bpb <= 128 && d.bpb % 8 == 0 && d.block_width >= 1 && d.block_height >= 1 &&
                      d.block_width <= 16 && d.block_height <= 16;
  const bool samples = d.samples == 1 || d.samples == 2 || d.samples == 4 || d.samples == 8 || d.samples == 16;
  if (!sizes || !format || !samples) [[unlikely]] return false;
  if (d.dim == SurfaceDim::D1 && (d.height != 1 || d.depth != 1)) [[unlikely]] return false;
  if (d.dim == SurfaceDim::D2 && d.depth != 1) [[unlikely]] return false;
  if (d.dim == SurfaceDim::D3 && d.array_layers != 1) [[unlikely]] return false;
  const uint32_t largest = max32(d.width, max32(d.height, d.dim == SurfaceDim::D3 ? d.depth : 1));
  const uint32_t max_levels = 32 - static_cast<uint32_t>(__builtin_clz(largest));
  if (d.levels < 1 || d.levels > min32(max_levels, kMaxLevels)) [[unlikely]] return false;
  // Multisampled surfaces are 2D with one level.
  if (d.samples > 1 && (d.dim != SurfaceDim::D2 || d.levels != 1)) [[unlikely]] return false;
  return true;
}

bool tiling_allowed(const SurfaceDesc& d, Tiling t) {
  if (!surface_desc_valid(d)) [[unlikely]] return false;
  const bool tile64 = t == Tiling::Tile64;
  if (has(d, surface_usage::kHiZ)) return t == Tiling::HiZ;
  if (t == Tiling::HiZ) return false;
  if (depth_or_stencil(d)) {
    if (t != Tiling::Tile4 && !tile64) return false;
    if (d.dim == SurfaceDim::D3 && has(d, surface_usage::kDepth) && tile64) return false;   // 3D depth: Tile4 only
  }
  if (d.samples > 1 && !depth_or_stencil(d) && !tile64) return false;   // multisampled colour: Tile64 only
  if (has(d, surface_usage::kMcs) && t != Tiling::Tile4) return false;
  if (has(d, surface_usage::kDisplay) && tile64) return false;
  if (d.dim == SurfaceDim::D1 && t != Tiling::Linear && t != Tiling::Tile4) return false;
  if ((d.yuv || d.volume_2d_compatible || d.bpb % 24 == 0) && tile64) return false;
  if (has(d, surface_usage::kCpb) && t != Tiling::Tile4 && !tile64) return false;
  if (has(d, surface_usage::kVideoDecode) && t != Tiling::Tile4) return false;
  if (t == Tiling::X && d.dim != SurfaceDim::D2) return false;   // X: 2D only
  return true;
}

const Swizzle* tile_swizzle(Tiling tiling, uint32_t bpb, uint32_t samples, bool dim3d) {
  // Tile4 swizzles bytes, whatever the element size; Tile64 has a row per bpp.
  if (tiling == Tiling::Tile4) return (samples == 1 && !dim3d && bpb >= 8 && bpb % 8 == 0) ? &surface_tables::kTile4 : nullptr;
  const uint32_t bit = bpp_bit(bpb);
  if (bit == 0) return nullptr;
  if (tiling != Tiling::Tile64) return nullptr;
  for (const Swizzle& s : surface_tables::kTile64) {
    if (s.dim3d == dim3d && s.samples == samples && (s.bpp_mask & bit) != 0) return &s;
  }
  return nullptr;
}

Optional<TileExtent> tile_extent(Tiling tiling, uint32_t bpb, uint32_t samples, bool dim3d) {
  if (tiling == Tiling::HiZ) return TileExtent{16 * 16, 16, 1, 1, 4096, 128};   // 16 x 16 blocks of 16 bytes
  if (tiling == Tiling::Tile4 && dim3d) dim3d = false;   // Tile4 has one swizzle for every dimension
  const Swizzle* s = tile_swizzle(tiling, bpb, samples, dim3d);
  if (!s) return {};
  uint32_t count[4] = {};   // u, v, r, s bits
  for (uint32_t i = 0; i < s->bits; ++i) {
    const char c = s->lsb_first[i].coord;
    count[c == 'u' ? 0 : c == 'v' ? 1 : c == 'r' ? 2 : 3] += 1;
  }
  TileExtent e;
  e.width_bytes = 1u << count[0];
  e.rows = 1u << count[1];
  e.depth = 1u << count[2];
  e.samples = 1u << count[3];
  e.bytes = 1u << s->bits;
  e.phys_width_bytes = e.width_bytes;
  return e;
}

uint32_t tile_offset(const Swizzle& swizzle, uint32_t u, uint32_t v, uint32_t r, uint32_t s) {
  uint32_t offset = 0;
  for (uint32_t i = 0; i < swizzle.bits; ++i) {
    const surface_tables::SwizzleBit b = swizzle.lsb_first[i];
    const uint32_t source = b.coord == 'u' ? u : b.coord == 'v' ? v : b.coord == 'r' ? r : s;
    offset |= ((source >> b.bit) & 1u) << i;
  }
  return offset;
}

MsaaLayout msaa_layout(const SurfaceDesc& d) {
  if (d.samples <= 1) return MsaaLayout::None;
  return (depth_or_stencil(d) || has(d, surface_usage::kHiZ)) ? MsaaLayout::Interleaved : MsaaLayout::Array;
}

SampleGrid interleaved_grid(uint32_t samples) {
  switch (samples) {
    case 2: return {2, 1};
    case 4: return {2, 2};
    case 8: return {4, 2};
    case 16: return {4, 4};
    default: return {1, 1};
  }
}

Optional<ImageAlignment> image_alignment(const SurfaceDesc& d, Tiling t) {
  if (!tiling_allowed(d, t)) [[unlikely]] return {};
  const uint32_t bytes = d.bpb / 8;
  if (t == Tiling::Tile64) {
    const bool dim3d = d.dim == SurfaceDim::D3;
    const uint32_t samples = msaa_layout(d) == MsaaLayout::Array ? d.samples : 1;
    const Optional<TileExtent> e = tile_extent(t, d.bpb, samples, dim3d);
    if (!e) return {};
    return ImageAlignment{e->width_bytes / bytes, e->rows, e->depth};
  }
  if (t == Tiling::HiZ) return ImageAlignment{2, 2, 1};                     // 16 x 16 depth pixels = 2 x 2 blocks
  if (has(d, surface_usage::kMcs)) return ImageAlignment{128 / bytes, 4, 1};  // (1024 / MCS bits per pixel) x 4
  if (has(d, surface_usage::kDepth)) return ImageAlignment{8, d.bpb == 16 ? 8u : 4u, 1};
  if (has(d, surface_usage::kStencil | surface_usage::kCpb)) return ImageAlignment{16, 8, 1};
  if (!power_of_two(bytes)) return ImageAlignment{t == Tiling::Linear ? 128u : 16u, 4, 1};
  if (t == Tiling::Linear) return ImageAlignment{128 / bytes, 4, 1};
  if (t == Tiling::Tile4) {
    const bool block_compressed = d.block_width > 1 || d.block_height > 1;
    // Workaround 22018390030 (and Xe3P): 8 rows for a surface that can be compressed.
    const uint32_t rows = (d.compressible && !block_compressed && d.dim != SurfaceDim::D3) ? 8 : 4;
    return ImageAlignment{(d.bpb >= 64 ? 64u : 32u) / bytes, rows, 1};
  }
  return {};   // X: not given by 11.1
}

uint32_t choose_miptail_start(const SurfaceDesc& d, Tiling t) {
  // Rule 1 (workaround 22015614752 never applies on these platforms).
  if (t != Tiling::Tile64 || d.samples > 1 || d.planar_yuv || d.software_detile || !surface_desc_valid(d)) return d.levels;
  const bool dim3d = d.dim == SurfaceDim::D3;
  const Optional<uint32_t> column = tail_column(d.bpb);
  const Optional<TileExtent> tile = tile_extent(t, d.bpb, 1, dim3d);
  if (!column || !tile) return d.levels;
  // Rules 2 and 3.
  uint32_t max_tail = 15;
  if (!dim3d && (d.compressible || d.bpb == 128)) max_tail = 11;
  // Rule 4.
  uint32_t first = d.levels > max_tail ? d.levels - max_tail : 0;
  first = max32(first, d.min_miptail_start);
  // Rule 5.
  const TailOffset slot0 = (dim3d ? surface_tables::kMipTail3d : surface_tables::kMipTail2d)[0][*column];
  const uint32_t tile_w = tile->width_bytes / (d.bpb / 8);
  const uint32_t room_w = tile_w - slot0.x, room_h = tile->rows - slot0.y, room_d = tile->depth - slot0.z;
  for (uint32_t level = first; level < d.levels; ++level) {
    const LevelSize s = level_size(d, level);
    if (s.w <= room_w && s.h <= room_h && (!dim3d || s.d <= room_d)) return level;
  }
  return d.levels;
}

Optional<TailOffset> miptail_slot(uint32_t index, uint32_t bpb, bool dim3d) {
  const Optional<uint32_t> column = tail_column(bpb);
  if (index >= 15 || !column) return {};
  return (dim3d ? surface_tables::kMipTail3d : surface_tables::kMipTail2d)[index][*column];
}

const char* layout_status_name(LayoutStatus status) {
  switch (status) {
    case LayoutStatus::Ok: return "ok";
    case LayoutStatus::BadDesc: return "bad surface";
    case LayoutStatus::TilingNotAllowed: return "tiling not allowed";
    case LayoutStatus::NoAlignment: return "no alignment";
    case LayoutStatus::FieldOverflow: return "field overflow";
  }
  return "unknown";
}

LayoutStatus calc_layout(const SurfaceDesc& d, Tiling t, SurfaceLayout* out) {
  if (!surface_desc_valid(d)) [[unlikely]] return LayoutStatus::BadDesc;
  if (!tiling_allowed(d, t)) [[unlikely]] return LayoutStatus::TilingNotAllowed;
  const Optional<ImageAlignment> alignment = image_alignment(d, t);
  if (!alignment) [[unlikely]] return LayoutStatus::NoAlignment;
  SurfaceLayout l;
  l.tiling = t;
  l.msaa = msaa_layout(d);
  l.alignment = *alignment;
  l.bytes_per_element = d.bpb / 8;
  const bool dim3d = d.dim == SurfaceDim::D3;
  if (t == Tiling::Linear) {
    l.tile = TileExtent{1, 1, 1, 1, 1, 1};
  } else {
    const Optional<TileExtent> tile = tile_extent(t, d.bpb, l.msaa == MsaaLayout::Array && t == Tiling::Tile64 ? d.samples : 1,
                                                  dim3d && t == Tiling::Tile64);
    if (!tile) [[unlikely]] return LayoutStatus::NoAlignment;
    l.tile = *tile;
  }
  l.miptail_start = choose_miptail_start(d, t);
  l.miptail_field = static_cast<uint8_t>(l.miptail_start < d.levels ? l.miptail_start : kNoMipTail);

  // Slice 0's extent (11.1 "Miplevel and slice placement").
  const uint32_t placed = min32(d.levels - 1, l.miptail_start);
  uint32_t aw[3] = {}, ah0 = 0, ah1 = 0, ah_rest = 0;
  for (uint32_t level = 0; level <= placed; ++level) {
    const LevelSize s = level_size(d, level);
    const uint32_t w = align_up(s.w, l.alignment.width), h = align_up(s.h, l.alignment.height);
    if (level < 3) aw[level] = w;
    if (level == 0) ah0 = h;
    else if (level == 1) ah1 = h;
    else ah_rest += h;
  }
  if (placed == 0) {
    l.slice_width = aw[0];
    l.slice_height = ah0;
  } else {
    l.slice_width = max32(aw[0], aw[1] + aw[2]);
    l.slice_height = max32(ah0 + ah1, ah0 + ah_rest);
  }

  // Array pitch (QPitch), steps 1 to 4.
  uint32_t pitch = align_up(l.slice_height, l.alignment.height);
  if (dim3d && t != Tiling::Linear) pitch = align_up(pitch, l.tile.rows);
  if (has(d, surface_usage::kDepth) && d.compressible) pitch = align_up(pitch, 8);
  l.array_pitch_rows = pitch;
  // Step 6: the slices.
  if (dim3d) {
    l.slices = t == Tiling::Tile64 ? div_up(align_up(d.depth, l.alignment.depth), l.tile.depth) : d.depth;
  } else {
    l.slices = d.array_layers * (l.msaa == MsaaLayout::Array && t != Tiling::Tile64 ? d.samples : 1);
  }
  // Step 5: the field.
  const bool stencil_3d = dim3d && has(d, surface_usage::kStencil) && t != Tiling::Tile64;
  const uint32_t qpitch = stencil_3d ? pitch / 8 : pitch / 4;
  if (qpitch > kQpitchMax && l.slices > 1) [[unlikely]] return LayoutStatus::FieldOverflow;
  l.qpitch_field = qpitch > kQpitchMax ? 0 : qpitch;

  // Row pitch and size.
  const uint64_t tiles_across = (uint64_t{l.slice_width} * l.bytes_per_element + l.tile.width_bytes - 1) / l.tile.width_bytes;
  const uint64_t row_bytes = tiles_across * l.tile.phys_width_bytes;
  if (row_bytes > UINT32_MAX) [[unlikely]] return LayoutStatus::FieldOverflow;
  l.row_pitch = static_cast<uint32_t>(row_bytes);
  l.total_rows = uint64_t{pitch} * l.slices;
  if (t == Tiling::Linear) {
    l.size = row_bytes * l.total_rows;
  } else {
    const uint64_t tile_rows = (l.total_rows + l.tile.rows - 1) / l.tile.rows;
    uint64_t size = 0;
    if (__builtin_mul_overflow(tiles_across, tile_rows, &size) ||
        __builtin_mul_overflow(size, uint64_t{l.tile.bytes}, &size)) [[unlikely]] {
      return LayoutStatus::FieldOverflow;
    }
    l.size = size;
  }

  // RENDER_SURFACE_STATE alignment fields.
  const bool trivial = d.levels == 1 && l.slices == 1 && d.depth == 1;
  if (t == Tiling::Tile64 || trivial) {
    l.halign_code = 3;   // 128 bytes
    l.valign_code = 1;   // 4 rows
  } else {
    const bool in_elements = l.bytes_per_element % 3 == 0;
    l.halign_code = halign_code(in_elements ? l.alignment.width : l.alignment.width * l.bytes_per_element);
    l.valign_code = valign_code(l.alignment.height);
    if (l.halign_code == 0xFF || l.valign_code == 0xFF) [[unlikely]] return LayoutStatus::NoAlignment;
  }
  *out = l;
  return LayoutStatus::Ok;
}

Optional<LevelOffset> level_offset(const SurfaceDesc& d, const SurfaceLayout& l, uint32_t level, uint32_t z) {
  if (level >= d.levels) [[unlikely]] return {};
  const LevelSize size = level_size(d, level);
  if (z >= size.d) [[unlikely]] return {};
  const uint32_t base = min32(level, l.miptail_start);
  LevelOffset o;
  auto aligned_w = [&](uint32_t lv) { return align_up(level_size(d, lv).w, l.alignment.width); };
  auto aligned_h = [&](uint32_t lv) { return align_up(level_size(d, lv).h, l.alignment.height); };
  if (base >= 1) o.y = aligned_h(0);
  if (base >= 2) o.x = aligned_w(1);
  for (uint32_t lv = 2; lv < base; ++lv) o.y += aligned_h(lv);
  if (level >= l.miptail_start) {
    const Optional<TailOffset> slot = miptail_slot(level - l.miptail_start, d.bpb, d.dim == SurfaceDim::D3);
    if (!slot) [[unlikely]] return {};
    o.x += slot->x;
    o.y += slot->y;
    o.z += slot->z;
  }
  if (d.dim == SurfaceDim::D3 && l.tiling == Tiling::Tile64) o.z += z;
  return o;
}

Optional<uint64_t> element_offset(const SurfaceDesc& d, const SurfaceLayout& l, uint32_t level, uint32_t layer, uint32_t z,
                                  uint32_t sample, uint32_t x, uint32_t y) {
  const Optional<LevelOffset> o = level_offset(d, l, level, z);
  if (!o) [[unlikely]] return {};
  const LevelSize size = level_size(d, level);
  const bool tile64 = l.tiling == Tiling::Tile64;
  const bool sample_in_tile = tile64 && l.msaa == MsaaLayout::Array;
  const bool sample_in_slice = !tile64 && l.msaa == MsaaLayout::Array;
  const uint32_t samples = l.msaa == MsaaLayout::Array ? d.samples : 1;   // interleaved: the caller addresses the sample grid
  if (x >= size.w || y >= size.h || layer >= d.array_layers || sample >= samples || l.tiling == Tiling::HiZ) [[unlikely]] return {};
  uint32_t slice = 0, r = 0;
  if (d.dim == SurfaceDim::D3) {
    if (tile64) {
      slice = o->z / l.tile.depth;
      r = o->z % l.tile.depth;
    } else {
      slice = z;
    }
  } else {
    slice = sample_in_slice ? layer * d.samples + sample : layer;
  }
  const uint64_t xe = uint64_t{o->x} + x;
  const uint64_t ye = uint64_t{o->y} + y + uint64_t{slice} * l.array_pitch_rows;
  const uint64_t xb = xe * l.bytes_per_element;
  if (l.tiling == Tiling::Linear) return ye * l.row_pitch + xb;
  const Swizzle* swizzle = tile_swizzle(l.tiling, d.bpb, sample_in_tile ? d.samples : 1, d.dim == SurfaceDim::D3 && tile64);
  if (!swizzle) [[unlikely]] return {};
  const uint64_t tiles_per_row = l.row_pitch / l.tile.phys_width_bytes;
  const uint64_t tile = (ye / l.tile.rows) * tiles_per_row + xb / l.tile.width_bytes;
  return tile * l.tile.bytes + tile_offset(*swizzle, static_cast<uint32_t>(xb % l.tile.width_bytes),
                                           static_cast<uint32_t>(ye % l.tile.rows), r, sample_in_tile ? sample : 0);
}

Optional<SurfaceDesc> hiz_desc(const SurfaceDesc& depth) {
  if (!surface_desc_valid(depth) || !has(depth, surface_usage::kDepth) || has(depth, surface_usage::kStencil)) [[unlikely]] return {};
  SurfaceDesc h;
  h.dim = depth.dim;
  h.width = depth.width;
  h.height = depth.height;
  h.depth = depth.depth;
  h.levels = depth.levels;
  h.array_layers = depth.array_layers;
  h.samples = 1;                  // HiZ covers pixels, not samples
  h.bpb = 128;
  h.block_width = 8;              // one block covers 8 x 8 depth pixels on Xe-HPG and later
  h.block_height = 8;
  h.usage = surface_usage::kHiZ;
  return h;
}

Optional<HizCommandFields> hiz_command_fields(const SurfaceLayout& hiz) {
  if (hiz.tiling != Tiling::HiZ || hiz.row_pitch == 0 || hiz.row_pitch > kHizPitchMax) [[unlikely]] return {};
  return HizCommandFields{hiz.row_pitch - 1, hiz.qpitch_field, 3};
}

uint32_t mcs_bits_per_pixel(uint32_t samples) {
  switch (samples) {
    case 2:
    case 4: return 8;
    case 8: return 32;
    case 16: return 64;
    default: return 0;
  }
}

Optional<SurfaceDesc> mcs_desc(const SurfaceDesc& main, const SurfaceLayout& main_layout) {
  const uint32_t bpp = mcs_bits_per_pixel(main.samples);
  const bool bad = bpp == 0 || main.dim != SurfaceDim::D2 || main.levels != 1 || msaa_layout(main) != MsaaLayout::Array ||
                   main_layout.msaa != MsaaLayout::Array;
  if (bad) [[unlikely]] return {};
  SurfaceDesc m;
  m.dim = SurfaceDim::D2;
  m.width = main.width;
  m.height = align_up(main.height, main_layout.alignment.height);
  m.array_layers = main.array_layers;
  m.bpb = bpp;
  m.usage = surface_usage::kMcs;
  return m;
}

}  // namespace hardware::intel_xe2
