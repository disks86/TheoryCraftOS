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

#include "Paint/Gradients.hpp"
#include "Math/FloatMath.hpp"

namespace paint {

namespace {

uint8_t to_byte(float v) { return static_cast<uint8_t>(v <= 0.0f ? 0 : v >= 255.0f ? 255 : static_cast<int32_t>(v + 0.5f)); }

// What is left of a number above the next whole one below it (0 for what is too large to have such a part).
float fract(float v) {
  if (!(v > -1e9f && v < 1e9f)) return 0.0f;
  const float whole = static_cast<float>(static_cast<int32_t>(v));
  return v - (whole > v ? whole - 1 : whole);
}

}  // namespace

float dimension_px(const browser::Dimension& d, float base) {
  if (d.kind == browser::Dimension::Px) return static_cast<float>(d.x100) / 100.0f;
  if (d.kind == browser::Dimension::Percent) return base * static_cast<float>(d.x100) / 10000.0f;
  return 0.0f;
}

bool place_gradient(const browser::Gradient& g, uint32_t ink, float left, float top, float w, float h, float least, GradientData* out) {
  out->stop_count = 0;
  out->repeating = g.repeating;
  // the positions of the stops along the line, in pixels once the line is known: work out `length` first
  float length = 1.0f;
  if (g.kind == browser::Gradient::Linear) {
    float dx, dy;
    if (g.to_sides) {
      const bool to_top = g.to_sides & 1, to_right = g.to_sides & 2, to_bottom = g.to_sides & 4, to_left = g.to_sides & 8;
      if ((to_top || to_bottom) && (to_left || to_right)) {   // a corner: the 50% line passes through the other two corners
        const float norm = fmath::sqrt(static_cast<double>(w * w + h * h));
        const float n = norm > 0 ? norm : 1.0f;
        dx = (to_right ? h : -h) / n;
        dy = (to_bottom ? w : -w) / n;
      } else {
        dx = to_right ? 1.0f : to_left ? -1.0f : 0.0f;
        dy = to_bottom ? 1.0f : to_top ? -1.0f : 0.0f;
      }
    } else {
      const double a = static_cast<double>(g.angle_x100) / 100.0 * 3.14159265358979323846 / 180.0;
      dx = static_cast<float>(fmath::sin(a));
      dy = static_cast<float>(-fmath::cos(a));
    }
    length = (dx < 0 ? -dx : dx) * w + (dy < 0 ? -dy : dy) * h;
    if (length < least) length = least;
    const float cx = left + w / 2, cy = top + h / 2;
    out->kind = GradientData::Linear;
    out->from = {cx - dx * length / 2, cy - dy * length / 2};
    out->to = {cx + dx * length / 2, cy + dy * length / 2};
  } else if (g.kind == browser::Gradient::Radial) {
    const float cx = left + static_cast<float>(g.center_x.resolve(static_cast<int32_t>(w * 100))) / 100.0f;
    const float cy = top + static_cast<float>(g.center_y.resolve(static_cast<int32_t>(h * 100))) / 100.0f;
    const float rel_x = cx - left, rel_y = cy - top;
    const float near_x = rel_x < w - rel_x ? rel_x : w - rel_x, near_y = rel_y < h - rel_y ? rel_y : h - rel_y;
    const float far_x = rel_x > w - rel_x ? rel_x : w - rel_x, far_y = rel_y > h - rel_y ? rel_y : h - rel_y;
    float rx, ry;
    const float k = 1.41421356f;
    switch (g.extent) {
      case browser::Gradient::ClosestSide: rx = near_x; ry = near_y; break;
      case browser::Gradient::FarthestSide: rx = far_x; ry = far_y; break;
      case browser::Gradient::ClosestCorner: rx = near_x * k; ry = near_y * k; break;
      case browser::Gradient::Explicit: rx = dimension_px(g.radius_x, w); ry = g.circle ? rx : dimension_px(g.radius_y, h); break;
      default: rx = far_x * k; ry = far_y * k; break;   // farthest-corner
    }
    if (g.circle && g.extent != browser::Gradient::Explicit) {
      const float r = g.extent == browser::Gradient::ClosestSide ? (near_x < near_y ? near_x : near_y)
                      : g.extent == browser::Gradient::FarthestSide ? (far_x > far_y ? far_x : far_y)
                      : g.extent == browser::Gradient::ClosestCorner ? fmath::sqrt(static_cast<double>(near_x * near_x + near_y * near_y))
                                                                     : fmath::sqrt(static_cast<double>(far_x * far_x + far_y * far_y));
      rx = ry = static_cast<float>(r);
    }
    if (rx < least / 2) rx = least / 2;
    if (ry < least / 2) ry = least / 2;
    out->kind = GradientData::Radial;
    out->center = {cx, cy};
    out->radii = {rx, ry};
    length = rx;   // (stop positions in pixels are along the horizontal radius)
  } else {
    // conic: the stops are in turns, the sweep starts at the angle (clockwise from the top) around the centre
    out->kind = GradientData::Conic;
    out->center = {left + static_cast<float>(g.center_x.resolve(static_cast<int32_t>(w * 100))) / 100.0f,
                   top + static_cast<float>(g.center_y.resolve(static_cast<int32_t>(h * 100))) / 100.0f};
    // (the style's default angle is 180 for every gradient kind: a conic gradient without `from` starts at the top)
    const int32_t angle_x100 = g.angle_x100 == 18000 ? 0 : g.angle_x100;
    out->start_angle = static_cast<float>(static_cast<double>(angle_x100) / 100.0 * 3.14159265358979323846 / 180.0);
    length = 1.0f;
  }
  // the stops: positions in pixels (or percent of the length), the missing ones spread evenly, never going back
  float pos[browser::kMaxGradientStops];
  float hint_pos[browser::kMaxGradientStops];   // the colour hint after a stop, in the same unit as pos (NaN-free: has_hint says whether)
  bool given[browser::kMaxGradientStops], has_hint[browser::kMaxGradientStops];
  uint32_t n = 0;
  for (uint32_t i = 0; i < g.stop_count && n < browser::kMaxGradientStops && n < graphics::kMaxGradientStops; ++i) {
    if (g.stops[i].hint) {
      if (n > 0 && !g.stops[i].position.is_auto()) {
        has_hint[n - 1] = true;
        hint_pos[n - 1] = dimension_px(g.stops[i].position, length);
      }
      continue;
    }
    has_hint[n] = false;
    hint_pos[n] = 0.0f;
    given[n] = !g.stops[i].position.is_auto();
    pos[n] = given[n] ? dimension_px(g.stops[i].position, length) : 0.0f;
    out->stops[n].color = g.stops[i].current_color ? ink : g.stops[i].color;
    ++n;
  }
  if (n == 0) return false;
  if (!given[0]) { pos[0] = 0.0f; given[0] = true; }
  if (!given[n - 1]) { pos[n - 1] = length; given[n - 1] = true; }
  for (uint32_t i = 1; i < n; ++i) {
    if (given[i] && pos[i] < pos[i - 1]) pos[i] = pos[i - 1];
  }
  for (uint32_t i = 1; i + 1 < n; ++i) {
    if (given[i]) continue;
    uint32_t j = i;
    while (j < n && !given[j]) ++j;
    const float a = pos[i - 1], c = pos[j];
    for (uint32_t k = i; k < j; ++k) pos[k] = a + (c - a) * static_cast<float>(k - i + 1) / static_cast<float>(j - i + 1);
    i = j - 1;
  }
  for (uint32_t i = 0; i < n; ++i) out->stops[i].offset = length > 0 ? pos[i] / length : 0.0f;
  for (uint32_t i = 0; i < graphics::kMaxGradientStops; ++i) out->hints[i] = -1.0f;
  for (uint32_t i = 0; i + 1 < n; ++i) {
    if (!has_hint[i] || pos[i + 1] <= pos[i]) continue;
    float u = (hint_pos[i] - pos[i]) / (pos[i + 1] - pos[i]);
    out->hints[i] = u < 0.0f ? 0.0f : u > 1.0f ? 1.0f : u;   // (0 and 1 are a hard transition: the painter treats them as none)
  }
  out->stop_count = n;
  return true;
}

float fast_atan2(float y, float x) {   // radians, about 1e-4 accurate
  const float ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
  const float mx = ax > ay ? ax : ay, mn = ax > ay ? ay : ax;
  if (mx == 0.0f) return 0.0f;
  const float a = mn / mx, s = a * a;
  float r = ((-0.0464964749f * s + 0.15931422f) * s - 0.327622764f) * s * a + a;
  if (ay > ax) r = 1.57079637f - r;
  if (x < 0) r = 3.14159274f - r;
  return y < 0 ? -r : r;
}

uint32_t gradient_color(const GradientData& g, float t) {
  const uint32_t n = g.stop_count;
  if (n == 0) return 0;
  if (t <= g.stops[0].offset || n == 1) return g.stops[0].color;
  if (t >= g.stops[n - 1].offset) return g.stops[n - 1].color;
  uint32_t i = 0;
  while (i + 2 < n && t >= g.stops[i + 1].offset) ++i;
  const float o0 = g.stops[i].offset, o1 = g.stops[i + 1].offset;
  if (o1 <= o0) return g.stops[i + 1].color;
  float u = (t - o0) / (o1 - o0);
  const float h = g.hints[i];
  if (h > 0.0f && h < 1.0f && (h < 0.4999f || h > 0.5001f)) u = static_cast<float>(fmath::pow(static_cast<double>(u), fmath::ln(0.5) / fmath::ln(static_cast<double>(h))));
  const uint32_t c0 = g.stops[i].color, c1 = g.stops[i + 1].color;
  const float a0 = static_cast<float>(c0 >> 24), a1 = static_cast<float>(c1 >> 24);
  const float a = a0 + (a1 - a0) * u;
  if (a <= 0.0f) return 0;
  float rgb[3];
  for (int k = 0; k < 3; ++k) {   // premultiplied interpolation
    const int shift = 16 - 8 * k;
    const float p0 = static_cast<float>((c0 >> shift) & 0xFF) * a0, p1 = static_cast<float>((c1 >> shift) & 0xFF) * a1;
    rgb[k] = (p0 + (p1 - p0) * u) / a;
  }
  return (static_cast<uint32_t>(to_byte(a)) << 24) | (static_cast<uint32_t>(to_byte(rgb[0])) << 16) | (static_cast<uint32_t>(to_byte(rgb[1])) << 8) | to_byte(rgb[2]);
}

float gradient_at(const GradientData& g, float x, float y) {
  float t;
  if (g.kind == GradientData::Linear) {
    const float vx = g.to.x - g.from.x, vy = g.to.y - g.from.y, length = vx * vx + vy * vy;
    t = ((x - g.from.x) * vx + (y - g.from.y) * vy) / (length > 1e-12f ? length : 1.0f);
  } else if (g.kind == GradientData::Radial) {
    const float rx = g.radii.x > 1e-6f ? g.radii.x : 1e-6f, ry = g.radii.y > 1e-6f ? g.radii.y : 1e-6f, u = (x - g.center.x) / rx, v = (y - g.center.y) / ry, square = u * u + v * v;
    t = square > 0.0f ? static_cast<float>(fmath::sqrt(static_cast<double>(square))) : 0.0f;
  } else {
    t = fract((fast_atan2(x - g.center.x, -(y - g.center.y)) - g.start_angle) / 6.2831853f);
  }
  if (!g.repeating || g.stop_count == 0) return t;
  const float first = g.stops[0].offset, last = g.stops[g.stop_count - 1].offset, period = last - first;
  return period > 1e-6f ? first + period * fract((t - first) / period) : last;
}

}  // namespace paint
