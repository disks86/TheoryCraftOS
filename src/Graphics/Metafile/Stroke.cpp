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

#include "Graphics/Metafile/Stroke.hpp"

namespace graphics::metafile {

namespace {
constexpr double kEpsilon = 1e-9;
constexpr uint32_t kMaxDashes = 1u << 20;   // dashes per line: a guard against a pattern of tiny lengths
}  // namespace

bool add_arc(Polygons* out, double cx, double cy, double rx, double ry, double start, double sweep, double tolerance, bool move_to_start) {
  rx = dabs(rx), ry = dabs(ry);
  if (!finite(start) || !finite(sweep)) [[unlikely]] return true;
  sweep = dclamp(sweep, -360.0, 360.0);
  // The angles are those of the points seen from the centre; the ellipse's parameter differs from them unless it is a circle.
  const auto parameter = [&](double degrees) {
    const double a = radians(degrees);
    double t = datan2(rx * dsin(a), ry * dcos(a));
    t += 2 * kPi * dround((a - t) / (2 * kPi));
    return t;
  };
  const double t0 = parameter(start);
  double t1 = parameter(start + sweep);
  if (dabs(sweep) >= 360) t1 = t0 + (sweep > 0 ? 2 * kPi : -2 * kPi);
  else if (sweep > 0 && t1 < t0) t1 += 2 * kPi;
  else if (sweep < 0 && t1 > t0) t1 -= 2 * kPi;
  const double total = t1 - t0;
  const auto point = [&](double t) { return PointF{cx + rx * dcos(t), cy + ry * dsin(t)}; };
  if (move_to_start) {
    if (!out->begin() || !out->add(point(t0))) [[unlikely]] return false;
  } else if (!out->add(point(t0))) [[unlikely]] {
    return false;
  }
  const uint32_t pieces = static_cast<uint32_t>(dceil(dabs(total) / (kPi / 2) - 1e-9)) > 0 ? static_cast<uint32_t>(dceil(dabs(total) / (kPi / 2) - 1e-9)) : 0;
  for (uint32_t i = 0; i < pieces; ++i) {
    const double a = t0 + total * i / pieces, b = t0 + total * (i + 1) / pieces;
    const double k = 4.0 / 3.0 * fmath::tan((b - a) / 4);
    const PointF p0 = point(a), p3 = point(b);
    const PointF d0{-rx * dsin(a), ry * dcos(a)}, d3{-rx * dsin(b), ry * dcos(b)};
    if (!add_bezier(out, p0, p0 + d0 * k, p3 - d3 * k, p3, tolerance)) [[unlikely]] return false;
  }
  return true;
}

Stroker::Stroker(allocators::IAllocator& allocator) : allocator_(allocator), clean_(allocator), offset_(allocator), dash_(allocator), scratch_(allocator) {}

bool Stroker::circle(PointF c, double r, double tolerance, Polygons* out) {
  if (!(r > 0)) return true;
  // Enough sides that no chord strays more than `tolerance` from the circle.
  double n = kPi / fmath::sqrt(2 * dmin(tolerance, r) / r);
  n = dclamp(n, 8, 512);
  const uint32_t sides = static_cast<uint32_t>(n);
  if (!out->contours.push_back(Polygons::Contour{static_cast<uint32_t>(out->points.count()), 0, true})) [[unlikely]] return false;
  for (uint32_t i = 0; i < sides; ++i) {
    const double t = 2 * kPi * i / sides;
    if (!out->add(PointF{c.x + r * dcos(t), c.y + r * dsin(t)})) [[unlikely]] return false;
  }
  return true;
}

bool Stroker::cap(PointF at, PointF d, double half, uint8_t type, const CapShape* custom, const StrokeStyle& s, Polygons* out) {
  const PointF n{-d.y, d.x};
  switch (type) {
    case kCapSquare: {
      const PointF q[4] = {at + n * half, at + n * half + d * half, at - n * half + d * half, at - n * half};
      return out->add_positive(q);
    }
    case kCapRound:
      return circle(at, half, s.tolerance, out);
    case kCapTriangle: {
      const PointF q[3] = {at + n * half, at + d * half, at - n * half};
      return out->add_positive(q);
    }
    case kCapSquareAnchor: {
      const double h = half * 2;
      const PointF q[4] = {at + n * h + d * h, at - n * h + d * h, at - n * h - d * h, at + n * h - d * h};
      return out->add_positive(q);
    }
    case kCapRoundAnchor:
      return circle(at, half * 2, s.tolerance, out);
    case kCapDiamondAnchor: {
      const double h = half * 2;
      const PointF q[4] = {at + d * h, at + n * h, at - d * h, at - n * h};
      return out->add_positive(q);
    }
    case kCapArrowAnchor: {
      const double h = half * 2;
      const PointF q[3] = {at, at - d * (h * 1.7320508) + n * h, at - d * (h * 1.7320508) - n * h};
      return out->add_positive(q);
    }
    case kCapCustom: {
      if (!custom) return true;
      // Cap units: x across the line, y along it away from the line; one unit is the pen width times the width scale.
      const double unit = half * 2 * custom->width_scale;
      const auto place = [&](PointF p) { return PointF{at.x + (-n.x * p.x + d.x * p.y) * unit, at.y + (-n.y * p.x + d.y * p.y) * unit}; };
      if (custom->has_fill) {
        for (const Polygons::Contour& c : custom->fill.contours) {
          offset_.clear();
          for (const PointF& p : custom->fill.contour(c))
            if (!offset_.push_back(place(p))) [[unlikely]] return false;
          if (!out->add_positive(offset_.view())) [[unlikely]] return false;
        }
      }
      if (custom->has_outline) {
        for (const Polygons::Contour& c : custom->outline.contours) {
          List<PointF> placed(allocator_);
          for (const PointF& p : custom->outline.contour(c))
            if (!placed.push_back(place(p))) [[unlikely]] return false;
          StrokeStyle inner;
          inner.width = half * 2;
          inner.join = custom->stroke_join;
          inner.miter_limit = custom->stroke_miter;
          inner.tolerance = s.tolerance;
          if (!stroke_band(placed.view(), c.closed, inner, half, custom->stroke_start, custom->stroke_end, nullptr, nullptr, out)) [[unlikely]] return false;
        }
      }
      return true;
    }
    default:   // flat, no anchor
      return true;
  }
}

// One polyline (consecutive duplicates removed) as quads, joins and caps.
bool Stroker::stroke_band(ArrayView<const PointF> src, bool closed, const StrokeStyle& s, double half, uint8_t first_cap, uint8_t last_cap,
                          const CapShape* first_custom, const CapShape* last_custom, Polygons* out) {
  List<PointF> v(allocator_);
  for (const PointF& p : src) {
    if (v.count() > 0) {
      const PointF& l = v[v.count() - 1];
      if (dabs(l.x - p.x) < kEpsilon && dabs(l.y - p.y) < kEpsilon) continue;
    }
    if (!v.push_back(p)) [[unlikely]] return false;
  }
  if (closed && v.count() > 1 && dabs(v[v.count() - 1].x - v[0].x) < kEpsilon && dabs(v[v.count() - 1].y - v[0].y) < kEpsilon) (void)v.remove_at(v.count() - 1);
  const uint32_t n = static_cast<uint32_t>(v.count());
  if (n == 0 || !(half > 0)) return true;
  if (n == 1) {   // a point: what the caps make of it
    if (first_cap == kCapRound || first_cap == kCapRoundAnchor) return circle(v[0], first_cap == kCapRound ? half : half * 2, s.tolerance, out);
    if (first_cap == kCapSquare) {
      const PointF q[4] = {{v[0].x - half, v[0].y - half}, {v[0].x + half, v[0].y - half}, {v[0].x + half, v[0].y + half}, {v[0].x - half, v[0].y + half}};
      return out->add_positive(q);
    }
    return true;
  }
  if (closed && n < 3) closed = false;
  // A custom cap's base inset shortens the line at that end.
  if (!closed) {
    const auto inset = [&](uint32_t end, uint32_t other, const CapShape* custom, uint8_t type) {
      if (type != kCapCustom || !custom || !(custom->base_inset > 0)) return;
      const PointF d = v[end] - v[other];
      const double len = length(d), cut = custom->base_inset * half * 2 * custom->width_scale;
      if (len > kEpsilon) v[end] = v[end] - d * (dmin(cut, len * 0.999) / len);
    };
    inset(0, 1, first_custom, first_cap);
    inset(n - 1, n - 2, last_custom, last_cap);
  }
  const uint32_t segments = closed ? n : n - 1;
  for (uint32_t i = 0; i < segments; ++i) {
    const PointF p0 = v[i], p1 = v[(i + 1) % n];
    const PointF d = p1 - p0;
    const double len = length(d);
    if (!(len > kEpsilon)) continue;
    const PointF nn{-d.y / len * half, d.x / len * half};
    const PointF q[4] = {p0 + nn, p1 + nn, p1 - nn, p0 - nn};
    if (!out->add_positive(q)) [[unlikely]] return false;
  }
  const uint32_t first_join = closed ? 0 : 1, last_join = closed ? n : n - 1;
  for (uint32_t i = first_join; i < last_join; ++i) {
    const PointF prev = v[(i + n - 1) % n], at = v[i], next = v[(i + 1) % n];
    PointF d0 = at - prev, d1 = next - at;
    const double l0 = length(d0), l1 = length(d1);
    if (!(l0 > kEpsilon) || !(l1 > kEpsilon)) continue;
    d0 = d0 * (1 / l0), d1 = d1 * (1 / l1);
    const double turn = cross(d0, d1), cosine = dot(d0, d1);
    if (dabs(turn) < 1e-12 && cosine > 0) continue;
    if (s.join == kJoinRound) {
      if (!circle(at, half, s.tolerance, out)) [[unlikely]] return false;
      continue;
    }
    // The outer side of the turn.
    const double side = turn > 0 ? -1 : 1;
    const PointF o0 = at + PointF{-d0.y, d0.x} * (side * half), o1 = at + PointF{-d1.y, d1.x} * (side * half);
    if (s.join == kJoinBevel || cosine <= -0.9999999) {
      const PointF q[3] = {at, o0, o1};
      if (!out->add_positive(q)) [[unlikely]] return false;
      continue;
    }
    // The miter's length over the line width is 1 / sin(half the angle between the segments) = 1 / sqrt((1 - cos) / 2) in terms of the
    // turn; with the turn's cosine c, the tip lies at distance half / cos(turn / 2) = half / sqrt((1 + c) / 2) from the vertex.
    const double tip_distance = half / dsqrt((1 + cosine) / 2);
    PointF bisector = (PointF{-d0.y, d0.x} + PointF{-d1.y, d1.x}) * side;
    const double bl = length(bisector);
    if (!(bl > kEpsilon)) continue;
    bisector = bisector * (1 / bl);
    const double limit = s.miter_limit < 1 ? 1 : s.miter_limit;
    if (tip_distance <= limit * half) {
      const PointF q[4] = {at, o0, at + bisector * tip_distance, o1};
      if (!out->add_positive(q)) [[unlikely]] return false;
    } else if (s.join == kJoinMiterClipped) {
      // Cut perpendicular to the bisector at the miter limit.
      const double cut = limit * half, along0 = dot(o0 - at, bisector);
      const double t = (cut - along0) / (tip_distance - along0);
      const PointF tip = at + bisector * tip_distance;
      const PointF c0 = lerp(o0, tip, t), c1 = lerp(o1, tip, t);
      const PointF q[5] = {at, o0, c0, c1, o1};
      if (!out->add_positive(q)) [[unlikely]] return false;
    } else {
      const PointF q[3] = {at, o0, o1};
      if (!out->add_positive(q)) [[unlikely]] return false;
    }
  }
  if (!closed) {
    const PointF ds = v[0] - v[1], de = v[n - 1] - v[n - 2];
    const double ls = length(ds), le = length(de);
    if (ls > kEpsilon && !cap(v[0], ds * (1 / ls), half, first_cap, first_custom, s, out)) [[unlikely]] return false;
    if (le > kEpsilon && !cap(v[n - 1], de * (1 / le), half, last_cap, last_custom, s, out)) [[unlikely]] return false;
  }
  return true;
}

// The compound bands: each pair (a, b) of fractions is a line of width (b - a) w offset ((a + b) / 2 - 1 / 2) w to the left.
bool Stroker::compound(ArrayView<const PointF> v, bool closed, const StrokeStyle& s, uint8_t first_cap, uint8_t last_cap, const CapShape* first_custom,
                       const CapShape* last_custom, Polygons* out) {
  if (s.compound.size() < 2) return stroke_band(v, closed, s, s.width / 2, first_cap, last_cap, first_custom, last_custom, out);
  const uint32_t n = static_cast<uint32_t>(v.size());
  for (uint64_t k = 0; k + 1 < s.compound.size(); k += 2) {
    const double a = dclamp(s.compound[k], 0, 1), b = dclamp(s.compound[k + 1], 0, 1);
    if (!(b > a)) continue;
    const double shift = ((a + b) / 2 - 0.5) * s.width, half = (b - a) * s.width / 2;
    offset_.clear();
    for (uint32_t i = 0; i < n; ++i) {
      // The vertex moves along the average of its segments' normals, as far as keeps both segments `shift` away (a miter offset).
      const bool has_prev = closed || i > 0, has_next = closed || i + 1 < n;
      PointF n0{0, 0}, n1{0, 0};
      if (has_prev) {
        const PointF d = v[i] - v[(i + n - 1) % n];
        const double l = length(d);
        if (l > kEpsilon) n0 = PointF{-d.y / l, d.x / l};
      }
      if (has_next) {
        const PointF d = v[(i + 1) % n] - v[i];
        const double l = length(d);
        if (l > kEpsilon) n1 = PointF{-d.y / l, d.x / l};
      }
      PointF m = n0 + n1;
      const double ml = length(m);
      PointF moved = v[i];
      if (ml > kEpsilon) {
        m = m * (1 / ml);
        const double c = dot(m, length(n1) > 0.5 ? n1 : n0);
        moved = v[i] + m * (shift / dmax(c, 0.1));
      }
      if (!offset_.push_back(moved)) [[unlikely]] return false;
    }
    List<PointF> band(allocator_);
    if (!band.append(offset_.view())) [[unlikely]] return false;
    if (!stroke_band(band.view(), closed, s, half, first_cap, last_cap, first_custom, last_custom, out)) [[unlikely]] return false;
  }
  return true;
}

bool Stroker::dashed(ArrayView<const PointF> v, bool closed, const StrokeStyle& s, Polygons* out) {
  const uint64_t pattern_count = s.dashes.size();
  double total = 0;
  for (double d : s.dashes) total += d > 0 ? d : 0;
  const uint32_t n = static_cast<uint32_t>(v.size());
  if (n < 2 || !(total > kEpsilon) || pattern_count == 0)
    return compound(v, closed, s, s.start_cap, s.end_cap, s.custom_start, s.custom_end, out);
  uint64_t index = 0;
  double remaining = dmax(s.dashes[0], 0);
  bool on = true;
  double skip = dmod(s.dash_offset, total);
  for (uint32_t guard = 0; skip > 0 && guard < 100000; ++guard) {
    if (skip >= remaining) {
      skip -= remaining;
      index = (index + 1) % pattern_count;
      remaining = dmax(s.dashes[index], 0);
      on = index % 2 == 0;
    } else {
      remaining -= skip;
      skip = 0;
    }
  }
  dash_.clear();
  bool first_dash = true;
  uint32_t dashes = 0;
  const uint32_t segments = closed ? n : n - 1;
  const auto flush = [&](bool at_end) {
    if (dash_.count() == 0) return true;
    List<PointF> piece(allocator_);
    if (!piece.append(dash_.view())) [[unlikely]] return false;
    dash_.clear();
    // (A closed figure has no ends: its dashes all take the dash cap.)
    const bool start = first_dash && !closed, end = at_end && !closed;
    const uint8_t a = start ? s.start_cap : s.dash_cap, b = end ? s.end_cap : s.dash_cap;
    const CapShape* ca = start ? s.custom_start : nullptr;
    const CapShape* cb = end ? s.custom_end : nullptr;
    first_dash = false;
    if (++dashes > kMaxDashes) return true;
    return compound(piece.view(), false, s, a, b, ca, cb, out);
  };
  for (uint32_t i = 0; i < segments; ++i) {
    const PointF p0 = v[i], p1 = v[(i + 1) % n];
    const PointF d = p1 - p0;
    const double len = length(d);
    if (!(len > kEpsilon)) continue;
    double pos = 0;
    while (pos < len && dashes <= kMaxDashes) {
      const double take = dmin(remaining, len - pos);
      if (on && dash_.count() == 0 && !dash_.push_back(p0 + d * (pos / len))) [[unlikely]] return false;
      pos += take;
      remaining -= take;
      if (on && !dash_.push_back(p0 + d * (pos / len))) [[unlikely]] return false;
      if (remaining <= kEpsilon) {
        if (on && !flush(false)) [[unlikely]] return false;
        index = (index + 1) % pattern_count;
        remaining = dmax(s.dashes[index], 0);
        on = index % 2 == 0;
        // A pattern of zero lengths would never advance.
        if (remaining <= kEpsilon && total <= kEpsilon) return true;
      }
    }
  }
  return !on || flush(true);
}

bool Stroker::stroke(const Polygons& lines, const StrokeStyle& style, Polygons* out) {
  for (const Polygons::Contour& c : lines.contours) {
    if (c.count == 0) continue;
    if (!dashed(lines.contour(c), c.closed, style, out)) [[unlikely]] return false;
  }
  return true;
}

}  // namespace graphics::metafile
