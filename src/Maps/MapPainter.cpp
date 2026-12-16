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

#include "Maps/MapPainter.hpp"
#include "Math/FloatMath.hpp"
#include "Proofing/Sort.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace {

constexpr uint32_t kMostLabels = 6000, kMostTried = 2500;
constexpr uint32_t kMostPainted = 400;
constexpr uint64_t kMostNameBytes = 4000;

bool stopped(const bool* stop) { return stop && __atomic_load_n(stop, __ATOMIC_RELAXED); }

// Rounded down to a whole number.
int64_t whole(double v) {
  const int64_t t = static_cast<int64_t>(v);
  return t - (static_cast<double>(t) > v);
}
int64_t floor_divide(int64_t a, int64_t b) { return a / b - (a % b < 0); }

Box around(Vec2 middle, float half_width, float half_height) { return {middle.x - half_width, middle.y - half_height, middle.x + half_width, middle.y + half_height}; }

uint32_t mix(uint32_t a, uint32_t b, uint32_t part) {      // part: 0 (a) to 256 (b)
  const uint32_t rb = ((a & 0xFF00FF) * (256 - part) + (b & 0xFF00FF) * part) >> 8 & 0xFF00FF;
  const uint32_t ag = ((a >> 8 & 0xFF00FF) * (256 - part) + (b >> 8 & 0xFF00FF) * part) & 0xFF00FF00;
  return rb | ag;
}

}  // namespace

// ---- the view -----------------------------------------------------------------------------------------------------------------------------------------

uint32_t MapCamera::tile_side() const {
  static constexpr uint32_t kSides[kZoomSteps] = {512, 609, 724, 861};
  return kSides[static_cast<uint32_t>(step) % kZoomSteps] * scale_percent / 100;
}

WorldPoint MapCamera::at(double x, double y, uint32_t width, uint32_t height) const {
  const double side = world_side();
  return {center.x + (x - width / 2.0) / side, center.y + (y - height / 2.0) / side};
}

Vec2 MapCamera::pixel_of(const WorldPoint& p, uint32_t width, uint32_t height) const {
  double dx = p.x - center.x;
  dx -= static_cast<double>(whole(dx + 0.5));
  const double side = world_side();
  return {static_cast<float>(dx * side + width / 2.0), static_cast<float>((p.y - center.y) * side + height / 2.0)};
}

void MapCamera::move(double dx, double dy) {
  center.x += dx / world_side();
  center.y += dy / world_side();
}

void MapCamera::settle(uint32_t height) {
  step = step < 0 ? 0 : step > kMaxStep ? kMaxStep : step;
  // (never so far out that the world does not fill the view from north to south)
  while (step < kMaxStep && world_side() < height) ++step;
  center.x -= static_cast<double>(whole(center.x));
  const double half = height / 2.0 / world_side();
  center.y = half >= 0.5 ? 0.5 : center.y < half ? half : center.y > 1 - half ? 1 - half : center.y;
}

void MapCamera::show(const GeoBounds& area, uint32_t width, uint32_t height) {
  const WorldPoint a = to_world({area.west, area.north}), b = to_world({area.east, area.south});
  const double across = b.x >= a.x ? b.x - a.x : b.x + 1 - a.x, down = b.y - a.y;
  center = {a.x + across / 2, a.y + down / 2};
  step = 16 * kZoomSteps;
  while (step > 0 && (across * world_side() > width * 0.94 || down * world_side() > height * 0.94)) --step;
  settle(height);
}

// ---- tiles --------------------------------------------------------------------------------------------------------------------------------------------

MapPainter::MapPainter(allocators::IAllocator& a)
    : allocator_(a), maps_(a), coverage_(a), text_(a), tiles_(a), geometry_(a), pieces_(a), ordered_(a), points_(a), dash_points_(a), label_points_(a), labels_(a), taken_(a), taken_boxes_(a), fitted_(a), written_(a) {}

void MapPainter::maps_changed() { tiles_.clear(); }

