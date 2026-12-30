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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Setup.hpp"

namespace hardware::intel_gen6 {

namespace {

constexpr uint32_t kMaxPitch = 128u * 1024u;          // 9.5: 0x400 units of 128 bytes; also the surface state's pitch field
constexpr uint64_t kMaxOffset = uint64_t{1} << 48;
constexpr uint64_t kFourGiB = uint64_t{1} << 32;

constexpr uint64_t align_up(uint64_t x, uint64_t a) { return (x + a - 1) / a * a; }
constexpr uint32_t minify(uint32_t x, uint32_t level) {
  const uint32_t m = x >> level;
  return m == 0 ? 1u : m;
}
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a < b ? b : a; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr bool is_pow2(uint32_t x) { return x != 0 && (x & (x - 1)) == 0; }
// floor(log2(x)) + 1: the number of levels a dimension allows.
constexpr uint32_t level_count(uint32_t x) { return x == 0 ? 0u : 32u - static_cast<uint32_t>(__builtin_clz(x)); }

struct Element {
  uint32_t bw = 1, bh = 1, bytes = 1;
  bool power_of_two = true;
};

// Validates the usage, format and tiling and fills the element size. LayoutError::Ok on success.
LayoutError element_of(const SurfaceDesc& d, Element* e) {
  switch (d.usage) {
    case SurfaceUsage::Color: {
      const format::FormatInfo* info = format_info(d.format);
      if (info == nullptr || info->bits_per_block == 0 || info->bits_per_block % 8 != 0) [[unlikely]] return LayoutError::BadFormat;
      if ((info->caps & (format::kSample | format::kRenderTarget)) == 0) [[unlikely]] return LayoutError::BadFormat;
      e->bw = info->block_width;
      e->bh = info->block_height;
      e->bytes = info->bits_per_block / 8u;
      e->power_of_two = is_pow2(e->bytes);
      if (d.tiling != TileMode::Linear && d.tiling != TileMode::X && d.tiling != TileMode::Y) [[unlikely]] return LayoutError::BadTiling;
      // A tile row must hold whole elements (96-bit formats are linear only).
      if (d.tiling != TileMode::Linear && !e->power_of_two) [[unlikely]] return LayoutError::BadTiling;
      if (d.scanout && d.tiling == TileMode::Y) [[unlikely]] return LayoutError::BadTiling;
      return LayoutError::Ok;
    }
    case SurfaceUsage::Depth:
      if (d.depth_format != DepthFormat::D32Float && d.depth_format != DepthFormat::D24UnormX8 && d.depth_format != DepthFormat::D16Unorm)
          [[unlikely]]
        return LayoutError::BadFormat;
      e->bytes = d.depth_format == DepthFormat::D16Unorm ? 2u : 4u;
      return d.tiling == TileMode::Y && !d.scanout ? LayoutError::Ok : LayoutError::BadTiling;
    case SurfaceUsage::Stencil:
      e->bytes = 1;
      return d.tiling == TileMode::W && !d.scanout ? LayoutError::Ok : LayoutError::BadTiling;
    case SurfaceUsage::HiZ:
      e->bw = 8;
      e->bh = 4;
      e->bytes = 16;
      return d.tiling == TileMode::HiZ && !d.scanout ? LayoutError::Ok : LayoutError::BadTiling;
  }
  return LayoutError::BadFormat;
}

LayoutError check_dimensions(const SurfaceDesc& d) {
  if (d.width == 0 || d.height == 0 || d.depth == 0) [[unlikely]] return LayoutError::BadSize;
  uint32_t largest = max_u32(d.width, d.height);
  switch (d.dim) {
    case SurfaceDim::D1:
      if (d.height != 1 || d.depth != 1 || d.width > PipelineLimits::kMax2dSize) [[unlikely]] return LayoutError::BadSize;
      break;
    case SurfaceDim::D2:
      if (d.depth != 1 || largest > PipelineLimits::kMax2dSize) [[unlikely]] return LayoutError::BadSize;
      break;
    case SurfaceDim::Cube:
      if (d.depth != 1 || d.width != d.height || largest > PipelineLimits::kMax2dSize) [[unlikely]] return LayoutError::BadSize;
      if (d.layers != 1) [[unlikely]] return LayoutError::BadLayers;   // no cube arrays on this generation
      break;
    case SurfaceDim::D3:
      // 3D surfaces are colour textures only.
      if (d.usage != SurfaceUsage::Color || max_u32(largest, d.depth) > PipelineLimits::kMax3dSize) [[unlikely]] return LayoutError::BadSize;
      if (d.layers != 1) [[unlikely]] return LayoutError::BadLayers;
      largest = max_u32(largest, d.depth);
      break;
  }
  if (d.layers == 0 || d.layers > PipelineLimits::kMaxArrayLayers) [[unlikely]] return LayoutError::BadLayers;
  if (d.levels == 0 || d.levels > kMaxLevels || d.levels > level_count(largest)) [[unlikely]] return LayoutError::BadLevels;
  if (!PipelineLimits::sample_count_supported(d.samples)) [[unlikely]] return LayoutError::BadSamples;
  if (d.samples == 4) {
    // 9.8: multisampled surfaces are 2D, tiled, single-level and never scanout; a colour format must allow 4x MSAA.
    if (d.dim != SurfaceDim::D2 || d.tiling == TileMode::Linear || d.levels != 1 || d.scanout) [[unlikely]] return LayoutError::BadSamples;
    if (d.usage == SurfaceUsage::Color) {
      const format::FormatInfo* info = format_info(d.format);
      if (info == nullptr || (info->caps & format::kMsaa4x) == 0) [[unlikely]] return LayoutError::BadSamples;
    }
  }
  return LayoutError::Ok;
}

void alignment_of(const SurfaceDesc& d, const Element& e, uint32_t* i, uint32_t* j) {
  // 9.8, the alignment table; HiZ: one element (8 x 4 samples).
  if (d.usage == SurfaceUsage::HiZ) {
    *i = 8;
    *j = 4;
  } else if (e.bw > 1 || e.bh > 1) {
    *i = e.bw;
    *j = e.bh;
  } else if (d.usage == SurfaceUsage::Stencil) {
    *i = 4;
    *j = 2;
  } else if (d.usage == SurfaceUsage::Depth || d.samples == 4) {
    *i = 4;
    *j = 4;
  } else {
    *i = 4;
    *j = 2;
  }
}

// The row pitch and size from the total extent in samples (2D and 3D schemes).
LayoutError finish_memory(SurfaceLayout* l) {
  const uint64_t width_elements = align_up(l->total_width, l->block_width) / l->block_width;
  const uint64_t rows = align_up(l->total_height, l->block_height) / l->block_height;
  const TileShape t = tile_shape(l->desc.tiling);
  uint64_t pitch = align_up(width_elements * l->bytes_per_block, t.pitch_bytes);
  if (l->desc.scanout) pitch = align_up(pitch, 64);
  if (pitch > kMaxPitch) [[unlikely]] return LayoutError::BadSize;
  l->row_pitch = static_cast<uint32_t>(pitch);
  l->rows = static_cast<uint32_t>(rows);
  l->size = align_up(pitch * align_up(rows, t.rows), kTileBytes);
  return LayoutError::Ok;
}

void layout_2d(SurfaceLayout* l) {
  const uint32_t i = l->align_i, j = l->align_j;
  uint32_t w[kMaxLevels], h[kMaxLevels];
  for (uint32_t k = 0; k < kMaxLevels; ++k) {
    w[k] = static_cast<uint32_t>(align_up(minify(l->phys_width, k), i));
    h[k] = static_cast<uint32_t>(align_up(minify(l->phys_height, k), j));
  }
  // Level 0 at (0, 0); level 1 below it; level 2 to the right of level 1; levels 3 and up stacked below level 2.
  uint32_t below2 = h[0];
  for (uint32_t k = 0; k < l->levels; ++k) {
    LevelPlacement& p = l->level[k];
    p.width = w[k];
    p.height = h[k];
    p.depth = 1;
    if (k == 0) {
      p.x = 0;
      p.y = 0;
    } else if (k == 1) {
      p.x = 0;
      p.y = h[0];
    } else {
      p.x = w[1];
      p.y = below2;
    }
    if (k >= 2) below2 += h[k];
  }
  l->slice_width = l->levels >= 3 ? max_u32(w[0], w[1] + w[2]) : w[0];
  l->slice_height = l->levels == 1 ? h[0] : max_u32(h[0] + h[1], below2);
  // QPitch: h0 + h1 + 11 j, plus 4 rows for a multisampled surface whose (logical) height modulo 4 is 1.
  uint32_t qpitch = h[0] + h[1] + 11 * j;
  qpitch += (l->desc.samples == 4 && l->desc.height % 4 == 1) ? 4u : 0u;
  l->layer_pitch = l->layers > 1 ? qpitch : 0;
  l->qpitch_elements = l->layers > 1 ? qpitch / l->block_height : 0;
  l->total_width = l->slice_width;
  l->total_height = l->layer_pitch * (l->layers - 1) + l->slice_height;
}

void layout_3d(SurfaceLayout* l) {
  const uint32_t i = l->align_i, j = l->align_j;
  uint32_t y = 0, width = 0;
  for (uint32_t k = 0; k < l->levels; ++k) {
    LevelPlacement& p = l->level[k];
    p.width = static_cast<uint32_t>(align_up(minify(l->phys_width, k), i));
    p.height = static_cast<uint32_t>(align_up(minify(l->phys_height, k), j));
    p.depth = minify(l->desc.depth, k);
    p.x = 0;
    p.y = y;
    const uint32_t across = min_u32(p.depth, 1u << k);
    const uint32_t down = (p.depth + (1u << k) - 1) >> k;
    y += p.height * down;
    width = max_u32(width, p.width * across);
  }
  l->slice_width = width;
  l->slice_height = y;
  l->total_width = width;
  l->total_height = y;
}

void layout_stencil_hiz(SurfaceLayout* l) {
  const bool hiz = l->desc.usage == SurfaceUsage::HiZ;
  const uint32_t tw = hiz ? 128u : 64u, th = 64u;
  const uint32_t h = static_cast<uint32_t>(align_up(l->phys_height, l->align_j));
  const uint32_t level_height = static_cast<uint32_t>(align_up(uint64_t{h} * l->layers, th));
  uint32_t x = 0, right = 0;
  for (uint32_t k = 0; k < l->levels; ++k) {
    LevelPlacement& p = l->level[k];
    p.width = static_cast<uint32_t>(align_up(minify(l->phys_width, k), tw));
    p.height = level_height;   // every level reserves the full H * A height
    p.depth = 1;
    if (k <= 1) {
      p.x = 0;
      p.y = k == 0 ? 0 : level_height;
      x = k == 1 ? p.width : 0;
    } else {
      p.x = x;
      p.y = level_height;
      x += p.width;
    }
    right = max_u32(right, p.x + p.width);
  }
  l->layer_pitch = l->layers > 1 ? h : 0;
  l->slice_width = right;
  l->slice_height = level_height;
  l->total_width = right;
  l->total_height = level_height * (l->levels >= 2 ? 2u : 1u);
  if (hiz) {
    l->row_pitch = right / 8u * 16u;
    l->rows = l->total_height / 4u;
    l->size = uint64_t{l->row_pitch} * l->rows;   // pitch a multiple of 256, rows of 16: whole 4 KiB tiles
  } else {
    l->row_pitch = right * 2u;                     // a 64-pixel W tile counts 128 bytes
    l->rows = l->total_height;
    l->size = uint64_t{right / 64u} * (l->total_height / 64u) * kTileBytes;
  }
}

}  // namespace

const format::FormatInfo* format_info(uint16_t value) {
  // The generated table is sorted by value.
  uint32_t lo = 0, hi = sizeof(format::kFormats) / sizeof(format::kFormats[0]);
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const uint16_t v = format::kFormats[mid].value;
    if (v == value) return &format::kFormats[mid];
    if (v < value) lo = mid + 1;
    else hi = mid;
  }
  return nullptr;
}

