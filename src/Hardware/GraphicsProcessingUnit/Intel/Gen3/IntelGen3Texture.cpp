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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Texture.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr uint32_t kMaxSize = 2048;
constexpr uint32_t kMaxDepth = 256;   // MS4 bits 7:0
constexpr uint32_t kMaxMapPitch = 8192;   // MS4 bits 31:21: pitch in dwords - 1
constexpr uint32_t kMaxLodField = 63;     // MS4 bits 14:9
constexpr uint32_t kMaxLod16 = 176;       // 11.9: level 11

// Class 1 = 8-bit, 2 = 16-bit, 3 = 32-bit, 5 = 4:2:2, 6 = compressed (11.8 table).
constexpr TextureFormatInfo kFormats[static_cast<uint32_t>(TextureFormat::Count)] = {
    {1, 0, 1, false, false},  {1, 1, 1, false, false},  {1, 4, 1, false, false},                            // I8 L8 A8
    {2, 0, 2, false, false},  {2, 1, 2, false, false},  {2, 2, 2, false, false},  {2, 3, 2, false, false},  // 565 1555 4444 AY88
    {2, 7, 2, false, false},  {2, 8, 2, false, false},  {2, 9, 2, false, false},                            // I16 L16 A16
    {3, 0, 4, false, false},  {3, 1, 4, false, false},  {3, 2, 4, false, false},  {3, 3, 4, false, false},  // 8888 variants
    {3, 8, 4, false, false},  {3, 9, 4, false, false},  {3, 0xb, 4, false, false},                          // 2101010 x2, GR1616
    {3, 0xd, 4, false, false}, {3, 0xe, 4, false, false}, {3, 0xf, 4, false, false},                        // x8 I24/L24/A24
    {5, 0, 2, false, true},   {5, 1, 2, false, true},   {5, 2, 2, false, true},   {5, 3, 2, false, true},   // 4:2:2
    {6, 0, 8, true, false},   {6, 1, 16, true, false},  {6, 2, 16, true, false},  {6, 4, 8, true, false},   // DXT1 DXT2/3 DXT4/5 DXT1 RGB
};

constexpr uint32_t align(uint32_t v, uint32_t a) { return (v + a - 1) / a * a; }
constexpr uint32_t minify(uint32_t v, uint32_t level) { return (v >> level) == 0 ? 1u : (v >> level); }
uint32_t next_pow2(uint32_t v) {
  uint32_t p = 1;
  while (p < v) p <<= 1;
  return p;
}
uint32_t blocks(uint32_t pixels, bool compressed) { return compressed ? (pixels + 3) / 4 : pixels; }

// Cube table of 11.13 in the face order +X, -X, +Y, -Y, +Z, -Z.
struct Step {
  int32_t x, y;
};
constexpr Step kCubeStart[kCubeFaces] = {{0, 0}, {0, 2}, {1, 0}, {1, 2}, {1, 1}, {1, 3}};
constexpr Step kCubeStep[kCubeFaces] = {{0, 2}, {0, 2}, {-1, 2}, {-1, 2}, {-1, 1}, {-1, 1}};
constexpr uint32_t kBottomRow[kCubeFaces] = {16, 40, 24, 48, 32, 56};   // 945 compressed cube, pixels

Status layout_2d_915(const TextureFormatInfo& f, const TextureDesc& d, TextureLayout* out) {
  out->pitch = align(blocks(d.width, f.compressed) * f.bytes_per_block, 4);
  uint32_t y = 0;
  for (uint32_t l = 0; l < d.levels; ++l) {
    out->images[l][0] = {0, y};
    const uint32_t rows = blocks(minify(d.height, l), f.compressed);
    y += f.compressed ? rows : align(rows, 2);
  }
  out->rows = y;
  return Status::Ok;
}