MapPainter::PaintedTile* MapPainter::painted(const TileId& tile, uint32_t side, float zoom, uint64_t keep) {
  for (const UniquePointer<PaintedTile>& t : tiles_.view())
    if (t->id == tile && t->side == side) {
      t->used = ++uses_;
      return t.get();
    }
  UniquePointer<PaintedTile> made;
  if (tiles_.count() >= keep) {      // (the one not used for the longest time is painted anew)
    uint64_t oldest = 0;
    for (uint64_t i = 1; i < tiles_.count(); ++i) oldest = tiles_[i]->used < tiles_[oldest]->used ? i : oldest;
    made = util::move(tiles_[oldest]);
    (void)tiles_.remove_at(oldest);
  } else {
    made = UniquePointer<PaintedTile>::make(allocator_, allocator_);
  }
  if (!made || (made->side != side && !made->picture.create(static_cast<int32_t>(side), static_cast<int32_t>(side)))) [[unlikely]] return nullptr;
  made->id = tile, made->side = side, made->used = ++uses_;
  const Canvas canvas = {made->picture.pixels(), side, side};
  const SharedPointer<DecodedTile> source = maps_.best(tile);
  if (!source) canvas.pixels.fill(kNoMapColor);
  else if (source->picture.empty()) paint_vectors(*source, tile, side, zoom, canvas, static_cast<float>(side) / 512.0f);
  else paint_picture(source->picture, source->id, tile, side, canvas);
  PaintedTile* const result = made.get();
  return tiles_.push_back(util::move(made)) ? result : nullptr;
}

void MapPainter::dashed(ArrayView<const Vec2> line, float width, float dash, float gap) {
  float left = dash;      // of the dash or the gap
  bool drawing = true;
  dash_points_.clear();
  if (line.empty() || !dash_points_.push_back(line[0])) return;
  const float limit_x = static_cast<float>(coverage_.width()) + width, limit_y = static_cast<float>(coverage_.height()) + width;
  for (uint64_t i = 1; i < line.size(); ++i) {
    Vec2 a = line[i - 1];
    const Vec2 b = line[i];
    float length = static_cast<float>(fmath::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y)));
    if (length <= 0) continue;
    const Vec2 unit = {(b.x - a.x) / length, (b.y - a.y) / length};
    // A piece that is nowhere in the picture is not worth cutting up.
    if ((a.x < -width && b.x < -width) || (a.y < -width && b.y < -width) || (a.x > limit_x && b.x > limit_x) || (a.y > limit_y && b.y > limit_y)) {
      if (drawing) coverage_.line(dash_points_.view(), width);
      dash_points_.clear();
      if (!dash_points_.push_back(b)) return;
      drawing = true, left = dash;
      continue;
    }
    while (length > left) {
      a = {a.x + unit.x * left, a.y + unit.y * left};
      length -= left;
      if (drawing) {
        if (!dash_points_.push_back(a)) return;
        coverage_.line(dash_points_.view(), width);
        dash_points_.clear();
      } else if (!dash_points_.push_back(a)) {
        return;
      }
      drawing = !drawing;
      left = drawing ? dash : gap;
    }
    left -= length;
    if (drawing && !dash_points_.push_back(b)) return;
  }
  if (drawing) coverage_.line(dash_points_.view(), width);
}

