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

// The geometry of the metafile library (src/Graphics/Metafile): points, rectangles and affine matrices in double precision, with the
// few transcendental functions it needs (the kernel has no libm; Math/FloatMath.hpp supplies sin, cos, sqrt, pow and exp, atan2 is here).
#pragma once
#include <stdint.h>
#include "Math/FloatMath.hpp"

namespace graphics::metafile {

constexpr double kPi = 3.14159265358979323846;

inline double dabs(double v) { return v < 0 ? -v : v; }
inline double dmin(double a, double b) { return a < b ? a : b; }
inline double dmax(double a, double b) { return a > b ? a : b; }
inline double dclamp(double v, double lo, double hi) { return !(v > lo) ? lo : (v > hi ? hi : v); }   // NaN -> lo
inline bool finite(double v) { return v == v && v < 1e300 && v > -1e300; }
inline double dsqrt(double v) { return v > 0 ? fmath::sqrt(v) : 0; }
inline double dfloor(double v) {
  if (!(v > -9.0e15 && v < 9.0e15)) return v == v ? v : 0;
  const double t = static_cast<double>(static_cast<int64_t>(v));
  return t > v ? t - 1 : t;
}
inline double dceil(double v) { return -dfloor(-v); }
inline double dround(double v) { return dfloor(v + 0.5); }
inline double dmod(double v, double m) { return v - m * dfloor(v / m); }
// A double as an int32, saturating (and NaN as 0).
inline int32_t to_i32(double v) { return !(v == v) ? 0 : v < -2.0e9 ? -2000000000 : v > 2.0e9 ? 2000000000 : static_cast<int32_t>(v); }
inline int32_t floor_i32(double v) { return to_i32(dfloor(v)); }
inline int32_t ceil_i32(double v) { return to_i32(dceil(v)); }
inline int32_t round_i32(double v) { return to_i32(dfloor(v + 0.5)); }
inline double dsin(double v) { return fmath::sin(v); }
inline double dcos(double v) { return fmath::cos(v); }
inline double radians(double degrees) { return degrees * (kPi / 180.0); }

// atan(x) for any x: the argument is folded to |x| <= tan(pi/12) and a short series finishes it (error about 1e-12).
inline double datan(double x) {
  const bool negative = x < 0;
  if (negative) x = -x;
  const bool inverted = x > 1;
  if (inverted) x = 1 / x;
  constexpr double kTan15 = 0.26794919243112270647, kSqrt3 = 1.73205080756887729353;
  const bool shifted = x > kTan15;
  if (shifted) x = (x * kSqrt3 - 1) / (kSqrt3 + x);
  const double x2 = x * x;
  double r = x * (1 - x2 * (1.0 / 3 - x2 * (1.0 / 5 - x2 * (1.0 / 7 - x2 * (1.0 / 9 - x2 * (1.0 / 11 - x2 * (1.0 / 13 - x2 / 15)))))));
  if (shifted) r += kPi / 6;
  if (inverted) r = kPi / 2 - r;
  return negative ? -r : r;
}
inline double datan2(double y, double x) {
  if (x > 0) return datan(y / x);
  if (x < 0) return y >= 0 ? datan(y / x) + kPi : datan(y / x) - kPi;
  return y > 0 ? kPi / 2 : (y < 0 ? -kPi / 2 : 0);
}

struct PointF {
  double x = 0, y = 0;
};
inline PointF operator+(PointF a, PointF b) { return {a.x + b.x, a.y + b.y}; }
inline PointF operator-(PointF a, PointF b) { return {a.x - b.x, a.y - b.y}; }
inline PointF operator*(PointF a, double k) { return {a.x * k, a.y * k}; }
inline double dot(PointF a, PointF b) { return a.x * b.x + a.y * b.y; }
inline double cross(PointF a, PointF b) { return a.x * b.y - a.y * b.x; }
inline double length(PointF a) { return dsqrt(a.x * a.x + a.y * a.y); }
inline PointF lerp(PointF a, PointF b, double t) { return {a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t}; }

// A rectangle by its corner and size (the EMF+ RectF); width and height may be negative.
struct RectF {
  double x = 0, y = 0, width = 0, height = 0;
  double right() const { return x + width; }
  double bottom() const { return y + height; }
};

// A rectangle of pixels, right and bottom exclusive.
struct IRect {
  int32_t left = 0, top = 0, right = 0, bottom = 0;
  bool empty() const { return left >= right || top >= bottom; }
  int64_t width() const { return int64_t{right} - left; }
  int64_t height() const { return int64_t{bottom} - top; }
};
inline IRect intersect(const IRect& a, const IRect& b) {
  IRect r{a.left > b.left ? a.left : b.left, a.top > b.top ? a.top : b.top, a.right < b.right ? a.right : b.right,
          a.bottom < b.bottom ? a.bottom : b.bottom};
  if (r.empty()) r = IRect{};
  return r;
}
inline void unite(IRect* into, const IRect& r) {
  if (r.empty()) return;
  if (into->empty()) {
    *into = r;
    return;
  }
  into->left = into->left < r.left ? into->left : r.left;
  into->top = into->top < r.top ? into->top : r.top;
  into->right = into->right > r.right ? into->right : r.right;
  into->bottom = into->bottom > r.bottom ? into->bottom : r.bottom;
}

// An affine transform as EMF+ and EMF store it (EmfPlusTransformMatrix, XFORM): x' = m11 x + m21 y + dx, y' = m12 x + m22 y + dy.
struct Matrix {
  double m11 = 1, m12 = 0, m21 = 0, m22 = 1, dx = 0, dy = 0;
  static Matrix translation(double x, double y) { return Matrix{1, 0, 0, 1, x, y}; }
  static Matrix scaling(double x, double y) { return Matrix{x, 0, 0, y, 0, 0}; }
  static Matrix rotation(double degrees) {
    const double a = radians(degrees), c = dcos(a), s = dsin(a);
    return Matrix{c, s, -s, c, 0, 0};
  }
  PointF apply(PointF p) const { return {m11 * p.x + m21 * p.y + dx, m12 * p.x + m22 * p.y + dy}; }
  PointF apply_vector(PointF p) const { return {m11 * p.x + m21 * p.y, m12 * p.x + m22 * p.y}; }
  double determinant() const { return m11 * m22 - m12 * m21; }
  bool invertible() const {
    const double d = determinant();
    return finite(d) && dabs(d) > 1e-14;
  }
  // The inverse (the identity if there is none: check invertible() first where it matters).
  Matrix inverse() const {
    const double d = determinant();
    if (!(dabs(d) > 1e-14) || !finite(d)) return Matrix{};
    const double k = 1 / d;
    return Matrix{m22 * k, -m12 * k, -m21 * k, m11 * k, (m21 * dy - m22 * dx) * k, (m12 * dx - m11 * dy) * k};
  }
  bool finite_values() const { return finite(m11) && finite(m12) && finite(m21) && finite(m22) && finite(dx) && finite(dy); }
  // How much the transform stretches a length at most (for flattening tolerances and pen widths).
  double scale() const {
    const double a = m11 * m11 + m12 * m12, b = m21 * m21 + m22 * m22;
    return dsqrt(a > b ? a : b);
  }
  bool axis_aligned() const { return m12 == 0 && m21 == 0; }
};
// `first` then `second` (a point goes through `first` first).
inline Matrix multiply(const Matrix& first, const Matrix& second) {
  return Matrix{first.m11 * second.m11 + first.m12 * second.m21, first.m11 * second.m12 + first.m12 * second.m22,
                first.m21 * second.m11 + first.m22 * second.m21, first.m21 * second.m12 + first.m22 * second.m22,
                first.dx * second.m11 + first.dy * second.m21 + second.dx, first.dx * second.m12 + first.dy * second.m22 + second.dy};
}

// Colours: 0xAARRGGBB. Premultiplied where a function says so.
inline uint32_t div255(uint32_t v) {
  v += 128;
  return (v + (v >> 8)) >> 8;
}
inline uint32_t premultiply(uint32_t argb) {
  const uint32_t a = argb >> 24;
  if (a == 255) return argb;
  return (a << 24) | (div255(((argb >> 16) & 0xFF) * a) << 16) | (div255(((argb >> 8) & 0xFF) * a) << 8) | div255((argb & 0xFF) * a);
}
inline uint32_t unpremultiply(uint32_t p) {
  const uint32_t a = p >> 24;
  if (a == 255 || a == 0) return a == 0 ? 0 : p;
  const auto ch = [&](uint32_t c) {
    const uint32_t v = (c * 255 + a / 2) / a;
    return v > 255 ? 255u : v;
  };
  return (a << 24) | (ch((p >> 16) & 0xFF) << 16) | (ch((p >> 8) & 0xFF) << 8) | ch(p & 0xFF);
}
// A premultiplied colour scaled by k / 255.
inline uint32_t scale_premultiplied(uint32_t p, uint32_t k) {
  const uint32_t rb = (p & 0x00FF00FFu) * k + 0x00800080u, ag = ((p >> 8) & 0x00FF00FFu) * k + 0x00800080u;
  return (((ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u)) | (((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu);
}
// Source over destination, both premultiplied.
inline uint32_t over(uint32_t src, uint32_t dst) {
  const uint32_t a = src >> 24;
  if (a == 255) return src;
  return src + scale_premultiplied(dst, 255 - a);
}
// a + (b - a) * k / 255 for premultiplied colours.
inline uint32_t lerp_premultiplied(uint32_t a, uint32_t b, uint32_t k) { return scale_premultiplied(b, k) + scale_premultiplied(a, 255 - k); }

}  // namespace graphics::metafile