bool pitch_valid(TileMode mode, uint32_t pitch) {
  if (mode == TileMode::HiZ || pitch == 0 || pitch > kMaxPitch) [[unlikely]] return false;
  return pitch % tile_shape(mode).pitch_bytes == 0;
}

Optional<uint64_t> tiled_offset(TileMode mode, uint32_t pitch, uint32_t x, uint32_t y) {
  if (!pitch_valid(mode, pitch)) [[unlikely]] return {};
  uint64_t offset = 0;
  switch (mode) {
    case TileMode::Linear:
      if (x >= pitch) [[unlikely]] return {};
      offset = uint64_t{y} * pitch + x;
      break;
    case TileMode::X:
      if (x >= pitch) [[unlikely]] return {};
      offset = (uint64_t{y / 8u} * (pitch / 512u) + x / 512u) * kTileBytes + x_tile_offset(x % 512u, y % 8u);
      break;
    case TileMode::Y:
      if (x >= pitch) [[unlikely]] return {};
      offset = (uint64_t{y / 32u} * (pitch / 128u) + x / 128u) * kTileBytes + y_tile_offset(x % 128u, y % 32u);
      break;
    case TileMode::W:
      if (uint64_t{x} * 2u >= pitch) [[unlikely]] return {};
      offset = (uint64_t{y / 64u} * (pitch / 128u) + x / 64u) * kTileBytes + w_tile_offset(x % 64u, y % 64u);
      break;
    case TileMode::HiZ:
      return {};
  }
  if (offset >= kMaxOffset) [[unlikely]] return {};
  return offset;
}

