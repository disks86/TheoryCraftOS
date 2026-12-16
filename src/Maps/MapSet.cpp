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

#include "Maps/MapSet.hpp"
#include "Media/ImageCodecs.hpp"

namespace maps {

void MapSet::clear() {
  archives_.clear();
  cache_.clear();
  cached_bytes_ = 0;
}

bool MapSet::add(const SharedPointer<MapArchive>& archive) { return archive && archives_.push_back(archive); }

SharedPointer<DecodedTile> MapSet::load(MapArchive& archive, const TileId& tile) {
  for (Cached& c : cache_.view())
    if (c.archive == &archive && c.tile->id == tile) {
      c.used = ++uses_;
      return c.tile;
    }
  ByteBuffer bytes(allocator_);
  if (archive.read_tile(tile, &bytes) != ArchiveResult::Ok) return {};
  SharedPointer<DecodedTile> made = SharedPointer<DecodedTile>::make(allocator_, allocator_);
  if (!made) [[unlikely]] return {};
  made->id = tile;
  if (archive.header().type == TileType::Vector ? !made->vectors.parse(bytes.view()) : !media::decode_image(bytes.view(), &made->picture)) [[unlikely]] return {};
  const uint64_t size = made->memory_bytes();
  while (cache_.count() && cached_bytes_ + size > cache_bytes_) {      // (the one not used for the longest time goes)
    uint64_t oldest = 0;
    for (uint64_t i = 1; i < cache_.count(); ++i) oldest = cache_[i].used < cache_[oldest].used ? i : oldest;
    cached_bytes_ -= cache_[oldest].bytes;
    (void)cache_.remove_at(oldest);
  }
  if (cache_.push_back(Cached{&archive, made, ++uses_, size})) cached_bytes_ += size;
  return made;
}

SharedPointer<DecodedTile> MapSet::best(const TileId& tile) {
  for (uint32_t up = 0; up <= tile.zoom; ++up) {
    const TileId around = {tile.zoom - up, tile.x >> up, tile.y >> up};
    for (const SharedPointer<MapArchive>& a : archives_.view()) {
      SharedPointer<DecodedTile> found = load(*a, around);
      if (found) return found;
    }
  }
  return {};
}

uint32_t MapSet::detail_at(const WorldPoint& place) {
  uint32_t most = 0;
  for (const SharedPointer<MapArchive>& a : archives_.view())
    for (uint32_t zoom = a->header().max_zoom; zoom > most; --zoom) {
      const double side = static_cast<double>(uint32_t{1} << zoom);
      const double x = place.x * side, y = place.y * side;
      if (x < 0 || y < 0 || x >= side || y >= side) break;
      if (a->has_tile({zoom, static_cast<uint32_t>(x), static_cast<uint32_t>(y)})) most = zoom;
    }
  return most;
}

}  // namespace maps