void MapPainter::paint_vectors(const DecodedTile& source, const TileId& tile, uint32_t side, float zoom, const Canvas& canvas, float unit) {
  canvas.pixels.fill(kNoMapColor);
  const ArrayView<const UniquePointer<TileLayer>> layers = source.vectors.layers();
  const ArrayView<const Pass> all = passes();
  pieces_.clear();
  LayerStyle style;
  List<uint32_t> starts(allocator_);
  if (!starts.resize(all.size() + 1)) [[unlikely]] return;
  starts.view().fill(0);
  for (uint64_t l = 0; l < layers.size(); ++l) {
    if (!style.begin(*layers[l])) continue;
    for (uint64_t f = 0; f < layers[l]->features.count(); ++f) {
      const FeaturePasses p = style.of(layers[l]->features[f]);
      const uint8_t both[] = {p.first, p.second};
      for (const uint8_t pass : both) {
        if (pass >= all.size() || zoom < all[pass].from_zoom) continue;
        if (!pieces_.push_back(Piece{pass, static_cast<uint32_t>(l), static_cast<uint32_t>(f)})) [[unlikely]] return;
        ++starts[pass + 1u];
      }
    }
  }
  // Into the order of the passes.
  for (uint64_t i = 1; i < starts.count(); ++i) starts[i] += starts[i - 1];
  if (!ordered_.resize(pieces_.count()) || !coverage_.resize(side, side)) [[unlikely]] return;
  for (const Piece& p : pieces_.view()) ordered_[starts[p.pass]++] = p;

  const uint32_t up = tile.zoom - source.id.zoom;
  const double larger = static_cast<double>(uint64_t{side} << up);
  const double left = static_cast<double>(uint64_t{tile.x - (source.id.x << up)} * side), top = static_cast<double>(uint64_t{tile.y - (source.id.y << up)} * side);
  const float reach = static_cast<float>(side);
  for (uint64_t i = 0; i < ordered_.count(); ++i) {
    const Piece& piece = ordered_[i];
    const Pass& pass = all[piece.pass];
    const TileLayer& layer = *layers[piece.layer];
    geometry_.points.clear(), geometry_.ends.clear();
    (void)geometry_.unpack(layer.features[piece.feature]);      // (what could be read of a damaged one is shown)
    const double scale = larger / layer.extent;
    const float width = pass.width_at(zoom) * unit;
    uint32_t first = 0;
    for (const uint32_t end : geometry_.ends.view()) {
      points_.clear();
      Box box = {1e9f, 1e9f, -1e9f, -1e9f};
      for (const TilePoint& t : geometry_.points.view().subview(first, end - first)) {
        const Vec2 v = {static_cast<float>(t.x * scale - left), static_cast<float>(t.y * scale - top)};
        box = {v.x < box.x0 ? v.x : box.x0, v.y < box.y0 ? v.y : box.y0, v.x > box.x1 ? v.x : box.x1, v.y > box.y1 ? v.y : box.y1};
        if (!points_.push_back(v)) [[unlikely]] return;
      }
      first = end;
      if (box.x1 < -width || box.y1 < -width || box.x0 > reach + width || box.y0 > reach + width) continue;
      if (pass.area()) coverage_.ring(points_.view());
      else if (pass.dash) dashed(points_.view(), width, pass.dash * unit, pass.gap * unit);
      else coverage_.line(points_.view(), width);
    }
    if (i + 1 == ordered_.count() || ordered_[i + 1].pass != piece.pass) coverage_.paint(pass.color, canvas.pixels, side);
  }
}

void MapPainter::paint_picture(const media::Image& image, const TileId& from, const TileId& tile, uint32_t side, const Canvas& canvas) {
  const uint32_t up = tile.zoom - from.zoom, width = image.width(), height = image.height();
  const ArrayView<const uint32_t> pixels = image.frame(0);
  // In 1/65536 of a pixel of the picture.
  const uint64_t across = (uint64_t{width} << 16) >> up, down = (uint64_t{height} << 16) >> up;
  const uint64_t left = across * (tile.x - (from.x << up)), top = down * (tile.y - (from.y << up));
  for (uint32_t y = 0; y < side; ++y) {
    const uint64_t sy = top + (down * (2 * uint64_t{y} + 1)) / (2 * uint64_t{side}), shifted_y = sy > 32768 ? sy - 32768 : 0;
    const uint64_t y0 = shifted_y >> 16, y1 = y0 + 1 < height ? y0 + 1 : y0;
    const ArrayView<const uint32_t> upper = pixels.subview(y0 * width, width), lower = pixels.subview(y1 * width, width);
    const ArrayView<uint32_t> to = canvas.pixels.subview(uint64_t{y} * side, side);
    for (uint32_t x = 0; x < side; ++x) {
      const uint64_t sx = left + (across * (2 * uint64_t{x} + 1)) / (2 * uint64_t{side}), shifted_x = sx > 32768 ? sx - 32768 : 0;
      const uint64_t x0 = shifted_x >> 16, x1 = x0 + 1 < width ? x0 + 1 : x0;
      const uint32_t part_x = static_cast<uint32_t>(shifted_x >> 8 & 0xFF), part_y = static_cast<uint32_t>(shifted_y >> 8 & 0xFF);
      const uint32_t color = mix(mix(upper[x0], upper[x1], part_x), mix(lower[x0], lower[x1], part_x), part_y);
      to[x] = lay_over(kNoMapColor, color, 255);
    }
  }
}

// ---- names --------------------------------------------------------------------------------------------------------------------------------------------

