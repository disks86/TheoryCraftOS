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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringImage.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringKinds.hpp"

namespace hardware::nv_turing {

namespace {

constexpr uint64_t align_up(uint64_t value, uint64_t alignment) { return (value + alignment - 1) / alignment * alignment; }

constexpr uint32_t div_round_up(uint32_t value, uint32_t divisor) { return value / divisor + (value % divisor != 0); }

// ceil(log2(v)) for v >= 1.
constexpr uint32_t ceil_log2(uint64_t v) { return v <= 1 ? 0 : 64 - static_cast<uint32_t>(__builtin_clzll(v - 1)); }

constexpr uint8_t min8(uint32_t a, uint32_t b) { return static_cast<uint8_t>(a < b ? a : b); }

bool gob_addressable(NvTuringGobType type) {
  return (type != NvTuringGobType::FermiZS) & (type != NvTuringGobType::BlackwellZ24);
}

uint32_t gob_offset_unchecked(NvTuringGobType type, uint32_t x, uint32_t y) {
  switch (type) {
    case NvTuringGobType::TuringColor2D:
      return (x / 32) * 256 + ((y / 4) % 2) * 128 + ((x / 16) % 2) * 64 + (y % 4) * 16 + x % 16;
    case NvTuringGobType::Blackwell16Bit:
      return (x / 32) * 256 + ((x / 16) % 2) * 128 + ((y / 4) % 2) * 64 + (y % 4) * 16 + x % 16;
    case NvTuringGobType::Blackwell8Bit:
      return (x / 8) * 64 + y * 8 + x % 8;
    case NvTuringGobType::FermiZS:
    case NvTuringGobType::BlackwellZ24:
      break;
  }
  return 0;
}

// The block-linear geometry of a level, checked once.
struct Geometry {
  uint64_t bw, bh, bd, block_bytes, blocks_per_row, blocks_per_slice;
};

bool geometry(const NvTuringTiling& tiling, uint64_t pitch_bytes, uint32_t height_rows, Geometry* g) {
  if ((tiling.x_log2 > 5) | (tiling.y_log2 > 5) | (tiling.z_log2 > 5)) [[unlikely]] return false;
  g->bw = tiling.width_bytes();
  g->bh = tiling.height_rows();
  g->bd = tiling.depth();
  g->block_bytes = tiling.block_bytes();
  if ((pitch_bytes == 0) | (pitch_bytes % g->bw != 0) | (height_rows == 0) | (height_rows % g->bh != 0)) [[unlikely]] return false;
  g->blocks_per_row = pitch_bytes / g->bw;
  g->blocks_per_slice = g->blocks_per_row * (height_rows / g->bh);
  return true;
}

uint64_t offset_unchecked(const Geometry& g, NvTuringGobType type, uint64_t x, uint32_t y, uint32_t z) {
  const uint64_t block = (z / g.bd) * g.blocks_per_slice + (y / g.bh) * g.blocks_per_row + x / g.bw;
  const uint64_t gob = ((z % g.bd) * (g.bh / 8) + (y % g.bh) / 8) * (g.bw / 64) + (x % g.bw) / 64;
  return block * g.block_bytes + gob * kGobBytes + gob_offset_unchecked(type, static_cast<uint32_t>(x % 64), y % 8);
}

// Shared walk of tile/untile: calls copy(tiled_offset, linear_offset, bytes) per contiguous run.
template <class Copy>
bool walk(const NvTuringTiledSurface& s, uint64_t tiled_size, uint64_t linear_size, uint64_t linear_pitch, uint64_t x, uint32_t y,
          uint32_t z, uint64_t width_bytes, uint32_t rows, Copy copy) {
  if (!gob_addressable(s.gob)) [[unlikely]] return false;
  Geometry g;
  if (!geometry(s.tiling, s.pitch_bytes, s.height_rows, &g)) [[unlikely]] return false;
  if ((width_bytes == 0) | (rows == 0)) return true;
  if ((x > s.pitch_bytes) | (width_bytes > s.pitch_bytes - x) | (y > s.height_rows) | (rows > s.height_rows - y) | (z >= s.depth))
      [[unlikely]] return false;
  if ((s.depth % g.bd != 0) | (linear_pitch < width_bytes)) [[unlikely]] return false;
  uint64_t level_bytes = 0;
  if (__builtin_mul_overflow(g.blocks_per_slice * g.block_bytes, s.depth / g.bd, &level_bytes) || level_bytes > tiled_size) [[unlikely]]
    return false;
  uint64_t last_linear = 0;
  if (__builtin_mul_overflow(uint64_t{rows - 1}, linear_pitch, &last_linear) || last_linear > linear_size ||
      width_bytes > linear_size - last_linear) [[unlikely]]
    return false;
  const uint64_t run = nv_turing_gob_run_bytes(s.gob);
  for (uint32_t r = 0; r < rows; ++r) {
    uint64_t done = 0;
    while (done < width_bytes) {
      const uint64_t xx = x + done;
      const uint64_t room = run - xx % run;
      const uint64_t left = width_bytes - done;
      const uint64_t bytes = room < left ? room : left;
      copy(offset_unchecked(g, s.gob, xx, y + r, z), uint64_t{r} * linear_pitch + done, bytes);
      done += bytes;
    }
  }
  return true;
}

}  // namespace

NvTuringGobType nv_turing_gob_type(bool blackwell, uint32_t element_bytes, NvTuringZsClass zs) {
  if (!blackwell) return zs == NvTuringZsClass::None ? NvTuringGobType::TuringColor2D : NvTuringGobType::FermiZS;
  if ((zs == NvTuringZsClass::Z24S8) | (zs == NvTuringZsClass::S8Z24)) return NvTuringGobType::BlackwellZ24;
  if (element_bytes == 1) return NvTuringGobType::Blackwell8Bit;
  if (element_bytes == 2) return NvTuringGobType::Blackwell16Bit;
  return NvTuringGobType::TuringColor2D;
}

Optional<uint32_t> nv_turing_gob_offset(NvTuringGobType type, uint32_t x, uint32_t y) {
  if (!gob_addressable(type) || x >= kGobWidthBytes || y >= kGobHeightRows) [[unlikely]] return {};
  return gob_offset_unchecked(type, x, y);
}

uint32_t nv_turing_gob_run_bytes(NvTuringGobType type) { return type == NvTuringGobType::Blackwell8Bit ? 8 : 16; }

Optional<uint64_t> nv_turing_block_linear_offset(const NvTuringTiling& tiling, NvTuringGobType type, uint64_t pitch_bytes, uint32_t height_rows,
                                                uint64_t x, uint32_t y, uint32_t z) {
  if (!gob_addressable(type)) [[unlikely]] return {};
  Geometry g;
  if (!geometry(tiling, pitch_bytes, height_rows, &g)) [[unlikely]] return {};
  if ((x >= pitch_bytes) | (y >= height_rows)) [[unlikely]] return {};
  return offset_unchecked(g, type, x, y, z);
}

uint64_t nv_turing_z_slice_offset(const NvTuringTiling& tiling, uint64_t pitch_bytes, uint32_t height_rows, uint32_t z) {
  const uint64_t bw = tiling.width_bytes(), bh = tiling.height_rows(), bd = tiling.depth();
  const uint64_t blocks_per_slice = (pitch_bytes / bw) * (height_rows / bh);
  return (z >> tiling.z_log2) * blocks_per_slice * tiling.block_bytes() + (z % bd) * bw * bh;
}

NvTuringTiling nv_turing_clamp_tiling(const NvTuringTiling& tiling, uint64_t width_bytes, uint32_t height_rows, uint32_t depth) {
  NvTuringTiling t = tiling;
  if (!t.block_linear) return t;
  if (width_bytes < t.width_bytes()) t.x_log2 = 0;
  const uint32_t height_gobs = div_round_up(height_rows == 0 ? 1 : height_rows, kGobHeightRows);
  t.y_log2 = min8(t.y_log2, ceil_log2(height_gobs));
  t.z_log2 = min8(t.z_log2, ceil_log2(depth == 0 ? 1 : depth));
  return t;
}

NvTuringTiling nv_turing_choose_tiling(const NvTuringTilingRequest& r) {
  NvTuringTiling t;
  t.block_linear = true;
  // Step 1. The height thresholds apply to every image with height; the depth thresholds to 3D images.
  const uint32_t h = r.height_pixels;
  t.y_log2 = h >= 86 ? 4 : h >= 43 ? 3 : h >= 22 ? 2 : h >= 11 ? 1 : 0;
  if (r.dim == NvTuringImageDim::D3) {
    const uint32_t d = r.depth;
    t.z_log2 = d >= 11 ? 4 : d >= 6 ? 3 : d >= 3 ? 2 : d >= 2 ? 1 : 0;
  }
  t.x_log2 = 0;
  // Step 2.
  if (r.view_as_2d_slices) t.z_log2 = 0;
  // Step 3.
  t = nv_turing_clamp_tiling(t, r.level0_width_bytes, r.level0_height_rows, r.level0_depth);
  // Step 4.
  if (r.video) t.y_log2 = 1;
  // Step 5: shrink the taller of height and depth (in GOBs) until the block fits.
  if (r.max_block_bytes != 0) {
    while (t.block_bytes() > r.max_block_bytes && (t.y_log2 | t.z_log2) != 0) {
      if (t.y_log2 > t.z_log2) {
        --t.y_log2;
      } else {
        --t.z_log2;   // y_log2 <= z_log2 and not both zero: z_log2 > 0
      }
    }
  }
  return t;
}

Optional<NvTuringTiling> nv_turing_sparse_tiling(NvTuringImageDim dim, uint32_t element_bytes) {
  struct Shape {
    uint32_t element_bytes, w2, h2, w3, h3, d3;
  };
  static constexpr Shape kShapes[] = {
      {1, 256, 256, 64, 32, 32}, {2, 256, 128, 32, 32, 32}, {4, 128, 128, 32, 32, 16}, {8, 128, 64, 32, 16, 16}, {16, 64, 64, 16, 16, 16},
  };
  for (const Shape& s : kShapes) {
    if (s.element_bytes != element_bytes) continue;
    const bool d3 = dim == NvTuringImageDim::D3;
    const uint32_t w = (d3 ? s.w3 : s.w2) * element_bytes, h = d3 ? s.h3 : s.h2, d = d3 ? s.d3 : 1;
    NvTuringTiling t;
    t.block_linear = true;
    t.x_log2 = static_cast<uint8_t>(ceil_log2(w / kGobWidthBytes));
    t.y_log2 = static_cast<uint8_t>(ceil_log2(h / kGobHeightRows));
    t.z_log2 = static_cast<uint8_t>(ceil_log2(d));
    return t;
  }
  return {};
}

Optional<NvTuringSampleGrid> nv_turing_sample_grid(uint32_t samples) {
  switch (samples) {
    case 1: return NvTuringSampleGrid{1, 1};
    case 2: return NvTuringSampleGrid{2, 1};
    case 4: return NvTuringSampleGrid{2, 2};
    case 8: return NvTuringSampleGrid{4, 2};
    case 16: return NvTuringSampleGrid{4, 4};
    default: return {};
  }
}

Optional<NvTuringSampleGrid> nv_turing_sample_position(uint32_t samples, NvTuringSampleLayout layout, uint32_t s) {
  if (s >= samples) [[unlikely]] return {};
  const bool d3d = layout == NvTuringSampleLayout::Direct3D;
  switch (samples) {
    case 1: return NvTuringSampleGrid{0, 0};
    case 2: return NvTuringSampleGrid{static_cast<uint8_t>(d3d ? 1 - s : s), 0};
    case 4: return NvTuringSampleGrid{static_cast<uint8_t>(s & 1), static_cast<uint8_t>(s >> 1)};
    case 8: {
      static constexpr NvTuringSampleGrid kD3d8[] = {{2, 0}, {1, 1}, {3, 1}, {1, 0}, {0, 1}, {0, 0}, {2, 1}, {3, 0}};
      if (d3d) return kD3d8[s];
      return NvTuringSampleGrid{static_cast<uint8_t>(s & 3), static_cast<uint8_t>(s >> 2)};
    }
    default: return {};   // 16 samples: the 4x4 arrangement is not published (19)
  }
}

Optional<uint64_t> nv_turing_linear_pitch(uint64_t width_bytes, uint64_t explicit_pitch) {
  if (explicit_pitch == 0) {
    if (width_bytes > ~uint64_t{0} - 127) [[unlikely]] return {};
    return align_up(width_bytes, 128);
  }
  if ((explicit_pitch % 32 != 0) | (explicit_pitch < width_bytes)) [[unlikely]] return {};
  return explicit_pitch;
}

NvTuringLayoutError nv_turing_image_layout(const NvTuringImageDesc& d, NvTuringImageLayout* out) {
  *out = NvTuringImageLayout{};
  if ((d.width == 0) | (d.height == 0) | (d.depth == 0) | (d.layers == 0) | (d.levels == 0) | (d.element_bytes == 0) |
      (d.block_width == 0) | (d.block_height == 0)) [[unlikely]]
    return NvTuringLayoutError::BadArgument;
  if ((d.dim != NvTuringImageDim::D3) & (d.depth != 1)) [[unlikely]] return NvTuringLayoutError::BadArgument;
  if (d.levels > kMaxMipLevels) [[unlikely]] return NvTuringLayoutError::TooManyLevels;
  const Optional<NvTuringSampleGrid> grid = nv_turing_sample_grid(d.samples);
  if (!grid.has_value() || (d.samples > 1 && d.levels > 1)) [[unlikely]] return NvTuringLayoutError::BadSamples;
  out->sample_width = grid->width;
  out->sample_height = grid->height;
  const uint64_t width_px = uint64_t{d.width} * grid->width, height_px = uint64_t{d.height} * grid->height;
  if (height_px > 0xffffffffu) [[unlikely]] return NvTuringLayoutError::Overflow;

  if (d.linear) {
    // A linear image: one level, one layer, one sample, 2D (9.8).
    if ((d.levels != 1) | (d.layers != 1) | (d.samples != 1) | (d.dim != NvTuringImageDim::D2) | d.sparse) [[unlikely]]
      return NvTuringLayoutError::BadArgument;
    const uint64_t width_bytes = (width_px + d.block_width - 1) / d.block_width * d.element_bytes;
    const uint32_t rows = div_round_up(static_cast<uint32_t>(height_px), d.block_height);
    const Optional<uint64_t> pitch = nv_turing_linear_pitch(width_bytes, d.explicit_row_pitch);
    if (!pitch.has_value()) [[unlikely]] return NvTuringLayoutError::BadPitch;
    uint64_t size = 0;
    if (__builtin_mul_overflow(pitch.value(), uint64_t{rows}, &size)) [[unlikely]] return NvTuringLayoutError::Overflow;
    out->level_count = 1;
    NvTuringLevel& level = out->levels[0];
    level.row_pitch = pitch.value();
    level.width_elements = static_cast<uint32_t>(width_bytes / d.element_bytes);
    level.height_rows = rows;
    level.depth = 1;
    level.padded_rows = rows;
    level.padded_depth = 1;
    level.size = size;
    out->layer_stride = size;
    out->size = align_up(size, 4096);
    out->alignment = 4096;
    return NvTuringLayoutError::None;
  }

  const uint64_t w0_el = (width_px + d.block_width - 1) / d.block_width;
  const uint32_t h0_rows = div_round_up(static_cast<uint32_t>(height_px), d.block_height);
  uint64_t w0_bytes = 0;
  if (__builtin_mul_overflow(w0_el, uint64_t{d.element_bytes}, &w0_bytes)) [[unlikely]] return NvTuringLayoutError::Overflow;

  NvTuringTiling tiling;
  if (d.sparse) {
    const Optional<NvTuringTiling> sparse = nv_turing_sparse_tiling(d.dim, d.element_bytes);
    if (!sparse.has_value()) [[unlikely]] return NvTuringLayoutError::BadArgument;
    tiling = sparse.value();
  } else {
    NvTuringTilingRequest request;
    request.dim = d.dim;
    request.height_pixels = static_cast<uint32_t>(height_px);
    request.depth = d.depth;
    request.level0_width_bytes = w0_bytes;
    request.level0_height_rows = h0_rows;
    request.level0_depth = d.depth;
    request.view_as_2d_slices = d.view_as_2d_slices;
    request.video = d.video;
    request.max_block_bytes = d.max_block_bytes;
    tiling = nv_turing_choose_tiling(request);
  }
  out->tiling = tiling;
  out->level_count = d.levels;
  out->mip_tail_first_level = d.sparse ? d.levels : 0;

  uint64_t running = 0;
  for (uint32_t l = 0; l < d.levels; ++l) {
    const uint64_t wpx = width_px >> l, hpx = height_px >> l;
    const uint64_t lw_px = wpx == 0 ? 1 : wpx, lh_px = hpx == 0 ? 1 : hpx;
    const uint32_t ld = d.dim == NvTuringImageDim::D3 ? ((d.depth >> l) == 0 ? 1 : (d.depth >> l)) : 1;
    const uint64_t lw_el = (lw_px + d.block_width - 1) / d.block_width;
    const uint32_t lh_rows = div_round_up(static_cast<uint32_t>(lh_px), d.block_height);
    const uint64_t lw_bytes = lw_el * d.element_bytes;
    const NvTuringTiling lt = nv_turing_clamp_tiling(tiling, lw_bytes, lh_rows, ld);
    if (d.sparse && out->mip_tail_first_level == d.levels && !(lt == tiling)) out->mip_tail_first_level = l;
    NvTuringLevel& level = out->levels[l];
    level.tiling = lt;
    level.width_elements = static_cast<uint32_t>(lw_el);
    level.height_rows = lh_rows;
    level.depth = ld;
    level.row_pitch = align_up(lw_bytes, lt.width_bytes());
    const uint64_t padded_rows = align_up(lh_rows, lt.height_rows()), padded_depth = align_up(ld, lt.depth());
    if ((padded_rows > 0xffffffffu) | (padded_depth > 0xffffffffu)) [[unlikely]] return NvTuringLayoutError::Overflow;
    level.padded_rows = static_cast<uint32_t>(padded_rows);
    level.padded_depth = static_cast<uint32_t>(padded_depth);
    if (l == 0 && d.explicit_row_pitch != 0 && d.explicit_row_pitch != level.row_pitch) [[unlikely]] return NvTuringLayoutError::BadPitch;
    uint64_t size = 0;
    if (__builtin_mul_overflow(level.row_pitch, uint64_t{level.padded_rows}, &size) ||
        __builtin_mul_overflow(size, uint64_t{level.padded_depth}, &size)) [[unlikely]]
      return NvTuringLayoutError::Overflow;
    level.offset = running;
    level.size = size;
    if (__builtin_add_overflow(running, size, &running)) [[unlikely]] return NvTuringLayoutError::Overflow;
  }
  const uint64_t level0_block = out->levels[0].tiling.block_bytes();
  out->layer_stride = align_up(running, level0_block);
  const uint64_t minimum = d.sparse ? 65536 : 4096;
  out->alignment = level0_block > minimum ? level0_block : minimum;
  uint64_t size = 0;
  if (__builtin_mul_overflow(out->layer_stride, uint64_t{d.layers}, &size) || size > ~uint64_t{0} - out->alignment) [[unlikely]]
    return NvTuringLayoutError::Overflow;
  out->size = align_up(size, out->alignment);
  return NvTuringLayoutError::None;
}

uint64_t nv_turing_modifier_encode(const NvTuringModifier& m) {
  const uint64_t sector = static_cast<uint64_t>(m.sector_layout) & 7u;
  return (uint64_t{0x03} << 56) | ((sector >> 1) << 26) | ((static_cast<uint64_t>(m.compression) & 7u) << 23) | ((sector & 1u) << 22) |
         ((static_cast<uint64_t>(m.gob_kind_version) & 3u) << 20) | (uint64_t{m.pte_kind} << 12) | (uint64_t{1} << 4) |
         (uint64_t{m.y_log2} & 0xfu);
}

Optional<NvTuringModifier> nv_turing_modifier_decode(uint64_t modifier) {
  if ((modifier >> 56) != 0x03) [[unlikely]] return {};
  if ((modifier & 0x00fffffff0000000ull) != 0) [[unlikely]] return {};   // bits 55:28
  if ((modifier & 0xfe0u) != 0 || (modifier & 0x10u) == 0) [[unlikely]] return {};   // bits 11:5 zero, bit 4 set
  NvTuringModifier m;
  const uint32_t sector = static_cast<uint32_t>(((modifier >> 22) & 1u) | (((modifier >> 26) & 3u) << 1));
  const uint32_t compression = static_cast<uint32_t>((modifier >> 23) & 7u);
  const uint32_t gob = static_cast<uint32_t>((modifier >> 20) & 3u);
  if ((sector > 3) | (compression > 4) | (gob > 2)) [[unlikely]] return {};
  m.sector_layout = static_cast<NvTuringSectorLayout>(sector);
  m.compression = static_cast<NvTuringCompression>(compression);
  m.gob_kind_version = static_cast<NvTuringGobKindVersion>(gob);
  m.pte_kind = static_cast<uint8_t>((modifier >> 12) & 0xffu);
  m.y_log2 = static_cast<uint8_t>(modifier & 0xfu);
  return m;
}

namespace {

// Blackwell scanout sector layout per pixel size (12); 0 (Tegra K1) marks "no block-linear scanout".
NvTuringSectorLayout scanout_layout(bool blackwell, uint32_t bytes_per_pixel, bool* allowed) {
  *allowed = true;
  if (!blackwell) return NvTuringSectorLayout::Desktop;
  if (bytes_per_pixel >= 4) return NvTuringSectorLayout::Desktop;
  if (bytes_per_pixel == 1) return NvTuringSectorLayout::Blackwell8Bpp;
  if (bytes_per_pixel == 2) return NvTuringSectorLayout::Blackwell16Bpp;
  *allowed = false;   // 3 bytes (and 0): a layout nouveau does not implement; offer linear only
  return NvTuringSectorLayout::TegraK1;
}

}  // namespace

uint32_t nv_turing_scanout_modifiers(bool blackwell, uint32_t bytes_per_pixel, ArrayView<uint64_t> out) {
  uint32_t count = 0;
  bool allowed = false;
  const NvTuringSectorLayout layout = scanout_layout(blackwell, bytes_per_pixel, &allowed);
  if (allowed) {
    for (uint8_t h = 0; h <= 5 && count < out.size(); ++h) {
      NvTuringModifier m;
      m.sector_layout = layout;
      m.compression = NvTuringCompression::None;
      m.gob_kind_version = NvTuringGobKindVersion::Turing;
      m.pte_kind = kinds::kGenericMemory;
      m.y_log2 = h;
      out[count++] = nv_turing_modifier_encode(m);
    }
  }
  if (count < out.size()) out[count++] = kDrmModLinear;
  return count;
}

bool nv_turing_scanout_modifier_ok(bool blackwell, uint32_t bytes_per_pixel, uint64_t modifier) {
  if (modifier == kDrmModLinear) return true;
  const Optional<NvTuringModifier> m = nv_turing_modifier_decode(modifier);
  if (!m.has_value()) [[unlikely]] return false;
  bool allowed = false;
  const NvTuringSectorLayout layout = scanout_layout(blackwell, bytes_per_pixel, &allowed);
  const NvTuringModifier& v = m.value();
  return allowed && v.sector_layout == layout && v.compression == NvTuringCompression::None &&
         v.gob_kind_version == NvTuringGobKindVersion::Turing && v.pte_kind == kinds::kGenericMemory && v.y_log2 <= 5;
}

uint8_t nv_turing_image_kind(NvTuringZsClass zs, bool compressed, bool blackwell) {
  if (blackwell) return compressed ? kinds::kGenericMemoryCompressible : kinds::kGenericMemory;
  switch (zs) {
    case NvTuringZsClass::Z16: return compressed ? kinds::kZ16CompressibleDisablePlc : kinds::kZ16;
    case NvTuringZsClass::Z24S8: return compressed ? kinds::kZ24s8CompressibleDisablePlc : kinds::kZ24s8;
    case NvTuringZsClass::S8Z24: return compressed ? kinds::kS8z24CompressibleDisablePlc : kinds::kS8z24;
    case NvTuringZsClass::ZF32X24S8: return compressed ? kinds::kZf32X24s8CompressibleDisablePlc : kinds::kZf32X24s8;
    case NvTuringZsClass::S8: return compressed ? kinds::kS8CompressibleDisablePlc : kinds::kS8;
    case NvTuringZsClass::Z32F:
    case NvTuringZsClass::None: break;
  }
  return compressed ? kinds::kGenericMemoryCompressible : kinds::kGenericMemory;
}

uint8_t nv_turing_uncompressed_kind(uint8_t kind) {
  static constexpr uint8_t kTable[16] = {0x0, 0x1, 0x2, 0x3, 0x4, 0x5, 0x6, 0x7, 0x6, 0x6, 0x2, 0x1, 0x3, 0x4, 0x5, 0x7};
  return kind < 16 ? kTable[kind] : kinds::kInvalid;
}

bool nv_turing_kind_compressible(uint8_t kind) { return (kind >= kinds::kGenericMemoryCompressible) & (kind <= kinds::kZ24s8CompressibleDisablePlc); }

uint8_t nv_turing_mapping_kind(uint8_t kind, bool gsp_rm) {
  if ((kind > 0xf) | (kind == kinds::kSmskedMessage) | (kind == kinds::kInvalid)) [[unlikely]] return kinds::kInvalid;
  return gsp_rm ? kind : nv_turing_uncompressed_kind(kind);
}

uint8_t nv_turing_disable_plc_kind(uint8_t kind) {
  return kind == kinds::kGenericMemoryCompressible ? kinds::kGenericMemoryCompressibleDisablePlc : kind;
}

Optional<uint32_t> nv_turing_comptagline(uint16_t chipset, uint64_t physical) {
  if (chipset >= 0x170) return {};
  return static_cast<uint32_t>(1 + (physical >> 16));
}

bool nv_turing_page_excluded_from_plc(uint32_t l2_slices, uint64_t physical, uint64_t page_bytes) {
  uint64_t period = 0, excluded = 0;
  switch (l2_slices) {
    case 48: period = 384; excluded = 6; break;
    case 40: period = 320; excluded = 5; break;
    case 32: period = 256; excluded = 4; break;
    case 24: period = 192; excluded = 3; break;
    default: return false;
  }
  constexpr uint64_t k64K = 65536;
  const uint64_t pages = page_bytes <= k64K ? 1 : page_bytes / k64K;
  for (uint64_t i = 0; i < pages; ++i) {
    const uint64_t unit = ((physical / k64K) + i) % period;
    if (unit < excluded) return true;
  }
  return false;
}

bool nv_turing_tile(const NvTuringTiledSurface& surface, ByteView tiled, ConstByteView linear, uint64_t linear_pitch, uint64_t x, uint32_t y,
                    uint32_t z, uint64_t width_bytes, uint32_t rows) {
  return walk(surface, tiled.size(), linear.size(), linear_pitch, x, y, z, width_bytes, rows,
              [&](uint64_t t, uint64_t l, uint64_t n) { (void)tiled.subview(t, n).copy_from(linear.subview(l, n)); });
}

bool nv_turing_untile(const NvTuringTiledSurface& surface, ConstByteView tiled, ByteView linear, uint64_t linear_pitch, uint64_t x, uint32_t y,
                      uint32_t z, uint64_t width_bytes, uint32_t rows) {
  return walk(surface, tiled.size(), linear.size(), linear_pitch, x, y, z, width_bytes, rows,
              [&](uint64_t t, uint64_t l, uint64_t n) { (void)linear.subview(l, n).copy_from(tiled.subview(t, n)); });
}

}  // namespace hardware::nv_turing
