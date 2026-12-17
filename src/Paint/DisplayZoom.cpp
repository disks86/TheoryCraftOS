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
#include "Paint/DisplayList.hpp"

namespace paint {

namespace {

// Lengths, positions and shapes multiplied by the zoom. Rectangles are scaled by their edges, so that what touched still does.
class Zoom {
 public:
  explicit Zoom(uint32_t percent) : percent_(percent), factor_(static_cast<float>(percent) / 100.0f) {}

  int32_t operator()(int32_t v) const {
    const int64_t scaled = int64_t{v} * percent_, half = scaled < 0 ? -50 : 50, r = (scaled + half) / 100;
    return static_cast<int32_t>(r > kMost ? kMost : r < -kMost ? -kMost : r);
  }
  float operator()(float v) const { return v * factor_; }
  double operator()(double v) const { return v * percent_ / 100.0; }
  graphics::Vec2 operator()(const graphics::Vec2& v) const {
    graphics::Vec2 out = v;
    out.x = (*this)(v.x), out.y = (*this)(v.y);
    return out;
  }
  IRect operator()(const IRect& r) const {
    IRect out;
    out.x = (*this)(r.x), out.y = (*this)(r.y);
    out.width = r.width > 0 ? at_least_one((*this)(sum(r.x, r.width)) - out.x) : r.width;
    out.height = r.height > 0 ? at_least_one((*this)(sum(r.y, r.height)) - out.y) : r.height;
    return out;
  }
  graphics::CornerRadii operator()(const graphics::CornerRadii& r) const {
    return {(*this)(r.tl_x), (*this)(r.tl_y), (*this)(r.tr_x), (*this)(r.tr_y), (*this)(r.br_x), (*this)(r.br_y), (*this)(r.bl_x), (*this)(r.bl_y)};
  }
  // A line that can be seen stays one.
  int32_t line(int32_t width) const { return width > 0 ? at_least_one((*this)(width)) : width; }

 private:
  static constexpr int64_t kMost = int64_t{1} << 29;      // (two of them add up to an int32_t)
  static int32_t at_least_one(int32_t v) { return v < 1 ? 1 : v; }
  static int32_t sum(int32_t a, int32_t b) {
    const int64_t s = int64_t{a} + b;
    return static_cast<int32_t>(s > INT32_MAX ? INT32_MAX : s);
  }
  int64_t percent_;
  float factor_;
};

}  // namespace

void DisplayList::zoom(uint32_t percent) {
  if (percent == 100 || percent == 0) return;
  const Zoom z(percent);
  for (Op& op : ops_) {
    op.rect = z(op.rect);
    op.radii = z(op.radii);
    for (uint16_t& w : op.border_widths) {
      const int32_t to = z.line(w);
      w = static_cast<uint16_t>(to > UINT16_MAX ? UINT16_MAX : to);
    }
    op.text_x64 = z(op.text_x64);
    op.baseline = z(op.baseline);
    op.letter_spacing64 = z(op.letter_spacing64);
    op.word_spacing64 = z(op.word_spacing64);
    op.decoration_thickness = z.line(op.decoration_thickness);
    op.decoration_offset = z(op.decoration_offset);
    op.strike_offset = z(op.strike_offset);
    op.blur = z(op.blur);
  }
  for (GradientData& g : gradients_) g.from = z(g.from), g.to = z(g.to), g.center = z(g.center), g.radii = z(g.radii);
  for (FontSpec& f : fonts_) f.size = static_cast<font::Fixed>(z.line(static_cast<int32_t>(f.size)));
  for (Affine& m : transforms_) m.e = z(m.e), m.f = z(m.f);      // (the scale before and its inverse behind: the rest of the matrix stays)
  for (FilterData& chain : filters_)
    for (FilterStep& step : chain.steps) {
      if (step.kind == FilterStep::Blur) step.amount = z(step.amount);
      step.dx = z(step.dx), step.dy = z(step.dy), step.blur = z(step.blur);
    }
  for (ShadowData& s : shadows_) {
    s.box = z(s.box);
    s.radii = z(s.radii);
    s.dx = z(s.dx), s.dy = z(s.dy), s.spread = z(s.spread);
    s.blur = z(s.blur);
  }
  for (ClipShape& s : shapes_) {
    s.x = z(s.x), s.y = z(s.y), s.width = z(s.width), s.height = z(s.height);
    s.radii = z(s.radii);
    for (graphics::Vec2& p : s.points) p = z(p);
  }
  for (ImageLayerData& i : images_) {
    i.origin = z(i.origin);
    i.clip = z(i.clip);
    i.size_w = i.size_w >= 0 ? z(i.size_w) : i.size_w;
    i.size_h = i.size_h >= 0 ? z(i.size_h) : i.size_h;
    i.pos_x_px100 = z(i.pos_x_px100);
    i.pos_y_px100 = z(i.pos_y_px100);
    i.scale = z(i.scale);
  }
  width_ = z(width_);
  height_ = z(height_);
  left_ = z(left_);
}

}  // namespace paint