void MapPainter::collect_labels(const DecodedTile& tile, double left, double top, double side, const Canvas& canvas, float zoom) {
  LayerLabels rules;
  const double width = canvas.width, height = canvas.height;
  for (const UniquePointer<TileLayer>& l : tile.vectors.layers()) {
    if (!rules.begin(*l)) continue;
    const double scale = side / l->extent;
    const int32_t extent = static_cast<int32_t>(l->extent);
    for (const TileFeature& f : l->features.view()) {
      Label label;
      if (!rules.of(f, zoom, &label.rule)) continue;
      label.name = rules.name(f);
      if (label.name.empty()) label.name = label.rule.fallback;
      if (label.rule.shield) label.shield = rules.shield(f);
      if (label.name.empty() && label.shield.empty()) continue;
      geometry_.points.clear(), geometry_.ends.clear();
      (void)geometry_.unpack(f);
      uint32_t first = 0;
      for (const uint32_t end : geometry_.ends.view()) {
        const ArrayView<const TilePoint> part = static_cast<const List<TilePoint>&>(geometry_.points).view().subview(first, end - first);
        first = end;
        if (labels_.count() >= kMostLabels) return;
        if (f.type == ShapeType::Points) {
          for (const TilePoint& p : part) {
            // (what lies beyond the edge is in the next tile as well)
            if (p.x < 0 || p.y < 0 || p.x >= extent || p.y >= extent) continue;
            const double x = left + p.x * scale, y = top + p.y * scale;
            if (x < -100 || y < -100 || x > width + 100 || y > height + 100) continue;
            label.at = {static_cast<float>(x), static_cast<float>(y)};
            if (!labels_.push_back(label)) [[unlikely]] return;
          }
          continue;
        }
        label.first = static_cast<uint32_t>(label_points_.count());
        label.length = 0;
        bool seen = false;
        Vec2 before;
        for (const TilePoint& p : part) {
          const double x = left + p.x * scale, y = top + p.y * scale;
          seen = seen || (x >= 0 && y >= 0 && x < width && y < height);
          const Vec2 v = {static_cast<float>(x), static_cast<float>(y)};
          if (label_points_.count() > label.first) label.length += static_cast<float>(fmath::sqrt((v.x - before.x) * (v.x - before.x) + (v.y - before.y) * (v.y - before.y)));
          before = v;
          if (!label_points_.push_back(v)) [[unlikely]] return;
        }
        label.points = static_cast<uint32_t>(label_points_.count()) - label.first;
        if (!seen || label.points < 2 || label.length < 20) {
          (void)label_points_.resize(label.first);
          continue;
        }
        label.at = label_points_[label.first + label.points / 2];
        if (!labels_.push_back(label)) [[unlikely]] return;
      }
    }
  }
}

bool MapPainter::is_free(const Box& box) const {
  for (const Taken& t : taken_.view()) {
    if (!t.all.meets(box)) continue;
    if (t.boxes == 0) return false;
    for (const Box& b : taken_boxes_.view().subview(t.first, t.boxes))
      if (b.meets(box)) return false;
  }
  return true;
}

bool MapPainter::take(const Box& all, ArrayView<const Box> parts) {
  const uint32_t first = static_cast<uint32_t>(taken_boxes_.count());
  for (const Box& b : parts)
    if (!taken_boxes_.push_back(b)) [[unlikely]] return false;
  return taken_.push_back(Taken{all, first, static_cast<uint32_t>(parts.size())});
}

bool MapPainter::near_same(StringView name, Vec2 at, float distance) const {
  for (const Written& w : written_.view()) {
    const float dx = w.at.x - at.x, dy = w.at.y - at.y;
    if (dx * dx + dy * dy < distance * distance && w.name == name) return true;
  }
  return false;
}

