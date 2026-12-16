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

// Draws the part of the world a view shows: the ground, water, roads and buildings from tiles that are painted once and kept, and the names over them, placed
// anew for every picture so that none covers another. Slow (tens of milliseconds and more): the map's control has a thread for it.
#pragma once
#include <stdint.h>
#include "Maps/Coverage.hpp"
#include "Maps/MapSet.hpp"
#include "Maps/MapStyle.hpp"
#include "Maps/MapText.hpp"
#include "Maps/TileMath.hpp"
#include "Paint/Raster.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"
#include "Utility/UniquePointer.hpp"

namespace maps {

// What a view looks at. The world is a square of whole pixels at every step of the zoom, kZoomSteps of them for each doubling.
struct MapCamera {
  static constexpr int32_t kMaxStep = 19 * kZoomSteps;
  WorldPoint center = {0.5, 0.45};
  int32_t step = 2 * kZoomSteps;
  uint32_t scale_percent = 100;

  uint32_t tile_zoom() const { return static_cast<uint32_t>(step / kZoomSteps); }
  float zoom() const { return static_cast<float>(step) / kZoomSteps; }
  uint32_t tile_side() const;                  // pixels
  double world_side() const { return static_cast<double>(uint64_t{tile_side()} << tile_zoom()); }
  // Where a pixel of a view of that size is, and the other way round (nearest to the middle, the world going round).
  WorldPoint at(double x, double y, uint32_t width, uint32_t height) const;
  Vec2 pixel_of(const WorldPoint& place, uint32_t width, uint32_t height) const;
  void move(double dx, double dy);             // by pixels
  // Puts the step and the place within what there is: x goes round, and the view stays on the world from north to south.
  void settle(uint32_t height);
  // So that all of the area is seen.
  void show(const GeoBounds& area, uint32_t width, uint32_t height);
  bool operator==(const MapCamera& o) const { return center.x == o.center.x && center.y == o.center.y && step == o.step && scale_percent == o.scale_percent; }
};

// Not for use from several threads at once.
class MapPainter {
 public:
  explicit MapPainter(allocators::IAllocator& allocator);

  MapSet& maps() { return maps_; }
  void maps_changed();      // forgets what was painted
  // False if `stop` (atomic; may be null) was set meanwhile or memory ran out: `out` is then not to be shown. `names` (may be null) gets what was written on the
  // map, the most important first, one a line.
  [[nodiscard]] bool paint(const MapCamera& camera, uint32_t width, uint32_t height, const bool* stop, paint::Pixmap* out, String* names = nullptr);

 private:
  struct PaintedTile {
    explicit PaintedTile(allocators::IAllocator& a) : picture(a) {}
    TileId id;
    uint32_t side = 0;
    uint64_t used = 0;
    paint::Pixmap picture;
  };
  struct Piece {      // a feature to be painted in a pass
    uint32_t pass, layer, feature;
  };
  struct Label {
    LabelRule rule;
    StringView name, shield;
    Vec2 at;
    uint32_t first = 0, points = 0;      // of label_points_
    float length = 0;
  };
  struct Taken {
    Box all;
    uint32_t first = 0, boxes = 0;       // of taken_boxes_; none: all of it
  };
  struct Written {
    StringView name;
    Vec2 at;
  };

  PaintedTile* painted(const TileId& tile, uint32_t side, float zoom, uint64_t keep);
  void paint_vectors(const DecodedTile& source, const TileId& tile, uint32_t side, float zoom, const Canvas& canvas, float unit);
  void paint_picture(const media::Image& image, const TileId& from, const TileId& tile, uint32_t side, const Canvas& canvas);
  void dashed(ArrayView<const Vec2> line, float width, float dash, float gap);
  void collect_labels(const DecodedTile& tile, double left, double top, double side, const Canvas& canvas, float zoom);
  void write_labels(const Canvas& canvas, float unit, const bool* stop);
  bool is_free(const Box& box) const;
  bool take(const Box& all, ArrayView<const Box> parts);
  bool near_same(StringView name, Vec2 at, float distance) const;

  allocators::IAllocator& allocator_;
  MapSet maps_;
  Coverage coverage_;
  TextPainter text_;
  List<UniquePointer<PaintedTile>> tiles_;
  uint64_t uses_ = 0;
  // Working memory, kept between pictures.
  TileGeometry geometry_;
  List<Piece> pieces_, ordered_;
  List<Vec2> points_, dash_points_, label_points_;
  List<Label> labels_;
  List<Taken> taken_;
  List<Box> taken_boxes_, fitted_;
  List<Written> written_;
};

}  // namespace maps