Status layout_2d_945(const TextureFormatInfo& f, const TextureDesc& d, TextureLayout* out) {
  out->pitch = align(align(blocks(d.width, f.compressed) * f.bytes_per_block, 4), 64);
  const uint32_t ax = f.compressed ? 1 : 4, ay = f.compressed ? 1 : 2;
  uint32_t x = 0, y = 0, total = 0, prev_h = 0;
  for (uint32_t l = 0; l < d.levels; ++l) {
    const uint32_t fh = align(blocks(minify(d.height, l), f.compressed), ay);
    if (l == 1) {
      y = prev_h;   // level 1 directly below level 0
    } else if (l == 2) {
      x = align(blocks(minify(d.width, 1), f.compressed), ax);   // level 2 right of level 1, same y
    } else if (l > 2) {
      y += prev_h;  // below the one before
    }
    out->images[l][0] = {x, y};
    if (y + fh > total) total = y + fh;
    prev_h = fh;
  }
  out->rows = total;
  return Status::Ok;
}

Status layout_volume_915(const TextureFormatInfo& f, const TextureDesc& d, TextureLayout* out) {
  if (f.compressed) [[unlikely]] return Status::Unsupported;   // 11.13 gives the 915 volume layout for uncompressed rows only
  out->pitch = align(d.width * f.bytes_per_block, 4);
  const uint32_t laid = d.levels > 9 ? d.levels : 9;   // at least levels 0 to 8
  uint32_t y0[kMaxTextureLevels + 9] = {};
  uint32_t stack = 0;
  for (uint32_t l = 0; l < laid; ++l) {
    y0[l] = stack;
    const uint32_t rows = align(minify(d.height, l), 2);
    stack += rows < 2 ? 2 : rows;
  }
  for (uint32_t l = 0; l < d.levels; ++l) {
    out->images[l][0] = {0, y0[l]};
    out->volume[l] = {y0[l], 0, stack, 1};
  }
  out->rows = stack * d.depth;
  return Status::Ok;
}

Status layout_volume_945(const TextureFormatInfo& f, const TextureDesc& d, TextureLayout* out) {
  const uint32_t ax = f.compressed ? 1 : 4, ay = f.compressed ? 1 : 2;
  const uint32_t bpb = f.bytes_per_block;
  uint32_t pitch = align(blocks(d.width, f.compressed) * bpb, ax);
  uint32_t slot_w = pitch / bpb, per_row = 1;
  const uint32_t rows0 = blocks(d.height, f.compressed);
  uint32_t slot_h = rows0 < 2 ? 2 : rows0;
  uint32_t height = 0, current_w = blocks(d.width, f.compressed);
  for (uint32_t l = 0; l < d.levels; ++l) {
    const uint32_t slices = minify(d.depth, l);
    const uint32_t step_x = align(slot_w, ax), step_y = align(slot_h, ay);
    // The halving of 11.13 works on block counts; with compressed formats an odd block count halves below the level's own size
    // (100 rows: 25 blocks, then 12 for a level of 13), and the slices would overlap. The rule gives no answer for that case.
    if (step_y < blocks(minify(d.height, l), f.compressed) || step_x < blocks(minify(d.width, l), f.compressed)) [[unlikely]]
      return Status::Unsupported;
    uint32_t y = 0;
    for (uint32_t placed = 0; placed < slices;) {
      const uint32_t in_row = slices - placed < per_row ? slices - placed : per_row;
      const uint32_t x = in_row * step_x;   // after the row's slices
      if (x > current_w) {
        pitch = x * bpb;
        current_w = x;
      }
      y += step_y;
      placed += in_row;
    }
    out->images[l][0] = {0, height};
    out->volume[l] = {height, step_x, step_y, per_row};
    height += y;
    if (slot_w > 4) {
      slot_w /= 2;
      per_row *= 2;
    }
    if (slot_h > 2) slot_h /= 2;
  }
  out->pitch = pitch;
  out->rows = height;
  return Status::Ok;
}

