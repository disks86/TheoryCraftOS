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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Blt.hpp"

namespace hardware::intel_gen4 {

namespace {

struct Units {
  uint32_t unit_bytes = 0;   // 1, 2 or 4
  uint32_t scale = 0;        // units per pixel
  uint32_t depth = 0;        // the colour depth field
};

bool units_of(uint32_t bytes_per_pixel, Units* u) {
  switch (bytes_per_pixel) {
    case 1: *u = {1, 1, 0}; return true;
    case 2: *u = {2, 1, 1}; return true;
    case 4: *u = {4, 1, 3}; return true;
    case 6: *u = {2, 3, 1}; return true;
    case 8: *u = {4, 2, 3}; return true;
    case 12: *u = {4, 3, 3}; return true;
    case 16: *u = {4, 4, 3}; return true;
    default: return false;
  }
}

// The rules a surface must meet before any command is built.
MemStatus check_surface(const BltSurface& s, Units* u) {
  if (!units_of(s.bytes_per_pixel, u)) [[unlikely]] return MemStatus::Unsupported;
  if (s.tiling == Tiling::Y) [[unlikely]] return MemStatus::Unsupported;
  if (s.pitch == 0) [[unlikely]] return MemStatus::BadArgument;
  if (s.tiling == Tiling::Linear) {
    if (s.pitch % 4 != 0 || s.address % s.bytes_per_pixel != 0) [[unlikely]] return MemStatus::Unsupported;
    if (s.pitch >= kBltCoordinateLimit) [[unlikely]] return MemStatus::Unsupported;   // the signed 16-bit pitch field
  } else {
    if (s.pitch % 512 != 0 || (s.address & 0xFFFu) != 0) [[unlikely]] return MemStatus::Unsupported;
    if (s.pitch / 4 >= kBltCoordinateLimit) [[unlikely]] return MemStatus::Unsupported;
  }
  return MemStatus::Ok;
}

// A chunk origin (in units) rebased: the base address of the row (linear) or tile (X) that holds it, and the coordinates left inside.
bool rebase(const BltSurface& s, const Units& u, uint64_t ux, uint64_t uy, uint64_t* address, uint32_t* rx, uint32_t* ry) {
  uint64_t base = s.address;
  if (s.tiling == Tiling::Linear) {
    // Only whole chunk windows move into the base address, so a surface that needs no chunking is addressed as given.
    const uint64_t window_x = ux / kBltChunk * kBltChunk, window_y = uy / kBltChunk * kBltChunk;
    base += window_y * s.pitch + window_x * u.unit_bytes;
    *rx = static_cast<uint32_t>(ux - window_x);
    *ry = static_cast<uint32_t>(uy - window_y);
  } else {
    const uint64_t tile_units = 512 / u.unit_bytes;
    const uint64_t tile_col = ux / tile_units, tile_row = uy / 8;
    base += tile_row * 8 * s.pitch + tile_col * 4096;
    *rx = static_cast<uint32_t>(ux - tile_col * tile_units);
    *ry = static_cast<uint32_t>(uy - tile_row * 8);
  }
  if (base >= (uint64_t{1} << 32)) [[unlikely]] return false;
  *address = base;
  return true;
}

uint32_t chunks(uint64_t units_wide, uint64_t height) {
  const uint64_t n = ((units_wide + kBltChunk - 1) / kBltChunk) * ((height + kBltChunk - 1) / kBltChunk);
  return n > 0xFFFFu ? 0 : static_cast<uint32_t>(n);
}

uint32_t byte_mask(const Units& u, bool alpha_only) { return u.depth != 3 ? 0u : (alpha_only ? 2u : 3u); }

uint32_t pitch_field(const BltSurface& s) { return s.tiling == Tiling::Linear ? s.pitch : s.pitch / 4; }

MemStatus fill_impl(GenIndex gen, const BltSurface& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color,
                    bool alpha_only, IntelMemCommandWriter& w) {
  Units u;
  const MemStatus checked = check_surface(dst, &u);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  if (u.scale != 1) [[unlikely]] return MemStatus::Unsupported;   // a fill colour cannot be split into units
  if (alpha_only && dst.bytes_per_pixel != 4) [[unlikely]] return MemStatus::BadArgument;
  if (u.depth == 0 && color > 0xFFu) [[unlikely]] return MemStatus::BadArgument;
  if (u.depth == 1 && color > 0xFFFFu) [[unlikely]] return MemStatus::BadArgument;
  if (width == 0 || height == 0) return MemStatus::Ok;
  const uint64_t ux0 = x, uy0 = y, uw = width, uh = height;
  if (ux0 + uw > (uint64_t{1} << 32) || uy0 + uh > (uint64_t{1} << 32)) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t n = chunks(uw, uh);
  if (n == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t per = cmd::XyColorBlt::kDwords[gen_slot(gen)];
  if (!w.room(uint64_t{n} * per)) [[unlikely]] return MemStatus::NoSpace;
  // Build everything first: a chunk whose address does not fit leaves the writer untouched.
  uint64_t addresses_ok = 1;
  for (uint64_t cy = 0; cy < uh; cy += kBltChunk)
    for (uint64_t cx = 0; cx < uw; cx += kBltChunk) {
      uint64_t a;
      uint32_t rx, ry;
      addresses_ok &= rebase(dst, u, ux0 + cx, uy0 + cy, &a, &rx, &ry) ? 1u : 0u;
    }
  if (addresses_ok == 0) [[unlikely]] return MemStatus::BadArgument;
  for (uint64_t cy = 0; cy < uh; cy += kBltChunk)
    for (uint64_t cx = 0; cx < uw; cx += kBltChunk) {
      const uint32_t cw = static_cast<uint32_t>(uw - cx < kBltChunk ? uw - cx : kBltChunk);
      const uint32_t ch = static_cast<uint32_t>(uh - cy < kBltChunk ? uh - cy : kBltChunk);
      uint64_t a = 0;
      uint32_t rx = 0, ry = 0;
      (void)rebase(dst, u, ux0 + cx, uy0 + cy, &a, &rx, &ry);
      uint32_t cmd[6] = {};
      Packer p(ArrayView<uint32_t>(cmd, per), gen);
      p.raw(0, cmd::XyColorBlt::kHeader[gen_slot(gen)])
          .flag(cmd::XyColorBlt::kTilingEnable, dst.tiling != Tiling::Linear)
          .set(cmd::XyColorBlt::kN32bppByteMask, byte_mask(u, alpha_only))
          .set(cmd::XyColorBlt::kDestinationPitch, pitch_field(dst))
          .set(cmd::XyColorBlt::kRasterOperation, kRopFill)
          .set(cmd::XyColorBlt::kColorDepth, u.depth)
          .set(cmd::XyColorBlt::kDestinationX1Coordinate, rx)
          .set(cmd::XyColorBlt::kDestinationY1Coordinate, ry)
          .set(cmd::XyColorBlt::kDestinationX2Coordinate, rx + cw)
          .set(cmd::XyColorBlt::kDestinationY2Coordinate, ry + ch)
          .address(cmd::XyColorBlt::kDestinationBaseAddress, a)
          .set(cmd::XyColorBlt::kSolidPatternColor, color);
      if (!p.ok() || !w.emit(ArrayView<const uint32_t>(cmd, per))) [[unlikely]] return MemStatus::BadArgument;
    }
  return MemStatus::Ok;
}

}  // namespace

uint32_t blt_fill_dwords(GenIndex gen, const BltSurface& dst, uint32_t, uint32_t, uint32_t width, uint32_t height) {
  Units u;
  if (check_surface(dst, &u) != MemStatus::Ok || u.scale != 1) return 0;
  return chunks(width, height) * cmd::XyColorBlt::kDwords[gen_slot(gen)];
}

uint32_t blt_copy_dwords(GenIndex gen, const BltSurface& dst, const BltSurface& src, uint32_t width, uint32_t height) {
  Units u, v;
  if (check_surface(dst, &u) != MemStatus::Ok || check_surface(src, &v) != MemStatus::Ok) return 0;
  if (dst.bytes_per_pixel != src.bytes_per_pixel) return 0;
  return chunks(uint64_t{width} * u.scale, height) * cmd::XySrcCopyBlt::kDwords[gen_slot(gen)];
}

MemStatus blt_fill(GenIndex gen, const BltSurface& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height, uint32_t color,
                   IntelMemCommandWriter& w) {
  return fill_impl(gen, dst, x, y, width, height, color, false, w);
}

MemStatus blt_alpha_fixup(GenIndex gen, const BltSurface& dst, uint32_t x, uint32_t y, uint32_t width, uint32_t height,
                          IntelMemCommandWriter& w) {
  return fill_impl(gen, dst, x, y, width, height, 0xFFFFFFFFu, true, w);
}

MemStatus blt_copy(GenIndex gen, const BltSurface& dst, uint32_t dx, uint32_t dy, const BltSurface& src, uint32_t sx, uint32_t sy,
                   uint32_t width, uint32_t height, IntelMemCommandWriter& w) {
  Units u, v;
  MemStatus checked = check_surface(dst, &u);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  checked = check_surface(src, &v);
  if (checked != MemStatus::Ok) [[unlikely]] return checked;
  if (dst.bytes_per_pixel != src.bytes_per_pixel) [[unlikely]] return MemStatus::BadArgument;
  if (width == 0 || height == 0) return MemStatus::Ok;
  const uint64_t uw = uint64_t{width} * u.scale, uh = height;
  const uint64_t udx = uint64_t{dx} * u.scale, usx = uint64_t{sx} * u.scale;
  const uint64_t limit = uint64_t{1} << 32;
  if (dx + uint64_t{width} > limit || sx + uint64_t{width} > limit || dy + uh > limit || sy + uh > limit) [[unlikely]]
    return MemStatus::BadArgument;
  const uint32_t n = chunks(uw, uh);
  if (n == 0) [[unlikely]] return MemStatus::BadArgument;
  const uint32_t per = cmd::XySrcCopyBlt::kDwords[gen_slot(gen)];
  if (!w.room(uint64_t{n} * per)) [[unlikely]] return MemStatus::NoSpace;
  bool fits = true;
  for (uint64_t cy = 0; cy < uh; cy += kBltChunk)
    for (uint64_t cx = 0; cx < uw; cx += kBltChunk) {
      uint64_t a;
      uint32_t rx, ry;
      fits &= rebase(dst, u, udx + cx, dy + cy, &a, &rx, &ry);
      fits &= rebase(src, v, usx + cx, sy + cy, &a, &rx, &ry);
    }
  if (!fits) [[unlikely]] return MemStatus::BadArgument;
  for (uint64_t cy = 0; cy < uh; cy += kBltChunk)
    for (uint64_t cx = 0; cx < uw; cx += kBltChunk) {
      const uint32_t cw = static_cast<uint32_t>(uw - cx < kBltChunk ? uw - cx : kBltChunk);
      const uint32_t ch = static_cast<uint32_t>(uh - cy < kBltChunk ? uh - cy : kBltChunk);
      uint64_t da = 0, sa = 0;
      uint32_t drx = 0, dry = 0, srx = 0, sry = 0;
      (void)rebase(dst, u, udx + cx, dy + cy, &da, &drx, &dry);
      (void)rebase(src, v, usx + cx, sy + cy, &sa, &srx, &sry);
      uint32_t cmd[8] = {};
      Packer p(ArrayView<uint32_t>(cmd, per), gen);
      p.raw(0, cmd::XySrcCopyBlt::kHeader[gen_slot(gen)])
          .flag(cmd::XySrcCopyBlt::kDestinationTilingEnable, dst.tiling != Tiling::Linear)
          .flag(cmd::XySrcCopyBlt::kSourceTilingEnable, src.tiling != Tiling::Linear)
          .set(cmd::XySrcCopyBlt::kN32bppByteMask, byte_mask(u, false))
          .set(cmd::XySrcCopyBlt::kDestinationPitch, pitch_field(dst))
          .set(cmd::XySrcCopyBlt::kRasterOperation, kRopCopy)
          .set(cmd::XySrcCopyBlt::kColorDepth, u.depth)
          .set(cmd::XySrcCopyBlt::kDestinationX1Coordinate, drx)
          .set(cmd::XySrcCopyBlt::kDestinationY1Coordinate, dry)
          .set(cmd::XySrcCopyBlt::kDestinationX2Coordinate, drx + cw)
          .set(cmd::XySrcCopyBlt::kDestinationY2Coordinate, dry + ch)
          .address(cmd::XySrcCopyBlt::kDestinationBaseAddress, da)
          .set(cmd::XySrcCopyBlt::kSourceX1Coordinate, srx)
          .set(cmd::XySrcCopyBlt::kSourceY1Coordinate, sry)
          .set(cmd::XySrcCopyBlt::kSourcePitch, pitch_field(src))
          .address(cmd::XySrcCopyBlt::kSourceBaseAddress, sa);
      if (!p.ok() || !w.emit(ArrayView<const uint32_t>(cmd, per))) [[unlikely]] return MemStatus::BadArgument;
    }
  return MemStatus::Ok;
}

}  // namespace hardware::intel_gen4