Optional<uint64_t> cpu_offset(TileMode mode, uint32_t pitch, uint32_t x, uint32_t y, bool swizzling) {
  Optional<uint64_t> offset = tiled_offset(mode, pitch, x, y);
  if (!offset.has_value() || !swizzling) return offset;
  const intel_mem::Swizzle s = mode == TileMode::X ? intel_mem::Swizzle::Bit9_10
                               : (mode == TileMode::Y || mode == TileMode::W) ? intel_mem::Swizzle::Bit9
                                                                               : intel_mem::Swizzle::None;
  return swizzle_offset(s, offset.value());
}

void stencil_view_to_w(uint32_t x, uint32_t y, uint32_t* wx, uint32_t* wy) {
  *wx = ((x & ~0xBu) >> 1) | ((y & 1u) << 2) | (x & 1u);
  *wy = ((y & ~1u) << 1) | ((x & 8u) >> 2) | ((x & 2u) >> 1);
}

void w_to_stencil_view(uint32_t wx, uint32_t wy, uint32_t* x, uint32_t* y) {
  *x = ((wx & ~5u) << 1) | ((wy & 2u) << 2) | ((wy & 1u) << 1) | (wx & 1u);
  *y = ((wy & ~3u) >> 1) | ((wx & 4u) >> 2);
}