Status layout_cube(const TextureFormatInfo& f, const TextureDesc& d, TextureLayout* out) {
  const uint32_t n = blocks(next_pow2(d.width), f.compressed);
  out->pitch = align(2 * n * f.bytes_per_block, 4);
  out->rows = 4 * n;
  for (uint32_t face = 0; face < kCubeFaces; ++face) {
    int32_t x = kCubeStart[face].x * static_cast<int32_t>(n), y = kCubeStart[face].y * static_cast<int32_t>(n);
    uint32_t dd = n;
    for (uint32_t l = 0; l < d.levels; ++l) {
      if (l > 0) {
        dd /= 2;
        if (dd == 0) [[unlikely]] return Status::Unsupported;   // the step table would put this level on the one before
        x += kCubeStep[face].x * static_cast<int32_t>(dd);
        y += kCubeStep[face].y * static_cast<int32_t>(dd);
      }
      out->images[l][face] = {static_cast<uint32_t>(x), static_cast<uint32_t>(y)};
    }
  }
  return Status::Ok;
}

Status layout_cube_945_compressed(const TextureFormatInfo& f, const TextureDesc& d, TextureLayout* out) {
  const int32_t dim = static_cast<int32_t>(next_pow2(d.width));
  const int32_t n = dim / 4;
  out->pitch = (dim >= 64 ? 2 * static_cast<uint32_t>(n) : 28u) * f.bytes_per_block;
  out->rows = dim >= 4 ? 4 * static_cast<uint32_t>(n) + 1 : 1;
  const int32_t t = static_cast<int32_t>(out->rows) * 4;
  for (uint32_t face = 0; face < kCubeFaces; ++face) {
    const bool z_face = face == static_cast<uint32_t>(CubeFace::PosZ) || face == static_cast<uint32_t>(CubeFace::NegZ);
    const bool x_face = face == static_cast<uint32_t>(CubeFace::PosX) || face == static_cast<uint32_t>(CubeFace::NegX);
    const bool y_face = !z_face && !x_face;
    int32_t x = kCubeStart[face].x * dim, y = kCubeStart[face].y * dim;
    if (dim == 4 && z_face) {
      x = (static_cast<int32_t>(face) - 4) * 8;
      y = t - 4;
    } else if (dim < 4 && face != static_cast<uint32_t>(CubeFace::PosX)) {
      x = static_cast<int32_t>(face) * 8;
      y = t - 4;
    }
    int32_t dd = dim;
    for (uint32_t l = 0; l < d.levels; ++l) {
      if (x < 0 || y < 0) [[unlikely]] return Status::Invalid;
      out->images[l][face] = {static_cast<uint32_t>(x) / 4, static_cast<uint32_t>(y) / 4};
      dd /= 2;
      if (dd == 4) {
        if (x_face) {
          x += kCubeStep[face].x * 4;
          y += kCubeStep[face].y * 4;
        } else if (y_face) {
          y += 12;
          x -= 8;
        } else {
          y = t - 4;
          x = (static_cast<int32_t>(face) - 4) * 8;
        }
      } else if (dd == 2) {
        y = t - 4;
        x = static_cast<int32_t>(kBottomRow[face]);
      } else if (dd == 1) {
        x += 48;
      } else {
        x += kCubeStep[face].x * dd;
        y += kCubeStep[face].y * dd;
      }
    }
  }
  return Status::Ok;
}

uint32_t layers_of(const TextureLayout& l, uint32_t level) {
  if (l.desc.kind == TextureKind::Cube) return kCubeFaces;
  if (l.desc.kind == TextureKind::Volume) return minify(l.desc.depth, level);
  return 1;
}

}  // namespace

TextureFormatInfo texture_format_info(TextureFormat format) {
  const uint32_t i = static_cast<uint32_t>(format);
  if (i >= static_cast<uint32_t>(TextureFormat::Count)) [[unlikely]] return {};
  return kFormats[i];
}

uint32_t texture_full_levels(uint32_t width, uint32_t height, uint32_t depth) {
  uint32_t m = width > height ? width : height;
  if (depth > m) m = depth;
  if (m == 0) return 0;
  return 32 - static_cast<uint32_t>(__builtin_clz(m));
}

