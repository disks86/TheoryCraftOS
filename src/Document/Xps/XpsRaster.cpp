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

#include "Document/Xps/XpsRaster.hpp"
#include "Math/FloatMath.hpp"
#include "Proofing/Sort.hpp"

namespace document::xps {

namespace {

constexpr double kCoordLimit = 4194304.0;   // 2^22: far outside any page at any resolution; keeps 24.8 fixed point in int32

double clampd(double v, double lo, double hi) { return !(v > lo) ? lo : (v > hi ? hi : v); }   // NaN -> lo
double absd(double v) { return v < 0 ? -v : v; }
bool finite(double v) { return v == v && v < 1e300 && v > -1e300; }

double atan_unit(double x) {   // |x| <= 1
  // Two halvings (atan x = 2 atan(x / (1 + sqrt(1 + x^2)))) bring |x| under 0.2; the series then converges fast.
  double y = x / (1 + xps_sqrt(1 + x * x));
  y = y / (1 + xps_sqrt(1 + y * y));
  const double y2 = y * y;
  double term = y, sum = 0;
  for (int k = 0; k < 12; ++k) {
    sum += term / (2 * k + 1);
    term *= -y2;
  }
  return 4 * sum;
}

}  // namespace

double xps_sqrt(double x) { return fmath::sqrt(x); }
double xps_sin(double x) { return fmath::sin(x); }
double xps_cos(double x) { return fmath::cos(x); }

double xps_atan2(double y, double x) {
  if (x == 0 && y == 0) return 0;
  const double ax = absd(x), ay = absd(y);
  double a = ay <= ax ? atan_unit(ay / ax) : kPi / 2 - atan_unit(ax / ay);
  if (x < 0) a = kPi - a;
  return y < 0 ? -a : a;
}

bool Matrix::invert(Matrix* out) const {
  const double det = determinant();
  if (!(absd(det) > 1e-300) || !finite(det)) return false;
  const double inv = 1.0 / det;
  out->m11 = m22 * inv;
  out->m12 = -m12 * inv;
  out->m21 = -m21 * inv;
  out->m22 = m11 * inv;
  out->dx = (m21 * dy - m22 * dx) * inv;
  out->dy = (m12 * dx - m11 * dy) * inv;
  return true;
}

double Matrix::max_scale() const {
  // The largest singular value: sqrt of the largest eigenvalue of M^T M.
  const double a = m11 * m11 + m12 * m12, b = m11 * m21 + m12 * m22, c = m21 * m21 + m22 * m22;
  const double t = (a + c) / 2, d = xps_sqrt(((a - c) / 2) * ((a - c) / 2) + b * b);
  return xps_sqrt(t + d);
}

// ---- Numbers ----------------------------------------------------------------------------------------------------------------

namespace {
bool blank(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }
void skip_blanks(StringView* t) {
  uint64_t i = 0;
  while (i < t->size() && blank((*t)[i])) ++i;
  *t = t->without_prefix(i);
}
}  // namespace

bool parse_number(StringView* text, double* out) {
  skip_blanks(text);
  if (text->starts_with(',')) {
    *text = text->without_prefix(1);
    skip_blanks(text);
  }
  const StringView t = *text;
  uint64_t i = 0;
  bool negative = false;
  if (i < t.size() && (t[i] == '+' || t[i] == '-')) negative = t[i++] == '-';
  double value = 0;
  bool digits = false;
  while (i < t.size() && uint32_t(t[i] - '0') < 10) {
    value = value * 10 + (t[i++] - '0');
    digits = true;
  }
  if (i < t.size() && t[i] == '.') {
    ++i;
    double scale = 0.1;
    while (i < t.size() && uint32_t(t[i] - '0') < 10) {
      value += (t[i++] - '0') * scale;
      scale *= 0.1;
      digits = true;
    }
  }
  if (!digits) return false;
  if (i < t.size() && (t[i] == 'e' || t[i] == 'E')) {
    uint64_t j = i + 1;
    bool eneg = false;
    if (j < t.size() && (t[j] == '+' || t[j] == '-')) eneg = t[j++] == '-';
    int32_t e = 0;
    bool edigits = false;
    while (j < t.size() && uint32_t(t[j] - '0') < 10) {
      e = e < 10000 ? e * 10 + (t[j] - '0') : e;
      ++j;
      edigits = true;
    }
    if (edigits) {
      i = j;
      if (e > 300) e = 300;
      double p = 1;
      for (int32_t k = 0; k < e; ++k) p *= 10;
      value = eneg ? value / p : value * p;
    }
  }
  if (!finite(value)) [[unlikely]] return false;
  *out = negative ? -value : value;
  *text = t.without_prefix(i);
  return true;
}

bool parse_matrix(StringView text, Matrix* out) {
  double v[6];
  for (double& d : v)
    if (!parse_number(&text, &d)) [[unlikely]] return false;
  skip_blanks(&text);
  if (!text.empty()) [[unlikely]] return false;
  *out = Matrix{v[0], v[1], v[2], v[3], v[4], v[5]};
  return true;
}

bool parse_point(StringView text, Point* out) {
  double x, y;
  if (!parse_number(&text, &x) || !parse_number(&text, &y)) [[unlikely]] return false;
  skip_blanks(&text);
  if (!text.empty()) [[unlikely]] return false;
  *out = {x, y};
  return true;
}

// ---- Paths ------------------------------------------------------------------------------------------------------------------

void PathData::clear() {
  elements_.clear();
  points_.clear();
  figure_filled_.clear();
  has_current_ = false;
  current_ = start_ = Point{};
  nonzero = false;
}

bool PathData::add(Verb verb, bool stroked, bool corner, ArrayView<const Point> pts) {
  if (points_.count() + pts.size() > kMaxPathPoints) [[unlikely]] return false;
  for (const Point& p : pts)
    if (!finite(p.x) || !finite(p.y)) [[unlikely]] return false;
  if (!elements_.push_back(Element{verb, stroked, corner})) [[unlikely]] return false;
  if (!points_.append(pts)) [[unlikely]] return false;
  if (!pts.empty()) current_ = pts[pts.size() - 1];
  return true;
}

bool PathData::move_to(Point p, bool filled) {
  if (!add(Verb::Move, false, true, ArrayView<const Point>(&p, 1)) || !figure_filled_.push_back(filled ? 1 : 0)) [[unlikely]] return false;
  start_ = p;
  has_current_ = true;
  return true;
}

bool PathData::line_to(Point p, bool stroked, bool corner) {
  if (!has_current_ && !move_to(current_)) [[unlikely]] return false;
  return add(Verb::Line, stroked, corner, ArrayView<const Point>(&p, 1));
}

bool PathData::quad_to(Point c, Point p, bool stroked) {
  if (!has_current_ && !move_to(current_)) [[unlikely]] return false;
  const Point pts[2] = {c, p};
  return add(Verb::Quad, stroked, true, ArrayView<const Point>(pts, 2));
}

bool PathData::cubic_to(Point c1, Point c2, Point p, bool stroked, bool corner) {
  if (!has_current_ && !move_to(current_)) [[unlikely]] return false;
  const Point pts[3] = {c1, c2, p};
  return add(Verb::Cubic, stroked, corner, ArrayView<const Point>(pts, 3));
}

bool PathData::close() {
  if (!has_current_) return true;
  if (!add(Verb::Close, true, true, ArrayView<const Point>())) [[unlikely]] return false;
  current_ = start_;
  has_current_ = false;   // the next drawing command starts a figure at the start point
  return true;
}

bool PathData::arc_to(double rx, double ry, double rotation, bool large, bool clockwise, Point p, bool stroked) {
  if (!has_current_ && !move_to(current_)) [[unlikely]] return false;
  const Point p0 = current_;
  rx = absd(rx);
  ry = absd(ry);
  if ((p0.x == p.x && p0.y == p.y)) return true;   // SVG F.6.2: no arc
  if (rx == 0 || ry == 0 || !finite(rx) || !finite(ry)) return line_to(p, stroked);
  const double phi = rotation * kPi / 180.0, cphi = xps_cos(phi), sphi = xps_sin(phi);
  const double hx = (p0.x - p.x) / 2, hy = (p0.y - p.y) / 2;
  const double x1 = cphi * hx + sphi * hy, y1 = -sphi * hx + cphi * hy;
  const double lambda = (x1 * x1) / (rx * rx) + (y1 * y1) / (ry * ry);
  if (lambda > 1) {
    const double s = xps_sqrt(lambda);
    rx *= s;
    ry *= s;
  }
  const double num = rx * rx * ry * ry - rx * rx * y1 * y1 - ry * ry * x1 * x1, den = rx * rx * y1 * y1 + ry * ry * x1 * x1;
  double coef = den > 0 && num > 0 ? xps_sqrt(num / den) : 0;
  if (large == clockwise) coef = -coef;
  const double cx1 = coef * rx * y1 / ry, cy1 = -coef * ry * x1 / rx;
  const double cx = cphi * cx1 - sphi * cy1 + (p0.x + p.x) / 2, cy = sphi * cx1 + cphi * cy1 + (p0.y + p.y) / 2;
  const double ux = (x1 - cx1) / rx, uy = (y1 - cy1) / ry, vx = (-x1 - cx1) / rx, vy = (-y1 - cy1) / ry;
  const double theta1 = xps_atan2(uy, ux);
  double delta = xps_atan2(ux * vy - uy * vx, ux * vx + uy * vy);
  if (!clockwise && delta > 0) delta -= 2 * kPi;
  else if (clockwise && delta < 0) delta += 2 * kPi;
  uint32_t segments = static_cast<uint32_t>(absd(delta) / (kPi / 2) + 0.999999);
  if (segments == 0) segments = 1;
  if (segments > 8) segments = 8;
  const double step = delta / segments;
  const double k = 4.0 / 3.0 * (xps_sin(step / 4) / xps_cos(step / 4));
  double a = theta1;
  for (uint32_t i = 0; i < segments; ++i) {
    const double b = a + step;
    const double ca = xps_cos(a), sa = xps_sin(a), cb = xps_cos(b), sb = xps_sin(b);
    auto map = [&](double ex, double ey) { return Point{cphi * rx * ex - sphi * ry * ey + cx, sphi * rx * ex + cphi * ry * ey + cy}; };
    const Point c1 = map(ca - k * sa, sa + k * ca), c2 = map(cb + k * sb, sb - k * cb);
    const Point end = i + 1 == segments ? p : map(cb, sb);
    if (!cubic_to(c1, c2, end, stroked, i == 0)) [[unlikely]] return false;
    a = b;
  }
  return true;
}

bool PathData::append(const PathData& other, const Matrix& m) {
  uint64_t pi = 0, fi = 0;
  for (const Element& e : other.elements_) {
    const uint32_t n = e.verb == Verb::Move || e.verb == Verb::Line ? 1 : e.verb == Verb::Quad ? 2 : e.verb == Verb::Cubic ? 3 : 0;
    Point pts[3];
    for (uint32_t i = 0; i < n; ++i) {
      if (pi >= other.points_.count()) [[unlikely]] return false;
      pts[i] = m.apply(other.points_[pi++]);
    }
    bool ok = true;
    switch (e.verb) {
      case Verb::Move: ok = move_to(pts[0], fi < other.figure_filled_.count() ? other.figure_filled_[fi++] != 0 : true); break;
      case Verb::Line: ok = line_to(pts[0], e.stroked, e.corner); break;
      case Verb::Quad: ok = quad_to(pts[0], pts[1], e.stroked); break;
      case Verb::Cubic: ok = cubic_to(pts[0], pts[1], pts[2], e.stroked, e.corner); break;
      case Verb::Close: ok = close(); break;
    }
    if (!ok) [[unlikely]] return false;
  }
  return true;
}

void PathData::transform(const Matrix& m) {
  for (Point& p : points_.view()) p = m.apply(p);
  current_ = m.apply(current_);
  start_ = m.apply(start_);
}

bool PathData::bounds(Point* min, Point* max) const {
  if (points_.count() == 0) return false;
  Point lo = points_[0], hi = points_[0];
  for (const Point& p : points_) {
    lo.x = p.x < lo.x ? p.x : lo.x;
    lo.y = p.y < lo.y ? p.y : lo.y;
    hi.x = p.x > hi.x ? p.x : hi.x;
    hi.y = p.y > hi.y ? p.y : hi.y;
  }
  *min = lo;
  *max = hi;
  return true;
}

// ---- The abbreviated syntax -------------------------------------------------------------------------------------------------

Status parse_path_data(StringView data, PathData* out) {
  StringView t = data;
  skip_blanks(&t);
  if (t.size() >= 2 && t[0] == 'F' && (t[1] == '0' || t[1] == '1')) {
    out->nonzero = t[1] == '1';
    t = t.without_prefix(2);
  }
  char command = 0;
  Point last_control{};
  char last_command = 0;
  bool first = true;
  for (;;) {
    skip_blanks(&t);
    if (t.empty()) break;
    const char c = t[0];
    const bool letter = (uint32_t((c | 0x20) - 'a') < 26);
    if (letter) {
      command = c;
      t = t.without_prefix(1);
      if (first && command != 'M' && command != 'm') [[unlikely]] return Status::Damaged;   // a path begins with a move
    } else if (command == 0 || command == 'Z' || command == 'z') {
      return Status::Damaged;   // numbers with no command to repeat
    } else if (t.starts_with(',')) {
      t = t.without_prefix(1);   // (a comma between repeated parameter sets)
    }
    first = false;
    const bool rel = command >= 'a';
    const Point cur = out->current();
    auto num = [&](double* v) { return parse_number(&t, v); };
    auto pt = [&](Point* p) {
      double x, y;
      if (!num(&x) || !num(&y)) return false;
      *p = rel ? Point{cur.x + x, cur.y + y} : Point{x, y};
      return true;
    };
    bool ok = true;
    switch (command | 0x20) {
      case 'm': {
        Point p;
        if (!pt(&p)) [[unlikely]] return Status::Damaged;
        ok = out->move_to(p);
        command = rel ? 'l' : 'L';   // further pairs are lines
        break;
      }
      case 'l': {
        Point p;
        if (!pt(&p)) [[unlikely]] return Status::Damaged;
        ok = out->line_to(p);
        break;
      }
      case 'h': {
        double x;
        if (!num(&x)) [[unlikely]] return Status::Damaged;
        ok = out->line_to(Point{rel ? cur.x + x : x, cur.y});
        break;
      }
      case 'v': {
        double y;
        if (!num(&y)) [[unlikely]] return Status::Damaged;
        ok = out->line_to(Point{cur.x, rel ? cur.y + y : y});
        break;
      }
      case 'c': {
        Point c1, c2, p;
        if (!pt(&c1) || !pt(&c2) || !pt(&p)) [[unlikely]] return Status::Damaged;
        ok = out->cubic_to(c1, c2, p);
        last_control = c2;
        break;
      }
      case 's': {
        Point c2, p;
        if (!pt(&c2) || !pt(&p)) [[unlikely]] return Status::Damaged;
        const bool smooth = (last_command | 0x20) == 'c' || (last_command | 0x20) == 's';
        const Point c1 = smooth ? Point{2 * cur.x - last_control.x, 2 * cur.y - last_control.y} : cur;
        ok = out->cubic_to(c1, c2, p);
        last_control = c2;
        break;
      }
      case 'q': {
        Point c1, p;
        if (!pt(&c1) || !pt(&p)) [[unlikely]] return Status::Damaged;
        ok = out->quad_to(c1, p);
        break;
      }
      case 'a': {
        double rx, ry, rot, large, sweep;
        Point p;
        if (!num(&rx) || !num(&ry) || !num(&rot) || !num(&large) || !num(&sweep) || !pt(&p)) [[unlikely]] return Status::Damaged;
        if ((large != 0 && large != 1) || (sweep != 0 && sweep != 1)) [[unlikely]] return Status::Damaged;
        ok = out->arc_to(rx, ry, rot, large != 0, sweep != 0, p);
        break;
      }
      case 'z':
        ok = out->close();
        break;
      default:
        return Status::Damaged;
    }
    if (!ok) [[unlikely]] return Status::OutOfMemory;
    last_command = command;
  }
  return Status::Ok;
}

// ---- Flattening ---------------------------------------------------------------------------------------------------------------

namespace {

struct Flattener {
  Polygons& out;
  double tolerance;
  bool contour_open = false;
  bool push(Point p, bool stroked, bool corner) {
    if (out.points.count() >= kMaxPathPoints) [[unlikely]] return false;
    p.x = clampd(p.x, -kCoordLimit, kCoordLimit);
    p.y = clampd(p.y, -kCoordLimit, kCoordLimit);
    return out.points.push_back(p) && out.stroked.push_back(stroked ? 1 : 0) && out.corners.push_back(corner ? 1 : 0);
  }
  uint32_t pieces(double dd) const {
    // Wang's bound: n segments keep the curve within tolerance when n^2 >= dd / (8 tol) (dd: twice the largest second difference).
    const double n2 = dd / (8 * tolerance);
    if (!(n2 > 1)) return 1;
    double n = xps_sqrt(n2) + 1;
    return n > 512 ? 512 : static_cast<uint32_t>(n);
  }
};

double len(Point a) { return xps_sqrt(a.x * a.x + a.y * a.y); }

}  // namespace

bool Polygons::add_contour(const Point* pts, uint32_t count) {
  if (count < 3) return true;
  double area = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const Point a = pts[i], b = pts[(i + 1) % count];
    area += a.x * b.y - b.x * a.y;
  }
  if (points.count() + count > kMaxPathPoints) [[unlikely]] return false;
  for (uint32_t i = 0; i < count; ++i) {
    const Point p = area >= 0 ? pts[i] : pts[count - 1 - i];
    const Point q{clampd(p.x, -kCoordLimit, kCoordLimit), clampd(p.y, -kCoordLimit, kCoordLimit)};
    if (!points.push_back(q) || !stroked.push_back(0) || !corners.push_back(1)) [[unlikely]] return false;
  }
  return ends.push_back(static_cast<uint32_t>(points.count())) && closed.push_back(1);
}

