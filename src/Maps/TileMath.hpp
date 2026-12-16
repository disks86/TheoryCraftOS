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

// Where things are on the map. The map is the square Web Mercator picture of the world every web map uses, cut into 2^zoom x 2^zoom tiles; a tile has
// zoom, x (from the west) and y (from the north). Map archives (MapArchive.hpp) number the tiles of all zooms in one row: zoom by zoom, and within one
// along a Hilbert curve, so that neighbours on the map are mostly neighbours in the file.
#pragma once
#include <stdint.h>
#include "ObjectContainer/List.hpp"

namespace maps {

constexpr uint32_t kMaxZoom = 22;
constexpr double kMaxLatitude = 85.0511287798066;      // where the Mercator square ends

struct TileId {
  uint32_t zoom = 0, x = 0, y = 0;
  bool valid() const { return zoom <= kMaxZoom && x >> zoom == 0 && y >> zoom == 0; }
  bool operator==(const TileId& o) const { return zoom == o.zoom && x == o.x && y == o.y; }
};

// Degrees; east and north are positive.
struct GeoPoint {
  double longitude = 0, latitude = 0;
};
// An area, west and south edge first. One that crosses the 180th meridian has west > east.
struct GeoBounds {
  double west = 0, south = 0, east = 0, north = 0;
  bool contains(const GeoPoint& p) const {
    const bool across = west <= east ? (p.longitude >= west) & (p.longitude <= east) : (p.longitude >= west) | (p.longitude <= east);
    return across && p.latitude >= south && p.latitude <= north;
  }
};
// On the Mercator square: 0..1 from the north-west corner.
struct WorldPoint {
  double x = 0, y = 0;
};

[[nodiscard]] WorldPoint to_world(const GeoPoint& p);      // latitudes beyond the square end at its edge
[[nodiscard]] GeoPoint to_geo(const WorldPoint& p);
// Metres on the ground that the whole width of the square stands for, at that latitude.
[[nodiscard]] double world_metres(double latitude);

// The number of a (valid) tile in archives, and back. False for numbers beyond kMaxZoom.
[[nodiscard]] uint64_t tile_number(const TileId& tile);
[[nodiscard]] bool tile_at(uint64_t number, TileId* tile);
// The number of the first tile of a zoom: how many there are in the zooms before it.
constexpr uint64_t first_number(uint32_t zoom) { return ((uint64_t{1} << (2 * zoom)) - 1) / 3; }

// Numbers from `first` up to, not including, `end`.
struct NumberRange {
  uint64_t first = 0, end = 0;
};
// The numbers of every tile from zoom 0 to `max_zoom` that touches the area, in order, as few ranges as possible. False if memory ran out or the area is
// none.
[[nodiscard]] bool tiles_in(const GeoBounds& area, uint32_t max_zoom, List<NumberRange>* out);

}  // namespace maps
