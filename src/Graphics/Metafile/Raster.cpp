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

#include "Graphics/Metafile/Raster.hpp"

namespace graphics::metafile {

namespace {

constexpr double kCoordinateLimit = 1.0e7;   // device coordinates beyond this are clamped (the pixels there are never drawn)

double clamp_coordinate(double v) { return dclamp(v, -kCoordinateLimit, kCoordinateLimit); }

// The number of line segments that keep a Bezier within `tolerance` of its flattened form (Wang's bound).
uint32_t bezier_segments(PointF p0, PointF p1, PointF p2, PointF p3, double tolerance) {
  const PointF a = p0 - p1 * 2 + p2, b = p1 - p2 * 2 + p3;
  const double dd = dmax(length(a), length(b));
  const double n = dsqrt(dsqrt(dd * dd) * 0.75 / (tolerance > 1e-6 ? tolerance : 1e-6));   // sqrt(3 / 4 * max|d2| / tol)
  if (!(n == n)) return 1;
  const double c = dceil(n);
  return c < 1 ? 1 : (c > 1000 ? 1000 : static_cast<uint32_t>(c));
}

}  // namespace

bool Polygons::begin() {
  if (contours.count() > 0 && contours[contours.count() - 1].count == 0) return true;
  return contours.push_back(Contour{static_cast<uint32_t>(points.count()), 0, false});
}

bool Polygons::add(PointF p) {
  if (contours.count() == 0 && !begin()) [[unlikely]] return false;
  p.x = clamp_coordinate(p.x == p.x ? p.x : 0);
  p.y = clamp_coordinate(p.y == p.y ? p.y : 0);
  if (points.count() >= 0xFFFFFFF0u || !points.push_back(p)) [[unlikely]] return false;
  ++contours[contours.count() - 1].count;
  return true;
}

void Polygons::close() {
  if (contours.count() > 0) contours[contours.count() - 1].closed = true;
}

bool Polygons::add_contour(ArrayView<const PointF> p, bool closed) {
  if (p.size() == 0) return true;
  if (!contours.push_back(Contour{static_cast<uint32_t>(points.count()), 0, false})) [[unlikely]] return false;
  for (const PointF& q : p)
    if (!add(q)) [[unlikely]] return false;
  if (closed) close();
  return true;
}

bool Polygons::add_positive(ArrayView<const PointF> p) {
  const uint64_t n = p.size();
  if (n < 3) return true;
  double area = 0;
  for (uint64_t i = 0; i < n; ++i) area += cross(p[i], p[(i + 1) % n]);
  if (!contours.push_back(Contour{static_cast<uint32_t>(points.count()), 0, true})) [[unlikely]] return false;
  for (uint64_t i = 0; i < n; ++i)
    if (!add(area >= 0 ? p[i] : p[n - 1 - i])) [[unlikely]] return false;
  return true;
}

bool Polygons::append(const Polygons& other) {
  for (const Contour& c : other.contours)
    if (!add_contour(other.contour(c), c.closed)) [[unlikely]] return false;
  return true;
}

void Polygons::transform(const Matrix& m) {
  for (PointF& p : points) {
    const PointF q = m.apply(p);
    p = PointF{clamp_coordinate(q.x == q.x ? q.x : 0), clamp_coordinate(q.y == q.y ? q.y : 0)};
  }
}

bool Polygons::bounds(double* x0, double* y0, double* x1, double* y1) const {
  if (points.count() == 0) return false;
  double a = 1e300, b = 1e300, c = -1e300, d = -1e300;
  for (const PointF& p : points) {
    a = dmin(a, p.x), b = dmin(b, p.y), c = dmax(c, p.x), d = dmax(d, p.y);
  }
  *x0 = a, *y0 = b, *x1 = c, *y1 = d;
  return true;
}

bool add_bezier(Polygons* out, PointF p0, PointF p1, PointF p2, PointF p3, double tolerance) {
  const uint32_t n = bezier_segments(p0, p1, p2, p3, tolerance);
  for (uint32_t i = 1; i <= n; ++i) {
    const double t = static_cast<double>(i) / n, u = 1 - t;
    const double a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
    if (!out->add(PointF{a * p0.x + b * p1.x + c * p2.x + d * p3.x, a * p0.y + b * p1.y + c * p2.y + d * p3.y})) [[unlikely]] return false;
  }
  return true;
}

bool add_quadratic(Polygons* out, PointF p0, PointF p1, PointF p2, double tolerance) {
  return add_bezier(out, p0, p0 + (p1 - p0) * (2.0 / 3), p2 + (p1 - p2) * (2.0 / 3), p2, tolerance);
}

// --- the scan converter -------------------------------------------------------------------------------------------------------------

Rasterizer::Rasterizer(allocators::IAllocator& allocator)
    : allocator_(allocator), edges_(allocator), active_(allocator), crossings_(allocator), accumulator_(allocator), row_(allocator) {}

namespace {

template <typename T, typename Less>
void heap_sort(ArrayView<T> e, Less less) {
  const uint64_t n = e.size();
  if (n < 2) return;
  auto sift = [&](uint64_t root, uint64_t end) {
    while (root * 2 + 1 < end) {
      uint64_t child = root * 2 + 1;
      if (child + 1 < end && less(e[child], e[child + 1])) ++child;
      if (!less(e[root], e[child])) return;
      const T t = e[root];
      e[root] = e[child];
      e[child] = t;
      root = child;
    }
  };
  for (uint64_t start = n / 2; start > 0; --start) sift(start - 1, n);
  for (uint64_t end = n - 1; end > 0; --end) {
    const T t = e[0];
    e[0] = e[end];
    e[end] = t;
    sift(0, end);
  }
}

}  // namespace

bool Rasterizer::fill(const Polygons& polygons, FillRule rule, bool antialias, const IRect& box, CoverageSink& sink) {
  if (box.empty()) return true;
  edges_.clear();
  double min_y = 1e300, max_y = -1e300;
  for (const Polygons::Contour& c : polygons.contours) {
    if (c.count < 2) continue;
    const ArrayView<const PointF> p = polygons.contour(c);
    for (uint32_t i = 0; i < c.count; ++i) {
      const PointF a = p[i], b = p[i + 1 < c.count ? i + 1 : 0];
      if (a.y == b.y) continue;
      Edge e;
      if (a.y < b.y) e = Edge{a.x, a.y, b.y, (b.x - a.x) / (b.y - a.y), 1};
      else e = Edge{b.x, b.y, a.y, (a.x - b.x) / (a.y - b.y), -1};
      if (e.y1 <= box.top || e.y0 >= box.bottom) continue;
      min_y = dmin(min_y, e.y0);
      max_y = dmax(max_y, e.y1);
      if (!edges_.push_back(e)) [[unlikely]] return false;
    }
  }
  if (edges_.count() == 0) return true;
  heap_sort(edges_.view(), [](const Edge& a, const Edge& b) { return a.y0 < b.y0; });
  int32_t y_start = floor_i32(min_y), y_end = ceil_i32(max_y);
  if (y_start < box.top) y_start = box.top;
  if (y_end > box.bottom) y_end = box.bottom;
  const int64_t width = box.width();
  if (!accumulator_.resize(static_cast<uint64_t>(width) + 2) || !row_.resize(static_cast<uint64_t>(width))) [[unlikely]] return false;
  for (float& f : accumulator_) f = 0;
  active_.clear();
  const uint32_t samples = antialias ? kSubScanlines : 1;
  const float weight = 1.0f / static_cast<float>(samples);
  const double left = box.left, right = box.right;
  uint64_t next = 0;
  for (int32_t y = y_start; y < y_end; ++y) {
    int64_t lo = width, hi = -1;   // the accumulator cells touched
    for (uint32_t s = 0; s < samples; ++s) {
      const double sy = y + (s + 0.5) / samples;
      while (next < edges_.count() && edges_[next].y0 <= sy) {
        if (!active_.push_back(static_cast<uint32_t>(next))) [[unlikely]] return false;
        ++next;
      }
      crossings_.clear();
      uint64_t keep = 0;
      for (uint64_t k = 0; k < active_.count(); ++k) {
        const Edge& e = edges_[active_[k]];
        if (e.y1 <= sy) continue;
        active_[keep++] = active_[k];
        if (e.y0 > sy) continue;   // (an edge that starts lower on this row)
        if (!crossings_.push_back(Crossing{e.x0 + (sy - e.y0) * e.slope, e.direction})) [[unlikely]] return false;
      }
      while (active_.count() > keep) (void)active_.remove_at(active_.count() - 1);
      const uint64_t n = crossings_.count();
      if (n < 2) continue;
      if (n <= 32) {
        for (uint64_t i = 1; i < n; ++i) {   // (insertion sort: a row rarely has many crossings)
          const Crossing c = crossings_[i];
          uint64_t j = i;
          while (j > 0 && crossings_[j - 1].x > c.x) {
            crossings_[j] = crossings_[j - 1];
            --j;
          }
          crossings_[j] = c;
        }
      } else {
        heap_sort(crossings_.view(), [](const Crossing& a, const Crossing& b) { return a.x < b.x; });
      }
      int32_t wind = 0;
      double start = 0;
      for (uint64_t i = 0; i < n; ++i) {
        const bool was = rule == FillRule::Alternate ? (wind & 1) != 0 : wind != 0;
        wind = rule == FillRule::Alternate ? wind ^ 1 : wind + crossings_[i].direction;
        const bool now = rule == FillRule::Alternate ? (wind & 1) != 0 : wind != 0;
        if (!was && now) {
          start = crossings_[i].x;
          continue;
        }
        if (!(was && !now)) continue;
        double xa = dmax(start, left), xb = dmin(crossings_[i].x, right);
        if (!antialias) {   // the pixels whose centres lie in [xa, xb)
          xa = dceil(start - 0.5), xb = dceil(crossings_[i].x - 0.5);
          xa = dmax(xa, left), xb = dmin(xb, right);
        }
        if (!(xb > xa)) continue;
        const double ra = xa - left, rb = xb - left;
        const int64_t ia = static_cast<int64_t>(ra), ib = static_cast<int64_t>(rb);
        const float fa = static_cast<float>(ra - static_cast<double>(ia)), fb = static_cast<float>(rb - static_cast<double>(ib));
        accumulator_[uint64_t(ia)] += weight * (1 - fa);
        accumulator_[uint64_t(ia) + 1] += weight * fa;
        accumulator_[uint64_t(ib)] -= weight * (1 - fb);
        accumulator_[uint64_t(ib) + 1] -= weight * fb;
        lo = ia < lo ? ia : lo;
        hi = ib + 1 > hi ? ib + 1 : hi;
      }
    }
    if (hi < 0) {
      if (next >= edges_.count() && active_.count() == 0) break;
      continue;
    }
    if (hi > width) hi = width;
    float sum = 0;
    int64_t first = -1, last = -1;
    for (int64_t x = lo; x < hi; ++x) {
      sum += accumulator_[uint64_t(x)];
      accumulator_[uint64_t(x)] = 0;
      const float v = sum < 0 ? -sum : sum;
      const uint32_t c = v >= 0.998f ? 255u : static_cast<uint32_t>(v * 255.0f + 0.5f);
      row_[uint64_t(x)] = static_cast<uint8_t>(c);
      if (c) {
        if (first < 0) first = x;
        last = x;
      }
    }
    accumulator_[uint64_t(hi)] = 0;
    if (uint64_t(hi) + 1 < accumulator_.count()) accumulator_[uint64_t(hi) + 1] = 0;
    if (first >= 0) sink.row(y, static_cast<int32_t>(box.left + first), row_.view().subview(uint64_t(first), uint64_t(last - first + 1)));
  }
  return true;
}

// --- masks --------------------------------------------------------------------------------------------------------------------------

bool Mask::create(uint32_t width, uint32_t height, uint8_t value) {
  width_ = height_ = 0;
  if (!data_.resize(uint64_t{width} * height)) [[unlikely]] return false;
  width_ = width;
  height_ = height;
  data_.view().fill(value);
  box_ = value ? IRect{0, 0, int32_t(width), int32_t(height)} : IRect{};
  return true;
}

bool Mask::copy_from(const Mask& other) {
  if (!data_.resize(other.data_.count())) [[unlikely]] return false;
  (void)data_.view().copy_from(other.data_.view());
  width_ = other.width_;
  height_ = other.height_;
  box_ = other.box_;
  return true;
}

namespace {
class MaskWriter final : public CoverageSink {
 public:
  explicit MaskWriter(Mask& mask) : mask_(mask) {}
  void row(int32_t y, int32_t x0, ArrayView<const uint8_t> coverage) override {
    ArrayView<uint8_t> out = mask_.writable_row(y);
    (void)out.subview(uint64_t(x0), coverage.size()).copy_from(coverage);
    unite(&box_, IRect{x0, y, x0 + int32_t(coverage.size()), y + 1});
  }
  IRect box_;

