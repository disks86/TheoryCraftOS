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

#include "Hardware/Monitor/MonitorRotation.hpp"

namespace hardware {

namespace {

// rotate_to_oriented() as an affine map of the physical pixel: ox = ox0 + ox_px * px + ox_py * py, and the same for oy.
struct Affine {
  int64_t ox0, ox_px, ox_py, oy0, oy_px, oy_py;
};

constexpr Affine affine_for(MonitorRotation r, MonitorSize physical) {
  const int64_t pw = physical.width, ph = physical.height;
  switch (r) {
    case MonitorRotation::Rotate90: return {ph - 1, 0, -1, 0, 1, 0};
    case MonitorRotation::Rotate180: return {pw - 1, -1, 0, ph - 1, 0, -1};
    case MonitorRotation::Rotate270: return {0, 0, 1, pw - 1, -1, 0};
    default: return {0, 1, 0, 0, 0, 1};
  }
}

}  // namespace

bool rotate_gather(MonitorRotation r, MonitorSize oriented, MonitorPixels area, const RotatedSource& source, ArrayView<uint32_t> out,
                   uint32_t out_pitch) {
  const MonitorSize physical = rotated_size(r, oriented);
  if (area.x > physical.width || area.width > physical.width - area.x || area.y > physical.height || area.height > physical.height - area.y) [[unlikely]]
    return false;
  if (area.width == 0 || area.height == 0) return true;
  if (out_pitch < area.width || uint64_t{area.height - 1} * out_pitch + area.width > out.size()) [[unlikely]] return false;
  if (source.columns.size() < oriented.width || source.rows.size() < oriented.height || source.pitch == 0) [[unlikely]] return false;

  // Every source pixel the area reads must be inside `source.pixels`: checked once here over the oriented rectangle the area shows, so that the
  // loops below index without a check per pixel.
  const MonitorPixels o = rotate_rect_to_physical(rotation_inverse(r), physical, area);
  int64_t column_max = 0, row_max = 0;
  for (uint32_t ox = o.x; ox < o.x + o.width; ++ox) {
    const int64_t c = source.column_base + source.columns[ox];
    if (c < 0 || c >= int64_t{source.pitch}) [[unlikely]] return false;
    column_max = c > column_max ? c : column_max;
  }
  for (uint32_t oy = o.y; oy < o.y + o.height; ++oy) {
    const int64_t row = source.row_base + source.rows[oy];
    if (row < 0) [[unlikely]] return false;
    row_max = row > row_max ? row : row_max;
  }
  if (static_cast<uint64_t>(row_max) * source.pitch + static_cast<uint64_t>(column_max) >= source.pixels.size()) [[unlikely]] return false;

  const uint32_t* const pixels = source.pixels.data();
  const uint32_t* const columns = source.columns.data();
  const uint32_t* const rows = source.rows.data();
  uint32_t* const target = out.data();
  const Affine a = affine_for(r, physical);
  // Blocks of kRotateBlock x kRotateBlock output pixels: inside one, the gather touches kRotateBlock source rows (a quarter turn) or one source
  // row backwards (a half turn), all of which stay in L1 until the block is done.
  for (uint32_t by = 0; by < area.height; by += kRotateBlock) {
    const uint32_t bh = area.height - by < kRotateBlock ? area.height - by : kRotateBlock;
    for (uint32_t bx = 0; bx < area.width; bx += kRotateBlock) {
      const uint32_t bw = area.width - bx < kRotateBlock ? area.width - bx : kRotateBlock;
      for (uint32_t y = 0; y < bh; ++y) {
        const int64_t py = int64_t{area.y} + by + y, px0 = int64_t{area.x} + bx;
        int64_t ox = a.ox0 + a.ox_px * px0 + a.ox_py * py;
        int64_t oy = a.oy0 + a.oy_px * px0 + a.oy_py * py;
        uint32_t* const line = target + uint64_t{by + y} * out_pitch + bx;
        for (uint32_t x = 0; x < bw; ++x) {
          line[x] = pixels[(source.row_base + rows[oy]) * source.pitch + source.column_base + columns[ox]];
          ox += a.ox_px;
          oy += a.oy_px;
        }
      }
    }
  }
  return true;
}

}  // namespace hardware
