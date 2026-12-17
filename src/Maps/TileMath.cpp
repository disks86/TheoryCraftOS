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

#include "Maps/TileMath.hpp"
#include "Math/FloatMath.hpp"

namespace maps {

namespace {

constexpr double kPi = 3.14159265358979323846;
constexpr double kEquatorMetres = 40075016.68557849;

double clamped(double v, double low, double high) { return v < low ? low : v > high ? high : v; }

// One step of the Hilbert curve: the quarter (rx, ry) is turned and mirrored so that the curve runs on.
void turn(uint32_t side, uint32_t rx, uint32_t ry, uint32_t* x, uint32_t* y) {
  if (ry) return;
  if (rx) {
    *x = side - 1 - *x;
    *y = side - 1 - *y;
  }
  const uint32_t t = *x;
  *x = *y;
  *y = t;
}

// Where on the curve of its zoom a tile is. The first 2k bits are the position of the tile's ancestor at zoom k.
uint64_t position_of(const TileId& tile) {
  uint32_t x = tile.x, y = tile.y;
  uint64_t d = 0;
  const uint32_t side = uint32_t{1} << tile.zoom;
  for (uint32_t s = side / 2; s; s /= 2) {
    const uint32_t rx = (x & s) != 0, ry = (y & s) != 0;
    d += uint64_t{s} * s * ((3 * rx) ^ ry);
    turn(side, rx, ry, &x, &y);
  }
  return d;
}

TileId tile_of(uint32_t zoom, uint64_t position) {
  uint32_t x = 0, y = 0;
  for (uint32_t level = 0; level < zoom; ++level) {
    const uint32_t s = uint32_t{1} << level;
    const uint32_t rx = static_cast<uint32_t>(position / 2) & 1, ry = static_cast<uint32_t>(position ^ rx) & 1;
    turn(s, rx, ry, &x, &y);
    x += s * rx;
    y += s * ry;
    position /= 4;
  }
  return {zoom, x, y};
}

struct TileRect {
  uint32_t x0, y0, x1, y1;      // both ends included
};

bool append_range(uint64_t first, uint64_t end, List<NumberRange>* out) {
  if (out->count() && (*out)[out->count() - 1].end == first) {
    (*out)[out->count() - 1].end = end;
    return true;
  }
  return out->push_back(NumberRange{first, end});
}

// The tiles of `zoom` in the rectangles under the tile at `position` of `level`, in the order of the curve.
bool collect(ArrayView<const TileRect> rects, uint32_t zoom, uint32_t level, uint64_t position, List<NumberRange>* out) {
  const TileId tile = tile_of(level, position);
  const uint32_t down = zoom - level;
  const uint32_t x0 = tile.x << down, y0 = tile.y << down, last = (uint32_t{1} << down) - 1;
  bool touches = false;
  for (const TileRect& r : rects) {
    if (x0 > r.x1 || x0 + last < r.x0 || y0 > r.y1 || y0 + last < r.y0) continue;
    if (x0 >= r.x0 && x0 + last <= r.x1 && y0 >= r.y0 && y0 + last <= r.y1) {      // (all of it)
      const uint64_t base = first_number(zoom);
      return append_range(base + (position << (2 * down)), base + ((position + 1) << (2 * down)), out);
    }
    touches = true;
  }
  if (!touches) return true;
  for (uint64_t quarter = 0; quarter < 4; ++quarter)
    if (!collect(rects, zoom, level + 1, position * 4 + quarter, out)) [[unlikely]] return false;
  return true;
}

uint32_t tile_index(double world, uint32_t zoom) {
  const double at = world * static_cast<double>(uint32_t{1} << zoom);
  const uint32_t last = (uint32_t{1} << zoom) - 1;
  return at <= 0 ? 0 : at >= last ? last : static_cast<uint32_t>(at);
}

}  // namespace

WorldPoint to_world(const GeoPoint& p) {
  const double angle = clamped(p.latitude, -kMaxLatitude, kMaxLatitude) * kPi / 180;
  const double y = fmath::ln(fmath::tan(angle) + 1 / fmath::cos(angle));
  return {p.longitude / 360 + 0.5, clamped(0.5 - y / (2 * kPi), 0, 1)};
}

GeoPoint to_geo(const WorldPoint& p) {
  return {(p.x - 0.5) * 360, (2 * fmath::atan(fmath::exp(kPi * (1 - 2 * p.y))) - kPi / 2) * 180 / kPi};
}

double world_metres(double latitude) { return kEquatorMetres * fmath::cos(clamped(latitude, -kMaxLatitude, kMaxLatitude) * kPi / 180); }

uint64_t tile_number(const TileId& tile) { return first_number(tile.zoom) + position_of(tile); }

bool tile_at(uint64_t number, TileId* tile) {
  if (number >= first_number(kMaxZoom + 1)) [[unlikely]] return false;
  uint32_t zoom = 0;
  while (number >= first_number(zoom + 1)) ++zoom;
  *tile = tile_of(zoom, number - first_number(zoom));
  return true;
}

bool tiles_in(const GeoBounds& area, uint32_t max_zoom, List<NumberRange>* out) {
  out->clear();
  if (max_zoom > kMaxZoom || !(area.south < area.north)) [[unlikely]] return false;
  const WorldPoint a = to_world({area.west, area.north}), b = to_world({area.east, area.south});
  for (uint32_t zoom = 0; zoom <= max_zoom; ++zoom) {
    const uint32_t x0 = tile_index(a.x, zoom), x1 = tile_index(b.x, zoom), y0 = tile_index(a.y, zoom), y1 = tile_index(b.y, zoom), last = (uint32_t{1} << zoom) - 1;
    const TileRect whole[] = {{x0, y0, x1, y1}}, halves[] = {{x0, y0, last, y1}, {0, y0, x1, y1}};      // (the second: across the 180th meridian)
    const bool across = area.west > area.east;
    if (across && x0 <= x1) {      // (the two halves meet: every column)
      const TileRect all[] = {{0, y0, last, y1}};
      if (!collect(all, zoom, 0, 0, out)) [[unlikely]] return false;
    } else if (!collect(across ? ArrayView<const TileRect>(halves) : ArrayView<const TileRect>(whole), zoom, 0, 0, out)) [[unlikely]] {
      return false;
    }
  }
  return true;
}

}  // namespace maps