bool flatten(const PathData& path, const Matrix& m, double tolerance, bool fill, Polygons* out) {
  if (!(tolerance > 1e-9)) tolerance = 1e-9;
  Flattener f{*out, tolerance};
  const ArrayView<const Point> pts = path.points();
  const ArrayView<const uint8_t> filled = path.figure_filled();
  uint64_t pi = 0, fi = 0;
  bool skip = false;
  Point cur{};
  auto end_contour = [&](bool closed) {
    if (!f.contour_open) return true;
    f.contour_open = false;
    const uint32_t start = out->ends.count() ? out->ends[out->ends.count() - 1] : 0;
    if (out->points.count() == start) return true;
    return out->ends.push_back(static_cast<uint32_t>(out->points.count())) && out->closed.push_back(closed ? 1 : 0);
  };
  for (const PathData::Element& e : path.elements()) {
    const uint32_t n = e.verb == PathData::Verb::Move || e.verb == PathData::Verb::Line ? 1 : e.verb == PathData::Verb::Quad ? 2 : e.verb == PathData::Verb::Cubic ? 3 : 0;
    Point p[3];
    for (uint32_t i = 0; i < n; ++i) {
      if (pi >= pts.size()) [[unlikely]] return false;
      p[i] = m.apply(pts[pi++]);
    }
    // The end of a segment is a join, unless the next one carries it on (pieces of one arc).
    if (!e.corner && e.verb != PathData::Verb::Move && out->corners.count() != 0) out->corners[out->corners.count() - 1] = 0;
    switch (e.verb) {
      case PathData::Verb::Move:
        if (!end_contour(false)) [[unlikely]] return false;
        skip = fill && fi < filled.size() && filled[fi] == 0;
        ++fi;
        cur = p[0];
        if (!skip) {
          f.contour_open = true;
          if (!f.push(cur, false, true)) [[unlikely]] return false;
        }
        break;
      case PathData::Verb::Line:
        if (!skip && !f.push(p[0], e.stroked, true)) [[unlikely]] return false;
        cur = p[0];
        break;
      case PathData::Verb::Quad: {
        const Point d{cur.x - 2 * p[0].x + p[1].x, cur.y - 2 * p[0].y + p[1].y};
        const uint32_t k = f.pieces(2 * len(d));
        for (uint32_t i = 1; i <= k && !skip; ++i) {
          const double t = static_cast<double>(i) / k, u = 1 - t;
          const Point q{u * u * cur.x + 2 * u * t * p[0].x + t * t * p[1].x, u * u * cur.y + 2 * u * t * p[0].y + t * t * p[1].y};
          if (!f.push(i == k ? p[1] : q, e.stroked, i == k)) [[unlikely]] return false;
        }
        cur = p[1];
        break;
      }
      case PathData::Verb::Cubic: {
        const Point d1{cur.x - 2 * p[0].x + p[1].x, cur.y - 2 * p[0].y + p[1].y}, d2{p[0].x - 2 * p[1].x + p[2].x, p[0].y - 2 * p[1].y + p[2].y};
        const double dd = len(d1) > len(d2) ? len(d1) : len(d2);
        const uint32_t k = f.pieces(6 * dd);
        for (uint32_t i = 1; i <= k && !skip; ++i) {
          const double t = static_cast<double>(i) / k, u = 1 - t;
          const double a = u * u * u, b = 3 * u * u * t, c = 3 * u * t * t, d = t * t * t;
          const Point q{a * cur.x + b * p[0].x + c * p[1].x + d * p[2].x, a * cur.y + b * p[0].y + c * p[1].y + d * p[2].y};
          if (!f.push(i == k ? p[2] : q, e.stroked, i == k)) [[unlikely]] return false;
        }
        cur = p[2];
        break;
      }
      case PathData::Verb::Close: {
        if (!skip && f.contour_open) {
          // The closing edge is stroked as the Close says: mark it on the first point (the edge that ends there).
          const uint32_t start = out->ends.count() ? out->ends[out->ends.count() - 1] : 0;
          if (start < out->stroked.count()) out->stroked[start] = e.stroked ? 1 : 0;
        }
        if (!end_contour(true)) [[unlikely]] return false;
        break;
      }
    }
  }
  return end_contour(false);
}

