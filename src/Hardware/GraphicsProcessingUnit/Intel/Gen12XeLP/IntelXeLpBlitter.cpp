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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpBlitter.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPackets.hpp"

namespace hardware::intel_xelp {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace {

constexpr uint64_t kAddressLimit = uint64_t{1} << 48;
constexpr uint32_t kYTileWidth = 128;
constexpr uint64_t kYTileBytes = 4096;
constexpr uint32_t kPitchFieldLimit = 1u << 18;
constexpr uint32_t kCoordinateLimit = 1u << 16;

bool rect_ok(const XeLpBlitRect& r) { return r.x1 < r.x2 && r.y1 < r.y2 && r.x2 < kCoordinateLimit && r.y2 < kCoordinateLimit; }

bool surface_ok(const XeLpBlitSurface& s) {
  if (s.address >= kAddressLimit) return false;
  if (s.tiling == XeLpBlitTiling::Y && (s.address % kYTileBytes) != 0) return false;
  return s.tiling == XeLpBlitTiling::Linear || s.tiling == XeLpBlitTiling::Y;
}

[[nodiscard]] MemStatus put(IntelMemCommandWriter& w, ArrayView<const uint32_t> dwords) {
  if (!w.room(dwords.size())) [[unlikely]] {
    w.fail();
    return MemStatus::NoSpace;
  }
  return w.emit(dwords) ? MemStatus::Ok : MemStatus::NoSpace;
}

}  // namespace

bool blit_color_depth(uint32_t bits_per_pixel, uint32_t* code) {
  if (code == nullptr) [[unlikely]] return false;
  switch (bits_per_pixel) {
    case 8: *code = 0; return true;
    case 16: *code = 1; return true;
    case 32: *code = 2; return true;
    case 64: *code = 3; return true;
    case 96: *code = 4; return true;
    case 128: *code = 5; return true;
    default: return false;
  }
}

bool blit_pitch_field(const XeLpBlitSurface& surface, uint32_t* field) {
  if (field == nullptr || surface.pitch == 0) [[unlikely]] return false;
  uint32_t units = 0;
  if (surface.tiling == XeLpBlitTiling::Y) {
    if (surface.pitch % kYTileWidth != 0) [[unlikely]] return false;
    units = surface.pitch / 4;
  } else {
    if (surface.pitch % 4 != 0) [[unlikely]] return false;
    units = surface.pitch;
  }
  if (units > kPitchFieldLimit) [[unlikely]] return false;
  *field = units - 1;
  return true;
}

MemStatus emit_block_copy(IntelMemCommandWriter& w, uint32_t bits_per_pixel, const XeLpBlitSurface& dst, const XeLpBlitRect& rect,
                          const XeLpBlitSurface& src, uint32_t src_x, uint32_t src_y) {
  namespace bc = pkt::xy_block_copy_blt;
  uint32_t depth = 0, dst_pitch = 0, src_pitch = 0;
  if (!blit_color_depth(bits_per_pixel, &depth) || !blit_pitch_field(dst, &dst_pitch) || !blit_pitch_field(src, &src_pitch)) [[unlikely]]
    return MemStatus::BadArgument;
  if (!rect_ok(rect) || !surface_ok(dst) || !surface_ok(src) || dst.mocs == 0 || src.mocs == 0) [[unlikely]] return MemStatus::BadArgument;
  // The source rectangle (the destination's size from src_x, src_y) stays within the 16-bit coordinates.
  if (src_x >= kCoordinateLimit - (rect.x2 - rect.x1) || src_y >= kCoordinateLimit - (rect.y2 - rect.y1)) [[unlikely]]
    return MemStatus::BadArgument;
  if (bits_per_pixel == 96 && (dst.tiling != XeLpBlitTiling::Linear || src.tiling != XeLpBlitTiling::Linear)) [[unlikely]]
    return MemStatus::BadArgument;
  uint32_t p[bc::kDwords] = {bc::kHeader};
  const bool ok = put_field(p, bc::kColorDepth, depth) && put_field(p, bc::kDestinationPitch, dst_pitch) &&
                  put_field(p, bc::kDestinationMOCS, dst.mocs) && put_field(p, bc::kDestinationTiling, static_cast<uint32_t>(dst.tiling)) &&
                  put_field(p, bc::kDestinationX1, rect.x1) && put_field(p, bc::kDestinationY1, rect.y1) &&
                  put_field(p, bc::kDestinationX2, rect.x2) && put_field(p, bc::kDestinationY2, rect.y2) &&
                  put_field(p, bc::kDestinationBaseAddress, dst.address) && put_field(p, bc::kDestinationXOffset, dst.x_offset) &&
                  put_field(p, bc::kDestinationYOffset, dst.y_offset) && put_field(p, bc::kSourceX1, src_x) &&
                  put_field(p, bc::kSourceY1, src_y) && put_field(p, bc::kSourcePitch, src_pitch) &&
                  put_field(p, bc::kSourceMOCS, src.mocs) && put_field(p, bc::kSourceTiling, static_cast<uint32_t>(src.tiling)) &&
                  put_field(p, bc::kSourceBaseAddress, src.address) && put_field(p, bc::kSourceXOffset, src.x_offset) &&
                  put_field(p, bc::kSourceYOffset, src.y_offset);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;   // a MOCS or offset beyond its field
  return put(w, ArrayView<const uint32_t>(p, bc::kDwords));
}

MemStatus emit_fast_color(IntelMemCommandWriter& w, uint32_t bits_per_pixel, const XeLpBlitSurface& dst, const XeLpBlitRect& rect,
                          const uint32_t (&color)[4]) {
  namespace fc = pkt::xy_fast_color_blt;
  uint32_t depth = 0, dst_pitch = 0;
  if (!blit_color_depth(bits_per_pixel, &depth) || !blit_pitch_field(dst, &dst_pitch)) [[unlikely]] return MemStatus::BadArgument;
  if (!rect_ok(rect) || !surface_ok(dst)) [[unlikely]] return MemStatus::BadArgument;
  if (bits_per_pixel == 96 && dst.tiling != XeLpBlitTiling::Linear) [[unlikely]] return MemStatus::BadArgument;
  uint32_t p[fc::kDwords] = {fc::kHeader};
  const bool ok = put_field(p, fc::kColorDepth, depth) && put_field(p, fc::kDestinationPitch, dst_pitch) &&
                  put_field(p, fc::kDestinationMOCS, dst.mocs) && put_field(p, fc::kDestinationTiling, static_cast<uint32_t>(dst.tiling)) &&
                  put_field(p, fc::kDestinationX1, rect.x1) && put_field(p, fc::kDestinationY1, rect.y1) &&
                  put_field(p, fc::kDestinationX2, rect.x2) && put_field(p, fc::kDestinationY2, rect.y2) &&
                  put_field(p, fc::kDestinationBaseAddress, dst.address) && put_field(p, fc::kDestinationXOffset, dst.x_offset) &&
                  put_field(p, fc::kDestinationYOffset, dst.y_offset);
  if (!ok) [[unlikely]] return MemStatus::BadArgument;
  for (uint32_t i = 0; i < 4; ++i) p[fc::kArrayDword + i] = color[i];
  return put(w, ArrayView<const uint32_t>(p, fc::kDwords));
}

}  // namespace hardware::intel_xelp