void MapPainter::write_labels(const Canvas& canvas, float unit, const bool* stop) {
  taken_.clear(), taken_boxes_.clear(), written_.clear();
  // The important first, then the longer roads; the names decide between equals, so that the choice stays the same while the map is moved.
  proofing::sort_in_place(labels_.view(), [](const Label& a, const Label& b) {
    if (a.rule.priority != b.rule.priority) return a.rule.priority < b.rule.priority;
    if (a.length != b.length) return a.length > b.length;
    const int order = a.name.compare(b.name);
    return order != 0 ? order < 0 : a.at.x < b.at.x;
  });
  if (!coverage_.resize(canvas.width, canvas.height)) [[unlikely]] return;
  MapText text(allocator_);
  uint32_t tried = 0;
  const float width = static_cast<float>(canvas.width), height = static_cast<float>(canvas.height), pad = 2 * unit;
  for (const Label& l : labels_.view()) {
    if (++tried > kMostTried || stopped(stop)) return;
    if (l.rule.along) {
      const ArrayView<const Vec2> line = static_cast<const List<Vec2>&>(label_points_).view().subview(l.first, l.points);
      if (l.rule.shield && !near_same(l.shield, l.at, 220 * unit) && l.at.x > 0 && l.at.y > 0 && l.at.x < width && l.at.y < height) {
        TextStyle number = {9.5f, 700, false, 0xFF45403A};
        if (l.shield.size() <= 10 && text_.prepare(l.shield, number, unit, false, &text)) {
          const float half = (text.width() / 2 > text.height() / 2 ? text.width() / 2 : text.height() / 2) + 2.5f * unit, tall = text.height() / 2 + 0.5f * unit;
          const Box box = around(l.at, half + unit, tall + unit);
          if (is_free(box) && take(box, {})) {
            const Vec2 ends[] = {{l.at.x - half + tall, l.at.y}, {l.at.x + half - tall + 0.01f, l.at.y}};
            coverage_.line(ends, 2 * (tall + unit));
            coverage_.paint(0xFF8C857A, canvas.pixels, canvas.width);
            coverage_.line(ends, 2 * tall);
            coverage_.paint(0xFFFFFFFF, canvas.pixels, canvas.width);
            text_.draw(text, {l.at.x, l.at.y - text.height() / 2}, canvas);
            if (!written_.push_back(Written{l.shield, l.at})) [[unlikely]] return;
          }
        }
      }
      // (the cheap test first: a letter is at least a quarter as wide as it is tall)
      if (l.name.empty() || l.length < static_cast<float>(l.name.size()) * l.rule.text.size * unit * 0.25f || near_same(l.name, l.at, 280 * unit)) continue;
      if (!text_.prepare(l.name, l.rule.text, unit, true, &text) || !text_.fit(text, line, &fitted_)) continue;
      Box all = fitted_[0];
      bool free = true;
      for (const Box& b : fitted_.view()) {
        all = {b.x0 < all.x0 ? b.x0 : all.x0, b.y0 < all.y0 ? b.y0 : all.y0, b.x1 > all.x1 ? b.x1 : all.x1, b.y1 > all.y1 ? b.y1 : all.y1};
        free = free && is_free(b);
      }
      if (!free || !take(all, static_cast<const List<Box>&>(fitted_).view())) continue;
      text_.draw_fitted(text, canvas);
      if (!written_.push_back(Written{l.name, l.at})) [[unlikely]] return;
      continue;
    }
    if (near_same(l.name, l.at, 60 * unit) || !text_.prepare(l.name, l.rule.text, unit, false, &text)) continue;
    const float dot = l.rule.dot ? 3.2f * unit : 0;
    const Vec2 top = {l.at.x, l.rule.dot ? l.at.y + dot + 1.5f * unit : l.at.y - text.height() / 2};
    const Box box = {top.x - text.width() / 2 - pad, (l.rule.dot ? l.at.y - dot : top.y) - pad, top.x + text.width() / 2 + pad, top.y + text.height() + pad};
    if (!is_free(box) || !take(box, {})) continue;
    if (l.rule.dot) {
      coverage_.dot(l.at, dot + 1.2f * unit);
      coverage_.paint(0xFFFFFFFF, canvas.pixels, canvas.width);
      coverage_.dot(l.at, dot);
      coverage_.paint(l.rule.dot, canvas.pixels, canvas.width);
    }
    text_.draw(text, top, canvas);
    if (!written_.push_back(Written{l.name, l.at})) [[unlikely]] return;
  }
}

// ---- the picture --------------------------------------------------------------------------------------------------------------------------------------