// ---- Stroking -----------------------------------------------------------------------------------------------------------------

namespace {

Point sub(Point a, Point b) { return {a.x - b.x, a.y - b.y}; }
Point add(Point a, Point b) { return {a.x + b.x, a.y + b.y}; }
Point mul(Point a, double k) { return {a.x * k, a.y * k}; }
double dot(Point a, Point b) { return a.x * b.x + a.y * b.y; }
double cross(Point a, Point b) { return a.x * b.y - a.y * b.x; }
Point perp(Point d) { return {-d.y, d.x}; }
Point unit(Point d) {
  const double l = len(d);
  return l > 0 ? Point{d.x / l, d.y / l} : Point{1, 0};
}

struct Stroker {
  const Pen& pen;
  double hw, tolerance;
  Polygons& out;
  List<Point> scratch;

  uint32_t circle_segments() const {
    const double step = 2 * xps_sqrt(2 * tolerance / (hw > tolerance ? hw : tolerance));
    double n = 2 * kPi / (step > 1e-3 ? step : 1e-3);
    return n < 8 ? 8 : n > 256 ? 256 : static_cast<uint32_t>(n);
  }
  bool poly(const Point* p, uint32_t n) { return out.add_contour(p, n); }
  bool circle(Point c) {
    const uint32_t n = circle_segments();
    scratch.clear();
    for (uint32_t i = 0; i < n; ++i) {
      const double a = 2 * kPi * i / n;
      if (!scratch.push_back(Point{c.x + hw * xps_cos(a), c.y + hw * xps_sin(a)})) [[unlikely]] return false;
    }
    return poly(scratch.view().data(), n);
  }
  bool segment(Point a, Point b) {
    const Point n = mul(perp(unit(sub(b, a))), hw);
    const Point q[4] = {add(a, n), add(b, n), sub(b, n), sub(a, n)};
    return poly(q, 4);
  }
  // `d`: the direction out of the line at `e`.
  bool cap(Point e, Point d, LineCap cap) {
    const Point n = mul(perp(d), hw), f = mul(d, hw);
    switch (cap) {
      case LineCap::Flat: return true;
      case LineCap::Round: return circle(e);
      case LineCap::Square: {
        const Point q[4] = {add(e, n), add(add(e, n), f), add(sub(e, n), f), sub(e, n)};
        return poly(q, 4);
      }
      case LineCap::Triangle: {
        const Point q[3] = {add(e, n), add(e, f), sub(e, n)};
        return poly(q, 3);
      }
    }
    return true;
  }
  bool join(Point v, Point d0, Point d1, bool corner) {
    const double c = cross(d0, d1), k = dot(d0, d1);
    if (absd(c) < 1e-12 && k > 0) return true;   // straight on
    const double s = c > 0 ? -1 : 1;              // the outer side
    const Point n0 = mul(perp(d0), hw * s), n1 = mul(perp(d1), hw * s);
    const Point o0 = add(v, n0), o1 = add(v, n1);
    const LineJoin kind = corner ? pen.join : LineJoin::Bevel;
    if (kind == LineJoin::Round) return circle(v);
    if (kind == LineJoin::Miter) {
      const Point b = unit(add(n0, n1));
      const double cos_half = dot(b, unit(n0));
      if (cos_half > 1e-6) {
        const double ratio = 1 / cos_half;
        const double limit = pen.miter_limit < 1 ? 1 : pen.miter_limit;
        if (ratio <= limit) {
          const Point tip = add(v, mul(b, hw * ratio));
          const Point q[4] = {v, o0, tip, o1};
          return poly(q, 4);
        }
        if (pen.drop_long_miters) {
          const Point q[3] = {v, o0, o1};
          return poly(q, 3);
        }
        // Beyond the limit the miter is cut off square to the bisector at limit * half the thickness from the corner.
        const double reach = limit * hw;
        const double t0 = dot(d0, b), t1 = dot(mul(d1, -1), b);
        if (t0 > 1e-9 && t1 > 1e-9) {
          const Point c0 = add(o0, mul(d0, (reach - dot(n0, b)) / t0)), c1 = add(o1, mul(d1, -(reach - dot(n1, b)) / t1));
          const Point q[5] = {v, o0, c0, c1, o1};
          return poly(q, 5);
        }
      }
    }
    const Point q[3] = {v, o0, o1};
    return poly(q, 3);
  }
  // A stroked polyline: segments, joins between them, caps at its ends. `pts` has no two equal neighbours unless it is a dot.
  bool piece(ArrayView<const Point> pts, ArrayView<const uint8_t> corners, LineCap start, LineCap end, bool closed) {
    if (pts.size() == 1 || (pts.size() == 2 && pts[0].x == pts[1].x && pts[0].y == pts[1].y)) {
      // A dot: a zero-length dash or figure shows its caps (round or square), pointing along x.
      const Point d{1, 0};
      if (start == LineCap::Flat && end == LineCap::Flat) return true;
      if (start == LineCap::Round || end == LineCap::Round) return circle(pts[0]);
      return cap(pts[0], mul(d, -1), start) && cap(pts[0], d, end) && (start == LineCap::Flat || end == LineCap::Flat ? true : true);
    }
    for (uint64_t i = 0; i + 1 < pts.size(); ++i)
      if (!segment(pts[i], pts[i + 1])) [[unlikely]] return false;
    for (uint64_t i = 1; i + 1 < pts.size(); ++i)
      if (!join(pts[i], unit(sub(pts[i], pts[i - 1])), unit(sub(pts[i + 1], pts[i])), corners[i] != 0)) [[unlikely]] return false;
    const uint64_t n = pts.size();
    if (closed) return join(pts[0], unit(sub(pts[0], pts[n - 2])), unit(sub(pts[1], pts[0])), corners[0] != 0);
    return cap(pts[0], unit(sub(pts[0], pts[1])), start) && cap(pts[n - 1], unit(sub(pts[n - 1], pts[n - 2])), end);
  }
};

}  // namespace

