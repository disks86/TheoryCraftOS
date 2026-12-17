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

#include "Maps/Coverage.hpp"
#include "Math/FloatMath.hpp"

namespace maps {

namespace {

constexpr float kFar = 1 << 20;      // shapes reach no farther from the picture than this: the arithmetic stays exact enough

float limited(float v) { return v < -kFar ? -kFar : v > kFar ? kFar : v; }      // (NaN cannot come from whole-number tiles)
Vec2 between(Vec2 a, Vec2 b, float t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; }

// The corners of round ends and corners, an eighth of a turn apart.
constexpr Vec2 kCircle[8] = {{1, 0}, {0.70710678f, 0.70710678f}, {0, 1}, {-0.70710678f, 0.70710678f}, {-1, 0}, {-0.70710678f, -0.70710678f}, {0, -1}, {0.70710678f, -0.70710678f}};

}  // namespace

bool Coverage::resize(uint32_t width, uint32_t height) {
  width_ = height_ = 0;
  if (!width || !height || width > kMaxSide || height > kMaxSide) [[unlikely]] return false;
  sums_.clear();
  rows_.clear();
  if (!sums_.resize(uint64_t{width + 2} * height) || !rows_.resize(height)) [[unlikely]] return false;
  width_ = width, height_ = height;
  return true;
}

void Coverage::edge(Vec2 a, Vec2 b) {
  a = {limited(a.x), limited(a.y)}, b = {limited(b.x), limited(b.y)};
  const float bottom = static_cast<float>(height_), right = static_cast<float>(width_);
  if (a.y == b.y || (a.y <= 0 && b.y <= 0) || (a.y >= bottom && b.y >= bottom) || (a.x >= right && b.x >= right)) return;
  // Only the rows of the picture.
  const Vec2 from = a, to = b;
  const auto at_y = [&](float y) { return Vec2{between(from, to, (y - from.y) / (to.y - from.y)).x, y}; };
  if (a.y < 0) a = at_y(0);
  else if (a.y > bottom) a = at_y(bottom);
  if (b.y < 0) b = at_y(0);
  else if (b.y > bottom) b = at_y(bottom);
  // What is left of the picture covers its rows from the first pixel on; what is right of it covers nothing.
  if (a.x <= 0 && b.x <= 0) {
    clipped_edge({0, a.y}, {0, b.y});
    return;
  }
  if (a.x >= 0 && b.x >= 0 && a.x <= right && b.x <= right) {
    clipped_edge(a, b);
    return;
  }
  const auto at_x = [&](float x) { return Vec2{x, between(a, b, (x - a.x) / (b.x - a.x)).y}; };
  const bool turned = a.x > b.x;
  const Vec2 low = turned ? b : a, high = turned ? a : b;
  const Vec2 enter = low.x < 0 ? at_x(0) : low, leave = high.x > right ? at_x(right) : high;
  const auto put = [&](Vec2 p, Vec2 q) { turned ? clipped_edge(q, p) : clipped_edge(p, q); };
  if (low.x < 0) put({0, low.y}, enter);
  put(enter, leave);
}

void Coverage::clipped_edge(Vec2 a, Vec2 b) {
  if (a.y == b.y) return;
  const float direction = a.y < b.y ? 1.0f : -1.0f;
  const Vec2 top = a.y < b.y ? a : b, bottom = a.y < b.y ? b : a;
  const float slope = (bottom.x - top.x) / (bottom.y - top.y), right = static_cast<float>(width_);
  float x = top.x;
  const uint32_t first = static_cast<uint32_t>(top.y < 0 ? 0 : top.y), end_y = static_cast<uint32_t>(bottom.y) + 1, last = end_y < height_ ? end_y : height_;
  for (uint32_t y = first; y < last; ++y) {
    const float y0 = top.y > static_cast<float>(y) ? top.y : static_cast<float>(y), y1 = bottom.y < static_cast<float>(y + 1) ? bottom.y : static_cast<float>(y + 1);
    const float height = y1 - y0;
    if (height <= 0) continue;
    float next = x + slope * height;
    next = next < 0 ? 0 : next > right ? right : next;      // (rounding)
    const float covered = direction * height, x0 = x < next ? x : next, x1 = x < next ? next : x;
    x = next;
    const uint32_t from = static_cast<uint32_t>(x0), x1_floor = static_cast<uint32_t>(x1), to = x1_floor + (static_cast<float>(x1_floor) < x1);      // pixels [from, to)
    const ArrayView<float> row = sums_.view().subview(uint64_t{y} * stride(), stride());
    Row& touched = rows_[y];
    touched.first = touched.first < static_cast<int32_t>(from) ? touched.first : static_cast<int32_t>(from);
    const int32_t end = static_cast<int32_t>(to > from + 1 ? to : from + 1);
    touched.last = touched.last > end ? touched.last : end;
    if (to <= from + 1) {      // (within one pixel)
      const float middle = (x0 + x1) * 0.5f - static_cast<float>(from);
      row[from] += covered * (1 - middle);
      row[from + 1] += covered * middle;
      continue;
    }
    // Across several: a triangle in the first, a triangle's rest in the last, slices of equal size between.
    const float per_pixel = 1 / (x1 - x0), into = x0 - static_cast<float>(from), over = x1 - static_cast<float>(to) + 1;
    const float first_area = 0.5f * per_pixel * (1 - into) * (1 - into), last_area = 0.5f * per_pixel * over * over;
    row[from] += covered * first_area;
    if (to == from + 2) {
      row[from + 1] += covered * (1 - first_area - last_area);
    } else {
      const float second = per_pixel * (1.5f - into);
      row[from + 1] += covered * (second - first_area);
      for (float& sum : row.subview(from + 2, to - from - 3)) sum += covered * per_pixel;
      row[to - 1] += covered * (1 - (second + static_cast<float>(to - from - 3) * per_pixel) - last_area);
    }
    row[to] += covered * last_area;
  }
}

void Coverage::ring(ArrayView<const Vec2> points) {
  if (points.size() < 3) return;
  Vec2 before = points.back();
  for (const Vec2& p : points) {
    edge(before, p);
    before = p;
  }
}

void Coverage::dot(Vec2 c, float r) {
  Vec2 before = {c.x + kCircle[7].x * r, c.y + kCircle[7].y * r};
  for (const Vec2& k : kCircle) {
    const Vec2 p = {c.x + k.x * r, c.y + k.y * r};
    edge(before, p);
    before = p;
  }
}

void Coverage::line(ArrayView<const Vec2> points, float width) {
  const float r = width * 0.5f, w = static_cast<float>(width_), h = static_cast<float>(height_);
  if (points.empty() || r <= 0) return;
  const bool round = r > 0.7f;      // (a thinner line shows no corners)
  Vec2 before = points[0], along = {0, 0};
  bool had = false;
  for (const Vec2& p : points.dropped(1)) {
    const float dx = p.x - before.x, dy = p.y - before.y, squared = dx * dx + dy * dy;
    if (squared < 1e-6f) continue;
    const bool near = (before.x > -r || p.x > -r) && (before.x < w + r || p.x < w + r) && (before.y > -r || p.y > -r) && (before.y < h + r || p.y < h + r);
    const float length = static_cast<float>(fmath::sqrt(squared));
    const Vec2 unit = {dx / length, dy / length};
    if (near) {
      const Vec2 side = {-unit.y * r, unit.x * r};
      const Vec2 corners[4] = {{before.x - side.x, before.y - side.y}, {p.x - side.x, p.y - side.y}, {p.x + side.x, p.y + side.y}, {before.x + side.x, before.y + side.y}};
      ring(corners);
      // (a corner that hardly turns leaves no gap)
      if (round && (!had || unit.x * along.x + unit.y * along.y < 0.97f)) dot(before, r);
    }
    along = unit, had = true;
    before = p;
  }
  if (round && had) dot(before, r);
}

template <class F>
void Coverage::sweep(F&& pixel) {
  for (uint32_t y = 0; y < height_; ++y) {
    Row& touched = rows_[y];
    if (touched.last < 0) continue;
    const uint32_t first = static_cast<uint32_t>(touched.first), last = static_cast<uint32_t>(touched.last);
    const ArrayView<float> row = sums_.view().subview(uint64_t{y} * stride(), stride());
    float sum = 0;
    for (uint32_t x = first; x < width_ && (x <= last || sum > 0.002f || sum < -0.002f); ++x) {      // (behind the last edge the sum stays as it is: to the border if something is open there)
      sum += row[x];
      row[x] = 0;
      const float size = sum < 0 ? -sum : sum, value = (size < 1 ? size : 1) * 255 + 0.5f;
      pixel(y, x, static_cast<uint32_t>(value));
    }
    for (uint32_t x = width_; x <= last && x < stride(); ++x) row[x] = 0;
    touched = Row();
  }
}

void Coverage::paint(uint32_t color, ArrayView<uint32_t> pixels, uint32_t pitch) {
  if (pitch < width_ || pixels.size() < uint64_t{pitch} * height_) [[unlikely]] return;
  sweep([&](uint32_t y, uint32_t x, uint32_t coverage) {
    uint32_t& p = pixels[uint64_t{y} * pitch + x];
    if (coverage) p = lay_over(p, color, coverage);
  });
}

void Coverage::take_mask(ArrayView<uint8_t> out) {
  out.fill(0);
  if (out.size() < uint64_t{width_} * height_) [[unlikely]] return;
  sweep([&](uint32_t y, uint32_t x, uint32_t coverage) { out[uint64_t{y} * width_ + x] = static_cast<uint8_t>(coverage); });
}

}  // namespace maps
