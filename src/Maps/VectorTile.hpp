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

// A vector tile (Mapbox Vector Tile specification 2.1): named layers of features, each a set of points, lines or polygons in the tile's own whole-number
// coordinates (0 to `extent`, y down, a little beyond the edges), with properties. It is a Protocol Buffers message.
//
// The tile keeps the bytes it was made from; names, texts and geometries are views into them, and a geometry is unpacked only when it is drawn.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/StringView.hpp"
#include "Utility/UniquePointer.hpp"

namespace maps {

enum class ShapeType : uint8_t { Unknown = 0, Points = 1, Lines = 2, Polygons = 3 };

struct TileValue {
  enum class Kind : uint8_t { None, Text, Number, Flag };
  Kind kind = Kind::None;
  StringView text;
  double number = 0;      // (a flag: 0 or 1)
};

struct TilePoint {
  int32_t x = 0, y = 0;
};

struct TileFeature {
  ShapeType type = ShapeType::Unknown;
  ConstByteView tags, geometry;      // still packed
};

// The points of a feature. Part i (a line, a ring) ends before ends[i]. A ring does not repeat its first point.
class TileGeometry {
 public:
  explicit TileGeometry(allocators::IAllocator& a) : points(a), ends(a) {}
  List<TilePoint> points;
  List<uint32_t> ends;
  // False (with what came before) if the geometry is damaged or memory ran out.
  [[nodiscard]] bool unpack(const TileFeature& feature);
};

class TileLayer {
 public:
  explicit TileLayer(allocators::IAllocator& a) : keys(a), values(a), features(a) {}
  StringView name;
  uint32_t extent = 4096;
  List<StringView> keys;
  List<TileValue> values;
  List<TileFeature> features;

  // The number of a property's name in this layer, for value(); -1 if no feature has it.
  int32_t key(StringView name) const;
  // A property of a feature (Kind::None: it has none of that name).
  TileValue value(const TileFeature& feature, int32_t key) const;
};

class VectorTile {
 public:
  explicit VectorTile(allocators::IAllocator& allocator) : allocator_(allocator), bytes_(allocator), layers_(allocator) {}
  VectorTile(const VectorTile&) = delete;
  VectorTile& operator=(const VectorTile&) = delete;

  // Reads an uncompressed tile. False if it is damaged or memory ran out; the tile is then empty.
  [[nodiscard]] bool parse(ConstByteView bytes);
  ArrayView<const UniquePointer<TileLayer>> layers() const { return layers_.view(); }
  const TileLayer* layer(StringView name) const;      // null: there is none
  // About how much memory it takes.
  uint64_t memory_bytes() const;

 private:
  bool parse_layer(ConstByteView bytes);

  allocators::IAllocator& allocator_;
  ByteBuffer bytes_;
  List<UniquePointer<TileLayer>> layers_;
};

}  // namespace maps
