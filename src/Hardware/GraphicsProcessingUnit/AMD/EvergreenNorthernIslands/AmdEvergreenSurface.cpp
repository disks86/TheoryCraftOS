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

#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSurface.hpp"

namespace hardware::amd_evergreen::surface {
namespace {

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t log2_floor(uint32_t v) { return 31 - static_cast<uint32_t>(__builtin_clz(v)); }   // v != 0
constexpr uint32_t next_power_of_two(uint32_t v) { return v <= 1 ? 1 : 1u << (32 - __builtin_clz(v - 1)); }   // v <= 2^31
constexpr uint64_t align_up(uint64_t v, uint64_t a) { return (v + a - 1) / a * a; }   // a != 0, not only powers of two
constexpr uint32_t ceil_div(uint32_t v, uint32_t d) { return (v + d - 1) / d; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
constexpr uint32_t min_u32(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint64_t max_u64(uint64_t a, uint64_t b) { return a > b ? a : b; }

// The codes of a power-of-two table starting at `first`, with `count` entries.
bool pow2_code(uint32_t value, uint32_t first, uint32_t count, uint32_t* code) {
  if (!power_of_two(value) || value < first) [[unlikely]] return false;
  const uint32_t c = log2_floor(value) - log2_floor(first);
  if (c >= count) [[unlikely]] return false;
  *code = c;
  return true;
}
bool pow2_value(uint32_t code, uint32_t first, uint32_t count, uint32_t* value) {
  if (code >= count) [[unlikely]] return false;
  *value = first << code;
  return true;
}

bool samples_valid(uint32_t samples, bool cayman) {
  return samples == 1 || samples == 2 || samples == 4 || samples == 8 || (samples == 16 && cayman);
}
bool bpe_valid(uint32_t bpe) { return bpe == 1 || bpe == 2 || bpe == 4 || bpe == 8 || bpe == 16; }

SurfaceError check_request(const SurfaceRequest& r) {
  const bool dims = r.width - 1 < kMaxDimension && r.height - 1 < kMaxDimension && r.depth - 1 < kMaxDimension &&
                    r.array_size - 1 < kMaxDimension;
  const bool levels = r.levels - 1 < kMaxLevels;
  const bool blocks = (r.block_width == 1 || r.block_width == 4) && (r.block_height == 1 || r.block_height == 4);
  if (!dims || !levels || !blocks || !bpe_valid(r.bpe) || !samples_valid(r.samples, r.cayman)) [[unlikely]] {
    return SurfaceError::BadArgument;
  }
  // A 3D surface has no layers; MSAA has no mip levels and no depth; stencil belongs to a depth surface.
  if ((r.depth > 1 && r.array_size > 1) || (r.samples > 1 && (r.levels > 1 || r.depth > 1)) || (r.has_stencil && !r.depth_surface))
      [[unlikely]] {
    return SurfaceError::BadArgument;
  }
  return SurfaceError::Ok;
}

// 9.5: the mode a request ends up with.
SurfaceError effective_mode(const SurfaceRequest& r, ArrayMode* out) {
  ArrayMode mode = r.mode;
  if (mode != ArrayMode::LinearGeneral && mode != ArrayMode::LinearAligned && mode != ArrayMode::Tiled1D && mode != ArrayMode::Tiled2D)
      [[unlikely]] {
    return SurfaceError::BadArgument;
  }
  if (r.samples > 1) mode = ArrayMode::Tiled2D;   // MSAA surfaces are always 2D tiled
  if (r.depth_surface && (mode == ArrayMode::LinearGeneral || mode == ArrayMode::LinearAligned)) mode = ArrayMode::Tiled1D;
  if (mode == ArrayMode::Tiled2D && !r.tiling_2d_supported) {
    if (r.samples > 1) [[unlikely]] return SurfaceError::No2DTiling;
    mode = ArrayMode::Tiled1D;
  }
  *out = mode;
  return SurfaceError::Ok;
}

uint32_t group_raise_bank_height(uint32_t tile_bytes, uint32_t bank_width, uint32_t bank_height, uint32_t group) {
  while (tile_bytes * bank_height * bank_width < group && bank_height < 8) bank_height *= 2;
  return bank_height;
}

SurfaceError choose(const TilingConfig& c, const SurfaceRequest& r, ArrayMode mode, Tiling2D* out) {
  Tiling2D t;
  const uint32_t tile_bytes = 64 * r.bpe * r.samples;
  if (mode != ArrayMode::Tiled2D) {
    // Only so that the sanity check passes: split 1024, bank width/height 1 raised until the group constraint holds, aspect
    // min(banks, 8).
    // A depth/stencil surface raises them for the stencil plane (bpe 1), as the 2D choice does.
    t.tile_split = t.stencil_tile_split = 1024;
    const uint32_t tb = r.has_stencil ? min_u32(t.tile_split, 64 * r.samples) : min_u32(t.tile_split, tile_bytes);
    t.bank_height = group_raise_bank_height(tb, 1, 1, c.group_bytes);
    while (tb * t.bank_height * t.bank_width < c.group_bytes && t.bank_width < 8) t.bank_width *= 2;
    t.macro_aspect = min_u32(c.banks, 8);
    *out = t;
    return SurfaceError::Ok;
  }
  if (r.samples > 1) {
    if (r.depth_surface) {
      t.tile_split = r.samples <= 4 ? 128 : r.samples == 8 ? 256 : 512;
      t.stencil_tile_split = 64;
    } else {
      t.tile_split = t.stencil_tile_split = min_u32(max_u32(2 * r.bpe * 64, 256), 4096);
    }
  } else {
    t.tile_split = c.row_bytes;
    t.stencil_tile_split = c.row_bytes / 2;
  }
  t.bank_width = 1;
  const uint32_t tb = r.has_stencil ? min_u32(t.stencil_tile_split, 64 * r.samples) : min_u32(t.tile_split, tile_bytes);
  const uint32_t initial = tb == 64 ? 4 : (tb == 128 || tb == 256) ? 2 : 1;
  t.bank_height = group_raise_bank_height(tb, t.bank_width, initial, c.group_bytes);
  const uint32_t ratio = t.bank_height * c.banks / (t.bank_width * c.pipes);
  t.macro_aspect = ratio == 0 ? 1 : 1u << (log2_floor(ratio) >> 1);
  *out = t;
  return SurfaceError::Ok;
}

struct LevelShape {
  uint32_t nbx = 0, nby = 0, layers = 0;
  uint32_t bpe = 0, samples = 0;
  bool scanout = false;
  uint32_t pitch_multiplier = 1;
};

// One level in one mode: pitch, height, slice and base alignment.
void lay_out_level(const TilingConfig& c, const Tiling2D& t, uint32_t tile_split, ArrayMode mode, const LevelShape& s,
                   SurfaceLevel* level, uint64_t* base_alignment) {
  uint32_t palign = 1, halign = 1;
  const uint32_t scanout_min = s.bpe == 1 ? 64 : 32;
  switch (mode) {
    case ArrayMode::LinearGeneral:
      palign = max_u32(1, c.group_bytes / s.bpe);
      if (s.scanout) palign = max_u32(palign, scanout_min);
      *base_alignment = max_u32(256, c.group_bytes);
      break;
    case ArrayMode::LinearAligned:
      palign = max_u32(64, c.group_bytes / s.bpe);
      *base_alignment = max_u32(256, c.group_bytes);
      break;
    case ArrayMode::Tiled1D:
      palign = max_u32(8, c.group_bytes / (8 * s.bpe * s.samples));
      if (s.scanout) palign = max_u32(palign, scanout_min);
      halign = 8;
      *base_alignment = max_u32(256, c.group_bytes);
      break;
    case ArrayMode::Tiled2D: {
      const uint32_t tile_bytes = 64 * s.bpe * s.samples;
      const uint32_t pieces = tile_bytes > tile_split ? tile_bytes / tile_split : 1;
      const uint32_t piece_bytes = tile_bytes / pieces;
      const uint32_t mtw = 8 * t.bank_width * c.pipes * t.macro_aspect;
      const uint32_t mth = 8 * t.bank_height * c.banks / t.macro_aspect;
      const uint64_t macro_tile_bytes = uint64_t{mtw / 8} * (mth / 8) * piece_bytes;
      level->nblk_x = static_cast<uint32_t>(align_up(s.nbx, uint64_t{mtw} * s.pitch_multiplier));
      level->nblk_y = static_cast<uint32_t>(align_up(s.nby, mth));
      level->slice_bytes = uint64_t{level->nblk_x / mtw} * (level->nblk_y / mth) * macro_tile_bytes * pieces;
      level->layers = s.layers;
      level->bytes = level->slice_bytes * s.layers;
      level->mode = mode;
      *base_alignment = max_u64(256, macro_tile_bytes);
      return;
    }
  }
  level->nblk_x = static_cast<uint32_t>(align_up(s.nbx, uint64_t{palign} * s.pitch_multiplier));
  level->nblk_y = static_cast<uint32_t>(align_up(s.nby, halign));
  const uint64_t slice = uint64_t{level->nblk_x} * level->nblk_y * s.bpe * s.samples;
  level->slice_bytes = slice;
  level->layers = s.layers;
  level->bytes = slice * s.layers;
  level->mode = mode;
}

// A whole miptree from `base`. `stencil`: the stencil plane (bpe 1, its own tile split, no pitch multiplier).
uint64_t lay_out_miptree(const TilingConfig& c, const SurfaceRequest& r, const Tiling2D& t, ArrayMode mode, bool stencil, uint64_t base,
                         SurfaceLevel* levels, uint64_t* base_alignment) {
  const uint32_t bpe = stencil ? 1 : r.bpe;
  const uint32_t tile_split = stencil ? t.stencil_tile_split : t.tile_split;
  const uint32_t mtw = 8 * t.bank_width * c.pipes * t.macro_aspect;
  const uint32_t mth = 8 * t.bank_height * c.banks / t.macro_aspect;
  const bool may_fall_back = r.samples == 1 && !r.fmask;
  // 9.5: the depth pitch multiplier of a depth/stencil surface, so that both planes end with the same block counts.
  uint32_t multiplier_levels = 0;   // levels 0 .. n-1 get the multiplier
  if (!stencil && r.has_stencil) {
    const bool single_npot = !power_of_two(r.width) && r.levels == 1;
    if (mode == ArrayMode::Tiled2D) {
      multiplier_levels = (r.width < 16 || single_npot) ? r.levels : 0;
    } else if (mode == ArrayMode::Tiled1D) {
      if (r.width < 32 || single_npot) multiplier_levels = (r.width >= 4 && r.width < 32) ? 1 : r.levels;
    }
  }
  ArrayMode level_mode = mode;
  uint64_t offset = base;
  for (uint32_t l = 0; l < r.levels; ++l) {
    SurfaceLevel& level = levels[l];
    uint32_t w = max_u32(1, r.width >> l), h = max_u32(1, r.height >> l), d = max_u32(1, r.depth >> l);
    if (l > 0) w = next_power_of_two(w), h = next_power_of_two(h), d = next_power_of_two(d);
    LevelShape s;
    s.nbx = ceil_div(w, r.block_width);
    s.nby = ceil_div(h, r.block_height);
    s.layers = r.depth > 1 ? d : r.array_size;
    s.bpe = bpe;
    s.samples = r.samples;
    s.scanout = r.scanout;
    s.pitch_multiplier = l < multiplier_levels ? r.bpe : 1;
    if (level_mode == ArrayMode::Tiled2D && may_fall_back && (s.nbx < mtw || s.nby < mth)) level_mode = ArrayMode::Tiled1D;
    uint64_t alignment = 0;
    lay_out_level(c, t, tile_split, level_mode, s, &level, &alignment);
    level.width = w;
    level.height = h;
    level.depth = d;
    if (l == 0) *base_alignment = alignment;
    level.offset = offset;
    offset += level.bytes;
    if (l == 0) offset = align_up(offset - base, *base_alignment) + base;   // level 0 ends aligned to the base alignment
  }
  return offset - base;
}

}  // namespace

bool decode_tile_config(uint32_t tile_config, TilingConfig* out) {
  const uint32_t pipes = tile_config & 0xF, banks = (tile_config >> 4) & 0xF, group = (tile_config >> 8) & 0xF,
                 row = (tile_config >> 12) & 0xF;
  if (pipes > 3 || banks > 2 || group > 1 || row > 2) [[unlikely]] return false;
  out->pipes = 1u << pipes;
  out->banks = 4u << banks;
  out->group_bytes = 256u << group;
  out->row_bytes = 1024u << row;
  return true;
}

bool encode_tile_config(const TilingConfig& c, uint32_t* out) {
  uint32_t pipes = 0, banks = 0, group = 0, row = 0;
  if (!pow2_code(c.pipes, 1, 4, &pipes) || !pow2_code(c.banks, 4, 3, &banks) || !pow2_code(c.group_bytes, 256, 2, &group) ||
      !pow2_code(c.row_bytes, 1024, 3, &row)) [[unlikely]] {
    return false;
  }
  *out = pipes | (banks << 4) | (group << 8) | (row << 12);
  return true;
}

bool num_banks_code(uint32_t banks, uint32_t* code) { return pow2_code(banks, 2, 4, code); }
bool tile_split_code(uint32_t bytes, uint32_t* code) { return pow2_code(bytes, 64, 7, code); }
bool dimension_code(uint32_t value, uint32_t* code) { return pow2_code(value, 1, 4, code); }
bool num_banks_from_code(uint32_t code, uint32_t* banks) { return pow2_value(code, 2, 4, banks); }
bool tile_split_from_code(uint32_t code, uint32_t* bytes) { return pow2_value(code, 64, 7, bytes); }
bool dimension_from_code(uint32_t code, uint32_t* value) { return pow2_value(code, 1, 4, value); }

const char* surface_error_name(SurfaceError error) {
  switch (error) {
    case SurfaceError::Ok: return "ok";
    case SurfaceError::BadArgument: return "bad argument";
    case SurfaceError::No2DTiling: return "MSAA needs 2D tiling";
    case SurfaceError::BadTiling: return "bad 2D tiling parameters";
  }
  return "unknown";
}

bool tiling_2d_valid(const TilingConfig& c, const Tiling2D& t, uint32_t bpe, uint32_t samples, uint32_t tile_split) {
  const bool split_ok = power_of_two(tile_split) && tile_split >= 64 && tile_split <= 4096;
  const bool aspect_ok = power_of_two(t.macro_aspect) && t.macro_aspect <= 8 && t.macro_aspect <= c.banks;
  const bool bank_ok = power_of_two(t.bank_width) && t.bank_width <= 8 && power_of_two(t.bank_height) && t.bank_height <= 8;
  if (!split_ok || !aspect_ok || !bank_ok) [[unlikely]] return false;
  const uint64_t tb = min_u32(tile_split, 64 * bpe * samples);
  return tb * t.bank_height * t.bank_width >= c.group_bytes;
}

SurfaceError choose_tiling_2d(const TilingConfig& c, const SurfaceRequest& r, Tiling2D* out) {
  SurfaceError e = check_request(r);
  if (e != SurfaceError::Ok) [[unlikely]] return e;
  ArrayMode mode = ArrayMode::LinearGeneral;
  e = effective_mode(r, &mode);
  if (e != SurfaceError::Ok) [[unlikely]] return e;
  return choose(c, r, mode, out);
}

SurfaceError layout_surface(const TilingConfig& c, const SurfaceRequest& r, SurfaceLayout* out) {
  SurfaceError e = check_request(r);
  if (e != SurfaceError::Ok) [[unlikely]] return e;
  ArrayMode mode = ArrayMode::LinearGeneral;
  e = effective_mode(r, &mode);
  if (e != SurfaceError::Ok) [[unlikely]] return e;
  Tiling2D t = r.tiling;
  if (r.choose_2d) {
    e = choose(c, r, mode, &t);
    if (e != SurfaceError::Ok) [[unlikely]] return e;
  }
  if (!tiling_2d_valid(c, t, r.bpe, r.samples, t.tile_split)) [[unlikely]] return SurfaceError::BadTiling;
  if (r.has_stencil && !tiling_2d_valid(c, t, 1, r.samples, t.stencil_tile_split)) [[unlikely]] return SurfaceError::BadTiling;

  // Written in place: the layout is ~1.8 KiB and is not worth a second copy on a kernel stack. Nothing fails from here on.
  SurfaceLayout& layout = *out;
  layout = SurfaceLayout{};
  layout.mode = mode;
  layout.tiling = t;
  layout.levels = r.levels;
  layout.bytes = lay_out_miptree(c, r, t, mode, false, 0, layout.level, &layout.base_alignment);
  layout.total_bytes = layout.bytes;
  if (r.has_stencil) {
    layout.has_stencil = true;
    layout.stencil_offset = align_up(layout.bytes, layout.base_alignment);
    uint64_t stencil_alignment = 0;
    const uint64_t stencil_bytes = lay_out_miptree(c, r, t, mode, true, layout.stencil_offset, layout.stencil_level, &stencil_alignment);
    layout.total_bytes = layout.stencil_offset + stencil_bytes;
  }
  return SurfaceError::Ok;
}

}  // namespace hardware::amd_evergreen::surface
