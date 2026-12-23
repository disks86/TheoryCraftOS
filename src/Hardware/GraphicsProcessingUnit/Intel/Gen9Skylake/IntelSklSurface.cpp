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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklSurface.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklTileTables.hpp"

namespace hardware::intel_skl {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kTailLastUsableSlot = 11;   // 11.2: slots 12 to 14 are not 256-byte aligned and are not used

bool valid_samples(uint32_t samples) { return samples == 1 || samples == 2 || samples == 4 || samples == 8 || samples == 16; }
uint32_t log2_u32(uint32_t v) { return v ? 31u - static_cast<uint32_t>(__builtin_clz(v)) : 0u; }

// Index into the tile tables: 16, 8, 4, 2, 1 bytes -> 0..4; 5 for anything else.
uint32_t element_index(uint32_t bytes) {
  switch (bytes) {
    case 16: return 0;
    case 8: return 1;
    case 4: return 2;
    case 2: return 3;
    case 1: return 4;
    default: return 5;
  }
}

constexpr uint64_t align_up64(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t align_up32(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t ceil_div(uint32_t a, uint32_t b) { return (a + b - 1) / b; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
uint64_t gcd64(uint64_t a, uint64_t b) {
  while (b) {
    const uint64_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

// The sample grid of interleaved (MSFMT_DEPTH_STENCIL) storage: width and height factors.
void sample_grid(uint32_t samples, uint32_t* w, uint32_t* h) {
  constexpr uint8_t kW[5] = {1, 2, 2, 4, 4};
  constexpr uint8_t kH[5] = {1, 1, 2, 2, 4};
  const uint32_t i = log2_u32(samples);
  *w = kW[i < 5 ? i : 4];
  *h = kH[i < 5 ? i : 4];
}

// The extent of the swizzle of a Yf or Ys tile: the highest x and y bits used, from the generated table (bits 15 down to 4 for Ys, the
// low eight codes for Yf; bits 3:0 are always x3:x0).
void swizzle_extent(const uint8_t (&codes)[tile::kSwizzleBits], uint32_t first, uint32_t* x_bits, uint32_t* y_bits) {
  uint32_t xb = 4;
  uint32_t yb = 0;
  for (uint32_t k = first; k < tile::kSwizzleBits; ++k) {
    const uint32_t kind = codes[k] >> 4;
    const uint32_t index = codes[k] & 0xF;
    if (kind == tile::kSwizzleX) xb = max_u32(xb, index + 1);
    if (kind == tile::kSwizzleY) yb = max_u32(yb, index + 1);
  }
  *x_bits = xb;
  *y_bits = yb;
}

uint32_t swizzle(const uint8_t (&codes)[tile::kSwizzleBits], uint32_t first, uint32_t x_bytes, uint32_t y, uint32_t sample) {
  const uint32_t source[3] = {x_bytes, y, sample};
  uint32_t offset = x_bytes & 0xF;
  for (uint32_t k = first; k < tile::kSwizzleBits; ++k) {
    const uint32_t kind = codes[k] >> 4;
    const uint32_t index = codes[k] & 0xF;
    const uint32_t bit = (source[kind < 3 ? kind : 0] >> index) & 1u;
    offset |= bit << (15 - k);
  }
  return offset;
}

bool rect_inside(uint32_t u, uint32_t v, uint32_t w, uint32_t h, uint32_t tile_w, uint32_t tile_h) {
  return u <= tile_w && w <= tile_w - u && v <= tile_h && h <= tile_h - v;
}
bool rects_overlap(const LevelPlacement& a, const LevelPlacement& b) {
  return a.x < b.x + b.width && b.x < a.x + a.width && a.y < b.y + b.height && b.y < a.y + a.height;
}

}  // namespace

ElementLayout element_of(const format::FormatInfo& info) {
  ElementLayout e;
  e.bits = info.bpb;
  e.block_width = info.block_width;
  e.block_height = info.block_height;
  return e;
}

bool tile_shape(Tiling tiling, uint32_t element_bytes, uint32_t samples, TileShape* out) {
  if (!out || !valid_samples(samples)) [[unlikely]] return false;
  *out = TileShape{};
  switch (tiling) {
    case Tiling::Linear: return true;
    case Tiling::X: out->width_bytes = 512, out->height = 8; break;
    case Tiling::Y: out->width_bytes = 128, out->height = 32; break;
    case Tiling::W: out->width_bytes = 64, out->height = 64; break;
    case Tiling::Yf:
    case Tiling::Ys: {
      const uint32_t e = element_index(element_bytes);
      if (e > 4) [[unlikely]] return false;
      const uint32_t s = tiling == Tiling::Ys ? log2_u32(samples) : 0;
      uint32_t xb = 0, yb = 0;
      swizzle_extent(tile::kYsSwizzle[s][e], tiling == Tiling::Ys ? 0 : 4, &xb, &yb);
      out->width_bytes = 1u << xb;
      out->height = 1u << yb;
      break;
    }
  }
  out->width_elements = element_bytes ? out->width_bytes / element_bytes : 0;
  return true;
}

uint8_t alignment_code(uint32_t alignment) {
  switch (alignment) {
    case 4: return 1;
    case 8: return 2;
    case 16: return 3;
    default: return 0;
  }
}

bool level_alignment(const SurfaceDesc& desc, uint32_t* halign, uint32_t* valign) {
  if (!halign || !valign) [[unlikely]] return false;
  if (desc.tiling == Tiling::Yf || desc.tiling == Tiling::Ys) {
    if ((desc.element.bits & 7u) != 0) [[unlikely]] return false;
    TileShape t;
    if (!tile_shape(desc.tiling, desc.element.bits / 8, desc.samples, &t)) [[unlikely]] return false;
    *halign = t.width_elements;
    *valign = t.height;
    return true;
  }
  if (desc.dim == SurfaceDim::D1 && desc.tiling == Tiling::Linear) {
    *halign = 64, *valign = 1;
    return true;
  }
  const bool compressed = desc.element.block_width != 1 || desc.element.block_height != 1;
  switch (desc.usage) {
    case SurfaceUsage::Color:
      *halign = compressed ? 4 : (desc.aux_possible ? 16 : 4);
      *valign = 4;
      return true;
    case SurfaceUsage::Depth:
      *halign = desc.depth_16bit ? 8 : 4;
      *valign = 4;
      return true;
    case SurfaceUsage::Stencil: *halign = 8, *valign = 8; return true;
    case SurfaceUsage::HiZ: *halign = 2, *valign = 2; return true;
    case SurfaceUsage::Mcs: *halign = 16, *valign = 4; return true;
    case SurfaceUsage::Ccs:
      // 128 by 64 main-surface pixels, in CCS elements (each covers one block of the main surface).
      if (desc.element.block_width == 0 || desc.element.block_height == 0 || 128 % desc.element.block_width != 0 ||
          64 % desc.element.block_height != 0) [[unlikely]]
        return false;
      *halign = 128 / desc.element.block_width;
      *valign = 64 / desc.element.block_height;
      return true;
  }
  return false;
}

MemStatus compute_surface_layout(const SurfaceDesc& d, SurfaceLayout* out) {
  if (!out) [[unlikely]] return MemStatus::BadArgument;
  *out = SurfaceLayout{};
  // Limits and the shape rules.
  if (!valid_samples(d.samples) || d.width == 0 || d.height == 0 || d.depth == 0 || d.layers == 0 || d.levels == 0) [[unlikely]]
    return MemStatus::BadArgument;
  if (d.width > kMaxSurfaceDimension || d.height > kMaxSurfaceDimension || d.depth > kMaxSurfaceLayers || d.layers > kMaxSurfaceLayers ||
      d.levels > kMaxMipLevels) [[unlikely]]
    return MemStatus::BadArgument;
  if (d.element.bits == 0 || d.element.bits > 128 || d.element.block_width == 0 || d.element.block_height == 0) [[unlikely]]
    return MemStatus::BadArgument;
  if ((d.dim == SurfaceDim::D1 && (d.height != 1 || d.depth != 1)) || (d.dim != SurfaceDim::D3 && d.depth != 1) ||
      (d.dim == SurfaceDim::D3 && d.layers != 1)) [[unlikely]]
    return MemStatus::BadArgument;
  if (d.dim == SurfaceDim::Cube && (d.width != d.height || d.layers > kMaxSurfaceLayers / 6)) [[unlikely]] return MemStatus::BadArgument;
  if (d.samples > 1 && d.dim != SurfaceDim::D2) [[unlikely]] return MemStatus::BadArgument;
  {
    uint32_t largest = max_u32(d.width, d.height);
    if (d.dim == SurfaceDim::D3) largest = max_u32(largest, d.depth);
    if (d.levels > log2_u32(largest) + 1) [[unlikely]] return MemStatus::BadArgument;
  }
  // Usage and tiling.
  const bool w_tiled = d.tiling == Tiling::W;
  if (w_tiled != (d.usage == SurfaceUsage::Stencil)) [[unlikely]] return MemStatus::BadArgument;
  const bool aux = d.usage == SurfaceUsage::HiZ || d.usage == SurfaceUsage::Mcs || d.usage == SurfaceUsage::Ccs;
  if (aux && (d.tiling != Tiling::Y || d.samples != 1)) [[unlikely]] return MemStatus::BadArgument;
  const bool standard = d.tiling == Tiling::Yf || d.tiling == Tiling::Ys;
  if (standard && (d.usage != SurfaceUsage::Color && d.usage != SurfaceUsage::Depth)) [[unlikely]] return MemStatus::BadArgument;
  if (standard && (d.dim == SurfaceDim::D1 || d.dim == SurfaceDim::D3)) [[unlikely]] return MemStatus::Unsupported;
  const uint32_t element_bytes = (d.element.bits & 7u) == 0 ? d.element.bits / 8 : 0;
  if (standard && element_index(element_bytes) > 4) [[unlikely]] return MemStatus::Unsupported;

  SurfaceLayout& L = *out;
  L.tiling = d.tiling;
  L.samples = d.samples;
  L.levels = d.levels;
  L.interleaved = d.samples > 1 && (d.usage == SurfaceUsage::Depth || d.usage == SurfaceUsage::Stencil || d.usage == SurfaceUsage::HiZ);
  L.samples_in_tile = d.samples > 1 && !L.interleaved && d.tiling == Tiling::Ys;
  const bool arrayed = d.samples > 1 && !L.interleaved && !L.samples_in_tile;

  if (!level_alignment(d, &L.halign, &L.valign)) [[unlikely]] return MemStatus::BadArgument;
  L.halign_code = standard ? 0 : alignment_code(L.halign);
  L.valign_code = standard ? 0 : alignment_code(L.valign);

  TileShape shape;
  if (!tile_shape(d.tiling, element_bytes, d.samples, &shape)) [[unlikely]] return MemStatus::BadArgument;
  L.tile_width_bytes = shape.width_bytes;
  L.tile_height = shape.height;
  const bool tiled = d.tiling != Tiling::Linear;
  L.tile_bytes = d.tiling == Tiling::Ys ? kPageBytes64K : (tiled ? shape.width_bytes * shape.height : 0);
  const uint32_t tile_w_el = element_bytes ? shape.width_bytes / element_bytes : shape.width_bytes * 8 / d.element.bits;

  L.array_slices = d.dim == SurfaceDim::Cube ? 6 * d.layers : (d.dim == SurfaceDim::D3 ? d.depth : d.layers);
  if (arrayed) L.array_slices *= d.samples;
  if (L.array_slices > kMaxSurfaceLayers * 16u) [[unlikely]] return MemStatus::BadArgument;

  uint32_t grid_w = 1, grid_h = 1;
  if (L.interleaved) sample_grid(d.samples, &grid_w, &grid_h);

  // Level extents in elements.
  for (uint32_t i = 0; i < d.levels; ++i) {
    LevelPlacement& lv = L.level[i];
    const uint32_t pw = max_u32(1, d.width >> i) * grid_w;
    const uint32_t ph = (d.dim == SurfaceDim::D1 ? 1 : max_u32(1, d.height >> i)) * grid_h;
    lv.width = ceil_div(pw, d.element.block_width);
    lv.height = ceil_div(ph, d.element.block_height);
    lv.depth = d.dim == SurfaceDim::D3 ? max_u32(1, d.depth >> i) : 1;
  }

  uint32_t last_rows = 0;
  if (d.dim == SurfaceDim::D1 && !tiled) {
    // The Gen9 1D layout: all levels in one row, each aligned to 64 elements; array layers are rows.
    uint32_t x = 0;
    for (uint32_t i = 0; i < d.levels; ++i) {
      L.level[i].x = x;
      L.level[i].y = 0;
      x += align_up32(L.level[i].width, L.halign);
    }
    L.slice_width = x;
    L.slice_height = 1;
    L.qpitch = 1;
    last_rows = 1;
  } else {
    // Standard tiling: the first level from which every remaining one fits the tail slots inside one tile without overlapping.
    uint32_t placed = d.levels;
    if (standard) {
      L.mip_tail_first_slot = d.tiling == Tiling::Ys ? log2_u32(d.samples) : 4;
      const uint32_t e = element_index(element_bytes);
      for (uint32_t s = 0; s < d.levels && L.mip_tail_start == kNoMipTail; ++s) {
        if (L.mip_tail_first_slot + (d.levels - 1 - s) > kTailLastUsableSlot) continue;
        bool fits = true;
        for (uint32_t j = s; j < d.levels && fits; ++j) {
          const tile::TailOffset& o = tile::kMipTailOffset[L.mip_tail_first_slot + (j - s)][e];
          LevelPlacement r = L.level[j];
          r.x = o.u;
          r.y = o.v;
          fits = rect_inside(o.u, o.v, r.width, r.height, tile_w_el, L.tile_height);
          for (uint32_t k = s; k < j && fits; ++k) {
            const tile::TailOffset& p = tile::kMipTailOffset[L.mip_tail_first_slot + (k - s)][e];
            LevelPlacement q = L.level[k];
            q.x = p.u;
            q.y = p.v;
            fits = !rects_overlap(r, q);
          }
        }
        if (fits) L.mip_tail_start = s;
      }
      if (L.mip_tail_start != kNoMipTail) placed = L.mip_tail_start + 1;
    }
    // Aligned extents of the levels placed in the 2D arrangement (the tail counts as one tile).
    uint32_t aw[kMaxMipLevels] = {};
    uint32_t ah[kMaxMipLevels] = {};
    for (uint32_t i = 0; i < placed; ++i) {
      const bool tail = i == L.mip_tail_start;
      aw[i] = tail ? tile_w_el : align_up32(L.level[i].width, L.halign);
      ah[i] = tail ? L.tile_height : align_up32(L.level[i].height, L.valign);
    }
    // Level 0 at the top left, level 1 below it, levels 2 and up to the right of level 1, stacked downwards.
    uint32_t below = 0;
    for (uint32_t i = 0; i < placed; ++i) {
      LevelPlacement& lv = L.level[i];
      if (i == 0) {
        lv.x = 0, lv.y = 0;
      } else if (i == 1) {
        lv.x = 0, lv.y = ah[0];
      } else {
        lv.x = aw[1];
        lv.y = ah[0] + below;
        below += ah[i];
      }
    }
    if (placed == 1) {
      L.slice_width = aw[0];
      L.slice_height = ah[0];
    } else if (placed == 2) {
      L.slice_width = max_u32(aw[0], aw[1]);
      L.slice_height = ah[0] + ah[1];
    } else {
      L.slice_width = max_u32(aw[0], aw[1] + aw[2]);
      L.slice_height = max_u32(ah[0] + ah[1], ah[0] + below);
    }
    for (uint32_t i = 0; i < placed; ++i) {
      const uint32_t extent = i == L.mip_tail_start ? L.tile_height : L.level[i].height;
      last_rows = max_u32(last_rows, L.level[i].y + extent);
    }
    if (L.mip_tail_start != kNoMipTail) {
      const LevelPlacement base = L.level[L.mip_tail_start];
      const uint32_t e = element_index(element_bytes);
      for (uint32_t j = L.mip_tail_start; j < d.levels; ++j) {
        const tile::TailOffset& o = tile::kMipTailOffset[L.mip_tail_first_slot + (j - L.mip_tail_start)][e];
        L.level[j].x = base.x + o.u;
        L.level[j].y = base.y + o.v;
        L.level[j].in_tail = true;
      }
    }
    L.qpitch = align_up32(L.slice_height, L.valign);
    if (d.dim == SurfaceDim::D3 && tiled) L.qpitch = align_up32(L.qpitch, L.tile_height);
    if (d.usage == SurfaceUsage::Ccs) L.qpitch = align_up32(L.qpitch, 256 / d.element.block_height);
  }

  // Row pitch.
  const uint64_t row_bytes = (uint64_t{L.slice_width} * d.element.bits + 7) / 8;
  uint64_t pitch = 0;
  if (tiled) {
    pitch = align_up64(row_bytes, L.tile_width_bytes);
  } else {
    uint64_t unit = element_bytes ? element_bytes : 1;
    if (d.yuv_render_target) unit *= 2;
    if (d.scanout) unit = unit / gcd64(unit, 64) * 64;
    pitch = align_up64(row_bytes, unit);
  }
  if (pitch == 0 || pitch > kMaxPitchBytes) [[unlikely]] return MemStatus::BadArgument;
  L.row_pitch = static_cast<uint32_t>(pitch);

  // Height and size: whole QPitches for every slice but the last, which needs only the rows its levels reach.
  uint64_t rows = uint64_t{L.qpitch} * (L.array_slices - 1) + last_rows;
  if (tiled) rows = align_up64(rows, L.tile_height);
  if (rows > 0xFFFFFFFFu) [[unlikely]] return MemStatus::BadArgument;
  L.total_rows = static_cast<uint32_t>(rows);
  if (tiled) {
    const uint64_t tiles = (rows / L.tile_height) * (pitch / L.tile_width_bytes);
    L.size_bytes = tiles * L.tile_bytes;
    L.base_alignment = d.tiling == Tiling::Ys ? kPageBytes64K : kPageBytes4K;
    L.allocation_bytes = align_up64(L.size_bytes, L.base_alignment);
  } else {
    L.size_bytes = pitch * rows;
    L.base_alignment = 64;
    L.allocation_bytes = align_up64(L.size_bytes + kLinearOverfetchBytes, kPageBytes4K);
  }
  return MemStatus::Ok;
}

uint32_t tile_x_offset(uint32_t x_bytes, uint32_t y) { return (y & 7u) * 512u + (x_bytes & 511u); }

uint32_t tile_y_offset(uint32_t x_bytes, uint32_t y) {
  return ((x_bytes & 127u) >> 4) * 512u + (y & 31u) * 16u + (x_bytes & 15u);
}

uint32_t tile_ys_offset(uint32_t element_bytes, uint32_t samples, uint32_t x_bytes, uint32_t y, uint32_t sample) {
  const uint32_t e = element_index(element_bytes);
  const uint32_t s = log2_u32(samples);
  return swizzle(tile::kYsSwizzle[s < 5 ? s : 0][e < 5 ? e : 0], 0, x_bytes, y, sample);
}

uint32_t tile_yf_offset(uint32_t element_bytes, uint32_t x_bytes, uint32_t y) {
  const uint32_t e = element_index(element_bytes);
  return swizzle(tile::kYsSwizzle[0][e < 5 ? e : 0], 4, x_bytes, y, 0);
}

MemStatus element_offset(const SurfaceDesc& d, const SurfaceLayout& L, uint32_t level, uint32_t slice, uint32_t sample, uint32_t x,
                         uint32_t y, uint64_t* out) {
  if (!out || level >= L.levels || sample >= L.samples || (d.element.bits & 7u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (L.tiling == Tiling::W || L.interleaved) [[unlikely]] return MemStatus::Unsupported;
  const LevelPlacement& lv = L.level[level];
  if (x >= lv.width || y >= lv.height) [[unlikely]] return MemStatus::BadArgument;
  const bool arrayed = L.samples > 1 && !L.samples_in_tile;
  const uint32_t layers = arrayed ? L.array_slices / L.samples : L.array_slices;
  if (slice >= layers || (d.dim == SurfaceDim::D3 && slice >= lv.depth)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t index = arrayed ? slice * L.samples + sample : slice;
  const uint32_t bpe = d.element.bits / 8;
  const uint64_t x_bytes = uint64_t{lv.x + x} * bpe;
  const uint64_t row = uint64_t{lv.y} + y + uint64_t{index} * L.qpitch;
  if (L.tiling == Tiling::Linear) {
    *out = row * L.row_pitch + x_bytes;
    return MemStatus::Ok;
  }
  const uint64_t tiles_across = L.row_pitch / L.tile_width_bytes;
  const uint64_t tile = (row / L.tile_height) * tiles_across + x_bytes / L.tile_width_bytes;
  const uint32_t ix = static_cast<uint32_t>(x_bytes % L.tile_width_bytes);
  const uint32_t iy = static_cast<uint32_t>(row % L.tile_height);
  uint32_t inner = 0;
  switch (L.tiling) {
    case Tiling::X: inner = tile_x_offset(ix, iy); break;
    case Tiling::Y: inner = tile_y_offset(ix, iy); break;
    case Tiling::Yf: inner = tile_yf_offset(bpe, ix, iy); break;
    case Tiling::Ys: inner = tile_ys_offset(bpe, L.samples_in_tile ? L.samples : 1, ix, iy, L.samples_in_tile ? sample : 0); break;
    default: return MemStatus::Unsupported;
  }
  *out = tile * L.tile_bytes + inner;
  return MemStatus::Ok;
}

}  // namespace hardware::intel_skl