bool image_position(const TextureLayout& l, uint32_t level, uint32_t layer, ImagePosition* pos) {
  if (level >= l.desc.levels || layer >= layers_of(l, level)) [[unlikely]] return false;
  if (l.desc.kind == TextureKind::Cube) {
    *pos = l.images[level][layer];
    return true;
  }
  if (l.desc.kind == TextureKind::Volume) {
    const auto& v = l.volume[level];
    if (v.step_x == 0) {   // 915: one slice per stack
      *pos = {0, v.base_y + layer * v.step_y};
    } else {
      *pos = {(layer % v.per_row) * v.step_x, v.base_y + (layer / v.per_row) * v.step_y};
    }
    return true;
  }
  *pos = l.images[level][0];
  return true;
}

bool image_offset(const TextureLayout& l, uint32_t pitch, uint32_t level, uint32_t layer, uint64_t* offset) {
  ImagePosition p;
  if (pitch < l.pitch || !image_position(l, level, layer, &p)) [[unlikely]] return false;
  const TextureFormatInfo f = texture_format_info(l.desc.format);
  *offset = uint64_t{p.y} * pitch + uint64_t{p.x} * f.bytes_per_block;
  return true;
}

namespace {

// The layout rules shared by both generations; `i915` selects the 915 ("legacy") rules, which Gen2 also uses (Gen3.Gen2Render.md 5).
Status layout_with(const TextureDesc& d, bool i915, TextureLayout* out) {
  const TextureFormatInfo f = texture_format_info(d.format);
  if (f.bytes_per_block == 0) [[unlikely]] return Status::BadArgument;
  if (d.width == 0 || d.height == 0 || d.depth == 0 || d.width > kMaxSize || d.height > kMaxSize || d.depth > kMaxDepth) [[unlikely]]
    return Status::BadArgument;
  if (d.kind != TextureKind::Volume && d.depth != 1) [[unlikely]] return Status::BadArgument;
  if (d.kind == TextureKind::Tex1D && d.height != 1) [[unlikely]] return Status::BadArgument;
  if (d.kind == TextureKind::Cube && d.width != d.height) [[unlikely]] return Status::BadArgument;
  if (d.kind == TextureKind::Rect && d.levels != 1) [[unlikely]] return Status::BadArgument;
  if (f.yuv422 && (d.kind != TextureKind::Tex2D && d.kind != TextureKind::Rect)) [[unlikely]] return Status::BadArgument;
  if (d.levels == 0 || d.levels > texture_full_levels(d.width, d.height, d.depth) || d.levels > kMaxTextureLevels) [[unlikely]]
    return Status::BadArgument;
  TextureLayout l;
  l.desc = d;
  Status s = Status::Ok;
  switch (d.kind) {
    case TextureKind::Cube:
      s = (!i915 && f.compressed) ? layout_cube_945_compressed(f, d, &l) : layout_cube(f, d, &l);
      break;
    case TextureKind::Volume: s = i915 ? layout_volume_915(f, d, &l) : layout_volume_945(f, d, &l); break;
    default: s = i915 ? layout_2d_915(f, d, &l) : layout_2d_945(f, d, &l); break;
  }
  if (s != Status::Ok) [[unlikely]] return s;
  // Every image inside the pitch and the rows: a check of the rules above, which never overlap the buffer's edges.
  const uint32_t pitch_blocks = l.pitch / f.bytes_per_block;
  for (uint32_t level = 0; level < d.levels; ++level) {
    const uint32_t wb = blocks(minify(d.width, level), f.compressed), hb = blocks(minify(d.height, level), f.compressed);
    for (uint32_t layer = 0; layer < layers_of(l, level); ++layer) {
      ImagePosition p;
      if (!image_position(l, level, layer, &p)) [[unlikely]] return Status::Invalid;
      if (p.x + wb > pitch_blocks || p.y + hb > l.rows) [[unlikely]] return Status::Invalid;
    }
  }
  l.bytes = uint64_t{l.pitch} * l.rows;
  *out = l;
  return Status::Ok;
}

}  // namespace

Status texture_layout(const Chip& chip, const TextureDesc& d, TextureLayout* out) {
  if (!chip.gen3()) [[unlikely]] return Status::Unsupported;
  return layout_with(d, chip.i915_class(), out);
}