Optional<uint32_t> stencil_pitch(uint32_t width) {
  if (width == 0 || width > PipelineLimits::kMax2dSize) [[unlikely]] return {};
  return static_cast<uint32_t>(align_up(width, 64) * 2u);
}

const char* layout_error_name(LayoutError error) {
  switch (error) {
    case LayoutError::Ok: return "ok";
    case LayoutError::BadSize: return "bad size";
    case LayoutError::BadLevels: return "bad level count";
    case LayoutError::BadLayers: return "bad layer count";
    case LayoutError::BadSamples: return "bad sample count";
    case LayoutError::BadFormat: return "bad format";
    case LayoutError::BadTiling: return "bad tiling";
  }
  return "unknown";
}

LayoutError compute_layout(const SurfaceDesc& desc, SurfaceLayout* out) {
  Element e;
  const LayoutError fmt = element_of(desc, &e);
  if (fmt != LayoutError::Ok) [[unlikely]] return fmt;
  const LayoutError dims = check_dimensions(desc);
  if (dims != LayoutError::Ok) [[unlikely]] return dims;

  SurfaceLayout l;
  l.desc = desc;
  l.block_width = e.bw;
  l.block_height = e.bh;
  l.bytes_per_block = e.bytes;
  alignment_of(desc, e, &l.align_i, &l.align_j);
  l.vertical_alignment = l.align_j == 4 ? 1u : 0u;
  const uint32_t scale = desc.samples == 4 ? 2u : 1u;   // 4x interleaved: physically 2W x 2H
  l.phys_width = desc.width * scale;
  l.phys_height = desc.height * scale;
  l.layers = desc.dim == SurfaceDim::Cube ? 6u : desc.layers;
  l.levels = desc.levels;

  if (desc.usage == SurfaceUsage::Stencil || desc.usage == SurfaceUsage::HiZ) {
    l.scheme = LayoutScheme::Gen6StencilHiz;
    layout_stencil_hiz(&l);
    if (l.row_pitch > kMaxPitch) [[unlikely]] return LayoutError::BadSize;
  } else {
    if (desc.dim == SurfaceDim::D3) {
      l.scheme = LayoutScheme::Gen4_3d;
      layout_3d(&l);
    } else {
      l.scheme = LayoutScheme::Gen4_2d;
      layout_2d(&l);
    }
    const LayoutError mem = finish_memory(&l);
    if (mem != LayoutError::Ok) [[unlikely]] return mem;
  }
  *out = l;
  return LayoutError::Ok;
}

bool image_position(const SurfaceLayout& l, uint32_t level, uint32_t layer, uint32_t* x, uint32_t* y) {
  if (level >= l.levels) [[unlikely]] return false;
  const LevelPlacement& p = l.level[level];
  if (l.scheme == LayoutScheme::Gen4_3d) {
    if (layer >= p.depth) [[unlikely]] return false;
    const uint32_t across = 1u << level;
    *x = p.x + p.width * (layer % across);
    *y = p.y + p.height * (layer / across);
    return true;
  }
  if (layer >= l.layers) [[unlikely]] return false;
  *x = p.x;
  *y = p.y + l.layer_pitch * layer;
  return true;
}

