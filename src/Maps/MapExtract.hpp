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

// Cuts an area out of a large map on a server without downloading the map. A PMTiles file can be read in parts: the header and the directories say where the
// tiles of the area are, and those are put together to a new file:
//
//   AreaPlan plan(allocator);
//   plan.make(network, url, area, 14, report, &detail);       // asks for the directories; afterwards plan.bytes() is the size of the new file, to the byte
//   ... write plan.head(), then the parts plan.next(position) names, one after the other
//
// The same map and area always make the same plan, so a download that stopped goes on with a new one.
#pragma once
#include <stdint.h>
#include "Maps/MapArchive.hpp"
#include "Maps/MapNetwork.hpp"
#include "Maps/MapStore.hpp"
#include "Maps/TileMath.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace maps {

class AreaPlan {
 public:
  static constexpr uint64_t kMaxEntries = 3000000;              // (24 bytes each, twice)
  static constexpr uint64_t kMaxLeafBytes = uint64_t{64} << 20; // of directories to be fetched
  static constexpr uint64_t kMaxGapBytes = 512u << 10;          // fetched and thrown away rather than asked for anew

  explicit AreaPlan(allocators::IAllocator& a) : allocator_(a), entries_(a), contents_(a), head_(a) {}

  // `max_zoom` is lowered to what the map has. *detail: the technical reason of a failure.
  [[nodiscard]] MapResult make(IMapNetwork& network, StringView url, const GeoBounds& area, uint32_t max_zoom, MapReporter& report, String* detail);
  uint64_t bytes() const { return head_.size() + tile_bytes_; }
  uint64_t tiles() const { return tiles_; }
  uint32_t max_zoom() const { return header_.max_zoom; }
  // About how large the file would be with less detail: the tiles up to that zoom.
  uint64_t bytes_to(uint32_t zoom) const;
  ConstByteView head() const { return head_.view(); }

  // What to ask the server for to go on at `position` (head().size() <= position < bytes()) of the new file.
  FileRange next(uint64_t position) const;
  // Picks what belongs to the new file out of what came: `source` is where `bytes` lie in the server's file, *position where the new file ends. Calls
  // append(ConstByteView) with the pieces, in order, and moves *position. False if append() did.
  template <class F>
  bool sift(uint64_t source, ConstByteView bytes, uint64_t* position, F&& append) const {
    while (!bytes.empty() && *position < this->bytes()) {
      const uint64_t to = *position - head_.size();
      const Content& c = contents_[content_at(to)];
      const uint64_t wanted = c.from + (to - c.to);
      if (source > wanted) return false;      // (something is missing)
      if (wanted - source >= bytes.size()) return true;
      bytes = bytes.dropped(wanted - source);
      const ConstByteView piece = bytes.at_most(c.length - (to - c.to));
      if (!append(piece)) return false;
      *position += piece.size();
      bytes = bytes.dropped(piece.size());
      source = wanted + piece.size();
    }
    return true;
  }

 private:
  struct Content {
    uint64_t from = 0, to = 0;      // in the tiles of the server's file (absolute) and of the new one (from the first tile)
    uint32_t length = 0;
  };
  struct Leaf {
    uint64_t first = 0, end = 0;      // the tiles it may have
    uint64_t offset = 0, length = 0;
  };
  // `or_less`: the file may end before the part does.
  MapResult fetch(IMapNetwork& network, StringView url, const FileRange& part, bool or_less, MapReporter& report, ByteBuffer* out, String* detail);
  bool pick(ArrayView<const DirectoryEntry> entries, uint64_t end, ArrayView<const NumberRange> wanted, List<Leaf>* leaves);
  MapResult assemble(ConstByteView metadata, const GeoBounds& area);
  uint64_t content_at(uint64_t to) const;

  allocators::IAllocator& allocator_;
  ArchiveHeader source_, header_;
  List<DirectoryEntry> entries_;
  List<Content> contents_;      // in the order of both files
  ByteBuffer head_;
  uint64_t tile_bytes_ = 0, tiles_ = 0;
  uint64_t zoom_bytes_[kMaxZoom + 1] = {};
};

}  // namespace maps