bool stroke_path(const PathData& path, const Pen& pen, double tolerance, allocators::IAllocator& allocator, Polygons* out) {
  if (!(pen.thickness > 0)) return true;
  Polygons lines(allocator);
  if (!flatten(path, Matrix{}, tolerance, false, &lines)) [[unlikely]] return false;
  Stroker s{pen, pen.thickness / 2, tolerance, *out, List<Point>(allocator)};
  // The dash pattern in path units, doubled when its count is odd.
  double pattern[64];
  uint32_t count = 0;
  double total = 0;
  for (uint32_t r = 0; r < (pen.dash_count % 2 ? 2u : 1u); ++r)
    for (uint32_t i = 0; i < pen.dash_count && i < 32; ++i) {
      const double v = pen.dashes[i] > 0 ? pen.dashes[i] * pen.thickness : 0;
      pattern[count++] = v;
      total += v;
    }
  const bool dashed = count > 0 && total > 0;

  List<Point> pts(allocator), piece(allocator);
  List<uint8_t> stroked(allocator), corners(allocator), piece_corners(allocator);
  uint32_t start = 0;
  for (uint64_t c = 0; c < lines.ends.count(); ++c) {
    const uint32_t end = lines.ends[c];
    const bool closed = lines.closed[c] != 0;
    // The figure's points without repeats; a closed one gets its closing edge as a last point.
    pts.clear();
    stroked.clear();
    corners.clear();
    for (uint32_t i = start; i < end; ++i) {
      const Point p = lines.points[i];
      if (pts.count() && pts[pts.count() - 1].x == p.x && pts[pts.count() - 1].y == p.y) {
        if (lines.stroked[i]) stroked[stroked.count() - 1] = 1;
        continue;
      }
      if (!pts.push_back(p) || !stroked.push_back(i == start ? 0 : lines.stroked[i]) || !corners.push_back(lines.corners[i])) [[unlikely]] return false;
    }
    if (closed && pts.count() > 1) {
      const Point p0 = pts[0], pl = pts[pts.count() - 1];
      if (p0.x != pl.x || p0.y != pl.y) {
        if (!pts.push_back(p0) || !stroked.push_back(lines.stroked[start]) || !corners.push_back(lines.corners[start])) [[unlikely]] return false;
      } else {
        stroked[stroked.count() - 1] = stroked[stroked.count() - 1] | lines.stroked[start];
      }
    }
    start = end;
    if (pts.count() == 1) {   // a figure of one point: a dot if its caps show
      if (pen.only_round_dots && pen.start_cap != LineCap::Round) continue;
      if (!s.piece(pts.view(), corners.view(), pen.start_cap, pen.end_cap, false)) [[unlikely]] return false;
      continue;
    }
    bool all = true;
    for (uint64_t i = 1; i < pts.count(); ++i) all &= stroked[i] != 0;
    if (!dashed) {
      if (closed && all) {
        if (!s.piece(pts.view(), corners.view(), LineCap::Flat, LineCap::Flat, true)) [[unlikely]] return false;
        continue;
      }
      // Runs of stroked edges.
      uint64_t i = 1;
      while (i < pts.count()) {
        if (!stroked[i]) {
          ++i;
          continue;
        }
        const uint64_t first = i - 1;
        while (i < pts.count() && stroked[i]) ++i;
        const LineCap a = first == 0 ? pen.start_cap : LineCap::Flat, b = i == pts.count() ? pen.end_cap : LineCap::Flat;
        if (!s.piece(pts.view().subview(first, i - first), corners.view().subview(first, i - first), a, b, false)) [[unlikely]] return false;
      }
      continue;
    }
    // Dashes: the pattern runs on along the whole figure (unstroked segments too), from the offset.
    double phase = pen.dash_offset * pen.thickness;
    phase = phase - total * static_cast<double>(static_cast<int64_t>(phase / total));
    if (phase < 0) phase += total;
    uint32_t index = 0;
    while (phase > 0 && phase >= pattern[index]) {
      phase -= pattern[index];
      index = (index + 1) % count;
    }
    double left = pattern[index] - phase;   // of the current dash or gap
    bool on = index % 2 == 0;
    bool open = false;
    LineCap open_cap = LineCap::Flat;
    auto finish = [&](LineCap end_cap) {
      if (!open) return true;
      open = false;
      return s.piece(piece.view(), piece_corners.view(), open_cap, end_cap, false);
    };
    auto begin = [&](Point p, LineCap cap) {
      piece.clear();
      piece_corners.clear();
      open = true;
      open_cap = cap;
      return piece.push_back(p) && piece_corners.push_back(1);
    };
    auto extend = [&](Point p, uint8_t corner) {
      if (piece.count()) {
        const Point q = piece[piece.count() - 1];
        if (q.x == p.x && q.y == p.y) return true;
      }
      return piece.push_back(p) && piece_corners.push_back(corner);
    };
    auto advance = [&]() {
      index = (index + 1) % count;
      left = pattern[index];
      on = !on;
    };
    for (uint64_t i = 1; i < pts.count(); ++i) {
      const Point a = pts[i - 1], b = pts[i];
      const double length = len(sub(b, a));
      const Point d = unit(sub(b, a));
      const bool ink = stroked[i] != 0;
      if (!ink && !finish(LineCap::Flat)) [[unlikely]] return false;
      if (ink && on && !open && !begin(a, i == 1 && !closed ? pen.start_cap : (stroked[i - 1] || i == 1 ? pen.dash_cap : LineCap::Flat))) [[unlikely]] return false;
      double pos = 0;
      for (uint32_t guard = 0; guard < 1000000; ++guard) {
        if (on && left <= 0) {   // a dash of length zero: a dot with the dash caps
          if (ink) {
            const Point p = add(a, mul(d, pos));
            if (!open && !begin(p, pen.dash_cap)) [[unlikely]] return false;
            if (!finish(pen.dash_cap)) [[unlikely]] return false;
          }
          advance();
          continue;
        }
        const double remaining = length - pos;
        if (left > remaining) {
          left -= remaining;
          break;
        }
        pos += left;
        const Point p = add(a, mul(d, pos));
        if (ink) {
          if (on) {
            if (!extend(p, 0) || !finish(pen.dash_cap)) [[unlikely]] return false;
          } else if (!begin(p, pen.dash_cap)) {
            return false;
          }
        }
        advance();
        if (pos >= length && !on) break;
      }
      if (open && !extend(b, corners[i])) [[unlikely]] return false;
    }
    if (!finish(closed ? pen.dash_cap : pen.end_cap)) [[unlikely]] return false;
  }
  return true;
}

