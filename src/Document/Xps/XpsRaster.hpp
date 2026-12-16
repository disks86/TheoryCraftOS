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

// The vector side of the XPS renderer: affine matrices in XPS's order, paths of lines and Bezier curves (elliptical arcs become cubic
// curves when they are added), the abbreviated geometry syntax of ECMA-388 section 14.2 (every command: F0 F1 M L H V C Q S A Z, absolute
// and relative, implicit repeats, scientific numbers), flattening to polygons within a device tolerance, the stroker (thickness, joins
// with the miter limit, the four cap shapes at the start, the end and the dashes, dash arrays and offsets), and an anti-aliased scanline
// rasterizer with the even-odd and non-zero rules.
//
// Everything is allocator backed and bounded: a path has at most kMaxPathPoints points after flattening, numbers that are not finite
// are refused, and coordinates are clamped far outside any page so that the rasterizer's fixed-point arithmetic cannot overflow.
#pragma once
#include "Document/Xps/XpsTypes.hpp"
#include "ObjectContainer/List.hpp"

namespace document::xps {

constexpr uint32_t kMaxPathPoints = 4u << 20;
constexpr double kPi = 3.14159265358979323846;

double xps_atan2(double y, double x);
double xps_sqrt(double x);
double xps_sin(double x);
double xps_cos(double x);

struct Point {
  double x = 0, y = 0;
};

// XPS's matrix "m11,m12,m21,m22,dx,dy": x' = m11 x + m21 y + dx, y' = m12 x + m22 y + dy.
struct Matrix {
  double m11 = 1, m12 = 0, m21 = 0, m22 = 1, dx = 0, dy = 0;
  Point apply(Point p) const { return {m11 * p.x + m21 * p.y + dx, m12 * p.x + m22 * p.y + dy}; }
  Point apply_vector(Point p) const { return {m11 * p.x + m21 * p.y, m12 * p.x + m22 * p.y}; }
  // This matrix first, then `then`.
  Matrix then(const Matrix& t) const {
    return {m11 * t.m11 + m12 * t.m21, m11 * t.m12 + m12 * t.m22, m21 * t.m11 + m22 * t.m21, m21 * t.m12 + m22 * t.m22,
            dx * t.m11 + dy * t.m21 + t.dx, dx * t.m12 + dy * t.m22 + t.dy};
  }
  double determinant() const { return m11 * m22 - m12 * m21; }
  [[nodiscard]] bool invert(Matrix* out) const;
  // The largest factor by which the matrix stretches a length (for flattening tolerances and pen sizes).
  double max_scale() const;
  static Matrix translate(double x, double y) { return {1, 0, 0, 1, x, y}; }
  static Matrix scale(double x, double y) { return {x, 0, 0, y, 0, 0}; }
};

// Numbers of the XPS grammars: [+-] digits [. digits] [(e|E) [+-] digits], or a leading '.'. Skips blanks and one comma before.
[[nodiscard]] bool parse_number(StringView* text, double* out);
// "m11,m12,m21,m22,dx,dy".
[[nodiscard]] bool parse_matrix(StringView text, Matrix* out);
// "x,y".
[[nodiscard]] bool parse_point(StringView text, Point* out);

// A path: figures of lines and Bezier curves in user space.
class PathData {
 public:
  enum class Verb : uint8_t { Move, Line, Quad, Cubic, Close };
  struct Element {
    Verb verb;
    bool stroked;   // the segment is stroked (IsStroked)
    bool corner;    // a segment of its own (not a piece of one arc): its start is a join
  };
  explicit PathData(allocators::IAllocator& allocator) : elements_(allocator), points_(allocator), figure_filled_(allocator) {}

  void clear();
  bool empty() const { return elements_.count() == 0; }
  bool nonzero = false;   // FillRule: NonZero (F1); EvenOdd (F0) otherwise

  // Each returns false if memory ran out or the path is too big. move_to starts a figure (`filled`: IsFilled).
  [[nodiscard]] bool move_to(Point p, bool filled = true);
  [[nodiscard]] bool line_to(Point p, bool stroked = true, bool corner = true);
  [[nodiscard]] bool quad_to(Point c, Point p, bool stroked = true);
  [[nodiscard]] bool cubic_to(Point c1, Point c2, Point p, bool stroked = true, bool corner = true);
  // The SVG/XPS elliptical arc from the current point to `p`.
  [[nodiscard]] bool arc_to(double rx, double ry, double rotation_degrees, bool large, bool clockwise, Point p, bool stroked = true);
  [[nodiscard]] bool close();
  [[nodiscard]] bool append(const PathData& other, const Matrix& m);
  // Takes every point through `m`.
  void transform(const Matrix& m);
  bool has_current() const { return has_current_; }
  Point current() const { return current_; }

  ArrayView<const Element> elements() const { return elements_.view(); }
  ArrayView<const Point> points() const { return points_.view(); }
  ArrayView<const uint8_t> figure_filled() const { return figure_filled_.view(); }
  bool bounds(Point* min, Point* max) const;