bool interleaved_sample(uint32_t x, uint32_t y, uint32_t s, uint32_t* sx, uint32_t* sy) {
  if (s > 3 || x >= PipelineLimits::kMax2dSize || y >= PipelineLimits::kMax2dSize) [[unlikely]] return false;
  *sx = ((x & ~1u) << 1) | ((s & 1u) << 1) | (x & 1u);
  *sy = ((y & ~1u) << 1) | (s & 2u) | (y & 1u);
  return true;
}

bool image_address(const SurfaceLayout& l, uint32_t level, uint32_t layer, ImageAddress* out) {
  uint32_t x = 0, y = 0;
  if (l.scheme == LayoutScheme::Gen6StencilHiz && layer != 0) [[unlikely]] return false;
  if (!image_position(l, level, layer, &x, &y)) [[unlikely]] return false;
  const uint32_t xe = x / l.block_width, ye = y / l.block_height;
  const uint64_t x_bytes = uint64_t{xe} * l.bytes_per_block;
  ImageAddress a;
  switch (l.desc.tiling) {
    case TileMode::Linear:
      a.offset = uint64_t{ye} * l.row_pitch + x_bytes;
      break;
    case TileMode::X:
    case TileMode::Y:
    case TileMode::HiZ: {
      const TileShape t = tile_shape(l.desc.tiling);
      a.offset = (uint64_t{ye / t.rows} * (l.row_pitch / t.pitch_bytes) + x_bytes / t.pitch_bytes) * kTileBytes;
      a.x_elements = static_cast<uint32_t>((x_bytes % t.pitch_bytes) / l.bytes_per_block);
      a.y_rows = ye % t.rows;
      break;
    }
    case TileMode::W:
      a.offset = (uint64_t{y / 64u} * (l.row_pitch / 128u) + x / 64u) * kTileBytes;
      a.x_elements = x % 64u;
      a.y_rows = y % 64u;
      break;
  }
  *out = a;
  return true;
}

bool element_offset(const SurfaceLayout& l, uint32_t level, uint32_t layer, uint32_t x, uint32_t y, bool swizzling, uint64_t* offset) {
  if (l.desc.tiling == TileMode::HiZ) [[unlikely]] return false;
  uint32_t px = 0, py = 0;
  if (!image_position(l, level, layer, &px, &py)) [[unlikely]] return false;
  const LevelPlacement& p = l.level[level];
  const uint32_t width_elements = (p.width + l.block_width - 1) / l.block_width;
  // In the stencil scheme a layer is H rows tall inside its level; elsewhere the level's aligned height.
  const uint32_t height_samples = l.scheme == LayoutScheme::Gen6StencilHiz && l.layers > 1 ? l.layer_pitch : p.height;
  const uint32_t height_elements = (height_samples + l.block_height - 1) / l.block_height;
  if (x >= width_elements || y >= height_elements) [[unlikely]] return false;
  const uint32_t ex = px / l.block_width + x, ey = py / l.block_height + y;
  const uint32_t xb = l.desc.tiling == TileMode::W ? ex : ex * l.bytes_per_block;
  const Optional<uint64_t> o = cpu_offset(l.desc.tiling, l.row_pitch, xb, ey, swizzling);
  if (!o.has_value()) [[unlikely]] return false;
  *offset = o.value();
  return true;
}

bool fence_region(const SurfaceLayout& l, uint64_t gtt_address, intel_mem::FenceRegion* out) {
  if (l.desc.tiling != TileMode::X && l.desc.tiling != TileMode::Y) [[unlikely]] return false;
  const TileShape t = tile_shape(l.desc.tiling);
  const uint64_t tile_row = uint64_t{l.row_pitch} * t.rows;
  if (l.size == 0 || l.size % tile_row != 0 || l.row_pitch / 128u > 0x400u) [[unlikely]] return false;
  if ((gtt_address & (kTileBytes - 1)) != 0 || gtt_address >= kFourGiB || l.size > kFourGiB - gtt_address) [[unlikely]] return false;
  out->start = gtt_address;
  out->size = l.size;
  out->stride = l.row_pitch;
  out->tiling = l.desc.tiling == TileMode::X ? intel_mem::Tiling::X : intel_mem::Tiling::Y;
  return true;
}

}  // namespace hardware::intel_gen6
