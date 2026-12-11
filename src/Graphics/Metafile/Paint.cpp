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

#include "Graphics/Metafile/Paint.hpp"

namespace graphics::metafile {

namespace {

// HatchStyle 0 (Horizontal) to 52 (SolidDiamond), in the order of the enumeration.
constexpr uint8_t kHatches[53][8] = {
    {0xFF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00},   // Horizontal
    {0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80},   // Vertical
    {0x80, 0x40, 0x20, 0x10, 0x08, 0x04, 0x02, 0x01},   // ForwardDiagonal
    {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80},   // BackwardDiagonal
    {0xFF, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80, 0x80},   // Cross (LargeGrid)
    {0x81, 0x42, 0x24, 0x18, 0x18, 0x24, 0x42, 0x81},   // DiagonalCross
    {0x80, 0x00, 0x00, 0x00, 0x08, 0x00, 0x00, 0x00},   // 05Percent
    {0x80, 0x00, 0x08, 0x00, 0x80, 0x00, 0x08, 0x00},   // 10Percent
    {0x88, 0x00, 0x22, 0x00, 0x88, 0x00, 0x22, 0x00},   // 20Percent
    {0x88, 0x22, 0x88, 0x22, 0x88, 0x22, 0x88, 0x22},   // 25Percent
    {0xAA, 0x44, 0xAA, 0x11, 0xAA, 0x44, 0xAA, 0x11},   // 30Percent
    {0xAA, 0x44, 0xAA, 0x55, 0xAA, 0x44, 0xAA, 0x55},   // 40Percent
    {0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55, 0xAA, 0x55},   // 50Percent
    {0xBB, 0x55, 0xEE, 0x55, 0xBB, 0x55, 0xEE, 0x55},   // 60Percent
    {0xBB, 0x77, 0xEE, 0x55, 0xBB, 0x77, 0xEE, 0x55},   // 70Percent
    {0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD, 0x77, 0xDD},   // 75Percent
    {0x77, 0xFF, 0xDD, 0xFF, 0x77, 0xFF, 0xDD, 0xFF},   // 80Percent
    {0x7F, 0xFF, 0xF7, 0xFF, 0x7F, 0xFF, 0xF7, 0xFF},   // 90Percent
    {0x88, 0x44, 0x22, 0x11, 0x88, 0x44, 0x22, 0x11},   // LightDownwardDiagonal
    {0x11, 0x22, 0x44, 0x88, 0x11, 0x22, 0x44, 0x88},   // LightUpwardDiagonal
    {0xCC, 0x66, 0x33, 0x99, 0xCC, 0x66, 0x33, 0x99},   // DarkDownwardDiagonal
    {0x33, 0x66, 0xCC, 0x99, 0x33, 0x66, 0xCC, 0x99},   // DarkUpwardDiagonal
    {0xC1, 0xE0, 0x70, 0x38, 0x1C, 0x0E, 0x07, 0x83},   // WideDownwardDiagonal
    {0x83, 0x07, 0x0E, 0x1C, 0x38, 0x70, 0xE0, 0xC1},   // WideUpwardDiagonal
    {0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88, 0x88},   // LightVertical
    {0xFF, 0x00, 0x00, 0x00, 0xFF, 0x00, 0x00, 0x00},   // LightHorizontal
    {0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA, 0xAA},   // NarrowVertical
    {0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00, 0xFF, 0x00},   // NarrowHorizontal
    {0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC, 0xCC},   // DarkVertical
    {0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0x00, 0x00},   // DarkHorizontal
    {0x00, 0x00, 0x88, 0x44, 0x22, 0x11, 0x00, 0x00},   // DashedDownwardDiagonal
    {0x00, 0x00, 0x11, 0x22, 0x44, 0x88, 0x00, 0x00},   // DashedUpwardDiagonal
    {0xF0, 0x00, 0x00, 0x00, 0x0F, 0x00, 0x00, 0x00},   // DashedHorizontal
    {0x80, 0x80, 0x80, 0x80, 0x08, 0x08, 0x08, 0x08},   // DashedVertical
    {0x80, 0x10, 0x02, 0x20, 0x01, 0x08, 0x40, 0x04},   // SmallConfetti
    {0xB1, 0x30, 0x03, 0x1B, 0xD8, 0xC0, 0x0C, 0x8D},   // LargeConfetti
    {0x81, 0x42, 0x24, 0x18, 0x81, 0x42, 0x24, 0x18},   // ZigZag
    {0x00, 0x18, 0xA4, 0x03, 0x00, 0x18, 0xA4, 0x03},   // Wave
    {0x01, 0x02, 0x04, 0x08, 0x18, 0x24, 0x42, 0x81},   // DiagonalBrick
    {0xFF, 0x80, 0x80, 0x80, 0xFF, 0x08, 0x08, 0x08},   // HorizontalBrick
    {0x88, 0x54, 0x22, 0x45, 0x88, 0x14, 0x22, 0x51},   // Weave
    {0xAA, 0x55, 0xAA, 0x55, 0xF0, 0xF0, 0xF0, 0xF0},   // Plaid
    {0x80, 0x40, 0x80, 0x00, 0x08, 0x04, 0x08, 0x00},   // Divot
    {0xAA, 0x00, 0x80, 0x00, 0x80, 0x00, 0x80, 0x00},   // DottedGrid
    {0x80, 0x00, 0x22, 0x00, 0x08, 0x00, 0x22, 0x00},   // DottedDiamond
    {0x03, 0x84, 0x48, 0x30, 0x0C, 0x02, 0x01, 0x01},   // Shingle
    {0xFF, 0x66, 0xFF, 0x99, 0xFF, 0x66, 0xFF, 0x99},   // Trellis
    {0x77, 0x89, 0x8F, 0x8F, 0x77, 0x98, 0xF8, 0xF8},   // Sphere
    {0xFF, 0x88, 0x88, 0x88, 0xFF, 0x88, 0x88, 0x88},   // SmallGrid
    {0x99, 0x66, 0x66, 0x99, 0x99, 0x66, 0x66, 0x99},   // SmallCheckerBoard
    {0xF0, 0xF0, 0xF0, 0xF0, 0x0F, 0x0F, 0x0F, 0x0F},   // LargeCheckerBoard
    {0x82, 0x44, 0x28, 0x10, 0x28, 0x44, 0x82, 0x01},   // OutlinedDiamond
    {0x10, 0x38, 0x7C, 0xFE, 0x7C, 0x38, 0x10, 0x00},   // SolidDiamond
};

// A pixel index wrapped into [0, n): -1 when it falls outside a clamped picture.
int64_t wrap_index(int64_t i, int64_t n, bool flip, Wrap wrap) {
  if (i >= 0 && i < n) return i;
  if (wrap == Wrap::Clamp) return -1;
  if (wrap == Wrap::Extend) return i < 0 ? 0 : n - 1;
  if (!flip) return ((i % n) + n) % n;
  const int64_t m = ((i % (2 * n)) + 2 * n) % (2 * n);
  return m < n ? m : 2 * n - 1 - m;
}

uint32_t pixel(const ImageView& im, int64_t x, int64_t y, Wrap wrap, uint32_t clamp) {
  const bool fx = wrap == Wrap::TileFlipX || wrap == Wrap::TileFlipXY, fy = wrap == Wrap::TileFlipY || wrap == Wrap::TileFlipXY;
  const int64_t ix = wrap_index(x, im.width, fx, wrap), iy = wrap_index(y, im.height, fy, wrap);
  if (ix < 0 || iy < 0) return clamp;
  return im.pixels[uint64_t(iy) * im.width + uint64_t(ix)];
}

uint32_t bilinear(const ImageView& im, double u, double v, Wrap wrap, uint32_t clamp) {
  const double fu = u - 0.5, fv = v - 0.5;
  const double x0 = dfloor(fu), y0 = dfloor(fv);
  const uint32_t ax = static_cast<uint32_t>((fu - x0) * 256), ay = static_cast<uint32_t>((fv - y0) * 256);
  const int64_t ix = static_cast<int64_t>(x0), iy = static_cast<int64_t>(y0);
  const uint32_t p00 = pixel(im, ix, iy, wrap, clamp), p10 = pixel(im, ix + 1, iy, wrap, clamp);
  const uint32_t p01 = pixel(im, ix, iy + 1, wrap, clamp), p11 = pixel(im, ix + 1, iy + 1, wrap, clamp);
  uint32_t out = 0;
  for (uint32_t shift = 0; shift < 32; shift += 8) {
    const uint32_t a = (p00 >> shift) & 0xFF, b = (p10 >> shift) & 0xFF, c = (p01 >> shift) & 0xFF, d = (p11 >> shift) & 0xFF;
    const uint32_t top = a * (256 - ax) + b * ax, bottom = c * (256 - ax) + d * ax;
    out |= ((top * (256 - ay) + bottom * ay + 32768) >> 16) << shift;
  }
  return out;
}

double keys(double x) {   // the cubic convolution kernel, a = -1/2
  x = dabs(x);
  if (x < 1) return (1.5 * x - 2.5) * x * x + 1;
  if (x < 2) return ((-0.5 * x + 2.5) * x - 4) * x + 2;
  return 0;
}

uint32_t bicubic(const ImageView& im, double u, double v, Wrap wrap, uint32_t clamp) {
  const double fu = u - 0.5, fv = v - 0.5;
  const int64_t ix = static_cast<int64_t>(dfloor(fu)), iy = static_cast<int64_t>(dfloor(fv));
  double wx[4], wy[4];
  for (int k = 0; k < 4; ++k) {
    wx[k] = keys(fu - static_cast<double>(ix - 1 + k));
    wy[k] = keys(fv - static_cast<double>(iy - 1 + k));
  }
  double acc[4] = {0, 0, 0, 0};
  for (int j = 0; j < 4; ++j) {
    for (int i = 0; i < 4; ++i) {
      const uint32_t p = pixel(im, ix - 1 + i, iy - 1 + j, wrap, clamp);
      const double w = wx[i] * wy[j];
      for (int c = 0; c < 4; ++c) acc[c] += w * static_cast<double>((p >> (8 * c)) & 0xFF);
    }
  }
  const double alpha = dclamp(acc[3], 0, 255);
  uint32_t out = static_cast<uint32_t>(alpha + 0.5) << 24;
  for (int c = 0; c < 3; ++c) out |= static_cast<uint32_t>(dclamp(acc[c], 0, alpha) + 0.5) << (8 * c);   // (premultiplied: no channel above alpha)
  return out;
}

}  // namespace

const uint8_t* hatch_pattern(uint32_t style) { return style < 53 ? kHatches[style] : nullptr; }

uint32_t sample(const ImageView& image, double u, double v, Filter filter, Wrap wrap, uint32_t clamp, double footprint) {
  if (!image.valid() || !finite(u) || !finite(v)) [[unlikely]] return 0;
  switch (filter) {
    case Filter::Nearest:
      return pixel(image, static_cast<int64_t>(dfloor(u)), static_cast<int64_t>(dfloor(v)), wrap, clamp);
    case Filter::Bicubic:
      return bicubic(image, u, v, wrap, clamp);
    case Filter::Box: {
      if (footprint <= 1.5) return bilinear(image, u, v, wrap, clamp);
      const uint32_t k = footprint > 8 ? 8 : static_cast<uint32_t>(footprint + 0.5);
      uint32_t sum[4] = {0, 0, 0, 0};
      for (uint32_t j = 0; j < k; ++j) {
        for (uint32_t i = 0; i < k; ++i) {
          const double su = u + footprint * ((i + 0.5) / k - 0.5), sv = v + footprint * ((j + 0.5) / k - 0.5);
          const uint32_t p = bilinear(image, su, sv, wrap, clamp);
          for (int c = 0; c < 4; ++c) sum[c] += (p >> (8 * c)) & 0xFF;
        }
      }
      const uint32_t n = k * k;
      return ((sum[3] + n / 2) / n) << 24 | ((sum[2] + n / 2) / n) << 16 | ((sum[1] + n / 2) / n) << 8 | ((sum[0] + n / 2) / n);
    }
    default:
      return bilinear(image, u, v, wrap, clamp);
  }
}

void GammaTables::build() {
  if (built_) return;
  for (uint32_t i = 0; i < 256; ++i) linear_[i] = static_cast<float>(fmath::pow(i / 255.0, 2.2));
  for (uint32_t i = 0; i < 4096; ++i) encoded_[i] = static_cast<uint8_t>(fmath::pow(i / 4095.0, 1 / 2.2) * 255 + 0.5);
  encoded_[0] = 0;
  built_ = true;
}

// --- paints -------------------------------------------------------------------------------------------------------------------------

void Paint::set_solid(uint32_t argb) {
  kind_ = Kind::Solid;
  solid_ = premultiply(argb);
  opacity_ = 255;
}

void Paint::set_hatch(uint32_t style, uint32_t fore, uint32_t back, int32_t origin_x, int32_t origin_y) {
  kind_ = Kind::Hatch;
  hatch_ = hatch_pattern(style);
  if (!hatch_) hatch_ = kHatches[0];
  fore_ = premultiply(fore);
  back_ = premultiply(back);
  origin_x_ = origin_x;
  origin_y_ = origin_y;
  opacity_ = 255;
}

void Paint::set_texture(const ImageView& image, const Matrix& to_image, Wrap wrap, Filter filter) {
  kind_ = Kind::Texture;
  image_ = image;
  to_ = to_image;
  wrap_ = wrap;
  filter_ = filter;
  footprint_ = to_image.scale();
  opacity_ = 255;
}

uint32_t Paint::mix(uint32_t a, uint32_t b, double t) const {
  t = dclamp(t, 0, 1);
  if (!gamma_) {
    uint32_t out = 0;
    for (uint32_t shift = 0; shift < 32; shift += 8) {
      const double ca = (a >> shift) & 0xFF, cb = (b >> shift) & 0xFF;
      out |= static_cast<uint32_t>(ca + (cb - ca) * t + 0.5) << shift;
    }
    return premultiply(out);
  }
  const double aa = a >> 24, ab = b >> 24;
  uint32_t out = static_cast<uint32_t>(aa + (ab - aa) * t + 0.5) << 24;
  for (uint32_t shift = 0; shift < 24; shift += 8) {
    const float la = gamma_tables_.to_linear((a >> shift) & 0xFF), lb = gamma_tables_.to_linear((b >> shift) & 0xFF);
    out |= gamma_tables_.from_linear(la + (lb - la) * static_cast<float>(t)) << shift;
  }
  return premultiply(out);
}

namespace {
// The blend at t: a factor (blend factors) or a colour (presets), from the stops in increasing position.
double blend_factor(ArrayView<const BlendStop> stops, double t) {
  if (stops.size() == 0) return t;
  if (t <= stops[0].position) return stops[0].factor;
  for (uint64_t i = 1; i < stops.size(); ++i) {
    if (t <= stops[i].position) {
      const double span = stops[i].position - stops[i - 1].position;
      const double k = span > 1e-12 ? (t - stops[i - 1].position) / span : 1;
      return stops[i - 1].factor + (stops[i].factor - stops[i - 1].factor) * k;
    }
  }
  return stops[stops.size() - 1].factor;
}
}  // namespace

bool Paint::set_linear(const Matrix& to_brush, const RectF& rect, uint32_t start, uint32_t end, ArrayView<const BlendStop> blend, bool presets, Wrap wrap,
                       bool gamma) {
  kind_ = Kind::Linear;
  to_ = to_brush;
  rect_ = rect;
  wrap_ = wrap;
  gamma_ = gamma;
  opacity_ = 255;
  if (gamma) gamma_tables_.build();
  for (uint32_t i = 0; i < 1024; ++i) {
    const double t = i / 1023.0;
    if (presets && blend.size() > 0) {
      uint32_t c = blend[0].color;
      if (t > blend[0].position) {
        c = blend[blend.size() - 1].color;
        for (uint64_t k = 1; k < blend.size(); ++k) {
          if (t <= blend[k].position) {
            const double span = blend[k].position - blend[k - 1].position;
            table_[i] = mix(blend[k - 1].color, blend[k].color, span > 1e-12 ? (t - blend[k - 1].position) / span : 1);
            goto next;
          }
        }
      }
      table_[i] = premultiply(c);
    } else {
      table_[i] = mix(start, end, blend_factor(blend, t));
    }
  next:;
  }
  return true;
}

bool Paint::set_path(const Matrix& to_brush, ArrayView<const PointF> boundary, PointF centre, uint32_t centre_color, ArrayView<const uint32_t> surround,
                     ArrayView<const BlendStop> blend, bool presets, double focus_x, double focus_y, Wrap wrap, bool gamma) {
  kind_ = Kind::Path;
  to_ = to_brush;
  wrap_ = wrap;
  gamma_ = gamma;
  presets_ = presets;
  opacity_ = 255;
  if (gamma) gamma_tables_.build();
  boundary_.clear();
  surround_.clear();
  blend_.clear();
  if (!boundary_.append(boundary) || !blend_.append(blend)) [[unlikely]] return false;
  for (uint64_t i = 0; i < boundary.size(); ++i) {
    const uint32_t c = surround.size() == 0 ? 0xFFFFFFFFu : surround[i < surround.size() ? i : surround.size() - 1];
    if (!surround_.push_back(c)) [[unlikely]] return false;
  }
  centre_ = centre;
  centre_color_ = centre_color;
  focus_x_ = dclamp(focus_x, 0, 1);
  focus_y_ = dclamp(focus_y, 0, 1);
  box_x0_ = box_y0_ = 1e300;
  box_x1_ = box_y1_ = -1e300;
  for (const PointF& p : boundary) {
    box_x0_ = dmin(box_x0_, p.x), box_y0_ = dmin(box_y0_, p.y), box_x1_ = dmax(box_x1_, p.x), box_y1_ = dmax(box_y1_, p.y);
  }
  return true;
}

uint32_t Paint::path_color(PointF p) const {
  const uint64_t n = boundary_.count();
  if (n < 2) return 0;
  // Tiling: the point folded into the boundary's bounding box.
  if (wrap_ != Wrap::Clamp && box_x1_ > box_x0_ && box_y1_ > box_y0_) {
    const double w = box_x1_ - box_x0_, h = box_y1_ - box_y0_;
    const bool fx = wrap_ == Wrap::TileFlipX || wrap_ == Wrap::TileFlipXY, fy = wrap_ == Wrap::TileFlipY || wrap_ == Wrap::TileFlipXY;
    double u = dmod(p.x - box_x0_, fx ? 2 * w : w), v = dmod(p.y - box_y0_, fy ? 2 * h : h);
    if (u > w) u = 2 * w - u;
    if (v > h) v = 2 * h - v;
    p = PointF{box_x0_ + u, box_y0_ + v};
  }
  // Inside the boundary (alternate rule)?
  bool inside = false;
  for (uint64_t i = 0, j = n - 1; i < n; j = i++) {
    const PointF a = boundary_[i], b = boundary_[j];
    if ((a.y > p.y) != (b.y > p.y) && p.x < (b.x - a.x) * (p.y - a.y) / (b.y - a.y) + a.x) inside = !inside;
  }
  if (!inside) return 0;
  const PointF d = p - centre_;
  const double dl = length(d);
  if (!(dl > 1e-12)) return premultiply(centre_color_);
  // Where the ray from the centre through p leaves the boundary: the smallest s >= 1 with centre + s d on an edge.
  double best = 1e300;
  uint64_t edge = 0;
  double along = 0;
  for (uint64_t i = 0; i < n; ++i) {
    const PointF a = boundary_[i], b = boundary_[(i + 1) % n];
    const PointF e = b - a;
    const double den = cross(d, e);
    if (dabs(den) < 1e-15) continue;
    const PointF ac = a - centre_;
    const double s = cross(ac, e) / den, r = cross(ac, d) / den;
    if (r < -1e-9 || r > 1 + 1e-9 || s < 1 - 1e-9) continue;
    if (s < best) {
      best = s;
      edge = i;
      along = dclamp(r, 0, 1);
    }
  }
  if (!(best < 1e299)) best = 1, edge = 0, along = 0;
  double t = 1 - 1 / best;   // 0 on the boundary, 1 at the centre
  const double f = dsqrt((focus_x_ * d.x) * (focus_x_ * d.x) + (focus_y_ * d.y) * (focus_y_ * d.y)) / dl;
  if (f > 0) t = f >= 1 ? 1 : dmin(1, t / (1 - f));
  if (presets_ && blend_.count() > 0) {
    const ArrayView<const BlendStop> b = blend_.view();
    if (t <= b[0].position) return premultiply(b[0].color);
    for (uint64_t k = 1; k < b.size(); ++k) {
      if (t <= b[k].position) {
        const double span = b[k].position - b[k - 1].position;
        return mix(b[k - 1].color, b[k].color, span > 1e-12 ? (t - b[k - 1].position) / span : 1);
      }
    }
    return premultiply(b[b.size() - 1].color);
  }
  const uint32_t edge_color = mix(surround_[edge], surround_[(edge + 1) % n], along);
  return mix(unpremultiply(edge_color), centre_color_, blend_factor(blend_.view(), t));
}

void Paint::shade(int32_t y, int32_t x0, ArrayView<uint32_t> out) const {
  const uint64_t count = out.size();
  switch (kind_) {
    case Kind::Solid:
      out.fill(solid_);
      break;
    case Kind::Hatch: {
      const uint8_t bits = hatch_[uint32_t(y - origin_y_) & 7];
      for (uint64_t i = 0; i < count; ++i) {
        const uint32_t x = uint32_t(x0 + int32_t(i) - origin_x_) & 7;
        out[i] = (bits & (0x80u >> x)) ? fore_ : back_;
      }
      break;
    }
    case Kind::Texture: {
      const Filter filter = filter_ == Filter::Box && footprint_ <= 1.5 ? Filter::Bilinear : filter_;
      for (uint64_t i = 0; i < count; ++i) {
        const PointF p = to_.apply(PointF{x0 + double(i) + 0.5, y + 0.5});
        out[i] = sample(image_, p.x, p.y, filter, wrap_, 0, footprint_);
      }
      break;
    }
    case Kind::Linear: {
      const double inv_w = rect_.width != 0 ? 1 / rect_.width : 0;
      const bool mirror = wrap_ == Wrap::TileFlipX || wrap_ == Wrap::TileFlipXY;
      for (uint64_t i = 0; i < count; ++i) {
        const PointF p = to_.apply(PointF{x0 + double(i) + 0.5, y + 0.5});
        double t = (p.x - rect_.x) * inv_w;
        if (wrap_ == Wrap::Clamp) t = dclamp(t, 0, 1);
        else if (mirror) {
          t = dmod(t, 2);
          if (t > 1) t = 2 - t;
        } else {
          t = dmod(t, 1);
        }
        const int32_t k = static_cast<int32_t>(t * 1023 + 0.5);
        out[i] = table_[k < 0 ? 0 : (k > 1023 ? 1023 : k)];
      }
      break;
    }
    case Kind::Path:
      for (uint64_t i = 0; i < count; ++i) out[i] = path_color(to_.apply(PointF{x0 + double(i) + 0.5, y + 0.5}));
      break;
  }
  if (opacity_ != 255)
    for (uint32_t& p : out) p = scale_premultiplied(p, opacity_);
}

}  // namespace graphics::metafile