 private:
  [[nodiscard]] bool add(Verb verb, bool stroked, bool corner, ArrayView<const Point> pts);
  List<Element> elements_;
  List<Point> points_;
  List<uint8_t> figure_filled_;   // one per Move
  Point current_, start_;
  bool has_current_ = false;
};

// The abbreviated geometry syntax (Path Data="...", Clip="...", PathGeometry Figures="...") appended to `out`; the fill rule it names
// (F0, F1) is set. Damaged for anything the grammar does not allow.
[[nodiscard]] Status parse_path_data(StringView data, PathData* out);

// Flattened polygons: contours of points (in whatever space the path was taken into).
struct Polygons {
  explicit Polygons(allocators::IAllocator& allocator) : points(allocator), ends(allocator), stroked(allocator), corners(allocator), closed(allocator) {}
  void clear() {
    points.clear();
    ends.clear();
    stroked.clear();
    corners.clear();
    closed.clear();
  }
  // A contour of `count` points that winds the positive way (reversed if it does not), not stroked.
  [[nodiscard]] bool add_contour(const Point* pts, uint32_t count);
  List<Point> points;
  List<uint32_t> ends;      // one past the last point of each contour
  List<uint8_t> stroked;    // per point: the edge that ends at it is stroked
  List<uint8_t> corners;    // per point: a join (not a point inside a flattened curve)
  List<uint8_t> closed;     // per contour: the figure was closed (Z or IsClosed)
};

// Flattens `path` after taking it through `m`, with curves within `tolerance` (in the output space). Figures that are not filled are left out
// when `fill` is set. False if memory ran out or there would be too many points.
[[nodiscard]] bool flatten(const PathData& path, const Matrix& m, double tolerance, bool fill, Polygons* out);

enum class LineCap : uint8_t { Flat, Square, Round, Triangle };
enum class LineJoin : uint8_t { Miter, Bevel, Round };

struct Pen {
  double thickness = 1;
  LineCap start_cap = LineCap::Flat, end_cap = LineCap::Flat, dash_cap = LineCap::Flat;
  LineJoin join = LineJoin::Miter;
  double miter_limit = 10;                    // the miter's length over half the thickness
  bool drop_long_miters = false;              // beyond the limit, a bevel takes the miter's place (PDF) instead of the part up to the limit (XPS)
  bool only_round_dots = false;               // a figure without length shows round caps only (PDF)
  double dashes[32] = {};                     // in multiples of the thickness
  uint32_t dash_count = 0;
  double dash_offset = 0;                     // in multiples of the thickness
};

// The outline of `path` stroked with `pen`, in the path's own space (`tolerance` there), as polygons that all wind the same way: fill them
// with the non-zero rule. False if memory ran out or the outline would be too big.
[[nodiscard]] bool stroke_path(const PathData& path, const Pen& pen, double tolerance, allocators::IAllocator& allocator, Polygons* out);

// Pixels [x0, x1) x [y0, y1).
struct IRect {
  int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
  bool empty() const { return x1 <= x0 || y1 <= y0; }
  IRect intersect(const IRect& o) const {
    IRect r{x0 > o.x0 ? x0 : o.x0, y0 > o.y0 ? y0 : o.y0, x1 < o.x1 ? x1 : o.x1, y1 < o.y1 ? y1 : o.y1};
    if (r.empty()) r = IRect{};
    return r;
  }
};

// Where the rasterizer puts its coverage: one call per row that has some, `coverage[i]` (0..255) for pixel x0 + i, x0..x1 inside the clip.
class ICoverageSink {
 public:
  virtual void row(int32_t y, int32_t x0, int32_t x1, const uint8_t* coverage) = 0;

 protected:
  ~ICoverageSink() = default;
};

// Anti-aliased scan conversion: 16 sub-scanlines per pixel row, exact horizontal coverage at each (the area between the crossings),
// so a straight edge is right to within 1/16 of a pixel vertically and 1/256 horizontally.
class Rasterizer {
 public:
  static constexpr uint32_t kSubRows = 16;
  explicit Rasterizer(allocators::IAllocator& allocator) : allocator_(allocator), edges_(allocator), active_(allocator), crossings_(allocator), cells_(allocator), coverage_(allocator), buckets_(allocator) {}
  [[nodiscard]] bool fill(const Polygons& polygons, bool nonzero, const IRect& clip, ICoverageSink& sink);

 private:
  struct Edge {
    double x0, y0, slope, y1;   // top point, dx/dy, bottom
    int32_t dir;
    uint32_t next;              // bucket chain
  };
  struct Crossing {
    int32_t x;                  // 24.8 fixed
    int32_t dir;
  };
  allocators::IAllocator& allocator_;
  List<Edge> edges_;
  List<uint32_t> active_;
  List<Crossing> crossings_;
  List<int32_t> cells_;
  List<uint8_t> coverage_;
  List<uint32_t> buckets_;
};

}  // namespace document::xps
