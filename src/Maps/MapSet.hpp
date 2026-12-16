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

// The maps that are shown together: the overview of the world and the regions that were downloaded, as one. For a tile the map with the most detail there
// answers; where none has it, the part of a larger tile that covers the place.
#pragma once
#include <stdint.h>
#include "Maps/MapArchive.hpp"
#include "Maps/VectorTile.hpp"
#include "Media/Image.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace maps {

// A tile ready to be drawn: vectors, or a picture (a map made of PNG, JPEG or WebP tiles).
struct DecodedTile {
  explicit DecodedTile(allocators::IAllocator& a) : vectors(a), picture(a) {}
  TileId id;
  VectorTile vectors;
  media::Image picture;      // empty: vectors
  uint64_t memory_bytes() const { return vectors.memory_bytes() + uint64_t{picture.width()} * picture.height() * 4; }
};

// Not for use from several threads at once.
class MapSet {
 public:
  explicit MapSet(allocators::IAllocator& allocator, uint64_t cache_bytes = 64u << 20) : allocator_(allocator), archives_(allocator), cache_(allocator), cache_bytes_(cache_bytes) {}

  void clear();
  [[nodiscard]] bool add(const SharedPointer<MapArchive>& archive);
  ArrayView<const SharedPointer<MapArchive>> archives() const { return archives_.view(); }
  // The tile itself, or else the smallest one around it that a map has (its `id` says which). Null: no map has one, or none could be read.
  [[nodiscard]] SharedPointer<DecodedTile> best(const TileId& tile);
  // The deepest zoom any map has at that place.
  [[nodiscard]] uint32_t detail_at(const WorldPoint& place);

 private:
  struct Cached {
    const MapArchive* archive = nullptr;
    SharedPointer<DecodedTile> tile;
    uint64_t used = 0, bytes = 0;
  };
  SharedPointer<DecodedTile> load(MapArchive& archive, const TileId& tile);

  allocators::IAllocator& allocator_;
  List<SharedPointer<MapArchive>> archives_;
  List<Cached> cache_;
  uint64_t cache_bytes_, cached_bytes_ = 0, uses_ = 0;
};

}  // namespace maps