 private:
  Mask& mask_;
};
}  // namespace

bool Mask::set_polygons(Rasterizer& raster, const Polygons& polygons, FillRule rule, bool antialias) {
  data_.view().fill(0);
  MaskWriter writer(*this);
  const bool ok = raster.fill(polygons, rule, antialias, IRect{0, 0, int32_t(width_), int32_t(height_)}, writer);
  box_ = writer.box_;
  return ok;
}

void Mask::set_rect(const IRect& r) {
  data_.view().fill(0);
  box_ = intersect(r, IRect{0, 0, int32_t(width_), int32_t(height_)});
  for (int32_t y = box_.top; y < box_.bottom; ++y) writable_row(y).subview(uint64_t(box_.left), uint64_t(box_.width())).fill(255);
}

void Mask::combine(const Mask& other, Op op) {
  if (other.width_ != width_ || other.height_ != height_) return;
  const uint64_t n = data_.count();
  ArrayView<uint8_t> a = data_.view();
  ArrayView<const uint8_t> b = other.data_.view();
  // Coverage as fractions: intersect a b, union a + b - a b, xor a + b - 2 a b, exclude a (1 - b), complement b (1 - a).
  for (uint64_t i = 0; i < n; ++i) {
    const uint32_t x = a[i], y = b[i], xy = div255(x * y);
    uint32_t r;
    switch (op) {
      case Op::Replace: r = y; break;
      case Op::Intersect: r = xy; break;
      case Op::Union: r = x + y - xy; break;
      case Op::Xor: r = x + y - 2 * xy; break;
      case Op::Exclude: r = x - xy; break;
      default: r = y - xy; break;
    }
    a[i] = static_cast<uint8_t>(r);
  }
  recompute_box();
}

void Mask::offset(int32_t dx, int32_t dy) {
  if (dx == 0 && dy == 0) return;
  const int32_t w = int32_t(width_), h = int32_t(height_);
  ArrayView<uint8_t> a = data_.view();
  // Rows in the order that never reads a row already written.
  for (int32_t k = 0; k < h; ++k) {
    const int32_t y = dy > 0 ? h - 1 - k : k, sy = y - dy;
    for (int32_t j = 0; j < w; ++j) {
      const int32_t x = dx > 0 ? w - 1 - j : j, sx = x - dx;
      a[uint64_t(y) * width_ + uint32_t(x)] = (sx >= 0 && sx < w && sy >= 0 && sy < h) ? a[uint64_t(sy) * width_ + uint32_t(sx)] : 0;
    }
  }
  recompute_box();
}

bool Mask::erode(allocators::IAllocator& allocator, uint32_t rx, uint32_t ry) {
  if (!valid() || (rx == 0 && ry == 0)) return true;
  // Each pass counts the set pixels in a row (or column) ending at each place from both sides: a pixel stays when both runs pass the
  // radius.
  List<uint32_t> before(allocator);
  if (!before.resize(width_ > height_ ? width_ : height_)) [[unlikely]] return false;
  const uint64_t w = width_;
  if (rx) {
    for (uint32_t y = 0; y < height_; ++y) {
      uint32_t run = 0;
      for (uint32_t x = 0; x < width_; ++x) {
        run = data_[y * w + x] ? run + 1 : 0;
        before[x] = run;
      }
      run = 0;
      for (uint32_t x = width_; x-- > 0;) {
        uint8_t& v = data_[y * w + x];
        run = v ? run + 1 : 0;
        v = (before[x] > rx && run > rx) ? v : 0;
      }
    }
  }
  if (ry) {
    for (uint32_t x = 0; x < width_; ++x) {
      uint32_t run = 0;
      for (uint32_t y = 0; y < height_; ++y) {
        run = data_[y * w + x] ? run + 1 : 0;
        before[y] = run;
      }
      run = 0;
      for (uint32_t y = height_; y-- > 0;) {
        uint8_t& v = data_[y * w + x];
        run = v ? run + 1 : 0;
        v = (before[y] > ry && run > ry) ? v : 0;
      }
    }
  }
  recompute_box();
  return true;
}

void Mask::recompute_box() {
  box_ = IRect{};
  for (int32_t y = 0; y < int32_t(height_); ++y) {
    const ArrayView<const uint8_t> r = row(y);
    int32_t first = -1, last = -1;
    for (uint32_t x = 0; x < width_; ++x) {
      if (!r[x]) continue;
      if (first < 0) first = int32_t(x);
      last = int32_t(x);
    }
    if (first >= 0) unite(&box_, IRect{first, y, last + 1, y + 1});
  }
}

}  // namespace graphics::metafile