Status texture_layout_gen2(const Chip& chip, const TextureDesc& d, TextureLayout* out) {
  if (!chip.gen2()) [[unlikely]] return Status::Unsupported;
  // Gen3.Gen2Render.md 5: 2D and cube maps only (a 1D texture is a 2D map of height 1), 12 levels, cube maps 11 levels.
  if (d.kind == TextureKind::Volume || d.kind == TextureKind::Tex1D) [[unlikely]] return Status::Unsupported;
  if (d.kind == TextureKind::Cube && d.levels > kGen2CubeLevels) [[unlikely]] return Status::BadArgument;
  return layout_with(d, true, out);
}

bool special_2d_layout(uint32_t width, uint32_t height, uint32_t bpt, uint32_t levels, bool scanout, bool shared, Special2d* out) {
  if (levels != 1 || bpt != 4 || width == 0 || height == 0) return false;
  const uint32_t row = width * bpt;
  if (scanout && width == 64 && height == 64) {
    *out = {next_pow2(row), align(64, 8), false};
    return true;
  }
  if ((scanout || shared) && width >= 240) {
    *out = {align(row, 64), align(height, 8), true};
    return true;
  }
  return false;
}

Tiling choose_texture_tiling(const TextureDesc& d, bool streaming, bool tiling_off, bool use_blitter, bool force_x) {
  if (d.kind == TextureKind::Tex1D || streaming || tiling_off) return Tiling::None;
  if (force_x || use_blitter || texture_format_info(d.format).compressed) return Tiling::X;
  return Tiling::Y;
}

// ---- 11.8 ----

uint32_t map_max_lod(bool mip_filter, uint32_t maxlod16, uint32_t first, uint32_t last) {
  uint32_t m = first * 4;
  if (mip_filter) {
    const uint32_t a = maxlod16 / 4 + first * 4, b = last * 4;
    m = a < b ? a : b;
  }
  return m == 0 ? 1 : m;
}

Status map_words(const Chip& chip, const MapState& m, uint32_t (&words)[3]) {
  if (!chip.gen3() || m.layout == nullptr) [[unlikely]] return chip.gen3() ? Status::BadArgument : Status::Unsupported;
  const TextureLayout& l = *m.layout;
  const TextureFormatInfo f = texture_format_info(l.desc.format);
  if (f.bytes_per_block == 0 || m.slot > 15) [[unlikely]] return Status::BadArgument;
  if (m.pitch < l.pitch || (m.pitch & 3u) != 0 || m.pitch > kMaxMapPitch) [[unlikely]] return Status::BadArgument;
  if (m.max_lod == 0 || m.max_lod > kMaxLodField || m.max_lod > (l.desc.levels - 1) * 4 + 3) [[unlikely]] return Status::BadArgument;
  if (!address_fits(m.address, m.bytes, kMapAddressBits)) [[unlikely]] return Status::BadArgument;
  if (uint64_t{l.rows} * m.pitch > m.bytes) [[unlikely]] return Status::BadArgument;
  if (m.vertical_line_offset && !m.vertical_line_stride) [[unlikely]] return Status::BadArgument;
  if (m.tiling != Tiling::None) {
    const uint32_t tw = tile_shape(chip, m.tiling).width;
    if ((m.pitch & (m.pitch - 1)) != 0 || m.pitch % tw != 0) [[unlikely]] return Status::BadArgument;
  } else if (m.use_fence) [[unlikely]] {
    return Status::BadArgument;
  }
  const uint32_t depth = l.desc.kind == TextureKind::Volume ? l.desc.depth : 1;
  words[0] = static_cast<uint32_t>(m.address) | (m.vertical_line_stride ? 2u : 0u) | (m.vertical_line_offset ? 1u : 0u);
  words[1] = ((l.desc.height - 1) << 21) | ((l.desc.width - 1) << 10) | (uint32_t{f.surface_class} << 7) | (uint32_t{f.texel} << 3) |
             (m.use_fence ? mesa::kMs3UseFenceRegs : 0u) | (m.tiling != Tiling::None ? mesa::kMs3TiledSurface : 0u) |
             (m.tiling == Tiling::Y ? mesa::kMs3TileWalkY : 0u);
  // The reference enables all six cube faces on every map, and MS4 bit 8 stays 0 (the chip's own layout, 11.8).
  words[2] = ((m.pitch / 4 - 1) << 21) | mesa::kMs4CubeFaceEnaMask | (m.max_lod << 9) | (depth - 1);
  return Status::Ok;
}