// ---- Scan conversion --------------------------------------------------------------------------------------------------------

bool Rasterizer::fill(const Polygons& polygons, bool nonzero, const IRect& clip, ICoverageSink& sink) {
  if (clip.empty()) return true;
  const int32_t rows = clip.y1 - clip.y0, width = clip.x1 - clip.x0;
  edges_.clear();
  buckets_.clear();
  if (!buckets_.resize(uint64_t(rows))) [[unlikely]] return false;
  for (uint32_t& b : buckets_.view()) b = 0xFFFFFFFFu;
  int32_t min_row = rows, max_row = -1;
  uint32_t start = 0;
  for (const uint32_t end : polygons.ends) {
    if (end > polygons.points.count() || end < start) [[unlikely]] return false;
    for (uint32_t i = start; i < end; ++i) {
      Point a = polygons.points[i], b = polygons.points[i + 1 < end ? i + 1 : start];
      if (a.y == b.y) continue;
      int32_t dir = 1;
      if (a.y > b.y) {
        const Point t = a;
        a = b;
        b = t;
        dir = -1;
      }
      if (b.y <= clip.y0 || a.y >= clip.y1) continue;
      const double slope = (b.x - a.x) / (b.y - a.y);
      double top = a.y < clip.y0 ? clip.y0 : a.y;
      int32_t row = static_cast<int32_t>(top - clip.y0);   // (from the clip's top, so that what is cut off is never negative)
      if (row < 0) row = 0;
      if (row >= rows) continue;
      if (edges_.count() >= 0xFFFFFFF0u) [[unlikely]] return false;
      if (!edges_.push_back(Edge{a.x, a.y, slope, b.y, dir, buckets_[row]})) [[unlikely]] return false;
      buckets_[row] = static_cast<uint32_t>(edges_.count() - 1);
      min_row = row < min_row ? row : min_row;
      int32_t last = static_cast<int32_t>(b.y + 1 - clip.y0);
      last = last >= rows ? rows - 1 : last;
      max_row = last > max_row ? last : max_row;
    }
    start = end;
  }
  if (edges_.count() == 0) return true;
  cells_.clear();
  coverage_.clear();
  if (!cells_.resize(2 * (uint64_t(width) + 2)) || !coverage_.resize(uint64_t(width) + 1)) [[unlikely]] return false;
  for (int32_t& c : cells_.view()) c = 0;
  int32_t* cell = cells_.view().data();
  int32_t* run = cell + width + 2;
  active_.clear();
  const int32_t fx0 = 0, fx1 = width * 256;
  for (int32_t row = min_row; row <= max_row; ++row) {
    for (uint32_t e = buckets_[row]; e != 0xFFFFFFFFu; e = edges_[e].next)
      if (!active_.push_back(e)) [[unlikely]] return false;
    if (active_.count() == 0) continue;
    const double y = static_cast<double>(row + clip.y0);
    int32_t lo = width, hi = -1;
    for (uint32_t sub = 0; sub < kSubRows; ++sub) {
      const double ys = y + (sub + 0.5) / kSubRows;
      crossings_.clear();
      for (const uint32_t e : active_) {
        const Edge& edge = edges_[e];
        if (ys < edge.y0 || ys >= edge.y1) continue;
        const double x = (edge.x0 + (ys - edge.y0) * edge.slope - clip.x0) * 256.0;
        const int32_t xf = static_cast<int32_t>(clampd(x, -1.0e9, 1.0e9));
        if (!crossings_.push_back(Crossing{xf, edge.dir})) [[unlikely]] return false;
      }
      // (few crossings that come nearly in order as a rule, but a damaged or hostile path can have many thousands)
      const ArrayView<Crossing> cr = crossings_.view();
      proofing::sort_in_place(cr, [](const Crossing& p, const Crossing& q) { return p.x < q.x; });
      int32_t winding = 0;
      for (uint64_t i = 0; i + 1 < cr.size(); ++i) {
        winding += cr[i].dir;
        const bool inside = nonzero ? winding != 0 : (winding & 1) != 0;
        if (!inside) continue;
        int32_t xa = cr[i].x, xb = cr[i + 1].x;
        xa = xa < fx0 ? fx0 : xa;
        xb = xb > fx1 ? fx1 : xb;
        if (xb <= xa) continue;
        const int32_t ia = xa >> 8, ib = xb >> 8;
        if (ia == ib) {
          cell[ia] += xb - xa;
        } else {
          cell[ia] += 256 - (xa & 255);
          run[ia + 1] += 256;
          run[ib] -= 256;
          cell[ib] += xb & 255;
        }
        lo = ia < lo ? ia : lo;
        hi = ib > hi ? ib : hi;
      }
    }
    if (hi >= lo) {
      if (hi >= width) hi = width - 1;
      int32_t acc = 0;
      uint8_t* cov = coverage_.view().data();
      bool any = false;
      for (int32_t x = lo; x <= hi; ++x) {
        acc += run[x];
        int32_t v = acc + cell[x];
        v = (v * 255 + 2048) >> 12;   // 256 * 16 sub-rows is full
        v = v > 255 ? 255 : (v < 0 ? 0 : v);
        cov[x - lo] = static_cast<uint8_t>(v);
        any |= v != 0;
        cell[x] = 0;
        run[x] = 0;
      }
      run[hi + 1] = 0;
      if (hi + 2 <= width + 1) run[hi + 2] = 0;
      cell[hi + 1] = 0;
      if (any) sink.row(row + clip.y0, lo + clip.x0, hi + 1 + clip.x0, cov);
    }
    // Drop the edges that end in this row.
    const double next = y + 1;
    uint64_t kept = 0;
    ArrayView<uint32_t> act = active_.view();
    for (uint64_t i = 0; i < act.size(); ++i)
      if (edges_[act[i]].y1 > next) act[kept++] = act[i];
    (void)active_.resize(kept);
  }
  return true;
}

}  // namespace document::xps
