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

#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Surface.hpp"

namespace hardware::amd_r600 {
namespace {

constexpr bool power_of_two(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }
constexpr uint32_t max_u32(uint32_t a, uint32_t b) { return a > b ? a : b; }
constexpr uint64_t max_u64(uint64_t a, uint64_t b) { return a > b ? a : b; }

// Rounds `v` up to a multiple of `align` (any non-zero value). False on overflow.
[[nodiscard]] bool round_up(uint64_t v, uint64_t align, uint64_t* out) {
  const uint64_t rem = v % align;
  if (rem == 0) {
    *out = v;
    return true;
  }
  uint64_t r = 0;
  if (__builtin_add_overflow(v, align - rem, &r)) [[unlikely]] return false;
  *out = r;
  return true;
}

[[nodiscard]] bool mul3(uint64_t a, uint64_t b, uint64_t c, uint64_t* out) {
  uint64_t ab = 0;
  if (__builtin_mul_overflow(a, b, &ab)) [[unlikely]] return false;
  return !__builtin_mul_overflow(ab, c, out);
}

constexpr uint32_t next_power_of_two(uint32_t v) { return v <= 1 ? 1 : 1u << (32 - __builtin_clz(v - 1)); }

bool valid_samples(uint32_t samples) { return samples == 1 || samples == 2 || samples == 4 || samples == 8; }

}  // namespace

bool array_mode_from_field(uint32_t field, AmdR600ArrayMode* mode) {
  switch (field) {
    case 0: *mode = AmdR600ArrayMode::LinearGeneral; return true;
    case 1: *mode = AmdR600ArrayMode::LinearAligned; return true;
    case 2: *mode = AmdR600ArrayMode::Tiled1DThin; return true;
    case 4: *mode = AmdR600ArrayMode::Tiled2DThin; return true;
    default: return false;
  }
}

bool AmdR600Tiling::valid() const {
  return (banks == 4 || banks == 8) && (pipes == 1 || pipes == 2 || pipes == 4 || pipes == 8) && group_bytes != 0 &&
         power_of_two(group_bytes) && group_bytes <= 4096;
}

bool AmdR600Block::valid() const {
  const bool size = bytes == 1 || bytes == 2 || bytes == 4 || bytes == 8 || bytes == 12 || bytes == 16;
  const bool shape = (width == 1 && height == 1) || (width == 2 && height == 1) || (width == 4 && height == 4);
  return size && shape;
}

bool element_bytes_for_bits(uint32_t bits, uint32_t* bytes) {
  switch (bits) {
    case 8: *bytes = 1; return true;
    case 16: *bytes = 2; return true;
    case 24: case 32: *bytes = 4; return true;
    case 48: case 64: *bytes = 8; return true;
    case 96: *bytes = 12; return true;
    case 128: *bytes = 16; return true;
    default: return false;
  }
}

bool surface_alignment(AmdR600ArrayMode mode, const AmdR600Tiling& tiling, uint32_t bpe, uint32_t samples, AmdR600Alignment* out) {
  if (!tiling.valid() || bpe == 0 || bpe > 16 || !valid_samples(samples)) [[unlikely]] return false;
  const uint32_t g = tiling.group_bytes, b = tiling.banks, p = tiling.pipes;
  AmdR600Alignment a;
  switch (mode) {
    case AmdR600ArrayMode::LinearGeneral:
      break;
    case AmdR600ArrayMode::LinearAligned:
      a.pitch = max_u32(64, g / bpe);
      a.base = g;
      break;
    case AmdR600ArrayMode::Tiled1DThin:
      a.pitch = max_u32(8, g / (8 * bpe * samples));
      a.height = 8;
      a.base = g;
      break;
    case AmdR600ArrayMode::Tiled2DThin:
      a.pitch = max_u32(b * 8, (g * b) / (bpe * samples * 8));
      a.height = p * 8;
      a.base = max_u64(uint64_t{b} * p * 64 * bpe * samples, uint64_t{a.pitch} * bpe * a.height * samples);
      break;
    default:
      return false;
  }
  *out = a;
  return true;
}

const char* surface_status_name(AmdR600SurfaceStatus status) {
  switch (status) {
    case AmdR600SurfaceStatus::Ok: return "ok";
    case AmdR600SurfaceStatus::BadMode: return "array mode not used on these chips";
    case AmdR600SurfaceStatus::BadTiling: return "tiling configuration out of range";
    case AmdR600SurfaceStatus::BadBlock: return "element size or block shape not supported";
    case AmdR600SurfaceStatus::BadSamples: return "sample count not supported for this surface";
    case AmdR600SurfaceStatus::BadSize: return "surface size out of range";
    case AmdR600SurfaceStatus::TooLarge: return "surface does not fit in its buffer";
  }
  return "unknown";
}

AmdR600SurfaceStatus surface_layout(const AmdR600SurfaceDesc& d, const AmdR600Tiling& tiling, AmdR600SurfaceLayout* out) {
  if (!tiling.valid()) [[unlikely]] return AmdR600SurfaceStatus::BadTiling;
  if (!d.block.valid()) [[unlikely]] return AmdR600SurfaceStatus::BadBlock;
  AmdR600ArrayMode mode{};   // (a value cast in from a register field may be one the enum does not name)
  if (!array_mode_from_field(static_cast<uint32_t>(d.mode), &mode)) [[unlikely]] return AmdR600SurfaceStatus::BadMode;
  if (!valid_samples(d.samples)) [[unlikely]] return AmdR600SurfaceStatus::BadSamples;
  const bool msaa_kind = d.kind == AmdR600SurfaceKind::Plain2D || d.kind == AmdR600SurfaceKind::Array;
  if (d.samples > 1 && (!msaa_kind || d.levels != 1)) [[unlikely]] return AmdR600SurfaceStatus::BadSamples;
  const uint32_t largest = max_u32(max_u32(d.width, d.height), d.kind == AmdR600SurfaceKind::Volume ? d.depth : 1);
  const uint32_t max_levels = 32 - static_cast<uint32_t>(__builtin_clz(largest | 1));
  if (d.width == 0 || d.height == 0 || d.depth == 0 || d.width > kMaxSurfaceDimension || d.height > kMaxSurfaceDimension ||
      d.depth > kMaxSurfaceLayers || d.levels == 0 || d.levels > max_levels) [[unlikely]] {
    return AmdR600SurfaceStatus::BadSize;
  }
  if ((d.kind == AmdR600SurfaceKind::Plain2D || d.kind == AmdR600SurfaceKind::Cube) && d.depth != 1) [[unlikely]] {
    return AmdR600SurfaceStatus::BadSize;
  }
  if (d.kind == AmdR600SurfaceKind::Cube && d.width != d.height) [[unlikely]] return AmdR600SurfaceStatus::BadSize;

  AmdR600SurfaceLayout layout;
  if (!surface_alignment(d.mode, tiling, d.block.bytes, d.samples, &layout.align)) [[unlikely]] return AmdR600SurfaceStatus::BadMode;
  const AmdR600Alignment& a = layout.align;
  uint64_t offset = 0;
  for (uint32_t level = 0; level < d.levels; ++level) {
    AmdR600Level& l = layout.levels[level];
    uint32_t w = max_u32(1, d.width >> level);
    uint32_t h = max_u32(1, d.height >> level);
    uint32_t z = d.kind == AmdR600SurfaceKind::Volume ? max_u32(1, d.depth >> level) : 1;
    if (level > 0) {
      w = next_power_of_two(w);
      h = next_power_of_two(h);
      z = next_power_of_two(z);
    }
    l.width = w;
    l.height = h;
    switch (d.kind) {
      case AmdR600SurfaceKind::Plain2D: l.depth = 1; break;
      case AmdR600SurfaceKind::Array: l.depth = d.depth; break;
      case AmdR600SurfaceKind::Cube: l.depth = 6; break;
      case AmdR600SurfaceKind::Volume: l.depth = z; break;
    }
    const uint32_t bx = (w + d.block.width - 1) / d.block.width;
    const uint32_t by = (h + d.block.height - 1) / d.block.height;
    uint64_t px = 0, py = 0;
    if (!round_up(bx, a.pitch, &px) || !round_up(by, a.height, &py) || px > 0xFFFFFFFFu || py > 0xFFFFFFFFu) [[unlikely]] {
      return AmdR600SurfaceStatus::BadSize;
    }
    l.pitch = static_cast<uint32_t>(px);
    l.aligned_height = static_cast<uint32_t>(py);
    uint64_t slice = 0, bytes = 0;
    if (!mul3(px, py, uint64_t{d.block.bytes} * d.samples, &slice) || __builtin_mul_overflow(slice, uint64_t{l.depth}, &bytes)) [[unlikely]] {
      return AmdR600SurfaceStatus::BadSize;
    }
    // The base level and level 1 start base-aligned; the later levels follow level 1 contiguously.
    if (level <= 1 && !round_up(offset, a.base, &offset)) [[unlikely]] return AmdR600SurfaceStatus::BadSize;
    l.offset = offset;
    l.bytes = bytes;
    if (__builtin_add_overflow(offset, bytes, &offset)) [[unlikely]] return AmdR600SurfaceStatus::BadSize;
  }
  layout.level_count = d.levels;
  layout.base_bytes = layout.levels[0].bytes;
  layout.total_bytes = offset;
  layout.mip_bytes = d.levels > 1 ? offset - layout.levels[1].offset : 0;
  *out = layout;
  return AmdR600SurfaceStatus::Ok;
}

AmdR600SurfaceStatus check_surface(const AmdR600SurfaceCheck& c, const AmdR600Tiling& tiling) {
  AmdR600Alignment a;
  if (!tiling.valid()) [[unlikely]] return AmdR600SurfaceStatus::BadTiling;
  if (!surface_alignment(c.mode, tiling, c.bpe, c.samples, &a)) [[unlikely]] return AmdR600SurfaceStatus::BadMode;
  if (c.pitch == 0 || c.height == 0 || c.slices == 0 || c.pitch % a.pitch != 0 || c.height % a.height != 0) [[unlikely]] {
    return AmdR600SurfaceStatus::BadSize;
  }
  if (c.offset % a.base != 0) [[unlikely]] return AmdR600SurfaceStatus::BadSize;
  uint64_t slice = 0, bytes = 0;
  if (!mul3(c.pitch, c.height, uint64_t{c.bpe} * c.samples, &slice) || __builtin_mul_overflow(slice, uint64_t{c.slices}, &bytes)) [[unlikely]] {
    return AmdR600SurfaceStatus::TooLarge;
  }
  if (c.offset > c.buffer_bytes || bytes > c.buffer_bytes - c.offset) [[unlikely]] return AmdR600SurfaceStatus::TooLarge;
  return AmdR600SurfaceStatus::Ok;
}

bool cmask_layout(uint32_t width, uint32_t height, uint32_t slices, const AmdR600Tiling& tiling, AmdR600Cmask* out) {
  if (!tiling.valid() || width == 0 || height == 0 || slices == 0 || width > kMaxSurfaceDimension || height > kMaxSurfaceDimension ||
      slices > kMaxSurfaceLayers) [[unlikely]] {
    return false;
  }
  const uint32_t p = tiling.pipes;
  const uint32_t elements = (1024 / 4) * p;   // of 64 pixels each
  const uint32_t pixels = elements * 64;
  // Square root rounded up to a power of two: pixels is a power of two, 2^k; its root is 2^(k/2), rounded up for odd k.
  const uint32_t k = static_cast<uint32_t>(__builtin_ctz(pixels));
  AmdR600Cmask c;
  c.macro_width = 1u << ((k + 1) / 2);
  c.macro_height = pixels / c.macro_width;
  c.width = (width + c.macro_width - 1) / c.macro_width * c.macro_width;
  c.height = (height + c.macro_height - 1) / c.macro_height * c.macro_height;
  const uint64_t pi = uint64_t{p} * kPipeInterleaveBytes;
  const uint64_t raw = (uint64_t{c.width} * c.height * 4 / 8) / 64;
  if (!round_up(raw, pi, &c.slice_bytes)) [[unlikely]] return false;
  c.bytes = c.slice_bytes * slices;
  c.alignment = static_cast<uint32_t>(max_u64(256, pi));
  c.block_max = static_cast<uint32_t>(uint64_t{c.width} * c.height / (128 * 128) - 1);
  *out = c;
  return true;
}

bool fmask_layout(uint32_t width, uint32_t height, uint32_t slices, uint32_t samples, const AmdR600Tiling& tiling, AmdR600Fmask* out) {
  if (samples != 2 && samples != 4 && samples != 8) [[unlikely]] return false;
  if (slices == 0 || slices > kMaxSurfaceLayers) [[unlikely]] return false;
  AmdR600SurfaceDesc desc;
  desc.mode = AmdR600ArrayMode::Tiled2DThin;
  desc.kind = AmdR600SurfaceKind::Plain2D;
  // 1 byte for 2 and 4 samples, 4 for 8, doubled on these chips (9.5 and the quirk of section 16).
  const uint32_t bpe = (samples == 8 ? 4u : 1u) * 2u;
  desc.block = AmdR600Block{1, 1, static_cast<uint8_t>(bpe)};
  desc.width = width;
  desc.height = height;
  AmdR600SurfaceLayout layout;
  if (surface_layout(desc, tiling, &layout) != AmdR600SurfaceStatus::Ok) [[unlikely]] return false;
  AmdR600Fmask f;
  f.bpe = bpe;
  f.pitch = layout.levels[0].pitch;
  f.aligned_height = layout.levels[0].aligned_height;
  f.slice_bytes = layout.base_bytes;
  f.bytes = layout.base_bytes * slices;
  f.alignment = max_u64(256, layout.align.base);
  f.tile_max = static_cast<uint32_t>(uint64_t{f.pitch} * f.aligned_height / 64 - 1);
  *out = f;
  return true;
}

bool htile_layout(uint32_t width, uint32_t height, uint32_t slices, bool r6xx, const AmdR600Tiling& tiling, AmdR600Htile* out) {
  if (!tiling.valid() || width == 0 || height == 0 || slices == 0 || width > kMaxSurfaceDimension || height > kMaxSurfaceDimension ||
      slices > kMaxSurfaceLayers) [[unlikely]] {
    return false;
  }
  constexpr uint32_t kHtileLimitR6xx = 7680;
  if (r6xx && (width > kHtileLimitR6xx || height > kHtileLimitR6xx)) return false;   // quirk of section 16: no HTILE there
  // Cache-line size in 8 x 8 tiles per pipe count: 1: 32 x 16, 2: 32 x 32, 4: 64 x 32, 8: 64 x 64 (indexed by log2(P)).
  constexpr uint8_t kWidth[4] = {32, 32, 64, 64};
  constexpr uint8_t kHeight[4] = {16, 32, 32, 64};
  const uint32_t index = static_cast<uint32_t>(__builtin_ctz(tiling.pipes));
  AmdR600Htile h;
  h.cache_width = kWidth[index];
  h.cache_height = kHeight[index];
  const uint32_t wa = h.cache_width * 8, ha = h.cache_height * 8;
  h.width = (width + wa - 1) / wa * wa;
  h.height = (height + ha - 1) / ha * ha;
  const uint64_t raw = uint64_t{h.width} * h.height / 64 * 4;
  if (!round_up(raw, uint64_t{tiling.pipes} * kPipeInterleaveBytes, &h.slice_bytes)) [[unlikely]] return false;
  h.bytes = h.slice_bytes * slices;
  *out = h;
  return true;
}

}  // namespace hardware::amd_r600