Status emit_map_state(const Chip& chip, intel_mem::IntelMemCommandWriter& w, ArrayView<const MapState> maps) {
  if (maps.size() == 0 || maps.size() > 16) [[unlikely]] return Status::BadArgument;
  uint32_t dwords[2 + 3 * 16] = {};
  uint32_t mask = 0, n = 2;
  int32_t previous = -1;
  for (const MapState& m : maps) {
    if (static_cast<int32_t>(m.slot) <= previous) [[unlikely]] return Status::BadArgument;   // ascending, distinct
    uint32_t words[3];
    const Status s = map_words(chip, m, words);
    if (s != Status::Ok) [[unlikely]] return s;
    previous = static_cast<int32_t>(m.slot);
    mask |= 1u << m.slot;
    dwords[n++] = words[0];
    dwords[n++] = words[1];
    dwords[n++] = words[2];
  }
  dwords[0] = mesa::k3dstateMapState | static_cast<uint32_t>(3 * maps.size());
  dwords[1] = mask;
  if (!w.room(n)) [[unlikely]] return Status::NoSpace;
  return w.emit(ArrayView<const uint32_t>(dwords, n)) ? Status::Ok : Status::NoSpace;
}

// ---- 11.9 ----

CompareFunc shadow_hardware_func(CompareFunc api) {
  switch (api) {
    case CompareFunc::Never: return CompareFunc::Always;
    case CompareFunc::Less: return CompareFunc::LessEqual;
    case CompareFunc::LessEqual: return CompareFunc::Less;
    case CompareFunc::Greater: return CompareFunc::GreaterEqual;
    case CompareFunc::GreaterEqual: return CompareFunc::Greater;
    case CompareFunc::Equal: return CompareFunc::NotEqual;
    case CompareFunc::NotEqual: return CompareFunc::Equal;
    default: return CompareFunc::Never;   // always
  }
}

namespace {

// trunc(v * 16) clamped to [lo, hi]; NaN is refused by the caller.
int32_t sixteenths(float v, int32_t lo, int32_t hi) {
  const float s = v * 16.0f;
  if (s <= static_cast<float>(lo)) return lo;
  if (s >= static_cast<float>(hi)) return hi;
  return static_cast<int32_t>(s);
}

bool filter_ok(TexFilter f) { return f == TexFilter::Nearest || f == TexFilter::Linear || f == TexFilter::Anisotropic; }
bool mode_ok(AddressMode m) { return static_cast<uint8_t>(m) <= 5; }

}  // namespace

