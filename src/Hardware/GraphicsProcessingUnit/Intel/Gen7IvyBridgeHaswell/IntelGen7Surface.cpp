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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Layouts.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::intel_gen7 {

using intel_mem::MemStatus;

namespace {

constexpr uint32_t kR32G32B32Float = 64;     // Formats companion
constexpr uint32_t kTileBytes = 4096;
constexpr uint64_t kMaxSurfaceBytes = uint64_t(1) << 32;

constexpr uint32_t align_up(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t minify(uint32_t v, uint32_t level) { return (v >> level) != 0 ? v >> level : 1u; }

bool starts_with(const char* s, const char* prefix) {
  for (; *prefix != 0; ++s, ++prefix)
    if (*s != *prefix) return false;
  return true;
}
bool equals(const char* a, const char* b) {
  for (; *a != 0 && *a == *b; ++a, ++b) {
  }
  return *a == *b;
}

const formats::Format* find_format(uint16_t value) { return find_surface_format(value); }

// Section 11: these formats must be interleaved when multisampled.
bool must_interleave(const formats::Format& f) {
  return equals(f.name, "I24X8_UNORM") || equals(f.name, "L24X8_UNORM") || equals(f.name, "A24X8_UNORM") ||
         equals(f.name, "R24_UNORM_X8_TYPELESS");
}

uint32_t chip_bit(const Gen7Variant& v) { return format_chip_bit(v); }

uint32_t tile_width(SurfaceTiling t) {
  switch (t) {
    case SurfaceTiling::X: return 512;
    case SurfaceTiling::Y: return 128;
    case SurfaceTiling::W: return 64;
    default: return 0;
  }
}
uint32_t tile_rows(SurfaceTiling t) {
  switch (t) {
    case SurfaceTiling::X: return 8;
    case SurfaceTiling::Y: return 32;
    case SurfaceTiling::W: return 64;
    default: return 1;
  }
}

}  // namespace

const formats::Format* find_surface_format(uint16_t value) {
  for (const formats::Format& f : formats::kFormats)
    if (f.value == value) return &f;
  return nullptr;
}

uint32_t format_chip_bit(const Gen7Variant& v) { return v.ivb() ? formats::kIvb : v.byt() ? formats::kByt : formats::kHsw; }

bool format_supports(const Gen7Variant& variant, uint16_t value, formats::Use use) {
  const formats::Format* f = find_surface_format(value);
  return f != nullptr && (f->chips[use] & format_chip_bit(variant)) != 0;
}

MemStatus plan_surface(const Gen7Variant& variant, const SurfaceDesc& d, SurfaceLayout* out) {
  SurfaceLayout l;
  // Sizes (the field widths of RENDER_SURFACE_STATE and 3DSTATE_DEPTH_BUFFER).
  if (d.width == 0 || d.height == 0 || d.depth == 0 || d.layers == 0 || d.levels == 0) [[unlikely]] return MemStatus::BadArgument;
  if (d.width > kMaxSurfaceDimension || d.height > kMaxSurfaceDimension) [[unlikely]] return MemStatus::BadArgument;
  if (d.depth > kMaxSurfaceDepth || d.layers > kMaxSurfaceDepth) [[unlikely]] return MemStatus::BadArgument;
  if (d.dim == SurfaceDim::D1 && d.height != 1) [[unlikely]] return MemStatus::BadArgument;
  if (d.dim == SurfaceDim::Cube && d.width != d.height) [[unlikely]] return MemStatus::BadArgument;
  if (d.dim != SurfaceDim::D3 && d.depth != 1) [[unlikely]] return MemStatus::BadArgument;
  if (d.dim == SurfaceDim::D3 && d.layers != 1) [[unlikely]] return MemStatus::BadArgument;
  uint32_t largest = d.width > d.height ? d.width : d.height;
  if (d.dim == SurfaceDim::D3 && d.depth > largest) largest = d.depth;
  const uint32_t max_levels = 32u - uint32_t(__builtin_clz(largest));   // floor(log2) + 1
  if (d.levels > max_levels) [[unlikely]] return MemStatus::BadArgument;
  if (d.samples != 1 && d.samples != 4 && d.samples != 8) [[unlikely]] return MemStatus::BadArgument;   // no 2x on Gen7
  const bool ms = d.samples > 1;
  if (ms && (d.levels != 1 || d.dim != SurfaceDim::D2)) [[unlikely]] return MemStatus::BadArgument;

  // The element.
  bool valign2_only = false;
  const formats::Format* f = nullptr;
  switch (d.kind) {
    case SurfaceKind::Color: {
      f = find_format(d.format);
      if (f == nullptr || (f->bits_per_block % 8) != 0) [[unlikely]] return MemStatus::BadArgument;
      if ((f->chips[formats::kSample] | f->chips[formats::kRenderTarget] | f->chips[formats::kTypedWrite] | f->chips[formats::kTypedRead] |
           f->chips[formats::kVertexInput]) == 0 || (d.render_target && (f->chips[formats::kRenderTarget] & chip_bit(variant)) == 0))
        [[unlikely]] return MemStatus::Unsupported;
      if (ms && (f->chips[formats::kMsaa] & chip_bit(variant)) == 0) [[unlikely]] return MemStatus::Unsupported;
      l.cpp = f->bits_per_block / 8;
      l.block_width = f->block_width;
      l.block_height = f->block_height;
      valign2_only = starts_with(f->name, "YCRCB") || (d.format == kR32G32B32Float && !variant.hsw());
      break;
    }
    case SurfaceKind::Depth:
      if (d.depth_format != DepthFormat::D16Unorm && d.depth_format != DepthFormat::D24UnormX8 && d.depth_format != DepthFormat::D32Float)
        [[unlikely]] return MemStatus::BadArgument;
      l.cpp = d.depth_format == DepthFormat::D16Unorm ? 2 : 4;
      break;
    case SurfaceKind::Stencil: l.cpp = 1; break;
    default: return MemStatus::BadArgument;
  }
  const bool depth_or_stencil = d.kind != SurfaceKind::Color;
  const bool compressed = l.block_width > 1 || l.block_height > 1;
  if (valign2_only && ms) [[unlikely]] return MemStatus::BadArgument;
  if (compressed && (ms || d.render_target)) [[unlikely]] return MemStatus::BadArgument;
  if (depth_or_stencil && (d.display || d.dim == SurfaceDim::D3)) [[unlikely]] return MemStatus::BadArgument;

  // Tiling (section 11): depth Y, stencil W, multisampled Y, display linear or X; valign-2-only render targets not Y.
  SurfaceTiling t = d.tiling;
  const SurfaceTiling forced = d.kind == SurfaceKind::Depth ? SurfaceTiling::Y : d.kind == SurfaceKind::Stencil ? SurfaceTiling::W
                               : ms ? SurfaceTiling::Y : SurfaceTiling::Auto;
  if (forced != SurfaceTiling::Auto) {
    if (t != SurfaceTiling::Auto && t != forced) [[unlikely]] return MemStatus::BadArgument;
    t = forced;
  } else if (t == SurfaceTiling::W) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (d.display && ms) [[unlikely]] return MemStatus::BadArgument;
  if (d.display && t == SurfaceTiling::Y) [[unlikely]] return MemStatus::BadArgument;
  if (valign2_only && d.render_target && t == SurfaceTiling::Y) [[unlikely]] return MemStatus::BadArgument;
  if (t == SurfaceTiling::Auto) {
    if (d.display || (valign2_only && d.render_target)) t = SurfaceTiling::X;
    else if (d.dim == SurfaceDim::D1) t = SurfaceTiling::Linear;
    else t = SurfaceTiling::Y;
  }
  l.tiling = t;

  // Alignment table (section 11).
  if (d.kind == SurfaceKind::Depth) {
    l.halign = d.depth_format == DepthFormat::D16Unorm ? 8 : 4;
    l.valign = 4;
  } else if (d.kind == SurfaceKind::Stencil) {
    l.halign = 8;
    l.valign = 8;
  } else if (compressed) {
    l.halign = l.block_width;
    l.valign = l.block_height;
  } else if (ms || (d.render_target && t == SurfaceTiling::Y)) {
    l.halign = 4;
    l.valign = 4;
  } else {
    l.halign = 4;
    l.valign = 2;
  }
  l.rss_halign = l.halign == 8 ? 1u : 0u;
  l.rss_valign = l.valign == 2 ? 0u : 1u;
  if (valign2_only && l.valign != 2) [[unlikely]] return MemStatus::BadArgument;

  // Physical size of level 0 and the multisample layout.
  uint32_t w0 = d.width, h0 = d.height;
  if (ms) {
    bool interleave = depth_or_stencil || (f != nullptr && must_interleave(*f));
    if (!interleave) {
      // Section 11: an array layout 8x higher than 4194304 or 4x higher than 8388608 rows must be interleaved. A single-level
      // colour array has QPitch = the aligned height (valign 4), one slice per sample of each layer.
      const uint64_t array_rows = uint64_t(align_up(d.height, 4)) * d.layers * d.samples;
      interleave = array_rows > (d.samples == 8 ? 4194304u : 8388608u);
    }
    // 8x wider than 8192 must be array.
    if (!depth_or_stencil && d.samples == 8 && d.width > 8192 && interleave) [[unlikely]] return MemStatus::BadArgument;
    l.msaa = interleave ? MsaaLayout::Interleaved : MsaaLayout::Array;
    if (l.msaa == MsaaLayout::Interleaved) {
      w0 = (w0 + 1) & ~1u;
      h0 = (h0 + 1) & ~1u;
      w0 *= d.samples == 4 ? 2u : 4u;
      h0 *= 2u;
    } else if (d.mcs) {
      l.mcs_bytes_per_pixel = d.samples == 4 ? 1u : 4u;
    }
  } else if (d.mcs) [[unlikely]] {
    return MemStatus::BadArgument;
  }
  if (l.msaa != MsaaLayout::Array && d.mcs) [[unlikely]] return MemStatus::BadArgument;
  l.phys_width = w0;
  l.phys_height = h0;
  const uint32_t faces = d.dim == SurfaceDim::Cube ? 6u : 1u;
  l.slices = d.layers * faces * (l.msaa == MsaaLayout::Array ? d.samples : 1u);

  // Layout in pixels.
  uint32_t width_px = 0, height_px = 0;
  if (d.dim == SurfaceDim::D3) {
    // Level l: rows of 2^l slices, levels stacked from the top (section 11).
    uint32_t y = 0;
    for (uint32_t lv = 0; lv < d.levels; ++lv) {
      const uint32_t wa = align_up(minify(w0, lv), l.halign), ha = align_up(minify(h0, lv), l.valign);
      const uint32_t dl = minify(d.depth, lv), per_row = 1u << lv;
      const uint32_t cols = dl < per_row ? dl : per_row, rows = (dl + per_row - 1) / per_row;
      l.level_x[lv] = 0;
      l.level_y[lv] = y;
      const uint64_t lw = uint64_t(cols) * wa;
      if (lw > width_px) width_px = uint32_t(lw);
      y += rows * ha;
    }
    height_px = y;
    l.qpitch = 0;
    l.lod0_spacing = false;
  } else {
    const uint32_t wa0 = align_up(w0, l.halign), ha0 = align_up(h0, l.valign);
    const uint32_t wa1 = align_up(minify(w0, 1), l.halign), ha1 = align_up(minify(h0, 1), l.valign);
    uint32_t right_column = 0, right_width = 0;
    for (uint32_t lv = 0; lv < d.levels; ++lv) {
      const uint32_t wa = align_up(minify(w0, lv), l.halign), ha = align_up(minify(h0, lv), l.valign);
      if (lv == 0) {
        l.level_x[lv] = 0;
        l.level_y[lv] = 0;
      } else if (lv == 1) {
        l.level_x[lv] = 0;
        l.level_y[lv] = ha0;
      } else {
        l.level_x[lv] = wa1;
        l.level_y[lv] = ha0 + right_column;
        right_column += ha;
        if (wa > right_width) right_width = wa;
      }
    }
    width_px = wa0;
    if (d.levels > 1 && wa1 + right_width > width_px) width_px = wa1 + right_width;
    const uint32_t lower = d.levels > 1 ? (ha1 > right_column ? ha1 : right_column) : 0u;
    const uint32_t chain = ha0 + lower;
    // Array spacing: one slice, or a single-level colour surface, uses ARYSPC_LOD0 (QPitch = the aligned level 0); everything else
    // (multi-level arrays, and every depth or stencil array: the depth and stencil buffers imply ARYSPC_FULL) h0 + h1 + 12 x valign.
    l.lod0_spacing = l.slices == 1 || (!depth_or_stencil && d.levels == 1);
    l.qpitch = l.lod0_spacing ? chain : ha0 + ha1 + 12u * l.valign;
    const uint64_t total = uint64_t(l.qpitch) * (l.slices - 1) + chain;
    if (total > 0xffffffffull) [[unlikely]] return MemStatus::BadArgument;
    height_px = uint32_t(total);
  }
  l.width_px = width_px;
  l.height_px = height_px;

  // Memory: elements, pitch, rows, whole tiles.
  const uint64_t row_bytes = uint64_t(width_px / l.block_width) * l.cpp;
  const uint32_t rows = height_px / l.block_height;
  uint64_t pitch = 0, alloc_rows = 0;
  if (t == SurfaceTiling::Linear) {
    pitch = (row_bytes + kCacheLineBytes - 1) / kCacheLineBytes * kCacheLineBytes;
    alloc_rows = rows;
  } else if (t == SurfaceTiling::W) {
    // Stencil: W tiles (64 bytes x 64 rows) allocated as Y tiles (128 x 32) of twice the pitch; the hardware is told that pitch.
    const uint64_t w_pitch = (row_bytes + 63) / 64 * 64;
    pitch = w_pitch;
    alloc_rows = (uint64_t(rows) + 63) / 64 * 64;
  } else {
    pitch = (row_bytes + tile_width(t) - 1) / tile_width(t) * tile_width(t);
    alloc_rows = (uint64_t(rows) + tile_rows(t) - 1) / tile_rows(t) * tile_rows(t);
  }
  const uint64_t hw_pitch = t == SurfaceTiling::W ? 2 * pitch : pitch;
  if (hw_pitch > kMaxSurfacePitch) [[unlikely]] return MemStatus::BadArgument;
  l.row_pitch = uint32_t(pitch);
  l.hw_pitch = uint32_t(hw_pitch);
  l.size = pitch * alloc_rows;
  if (t != SurfaceTiling::Linear && (l.size % kTileBytes) != 0) [[unlikely]] return MemStatus::Invalid;   // cannot happen
  if (l.size > kMaxSurfaceBytes) [[unlikely]] return MemStatus::BadArgument;
  *out = l;
  return MemStatus::Ok;
}

ArrayView<const SamplePosition> sample_positions(uint32_t samples) {
  // Section 11, in sixteenths: 1x (0.5, 0.5); 4x and 8x as listed.
  static constexpr SamplePosition k1[] = {{8, 8}};
  static constexpr SamplePosition k4[] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
  static constexpr SamplePosition k8[] = {{9, 5}, {7, 11}, {13, 9}, {5, 3}, {3, 13}, {1, 7}, {11, 15}, {15, 1}};
  switch (samples) {
    case 1: return ArrayView<const SamplePosition>(k1);
    case 4: return ArrayView<const SamplePosition>(k4);
    case 8: return ArrayView<const SamplePosition>(k8);
    default: return ArrayView<const SamplePosition>();
  }
}

MemStatus sample_position_words(uint32_t samples, uint32_t* low, uint32_t* high) {
  namespace m = layout::gen7::gfx3dstate_multisample;
  static_assert(m::kSample0YOffset.shift == 0 && m::kSample0XOffset.shift == 4 && m::kSample1YOffset.shift == 8 &&
                m::kSample4YOffset.dword == 3 && m::kSample4YOffset.shift == 0);
  const ArrayView<const SamplePosition> p = sample_positions(samples);
  if (p.size() == 0) [[unlikely]] return MemStatus::BadArgument;
  uint32_t words[2] = {0, 0};
  for (uint32_t i = 0; i < p.size(); ++i) {
    // A position of 16 sixteenths would not fit the nibble; none of the standard ones is.
    words[i / 4] |= ((uint32_t(p[i].x16) << 4) | p[i].y16) << (8 * (i % 4));
  }
  *low = words[0];
  *high = words[1];
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen7