bool MapPainter::paint(const MapCamera& camera, uint32_t width, uint32_t height, const bool* stop, paint::Pixmap* out, String* names) {
  if (width == 0 || height == 0 || width > Coverage::kMaxSide || height > Coverage::kMaxSide) [[unlikely]] return false;
  if ((out->width() != static_cast<int32_t>(width) || out->height() != static_cast<int32_t>(height)) && !out->create(static_cast<int32_t>(width), static_cast<int32_t>(height))) [[unlikely]] return false;
  const Canvas canvas = {out->pixels(), width, height};
  canvas.pixels.fill(kNoMapColor);
  const uint32_t side = camera.tile_side(), zoom = camera.tile_zoom();
  if (side == 0) [[unlikely]] return false;
  const double world = camera.world_side();
  const int64_t left = whole(camera.center.x * world + 0.5) - width / 2, top = whole(camera.center.y * world + 0.5) - height / 2, count = int64_t{1} << zoom;
  const int64_t x0 = floor_divide(left, side), x1 = floor_divide(left + width - 1, side);
  const int64_t first_y = floor_divide(top, side), last_y = floor_divide(top + height - 1, side);
  const int64_t y0 = first_y < 0 ? 0 : first_y, y1 = last_y >= count ? count - 1 : last_y;
  const uint64_t seen = y1 < y0 ? 0 : static_cast<uint64_t>((x1 - x0 + 1) * (y1 - y0 + 1));
  const uint64_t keep = seen * 4 < 24 ? 24 : seen * 4 > kMostPainted ? (seen > kMostPainted ? seen : kMostPainted) : seen * 4;
  while (tiles_.count() > keep) (void)tiles_.remove_at(0);
  const float unit = static_cast<float>(camera.scale_percent) / 100.0f;
  for (int64_t ty = y0; ty <= y1; ++ty)
    for (int64_t tx = x0; tx <= x1; ++tx) {
      if (stopped(stop)) return false;
      const PaintedTile* tile = painted({zoom, static_cast<uint32_t>(tx - floor_divide(tx, count) * count), static_cast<uint32_t>(ty)}, side, camera.zoom(), keep);
      if (!tile) [[unlikely]] return false;
      // The part of it that is in the view.
      const int64_t ox = tx * side - left, oy = ty * side - top;
      const int64_t from_x = ox < 0 ? 0 : ox, to_x = ox + side > width ? width : ox + side, from_y = oy < 0 ? 0 : oy, to_y = oy + side > height ? height : oy + side;
      const ArrayView<const uint32_t> pixels = tile->picture.pixels();
      for (int64_t y = from_y; y < to_y; ++y)
        canvas.pixels.subview(static_cast<uint64_t>(y) * width + static_cast<uint64_t>(from_x), static_cast<uint64_t>(to_x - from_x))
            .copy_from(pixels.subview(static_cast<uint64_t>(y - oy) * side + static_cast<uint64_t>(from_x - ox), static_cast<uint64_t>(to_x - from_x)));
    }
  // The names, of every tile the picture was made from once for each place it is seen at.
  struct Source {
    SharedPointer<DecodedTile> tile;
    int64_t x;
  };
  List<Source> sources(allocator_);
  labels_.clear(), label_points_.clear();
  for (int64_t ty = y0; ty <= y1; ++ty)
    for (int64_t tx = x0; tx <= x1; ++tx) {
      if (stopped(stop)) return false;
      const int64_t turn = floor_divide(tx, count);
      SharedPointer<DecodedTile> source = maps_.best({zoom, static_cast<uint32_t>(tx - turn * count), static_cast<uint32_t>(ty)});
      if (!source || !source->picture.empty()) continue;
      const uint32_t up = zoom - source->id.zoom;
      const int64_t x = turn * (count >> up) + source->id.x;
      bool known = false;
      for (const Source& s : sources.view()) known = known || (s.tile->id == source->id && s.x == x);
      if (known) continue;
      if (!sources.push_back(Source{source, x})) [[unlikely]] return false;
      const double larger = static_cast<double>(uint64_t{side} << up);
      collect_labels(*source, static_cast<double>(x) * larger - static_cast<double>(left), source->id.y * larger - static_cast<double>(top), larger, canvas, camera.zoom());
    }
  write_labels(canvas, unit, stop);      // (the views of names point into `sources`)
  if (names) {
    names->clear();
    for (const Written& w : written_.view())
      if (names->size() > kMostNameBytes || !names->append(w.name) || !names->push_back('\n')) break;
  }
  return !stopped(stop);
}

}  // namespace maps
