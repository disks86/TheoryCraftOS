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

// Finding a place by its name. The towns, regions and countries of every open map are kept in memory (PlaceIndex, made once for each map); streets and the
// smaller things of a town are looked for in the tiles around the place the map shows. Case, accents and apostrophes make no difference.
#pragma once
#include <stdint.h>
#include "Maps/MapArchive.hpp"
#include "Maps/TileMath.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace maps {

// What the search compares: small ASCII letters for Latin ones with or without accents, no apostrophes, single blanks for the rest of the punctuation. Other
// scripts stay as they are. False if memory ran out.
[[nodiscard]] bool fold_name(StringView name, String* out);

// "21.3, -157.86", "21.3 N 157.86 W", "21.3° N, 157.86° W" (north first). False if it is not a position.
[[nodiscard]] bool parse_position(StringView text, GeoPoint* out);
// "21.3069 N, 157.8583 W": exact to about ten metres. False if memory ran out.
[[nodiscard]] bool write_position(const GeoPoint& position, String* out);

struct FoundPlace {
  explicit FoundPlace(allocators::IAllocator& a) : name(a), kind(a) {}
  String name, kind;        // "Honolulu", "City"
  WorldPoint at;
  uint32_t zoom = 12;       // to show it at
  double metres = 0;        // from the place the search was made at
  int32_t order = 0;        // the lowest is the best match
};
using FoundPlaces = List<UniquePointer<FoundPlace>>;

class PlaceIndex {
 public:
  static constexpr uint32_t kMaxPlaces = 400000;

  explicit PlaceIndex(allocators::IAllocator& a) : allocator_(a), text_(a), places_(a) {}
  // Reads the map's places. False if `stop` (atomic; may be null) was set or memory ran out; what was read until then can be searched.
  [[nodiscard]] bool build(MapArchive& archive, const bool* stop);
  uint64_t count() const { return places_.count(); }
  // Adds the places with `folded` (fold_name) in their names.
  [[nodiscard]] bool find(StringView folded, const WorldPoint& near, FoundPlaces* out) const;

 private:
  struct Place {
    double x = 0, y = 0;
    uint32_t name = 0, folded = 0;      // in text_, where the name is followed by its folded form and the kind
    uint16_t name_bytes = 0, folded_bytes = 0;
    uint8_t kind_bytes = 0, rank = 0, zoom = 0;
  };
  allocators::IAllocator& allocator_;
  String text_;
  List<Place> places_;
};

// Looks through the most detailed tiles around `near`, the nearest first, until enough was found. False if `stop` was set or memory ran out.
[[nodiscard]] bool find_nearby(allocators::IAllocator& allocator, ArrayView<const SharedPointer<MapArchive>> archives, StringView folded, const WorldPoint& near, uint32_t enough, const bool* stop, FoundPlaces* out);

// The best first, no place twice, at most `most`.
void arrange(FoundPlaces* found, uint32_t most);

}  // namespace maps