Status sampler_words(const SamplerDesc& s, TextureFormat format, SamplerWords* out) {
  const TextureFormatInfo f = texture_format_info(format);
  if (f.bytes_per_block == 0 || s.unit > 15) [[unlikely]] return Status::BadArgument;
  if (!filter_ok(s.min) || !filter_ok(s.mag) || s.max_anisotropy == 0) [[unlikely]] return Status::BadArgument;
  if (s.mip != MipFilter::None && s.mip != MipFilter::Nearest && s.mip != MipFilter::Linear) [[unlikely]] return Status::BadArgument;
  if (s.lod_bias != s.lod_bias || s.min_lod != s.min_lod || s.max_lod != s.max_lod) [[unlikely]] return Status::BadArgument;
  if (s.first_level > s.last_level || s.last_level >= kMaxTextureLevels) [[unlikely]] return Status::BadArgument;
  if (!mode_ok(s.wrap_u) || !mode_ok(s.wrap_v) || !mode_ok(s.wrap_w)) [[unlikely]] return Status::BadArgument;
  const bool cube = s.kind == TextureKind::Cube;
  if (!cube && (s.wrap_u == AddressMode::Cube || s.wrap_v == AddressMode::Cube || s.wrap_w == AddressMode::Cube)) [[unlikely]]
    return Status::BadArgument;

  TexFilter min = s.min, mag = s.mag;
  bool aniso4 = false;
  if (s.max_anisotropy > 1) {
    min = mag = TexFilter::Anisotropic;
    aniso4 = s.max_anisotropy > 2;
  }
  if (s.shadow) min = mag = TexFilter::Flat4x4;   // 11.9: shadow comparison needs the 4x4 flat filter

  const int32_t bias = sixteenths(s.lod_bias, -256, 255);
  const uint32_t minlod16 = static_cast<uint32_t>(sixteenths(s.min_lod, 0, kMaxLod16));
  uint32_t maxlod16 = static_cast<uint32_t>(sixteenths(s.max_lod, 0, kMaxLod16));
  if (maxlod16 < minlod16) maxlod16 = minlod16;
  uint32_t min_field = s.first_level * 16;
  if (s.mip != MipFilter::None) {
    const uint32_t a = minlod16 + s.first_level * 16, b = s.last_level * 16;
    min_field = a < b ? a : b;
  }

  AddressMode u = s.wrap_u, v = s.wrap_v, wmode = s.wrap_w;
  if (cube) u = v = wmode = AddressMode::ClampEdge;   // the reference clamps cube maps to the edge on all three axes
  if (s.kind == TextureKind::Tex1D) v = AddressMode::Wrap;   // 1D: V field 0

  SamplerWords r;
  r.unit = s.unit;
  r.ss2 = (s.srgb ? mesa::kSs2ReverseGammaEnable : 0u) | (f.yuv422 ? mesa::kSs2ColorspaceConversion : 0u) |
          (uint32_t{static_cast<uint8_t>(s.mip)} << 20) | (uint32_t{static_cast<uint8_t>(mag)} << 17) |
          (uint32_t{static_cast<uint8_t>(min)} << 14) | ((static_cast<uint32_t>(bias) & 0x1FFu) << 5) |
          (s.shadow ? mesa::kSs2ShadowEnable : 0u) | (aniso4 ? mesa::kSs2MaxAniso4 : 0u) |
          (s.shadow ? uint32_t{static_cast<uint8_t>(shadow_hardware_func(s.shadow_func))} : 0u);
  r.ss3 = (min_field << 24) | (uint32_t{static_cast<uint8_t>(u)} << 12) | (uint32_t{static_cast<uint8_t>(v)} << 9) |
          (uint32_t{static_cast<uint8_t>(wmode)} << 6) | (s.normalized ? mesa::kSs3NormalizedCoords : 0u) | (s.unit << 1);
  r.ss4 = s.border_argb;
  r.maxlod16 = maxlod16;
  *out = r;
  return Status::Ok;
}

Status emit_sampler_state(intel_mem::IntelMemCommandWriter& w, ArrayView<const SamplerWords> samplers) {
  if (samplers.size() == 0 || samplers.size() > 16) [[unlikely]] return Status::BadArgument;
  uint32_t dwords[2 + 3 * 16] = {};
  uint32_t mask = 0, n = 2;
  int32_t previous = -1;
  for (const SamplerWords& s : samplers) {
    if (s.unit > 15 || static_cast<int32_t>(s.unit) <= previous) [[unlikely]] return Status::BadArgument;
    previous = static_cast<int32_t>(s.unit);
    mask |= 1u << s.unit;
    dwords[n++] = s.ss2;
    dwords[n++] = s.ss3;
    dwords[n++] = s.ss4;
  }
  dwords[0] = mesa::k3dstateSamplerState | static_cast<uint32_t>(3 * samplers.size());
  dwords[1] = mask;
  if (!w.room(n)) [[unlikely]] return Status::NoSpace;
  return w.emit(ArrayView<const uint32_t>(dwords, n)) ? Status::Ok : Status::NoSpace;
}

}  // namespace hardware::intel_gen3
