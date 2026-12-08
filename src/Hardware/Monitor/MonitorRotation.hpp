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

// A monitor that stands turned: its pixels (the "physical" picture, the way the monitor scans them out) are not the way up the user sees them.
// The desktop is drawn upright (the "oriented" picture: the monitor's rectangle on the desktop) and turned onto the monitor's pixels when it is
// shown; a point on the monitor's pixels (a touchscreen on it, an absolute tablet over the surface) is turned back.
//
// MonitorRotation says how far the monitor is turned clockwise from its natural position: Rotate90 is a monitor whose top edge is now on the
// right (Linux's DRM_MODE_PANEL_ORIENTATION_RIGHT_UP, which DRM shows with DRM_MODE_ROTATE_270, its rotations being anticlockwise; the Steam
// Deck's 800x1280 panel), Rotate270 one whose top is on the left (LEFT_UP), Rotate180 one upside down (BOTTOM_UP). A quarter turn swaps width and
// height: a 800x1280 panel turned 90 shows a 1280x800 desktop.
//
// The mappings, with (ow, oh) the oriented size and (pw, ph) the physical one:
//   Rotate0:   (px, py) = (ox, oy)
//   Rotate90:  (px, py) = (oy, ow - 1 - ox)
//   Rotate180: (px, py) = (ow - 1 - ox, oh - 1 - oy)
//   Rotate270: (px, py) = (oh - 1 - oy, ox)
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware {

enum class MonitorRotation : uint8_t { Rotate0 = 0, Rotate90 = 1, Rotate180 = 2, Rotate270 = 3 };

inline constexpr uint32_t kMonitorRotationCount = 4;

constexpr uint32_t rotation_degrees(MonitorRotation r) { return static_cast<uint32_t>(r) * 90; }
// 0, 90, 180, 270 (any multiple of 90, also negative ones, is taken modulo 360); nothing for other angles.
constexpr bool rotation_from_degrees(int32_t degrees, MonitorRotation* out) {
  if (degrees % 90 != 0) [[unlikely]] return false;
  const int32_t quarter = ((degrees / 90) % 4 + 4) % 4;
  *out = static_cast<MonitorRotation>(quarter);
  return true;
}
// True for a quarter turn (width and height swap).
constexpr bool rotation_swaps(MonitorRotation r) { return (static_cast<uint32_t>(r) & 1u) != 0; }
// The rotation that undoes `r`.
constexpr MonitorRotation rotation_inverse(MonitorRotation r) { return static_cast<MonitorRotation>((4u - static_cast<uint32_t>(r)) & 3u); }
// `a` then `b`.
constexpr MonitorRotation rotation_compose(MonitorRotation a, MonitorRotation b) {
  return static_cast<MonitorRotation>((static_cast<uint32_t>(a) + static_cast<uint32_t>(b)) & 3u);
}

struct MonitorPoint {
  uint32_t x = 0, y = 0;
  constexpr bool operator==(const MonitorPoint& o) const { return x == o.x && y == o.y; }
};
struct MonitorSize {
  uint32_t width = 0, height = 0;
  constexpr bool operator==(const MonitorSize& o) const { return width == o.width && height == o.height; }
};
// A rectangle of pixels of a monitor, its own coordinates (top left 0, 0).
struct MonitorPixels {
  uint32_t x = 0, y = 0, width = 0, height = 0;
  constexpr bool operator==(const MonitorPixels& o) const { return x == o.x && y == o.y && width == o.width && height == o.height; }
};

// The oriented size of a monitor whose pixels are `physical` (and the physical size of an oriented one: the swap is its own inverse).
constexpr MonitorSize rotated_size(MonitorRotation r, MonitorSize size) {
  return rotation_swaps(r) ? MonitorSize{size.height, size.width} : size;
}

// Oriented point -> physical pixel. `oriented` is the oriented size; the point must be inside it.
constexpr MonitorPoint rotate_to_physical(MonitorRotation r, MonitorSize oriented, MonitorPoint p) {
  switch (r) {
    case MonitorRotation::Rotate90: return {p.y, oriented.width - 1 - p.x};
    case MonitorRotation::Rotate180: return {oriented.width - 1 - p.x, oriented.height - 1 - p.y};
    case MonitorRotation::Rotate270: return {oriented.height - 1 - p.y, p.x};
    default: return p;
  }
}
// Physical pixel -> oriented point. `physical` is the physical size; the pixel must be inside it.
constexpr MonitorPoint rotate_to_oriented(MonitorRotation r, MonitorSize physical, MonitorPoint p) {
  switch (r) {
    case MonitorRotation::Rotate90: return {physical.height - 1 - p.y, p.x};
    case MonitorRotation::Rotate180: return {physical.width - 1 - p.x, physical.height - 1 - p.y};
    case MonitorRotation::Rotate270: return {p.y, physical.width - 1 - p.x};
    default: return p;
  }
}
// The physical pixels that show an oriented rectangle (which must be inside `oriented`).
constexpr MonitorPixels rotate_rect_to_physical(MonitorRotation r, MonitorSize oriented, MonitorPixels rect) {
  switch (r) {
    case MonitorRotation::Rotate90: return {rect.y, oriented.width - rect.x - rect.width, rect.height, rect.width};
    case MonitorRotation::Rotate180: return {oriented.width - rect.x - rect.width, oriented.height - rect.y - rect.height, rect.width, rect.height};
    case MonitorRotation::Rotate270: return {oriented.height - rect.y - rect.height, rect.x, rect.height, rect.width};
    default: return rect;
  }
}

// A position in 0..max (inclusive, as absolute input devices report it) -> the pixel of a span of `size` pixels it falls on.
constexpr uint32_t scale_absolute(uint32_t value, uint32_t max, uint32_t size) {
  if (max == 0 || size == 0) [[unlikely]] return 0;
  const uint64_t v = value > max ? max : value;
  const uint64_t p = v * size / (uint64_t{max} + 1);
  return static_cast<uint32_t>(p < size ? p : size - 1);
}

// --- The turned copy.
//
// The picture a monitor shows is gathered from the oriented picture: physical pixel (px, py) shows oriented point (ox, oy) = rotate_to_oriented(),
// whose colour is source[(row_base + rows[oy]) * pitch + column_base + columns[ox]] - `columns` and `rows` map the oriented pixels to columns and
// rows of the source (identity for a monitor at the desktop's scale, nearest neighbour for a scaled one), and the bases place the source's origin.
struct RotatedSource {
  ArrayView<const uint32_t> pixels;
  uint32_t pitch = 0;               // pixels from one row of `pixels` to the next
  int64_t column_base = 0, row_base = 0;
  ArrayView<const uint32_t> columns;   // oriented width entries
  ArrayView<const uint32_t> rows;      // oriented height entries
};

// Square blocks of this many pixels are turned at a time: a block's source rows and its output rows (16 x 16 x 4 bytes each, 1 KiB) stay in L1
// while the gather walks the source across its rows, instead of a whole column of the source being pulled in for every output row.
inline constexpr uint32_t kRotateBlock = 16;

// Fills `out` (row pitch `out_pitch`) with the physical pixels `area` of a monitor turned by `r` whose oriented size is `oriented`. False (nothing
// is guaranteed written) when `area` is not inside the physical picture, `out` is too small, or a source pixel falls outside `source.pixels`.
[[nodiscard]] bool rotate_gather(MonitorRotation r, MonitorSize oriented, MonitorPixels area, const RotatedSource& source,
                                 ArrayView<uint32_t> out, uint32_t out_pitch);

}  // namespace hardware
