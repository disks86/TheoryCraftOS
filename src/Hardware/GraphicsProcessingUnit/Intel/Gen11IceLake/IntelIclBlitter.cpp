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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclBlitter.hpp"

#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclRegisters.hpp"

namespace hardware::intel_icl {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

// Companion section 3 and 4: DW0 bits of the XY_* commands.
constexpr uint32_t kWriteAlpha = 1u << 21;
constexpr uint32_t kWriteRgb = 1u << 20;
constexpr uint32_t kSourceTiled = 1u << 15;
constexpr uint32_t kDestinationTiled = 1u << 11;
constexpr uint32_t kTextBytePacked = 1u << 16;
// Section 5.6: XY_FAST_COPY_BLT.
constexpr uint32_t kFastSourceTilingShift = 20;
constexpr uint32_t kFastDestinationTilingShift = 13;
constexpr uint32_t kFastSourceYf = 1u << 31;
constexpr uint32_t kFastDestinationYf = 1u << 30;
constexpr uint32_t kFastDepthShift = 24;

constexpr int32_t kCoordMin = -32768;
constexpr int32_t kCoordMax = 32767;

uint32_t yx(int32_t x, int32_t y) { return (static_cast<uint32_t>(y) << 16) | (static_cast<uint32_t>(x) & 0xFFFFu); }
uint32_t lo32(uint64_t v) { return static_cast<uint32_t>(v); }
uint32_t hi32(uint64_t v) { return static_cast<uint32_t>(v >> 32); }

bool tiled(BltTiling t) { return t != BltTiling::Linear; }
bool legacy(BltTiling t) { return t == BltTiling::Linear || t == BltTiling::TileX || t == BltTiling::TileY; }

// A destination rectangle: signed 16-bit, not empty (section 1).
bool dst_rect_ok(BltRect r) {
  return r.x1 >= kCoordMin && r.y1 >= kCoordMin && r.x2 <= kCoordMax && r.y2 <= kCoordMax && r.x2 > r.x1 && r.y2 > r.y1;
}
// Source coordinates may not be negative (section 1).
bool src_point_ok(BltPoint p) { return p.x >= 0 && p.y >= 0 && p.x <= kCoordMax && p.y <= kCoordMax; }

uint32_t write_mask(BltDepth depth) { return depth == BltDepth::Bpp32 ? (kWriteAlpha | kWriteRgb) : 0u; }

uint32_t br13(const Br13& br, uint32_t pitch_field) {
  return (br.solid_pattern ? 1u << 31 : 0u) | (br.clip ? 1u << 30 : 0u) | (br.mono_source_transparent ? 1u << 29 : 0u) |
         (br.mono_pattern_transparent ? 1u << 28 : 0u) | (static_cast<uint32_t>(br.depth) << 24) | (uint32_t{br.rop} << 16) |
         (pitch_field & 0xFFFFu);
}

uint32_t fast_tiling(BltTiling t) {
  switch (t) {
    case BltTiling::Linear: return 0;
    case BltTiling::TileX: return 1;
    case BltTiling::TileY:
    case BltTiling::TileYf: return 2;
    case BltTiling::Tile64: return 3;
  }
  return 0;
}

uint32_t gcd(uint32_t a, uint32_t b) {
  while (b != 0) {
    const uint32_t t = a % b;
    a = b;
    b = t;
  }
  return a;
}

// Tile geometry of the legacy tilings (11.8 / companion section 4): width in bytes and height in rows of one 4 KiB tile.
struct TileShape {
  uint32_t width;
  uint32_t height;
};
TileShape tile_shape(BltTiling t) {
  switch (t) {
    case BltTiling::TileX: return {512, 8};
    case BltTiling::TileY: return {128, 32};
    default: return {0, 0};
  }
}

// Moves the start of a region of `s` at (x, y) to an address as close to it as the alignment rules allow, so that a command's
// coordinates stay small (section 6: "the tile-relative start plus the chunk still fits"). Linear: rows in steps that keep the address
// 64-byte aligned, then whole 64-byte units of the row; tiled: whole tile rows, then whole tiles. Yf and 64 KiB surfaces are not moved.
void rebase(const BltSurface& s, uint32_t bpp, uint32_t x, uint32_t y, BltSurface* out, uint32_t* rx, uint32_t* ry) {
  *out = s;
  const uint64_t pitch = static_cast<uint64_t>(static_cast<uint32_t>(s.pitch));
  const uint64_t bytes = uint64_t{x} * bpp;
  if (s.tiling == BltTiling::Linear) {
    const uint32_t step = kBltLinearAlign / gcd(static_cast<uint32_t>(pitch % kBltLinearAlign) == 0 ? kBltLinearAlign
                                                                                                    : static_cast<uint32_t>(pitch % kBltLinearAlign),
                                                 kBltLinearAlign);
    const uint32_t keep_rows = y % step;
    const uint64_t col = bytes & ~uint64_t{kBltLinearAlign - 1};
    out->address = s.address + uint64_t{y - keep_rows} * pitch + col;
    *ry = keep_rows;
    *rx = static_cast<uint32_t>((bytes - col) / bpp);
    return;
  }
  const TileShape t = tile_shape(s.tiling);
  if (t.width == 0) {
    *rx = x;
    *ry = y;
    return;
  }
  const uint32_t keep_rows = y % t.height;
  const uint64_t tiles = bytes / t.width;
  out->address = s.address + uint64_t{y - keep_rows} * pitch + tiles * kBltTiledAlign;
  *ry = keep_rows;
  *rx = static_cast<uint32_t>((bytes - tiles * t.width) / bpp);
}

// The bytes a region's rows occupy, whole tile rows for tiled surfaces (for the overlap test).
struct Span {
  uint64_t start;
  uint64_t end;
};
Span span_of(const BltSurface& s, uint32_t y, uint32_t height) {
  uint32_t rows_unit = 1;
  if (s.tiling == BltTiling::TileX) rows_unit = 8;
  else if (s.tiling == BltTiling::TileY) rows_unit = 32;
  else if (s.tiling == BltTiling::TileYf || s.tiling == BltTiling::Tile64) rows_unit = 0;   // whole surface rows unknown: from 0
  const uint64_t pitch = static_cast<uint32_t>(s.pitch);
  if (rows_unit == 0) return {s.address, s.address + (uint64_t{y} + height + 256) * pitch};
  const uint64_t first = (uint64_t{y} / rows_unit) * rows_unit;
  const uint64_t last = ((uint64_t{y} + height + rows_unit - 1) / rows_unit) * rows_unit;
  return {s.address + first * pitch, s.address + last * pitch};
}

}  // namespace

uint32_t blt_depth_bytes(BltDepth depth) {
  switch (depth) {
    case BltDepth::Bpp8: return 1;
    case BltDepth::Rgb565:
    case BltDepth::Argb1555: return 2;
    case BltDepth::Bpp32: return 4;
  }
  return 4;
}

MemStatus IntelIclBlitter::check_surface(const BltSurface& s, bool fast) const {
  if (address_bits_ < 64 && (s.address >> address_bits_) != 0) [[unlikely]] return MemStatus::BadArgument;
  // Section 6: tiled bases 4 KiB aligned, linear 64-byte aligned; fast copy addresses 64-byte aligned (5.6).
  const uint64_t align = (tiled(s.tiling) && !fast) ? kBltTiledAlign : kBltLinearAlign;
  if ((s.address & (align - 1)) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!fast && !legacy(s.tiling)) [[unlikely]] return MemStatus::Unsupported;   // Yf and 64 KiB tiling: fast copy only
  return MemStatus::Ok;
}

MemStatus IntelIclBlitter::pitch_field(const BltSurface& s, uint32_t* out) const {
  // Section 4 and 6: bytes for linear, dwords for tiled; signed 16-bit (32768 or more refused); a multiple of 4; a tiled pitch is
  // positive and a whole number of tiles.
  if (s.pitch == 0 || (s.pitch & 3) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (!tiled(s.tiling)) {
    if (s.pitch > kBltMaxPitchField || s.pitch < -kBltMaxPitchField) [[unlikely]] return MemStatus::BadArgument;
    *out = static_cast<uint32_t>(s.pitch) & 0xFFFFu;
    return MemStatus::Ok;
  }
  if (s.pitch < 0) [[unlikely]] return MemStatus::BadArgument;
  const TileShape t = tile_shape(s.tiling);
  if (t.width != 0 && (static_cast<uint32_t>(s.pitch) % t.width) != 0) [[unlikely]] return MemStatus::BadArgument;
  const int32_t dwords = s.pitch / 4;
  if (dwords > kBltMaxPitchField) [[unlikely]] return MemStatus::BadArgument;
  *out = static_cast<uint32_t>(dwords);
  return MemStatus::Ok;
}

MemStatus IntelIclBlitter::put(IntelMemCommandWriter& w, ArrayView<uint32_t> dwords) const {
  if (!w.room(dwords.size())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  if (!w.emit(ArrayView<const uint32_t>(dwords.data(), dwords.size()))) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelIclBlitter::xy_color_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, const Br13& br, uint32_t color) const {
  if (!dst_rect_ok(rect)) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = check_surface(dst, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t pitch = 0;
  st = pitch_field(dst, &pitch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t d[blt::xy_color_blt::kLength] = {
      blt::xy_color_blt::kHeader | write_mask(br.depth) | (tiled(dst.tiling) ? kDestinationTiled : 0u) | blt::xy_color_blt::kDwordLength,
      br13(br, pitch), yx(rect.x1, rect.y1), yx(rect.x2, rect.y2), lo32(dst.address), hi32(dst.address), color};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_src_copy_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, const BltSurface& src,
                                           BltPoint src_pos, const Br13& br) const {
  if (!dst_rect_ok(rect) || !src_point_ok(src_pos)) [[unlikely]] return MemStatus::BadArgument;
  // 5.2: the ROP uses the source and no pattern: f(P, S, D) does not depend on P (ROP3 bits: P is the high nibble against the low).
  if ((br.rop >> 4) != (br.rop & 0xF)) [[unlikely]] return MemStatus::BadArgument;
  if (br.solid_pattern) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = check_surface(dst, false);
  if (st == MemStatus::Ok) st = check_surface(src, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t dpitch = 0, spitch = 0;
  st = pitch_field(dst, &dpitch);
  if (st == MemStatus::Ok) st = pitch_field(src, &spitch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t d[blt::xy_src_copy_blt::kLength] = {
      blt::xy_src_copy_blt::kHeader | write_mask(br.depth) | (tiled(src.tiling) ? kSourceTiled : 0u) |
          (tiled(dst.tiling) ? kDestinationTiled : 0u) | blt::xy_src_copy_blt::kDwordLength,
      br13(br, dpitch), yx(rect.x1, rect.y1), yx(rect.x2, rect.y2), lo32(dst.address), hi32(dst.address), yx(src_pos.x, src_pos.y),
      spitch, lo32(src.address), hi32(src.address)};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_src_copy_chroma_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, const BltSurface& src,
                                                  BltPoint src_pos, const Br13& br, ChromaRange range, uint32_t low, uint32_t high) const {
  if (!dst_rect_ok(rect) || !src_point_ok(src_pos)) [[unlikely]] return MemStatus::BadArgument;
  // 5.3: BR13 bits 29:26 reserved, so no transparency bits; the range mode is one of the five of the table.
  if (br.mono_source_transparent || br.mono_pattern_transparent || br.solid_pattern) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t mode = static_cast<uint32_t>(range);
  if (mode != 0 && mode != 1 && mode != 3 && mode != 5 && mode != 7) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = check_surface(dst, false);
  if (st == MemStatus::Ok) st = check_surface(src, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t dpitch = 0, spitch = 0;
  st = pitch_field(dst, &dpitch);
  if (st == MemStatus::Ok) st = pitch_field(src, &spitch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t d[blt::xy_src_copy_chroma_blt::kLength] = {
      blt::xy_src_copy_chroma_blt::kHeader | write_mask(br.depth) | (mode << 17) | (tiled(src.tiling) ? kSourceTiled : 0u) |
          (tiled(dst.tiling) ? kDestinationTiled : 0u) | blt::xy_src_copy_chroma_blt::kDwordLength,
      br13(br, dpitch), yx(rect.x1, rect.y1), yx(rect.x2, rect.y2), lo32(dst.address), hi32(dst.address), yx(src_pos.x, src_pos.y),
      spitch, lo32(src.address), hi32(src.address), low, high};
  return put(w, ArrayView<uint32_t>(d));
}

namespace {
bool clip_ok(BltRect c) { return c.x1 >= 0 && c.y1 >= 0 && c.x2 <= kCoordMax && c.y2 <= kCoordMax && c.x2 >= c.x1 && c.y2 >= c.y1; }
}  // namespace

MemStatus IntelIclBlitter::xy_setup_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect clip, const Br13& br, uint32_t background,
                                        uint32_t foreground, uint64_t pattern_address) const {
  if (!clip_ok(clip)) [[unlikely]] return MemStatus::BadArgument;
  // 5.4: the colour pattern 64-byte aligned (section 1: pattern bases aligned to 64/128/256 bytes for 8/16/32 bpp).
  const uint64_t pattern_align = uint64_t{64} * blt_depth_bytes(br.depth == BltDepth::Argb1555 ? BltDepth::Rgb565 : br.depth);
  if ((pattern_address & (pattern_align - 1)) != 0 || (address_bits_ < 64 && (pattern_address >> address_bits_) != 0)) [[unlikely]]
    return MemStatus::BadArgument;
  MemStatus st = check_surface(dst, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t pitch = 0;
  st = pitch_field(dst, &pitch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t d[blt::xy_setup_blt::kLength] = {
      blt::xy_setup_blt::kHeader | write_mask(br.depth) | (tiled(dst.tiling) ? kDestinationTiled : 0u) | blt::xy_setup_blt::kDwordLength,
      br13(br, pitch), yx(clip.x1, clip.y1), yx(clip.x2, clip.y2), lo32(dst.address), hi32(dst.address), background, foreground,
      lo32(pattern_address), hi32(pattern_address)};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_setup_mono_pattern_sl_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect clip, const Br13& br,
                                                        uint32_t background, uint32_t foreground, uint64_t mono_pattern) const {
  if (!clip_ok(clip)) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = check_surface(dst, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t pitch = 0;
  st = pitch_field(dst, &pitch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t d[blt::xy_setup_mono_pattern_sl_blt::kLength] = {
      blt::xy_setup_mono_pattern_sl_blt::kHeader | write_mask(br.depth) | (tiled(dst.tiling) ? kDestinationTiled : 0u) |
          blt::xy_setup_mono_pattern_sl_blt::kDwordLength,
      br13(br, pitch), yx(clip.x1, clip.y1), yx(clip.x2, clip.y2), lo32(dst.address), hi32(dst.address), background, foreground,
      lo32(mono_pattern), hi32(mono_pattern)};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_setup_clip_blt(IntelMemCommandWriter& w, BltRect clip) const {
  if (!clip_ok(clip)) [[unlikely]] return MemStatus::BadArgument;
  uint32_t d[blt::xy_setup_clip_blt::kLength] = {blt::xy_setup_clip_blt::kHeader | blt::xy_setup_clip_blt::kDwordLength,
                                                 yx(clip.x1, clip.y1), yx(clip.x2, clip.y2)};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_text_blt(IntelMemCommandWriter& w, BltRect rect, uint64_t source, bool byte_packed) const {
  if (!dst_rect_ok(rect)) [[unlikely]] return MemStatus::BadArgument;
  // 5.5 and section 1: the mono source is 64-byte (cache-line) aligned.
  if ((source & (kBltLinearAlign - 1)) != 0 || (address_bits_ < 64 && (source >> address_bits_) != 0)) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t d[blt::xy_text_blt::kLength] = {
      blt::xy_text_blt::kHeader | (byte_packed ? kTextBytePacked : 0u) | blt::xy_text_blt::kDwordLength, yx(rect.x1, rect.y1),
      yx(rect.x2, rect.y2), lo32(source), hi32(source)};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_text_immediate_blt(IntelMemCommandWriter& w, BltRect rect, ArrayView<const uint32_t> bits) const {
  if (!dst_rect_ok(rect) || bits.size() == 0) [[unlikely]] return MemStatus::BadArgument;
  // Section 1: immediate mono source data is at most 128 bytes (32 dwords); the count is made even.
  if (bits.size() > 32) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t n = static_cast<uint32_t>(bits.size());
  const uint32_t padded = (n + 1u) & ~1u;
  const uint32_t total = blt::xy_text_immediate_blt::kLength + padded;
  if (!w.room(total)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  uint32_t d[blt::xy_text_immediate_blt::kLength + 32] = {};
  d[0] = blt::xy_text_immediate_blt::kHeader | (blt::xy_text_immediate_blt::kDwordLength + padded);
  d[1] = yx(rect.x1, rect.y1);
  d[2] = yx(rect.x2, rect.y2);
  uint32_t i = blt::xy_text_immediate_blt::kLength;
  for (uint32_t b : bits) d[i++] = b;
  return put(w, ArrayView<uint32_t>(d, total));
}

MemStatus IntelIclBlitter::xy_fast_copy_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, const BltSurface& src,
                                            BltPoint src_pos, FastDepth depth) const {
  // 5.6: no clipping, so the destination rectangle is positive; positive pitches.
  if (!dst_rect_ok(rect) || rect.x1 < 0 || rect.y1 < 0 || !src_point_ok(src_pos)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t dv = static_cast<uint32_t>(depth);
  if (dv > 5 || dv == 2) [[unlikely]] return MemStatus::BadArgument;
  // 64 and 128 bpp only with 64 KiB tiling (SKL and LKF Vol 2a).
  if (dv >= 4 && dst.tiling != BltTiling::Tile64 && src.tiling != BltTiling::Tile64) [[unlikely]] return MemStatus::Unsupported;
  MemStatus st = check_surface(dst, true);
  if (st == MemStatus::Ok) st = check_surface(src, true);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (dst.pitch <= 0 || src.pitch <= 0) [[unlikely]] return MemStatus::BadArgument;
  // Pitch: linear in bytes, a multiple of 16 for linear-to-linear and of 64 when a side is tiled; tiled in dwords.
  const bool any_tiled = tiled(dst.tiling) || tiled(src.tiling);
  const int32_t linear_multiple = any_tiled ? 64 : 16;
  uint32_t pitch_fields[2] = {};
  const BltSurface* sides[2] = {&dst, &src};
  for (uint32_t i = 0; i < 2; ++i) {
    const BltSurface& s = *sides[i];
    if (!tiled(s.tiling)) {
      if ((s.pitch % linear_multiple) != 0 || s.pitch > kBltMaxPitchField) [[unlikely]] return MemStatus::BadArgument;
      pitch_fields[i] = static_cast<uint32_t>(s.pitch);
    } else {
      const TileShape t = tile_shape(s.tiling);
      if ((s.pitch & 3) != 0 || (s.pitch % 64) != 0 || (t.width != 0 && (s.pitch % static_cast<int32_t>(t.width)) != 0)) [[unlikely]]
        return MemStatus::BadArgument;
      if (s.pitch / 4 > kBltMaxPitchField) [[unlikely]] return MemStatus::BadArgument;
      pitch_fields[i] = static_cast<uint32_t>(s.pitch / 4);
    }
  }
  // The first pixel of each row on a 16-byte boundary.
  const uint32_t bpp = dv == 0 ? 1u : dv == 1 ? 2u : dv == 3 ? 4u : dv == 4 ? 8u : 16u;
  if (((static_cast<uint32_t>(rect.x1) * bpp) & 15u) != 0 || ((static_cast<uint32_t>(src_pos.x) * bpp) & 15u) != 0) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t d[blt::xy_fast_copy_blt::kLength] = {
      blt::xy_fast_copy_blt::kHeader | (fast_tiling(src.tiling) << kFastSourceTilingShift) |
          (fast_tiling(dst.tiling) << kFastDestinationTilingShift) | blt::xy_fast_copy_blt::kDwordLength,
      (src.tiling == BltTiling::TileYf ? kFastSourceYf : 0u) | (dst.tiling == BltTiling::TileYf ? kFastDestinationYf : 0u) |
          (dv << kFastDepthShift) | pitch_fields[0],
      yx(rect.x1, rect.y1), yx(rect.x2, rect.y2), lo32(dst.address), hi32(dst.address), yx(src_pos.x, src_pos.y), pitch_fields[1],
      lo32(src.address), hi32(src.address)};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_full_mono_pattern_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, const BltSurface& src,
                                                    BltPoint src_pos, const Br13& br, BltPoint seed, uint32_t pattern_background,
                                                    uint32_t pattern_foreground, uint64_t pattern) const {
  if (!dst_rect_ok(rect) || !src_point_ok(src_pos)) [[unlikely]] return MemStatus::BadArgument;
  if (seed.x < 0 || seed.x > 7 || seed.y < 0 || seed.y > 7) [[unlikely]] return MemStatus::BadArgument;
  // 5.7: DW1 bit 29 is not a field of this command (the transparency mode is bits 28:27; Br13::mono_pattern_transparent sets bit 28).
  if (br.mono_source_transparent) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = check_surface(dst, false);
  if (st == MemStatus::Ok) st = check_surface(src, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t dpitch = 0, spitch = 0;
  st = pitch_field(dst, &dpitch);
  if (st == MemStatus::Ok) st = pitch_field(src, &spitch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t d[blt::xy_full_mono_pattern_blt::kLength] = {
      blt::xy_full_mono_pattern_blt::kHeader | write_mask(br.depth) | (tiled(src.tiling) ? kSourceTiled : 0u) |
          (static_cast<uint32_t>(seed.x) << 12) | (tiled(dst.tiling) ? kDestinationTiled : 0u) | (static_cast<uint32_t>(seed.y) << 8) |
          blt::xy_full_mono_pattern_blt::kDwordLength,
      br13(br, dpitch), yx(rect.x1, rect.y1), yx(rect.x2, rect.y2), lo32(dst.address), hi32(dst.address),
      spitch,   // 5.7: the source pitch comes before the source coordinates here
      yx(src_pos.x, src_pos.y), lo32(src.address), hi32(src.address), pattern_background, pattern_foreground, lo32(pattern),
      hi32(pattern)};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_mono_pat_fixed_blt(IntelMemCommandWriter& w, const BltSurface& dst, BltRect rect, const Br13& br,
                                                 FixedPattern pattern, BltPoint seed, uint32_t pattern_background,
                                                 uint32_t pattern_foreground) const {
  if (!dst_rect_ok(rect)) [[unlikely]] return MemStatus::BadArgument;
  if (seed.x < 0 || seed.x > 7 || seed.y < 0 || seed.y > 7) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t p = static_cast<uint32_t>(pattern);
  if (p == 6 || p == 7 || p > 11) [[unlikely]] return MemStatus::BadArgument;   // reserved values
  // 5.8: DW1 has no bit 31 or 29 here.
  if (br.solid_pattern || br.mono_source_transparent) [[unlikely]] return MemStatus::BadArgument;
  MemStatus st = check_surface(dst, false);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t pitch = 0;
  st = pitch_field(dst, &pitch);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  uint32_t d[blt::xy_mono_pat_fixed_blt::kLength] = {
      blt::xy_mono_pat_fixed_blt::kHeader | write_mask(br.depth) | (p << 15) | (static_cast<uint32_t>(seed.x) << 12) |
          (tiled(dst.tiling) ? kDestinationTiled : 0u) | (static_cast<uint32_t>(seed.y) << 8) | blt::xy_mono_pat_fixed_blt::kDwordLength,
      br13(br, pitch), yx(rect.x1, rect.y1), yx(rect.x2, rect.y2), lo32(dst.address), hi32(dst.address), pattern_background,
      pattern_foreground};
  return put(w, ArrayView<uint32_t>(d));
}

MemStatus IntelIclBlitter::xy_command(IntelMemCommandWriter& w, uint32_t opcode, uint32_t dw0_flags, ArrayView<const uint32_t> body) const {
  const blt::BltInfo* info = nullptr;
  for (const blt::BltInfo& c : blt::kCommands)
    if (c.opcode == opcode) info = &c;
  if (info == nullptr) [[unlikely]] return MemStatus::BadArgument;
  if ((dw0_flags & ~0x003FFF00u) != 0) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t fixed_body = info->length - 1u;
  if (body.size() < fixed_body || (!info->immediate && body.size() != fixed_body)) [[unlikely]] return MemStatus::BadArgument;
  const uint64_t n = body.size() - fixed_body;
  // XY_TEXT_IMMEDIATE_BLT: an odd immediate count hangs the engine (section 3).
  if (opcode == blt::xy_text_immediate_blt::kOpcode && (n & 1u) != 0) [[unlikely]] return MemStatus::BadArgument;
  if (info->dword_length + n > 0xFFu) [[unlikely]] return MemStatus::BadArgument;
  if (!w.room(body.size() + 1u)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const uint32_t header = (blt::kClient << 29) | blt::kOpcodeField.place(opcode) | dw0_flags | static_cast<uint32_t>(info->dword_length + n);
  if (!w.emit(header) || !w.emit(body)) [[unlikely]] return MemStatus::NoSpace;
  return MemStatus::Ok;
}

MemStatus IntelIclBlitter::flush(IntelMemCommandWriter& w, bool store, uint64_t address, uint32_t value) const {
  if (!store) return commands_.flush_dw(w, 0);
  return commands_.flush_dw(w, 0, intel_mem::PostSync::Dword, address, value, true);
}

MemStatus IntelIclBlitter::fast_chunk(IntelMemCommandWriter& w, const BltCopy& r, uint32_t x, uint32_t y, uint32_t cw, uint32_t ch,
                                      FastDepth depth, BltPlan* plan) {
  BltSurface d, s;
  uint32_t dx = 0, dy = 0, sx = 0, sy = 0;
  rebase(r.dst, r.bytes_per_pixel, r.dst_x + x, r.dst_y + y, &d, &dx, &dy);
  rebase(r.src, r.bytes_per_pixel, r.src_x + x, r.src_y + y, &s, &sx, &sy);
  if (dx + cw > static_cast<uint32_t>(kCoordMax) || dy + ch > static_cast<uint32_t>(kCoordMax) || sx > static_cast<uint32_t>(kCoordMax) ||
      sy > static_cast<uint32_t>(kCoordMax)) [[unlikely]]
    return MemStatus::BadArgument;
  // 5.6: the tiling must not change between fast copies without a flush, and two fast copies writing the same destination need one.
  const bool need_flush = have_fast_ && (last_src_tiling_ != r.src.tiling || last_dst_tiling_ != r.dst.tiling || last_fast_dst_ == r.dst.address);
  const uint32_t needed = (need_flush ? intel_mem::IntelMemCommands::flush_dw_dwords(1100, intel_mem::PostSync::None) : 0u) +
                          blt::xy_fast_copy_blt::kLength;
  if (!w.room(needed)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  const BltRect rect{static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dx + cw), static_cast<int32_t>(dy + ch)};
  const BltPoint sp{static_cast<int32_t>(sx), static_cast<int32_t>(sy)};
  // Check the command before the flush so that a refused chunk writes nothing.
  uint32_t scratch[blt::xy_fast_copy_blt::kLength] = {};
  IntelMemCommandWriter probe{ArrayView<uint32_t>(scratch)};
  MemStatus st = xy_fast_copy_blt(probe, d, rect, s, sp, depth);
  if (st != MemStatus::Ok) [[unlikely]] return st;
  if (need_flush) {
    st = flush(w);
    if (st != MemStatus::Ok) [[unlikely]] return st;
    if (plan) ++plan->flushes;
  }
  if (!w.emit(ArrayView<const uint32_t>(scratch))) [[unlikely]] return MemStatus::NoSpace;
  have_fast_ = true;
  last_src_tiling_ = r.src.tiling;
  last_dst_tiling_ = r.dst.tiling;
  last_fast_dst_ = r.dst.address;
  if (plan) ++plan->fast_copies;
  return MemStatus::Ok;
}

MemStatus IntelIclBlitter::src_chunk(IntelMemCommandWriter& w, const BltCopy& r, uint32_t x, uint32_t y, uint32_t cw, uint32_t ch,
                                     uint32_t scale, BltDepth depth, BltPlan* plan) const {
  // Coordinates in command pixels (scale command pixels per copy pixel for 8 and 16 bytes per pixel).
  const uint32_t cmd_bpp = blt_depth_bytes(depth);
  BltSurface d, s;
  uint32_t dx = 0, dy = 0, sx = 0, sy = 0;
  rebase(r.dst, cmd_bpp, (r.dst_x + x) * scale, r.dst_y + y, &d, &dx, &dy);
  rebase(r.src, cmd_bpp, (r.src_x + x) * scale, r.src_y + y, &s, &sx, &sy);
  const uint32_t w_cmd = cw * scale;
  if (dx + w_cmd > static_cast<uint32_t>(kCoordMax) || dy + ch > static_cast<uint32_t>(kCoordMax) || sx > static_cast<uint32_t>(kCoordMax) ||
      sy > static_cast<uint32_t>(kCoordMax)) [[unlikely]]
    return MemStatus::BadArgument;
  Br13 br;
  br.depth = depth;
  br.rop = 0xCC;
  const BltRect rect{static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dx + w_cmd), static_cast<int32_t>(dy + ch)};
  const MemStatus st = xy_src_copy_blt(w, d, rect, s, BltPoint{static_cast<int32_t>(sx), static_cast<int32_t>(sy)}, br);
  if (st == MemStatus::Ok && plan) ++plan->src_copies;
  return st;
}

namespace {

// Section 2: before an XY_* blit with a tiled operand, MI_FLUSH_DW, MI_LOAD_REGISTER_IMM of BCS_SWCTRL, MI_FLUSH_DW (the engine idle
// while bits 0-1 change; the register is reprogrammed before every such blit since it lives in the power context).
MemStatus program_swctrl(const intel_mem::IntelMemCommands& commands, IntelMemCommandWriter& w, bool src_y, bool dst_y, BltPlan* plan) {
  const uint32_t flush = intel_mem::IntelMemCommands::flush_dw_dwords(1100, intel_mem::PostSync::None);
  if (!w.room(2u * flush + 3u)) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  MemStatus st = commands.flush_dw(w, 0);
  if (st == MemStatus::Ok) st = commands.load_register_imm(w, reg::kBcsSwctrl, bcs_swctrl_tile_y(src_y, dst_y));
  if (st == MemStatus::Ok) st = commands.flush_dw(w, 0);
  if (st == MemStatus::Ok && plan) {
    plan->flushes += 2;
    plan->swctrl_written = true;
  }
  return st;
}

}  // namespace

MemStatus IntelIclBlitter::copy(IntelMemCommandWriter& w, const BltCopy& r, BltPlan* plan) {
  const uint32_t bpp = r.bytes_per_pixel;
  if ((bpp != 1 && bpp != 2 && bpp != 4 && bpp != 8 && bpp != 16) || r.width == 0 || r.height == 0) [[unlikely]] return MemStatus::BadArgument;
  if (r.height > kBltMaxHeight || r.dst.pitch <= 0 || r.src.pitch <= 0) [[unlikely]] return MemStatus::BadArgument;
  // Every coordinate and extent must be representable: the overall regions inside 2^32 and the rows inside the pitch.
  if (r.width > UINT32_MAX / 16u || r.dst_x > UINT32_MAX - r.width || r.src_x > UINT32_MAX - r.width || r.dst_y > UINT32_MAX - r.height ||
      r.src_y > UINT32_MAX - r.height) [[unlikely]]
    return MemStatus::BadArgument;
  if (uint64_t{r.width} * bpp > kBltMaxScanlineBytes) [[unlikely]] return MemStatus::BadArgument;
  if ((uint64_t{r.dst_x} + r.width) * bpp > static_cast<uint32_t>(r.dst.pitch) ||
      (uint64_t{r.src_x} + r.width) * bpp > static_cast<uint32_t>(r.src.pitch)) [[unlikely]]
    return MemStatus::BadArgument;

  const Span ds = span_of(r.dst, r.dst_y, r.height);
  const Span ss = span_of(r.src, r.src_y, r.height);
  const bool overlap = ds.start < ss.end && ss.start < ds.end;
  const bool same_surface = r.dst.address == r.src.address && r.dst.pitch == r.src.pitch && r.dst.tiling == r.src.tiling;
  // XY_* copies handle overlap only through equal base addresses (section 1 "Overlap"); overlapping memory reached through two bases
  // cannot be copied correctly.
  if (overlap && !same_surface) [[unlikely]] return MemStatus::BadArgument;

  // Fast copy (5.6).
  const bool fast_tilings = r.dst.tiling != BltTiling::TileX && r.src.tiling != BltTiling::TileX;
  const bool big_pixels = bpp >= 8;
  const bool tile64_side = r.dst.tiling == BltTiling::Tile64 || r.src.tiling == BltTiling::Tile64;
  const bool fast_depth_ok = !big_pixels || tile64_side;
  const bool any_tiled = tiled(r.dst.tiling) || tiled(r.src.tiling);
  const int32_t lin_mult = any_tiled ? 64 : 16;
  auto pitch_fast = [&](const BltSurface& s) { return tiled(s.tiling) ? (s.pitch % 64) == 0 : (s.pitch % lin_mult) == 0; };
  const bool aligned = (r.dst.address & (kBltLinearAlign - 1)) == 0 && (r.src.address & (kBltLinearAlign - 1)) == 0 &&
                       ((uint64_t{r.dst_x} * bpp) & 15u) == 0 && ((uint64_t{r.src_x} * bpp) & 15u) == 0 && pitch_fast(r.dst) &&
                       pitch_fast(r.src);
  const bool fast_rules = fast_tilings && fast_depth_ok && aligned && !overlap;
  const bool needs_fast = !legacy(r.dst.tiling) || !legacy(r.src.tiling);   // Yf / 64 KiB: only fast copy can reach them
  const FastDepth fd = bpp == 1 ? FastDepth::Bpp8 : bpp == 2 ? FastDepth::Bpp16 : bpp == 4 ? FastDepth::Bpp32 : bpp == 8 ? FastDepth::Bpp64
                                                                                                                         : FastDepth::Bpp128;
  if (fast_rules) {
    // Wa_1209644611 applies to the height of each command. Legacy tilings: XY_SRC_COPY_BLT for those; Yf/64 KiB: split h - 1 + 1.
    if (!wa_1209644611_applies(r.height > kBltChunk ? r.height % kBltChunk : r.height) || needs_fast) {
      for (uint32_t y = 0; y < r.height; y += kBltChunk) {
        uint32_t ch = r.height - y < kBltChunk ? r.height - y : kBltChunk;
        for (uint32_t x = 0; x < r.width; x += kBltChunk) {
          const uint32_t cw = r.width - x < kBltChunk ? r.width - x : kBltChunk;
          if (wa_1209644611_applies(ch)) {
            MemStatus st = fast_chunk(w, r, x, y, cw, ch - 1, fd, plan);
            if (st == MemStatus::Ok) st = fast_chunk(w, r, x, y + ch - 1, cw, 1, fd, plan);
            if (st != MemStatus::Ok) [[unlikely]] return st;
          } else {
            const MemStatus st = fast_chunk(w, r, x, y, cw, ch, fd, plan);
            if (st != MemStatus::Ok) [[unlikely]] return st;
          }
        }
      }
      return MemStatus::Ok;
    }
  }
  if (needs_fast) [[unlikely]] return MemStatus::Unsupported;

  // XY_SRC_COPY_BLT (5.2): 1, 2 or 4 bytes per pixel directly, 8 and 16 as 2 or 4 32-bpp pixels.
  const uint32_t scale = bpp > 4 ? bpp / 4 : 1;
  const BltDepth depth = bpp == 1 ? BltDepth::Bpp8 : bpp == 2 ? BltDepth::Rgb565 : BltDepth::Bpp32;
  if (overlap) {
    // An overlapping copy within one surface must be one command: the engine picks the walk direction from the base addresses, and
    // neither chunks nor a moved base keep that.
    if (uint64_t{r.width} * scale > kBltChunk || r.height > kBltChunk || (uint64_t{r.dst_x} + r.width) * scale > kCoordMax ||
        (uint64_t{r.src_x} + r.width) * scale > kCoordMax || uint64_t{r.dst_y} + r.height > kCoordMax ||
        uint64_t{r.src_y} + r.height > kCoordMax) [[unlikely]]
      return MemStatus::Unsupported;
  }
  if (any_tiled) {
    const MemStatus st = program_swctrl(commands_, w, r.src.tiling == BltTiling::TileY, r.dst.tiling == BltTiling::TileY, plan);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  if (overlap) {
    Br13 br;
    br.depth = depth;
    const BltRect rect{static_cast<int32_t>(r.dst_x * scale), static_cast<int32_t>(r.dst_y),
                       static_cast<int32_t>((r.dst_x + r.width) * scale), static_cast<int32_t>(r.dst_y + r.height)};
    const MemStatus st = xy_src_copy_blt(w, r.dst, rect, r.src, BltPoint{static_cast<int32_t>(r.src_x * scale), static_cast<int32_t>(r.src_y)}, br);
    if (st == MemStatus::Ok && plan) ++plan->src_copies;
    return st;
  }
  const uint32_t chunk_w = kBltChunk / scale;
  for (uint32_t y = 0; y < r.height; y += kBltChunk) {
    const uint32_t ch = r.height - y < kBltChunk ? r.height - y : kBltChunk;
    for (uint32_t x = 0; x < r.width; x += chunk_w) {
      const uint32_t cw = r.width - x < chunk_w ? r.width - x : chunk_w;
      const MemStatus st = src_chunk(w, r, x, y, cw, ch, scale, depth, plan);
      if (st != MemStatus::Ok) [[unlikely]] return st;
    }
  }
  return MemStatus::Ok;
}

MemStatus IntelIclBlitter::fill(IntelMemCommandWriter& w, const BltFill& r, BltPlan* plan) {
  const uint32_t bpp = r.bytes_per_pixel;
  if ((bpp != 1 && bpp != 2 && bpp != 4) || r.width == 0 || r.height == 0 || r.dst.pitch <= 0) [[unlikely]] return MemStatus::BadArgument;
  if (r.height > kBltMaxHeight || r.width > kBltMaxScanlineBytes || r.x > UINT32_MAX - r.width || r.y > UINT32_MAX - r.height) [[unlikely]]
    return MemStatus::BadArgument;
  if ((uint64_t{r.x} + r.width) * bpp > static_cast<uint32_t>(r.dst.pitch)) [[unlikely]] return MemStatus::BadArgument;
  if (!legacy(r.dst.tiling)) [[unlikely]] return MemStatus::Unsupported;
  // A colour wider than the depth is a caller error rather than something to truncate silently.
  if (bpp < 4 && (r.color >> (bpp * 8)) != 0) [[unlikely]] return MemStatus::BadArgument;
  const BltDepth depth = bpp == 1 ? BltDepth::Bpp8 : bpp == 2 ? BltDepth::Rgb565 : BltDepth::Bpp32;
  if (tiled(r.dst.tiling)) {
    const MemStatus st = program_swctrl(commands_, w, false, r.dst.tiling == BltTiling::TileY, plan);
    if (st != MemStatus::Ok) [[unlikely]] return st;
  }
  Br13 br;
  br.depth = depth;
  br.rop = 0xF0;   // pattern (colour) copy
  for (uint32_t y = 0; y < r.height; y += kBltChunk) {
    const uint32_t ch = r.height - y < kBltChunk ? r.height - y : kBltChunk;
    for (uint32_t x = 0; x < r.width; x += kBltChunk) {
      const uint32_t cw = r.width - x < kBltChunk ? r.width - x : kBltChunk;
      BltSurface d;
      uint32_t dx = 0, dy = 0;
      rebase(r.dst, bpp, r.x + x, r.y + y, &d, &dx, &dy);
      const BltRect rect{static_cast<int32_t>(dx), static_cast<int32_t>(dy), static_cast<int32_t>(dx + cw), static_cast<int32_t>(dy + ch)};
      const MemStatus st = xy_color_blt(w, d, rect, br, r.color);
      if (st != MemStatus::Ok) [[unlikely]] return st;
      if (plan) ++plan->color_fills;
    }
  }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_icl
