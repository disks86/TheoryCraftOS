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

#include "Document/Pdf/Reader/PdfCanvas.hpp"

namespace document::pdf {

namespace {

struct Rgb {
  float r, g, b;
};
float least(float a, float b) { return a < b ? a : b; }
float most(float a, float b) { return a > b ? a : b; }

// The blend functions of 11.3.5, one component at a time: b is the backdrop, s the source.
float blend_component(Blend mode, float b, float s) {
  switch (mode) {
    case Blend::Multiply: return b * s;
    case Blend::Screen: return b + s - b * s;
    case Blend::Overlay: return b <= 0.5f ? 2 * b * s : 1 - 2 * (1 - b) * (1 - s);
    case Blend::Darken: return least(b, s);
    case Blend::Lighten: return most(b, s);
    case Blend::ColorDodge: return b == 0 ? 0 : s >= 1 ? 1 : least(1, b / (1 - s));
    case Blend::ColorBurn: return b >= 1 ? 1 : s <= 0 ? 0 : 1 - least(1, (1 - b) / s);
    case Blend::HardLight: return s <= 0.5f ? 2 * b * s : 1 - 2 * (1 - b) * (1 - s);
    case Blend::SoftLight: {
      if (s <= 0.5f) return b - (1 - 2 * s) * b * (1 - b);
      const float d = b <= 0.25f ? ((16 * b - 12) * b + 4) * b : static_cast<float>(xps::xps_sqrt(static_cast<double>(b)));
      return b + (2 * s - 1) * (d - b);
    }
    case Blend::Difference: return b > s ? b - s : s - b;
    case Blend::Exclusion: return b + s - 2 * b * s;
    default: return s;
  }
}

float luminosity(const Rgb& c) { return 0.3f * c.r + 0.59f * c.g + 0.11f * c.b; }
float saturation(const Rgb& c) { return most(c.r, most(c.g, c.b)) - least(c.r, least(c.g, c.b)); }
Rgb with_luminosity(Rgb c, float l) {
  const float d = l - luminosity(c);
  c = {c.r + d, c.g + d, c.b + d};
  const float y = luminosity(c), n = least(c.r, least(c.g, c.b)), x = most(c.r, most(c.g, c.b));
  if (n < 0 && y - n > 1e-6f) c = {y + (c.r - y) * y / (y - n), y + (c.g - y) * y / (y - n), y + (c.b - y) * y / (y - n)};
  if (x > 1 && x - y > 1e-6f) c = {y + (c.r - y) * (1 - y) / (x - y), y + (c.g - y) * (1 - y) / (x - y), y + (c.b - y) * (1 - y) / (x - y)};
  return c;
}
Rgb with_saturation(const Rgb& c, float s) {
  const float n = least(c.r, least(c.g, c.b)), x = most(c.r, most(c.g, c.b));
  if (x - n < 1e-6f) return {0, 0, 0};
  const float by = s / (x - n);
  return {(c.r - n) * by, (c.g - n) * by, (c.b - n) * by};
}

Rgb blend(Blend mode, const Rgb& b, const Rgb& s) {
  switch (mode) {
    case Blend::Hue: return with_luminosity(with_saturation(s, saturation(b)), luminosity(b));
    case Blend::Saturation: return with_luminosity(with_saturation(b, saturation(s)), luminosity(b));
    case Blend::Color: return with_luminosity(s, luminosity(b));
    case Blend::Luminosity: return with_luminosity(b, luminosity(s));
    default: return {blend_component(mode, b.r, s.r), blend_component(mode, b.g, s.g), blend_component(mode, b.b, s.b)};
  }
}

Rgb straight(uint32_t pixel) {
  const uint32_t a = pixel >> 24;
  if (a == 0) return {0, 0, 0};
  const float by = 1.0f / static_cast<float>(a);
  return {static_cast<float>(pixel >> 16 & 255) * by, static_cast<float>(pixel >> 8 & 255) * by, static_cast<float>(pixel & 255) * by};
}
uint32_t byte_of(float v) { return v <= 0 ? 0 : v >= 1 ? 255 : static_cast<uint32_t>(v * 255 + 0.5f); }

// Both multiplied by their alpha.
uint32_t over(uint32_t below, uint32_t above) {
  const uint32_t left = 255 - (above >> 24);
  const auto channel = [&](uint32_t shift) {
    const uint32_t v = (above >> shift & 255) + multiply_255(below >> shift & 255, left);
    return (v > 255 ? 255 : v) << shift;
  };
  return channel(24) | channel(16) | channel(8) | channel(0);
}
uint32_t composite(uint32_t below, uint32_t above, Blend mode) {
  if (mode == Blend::Normal || below >> 24 == 0 || above >> 24 == 0) return over(below, above);
  const Rgb b = straight(below), s = straight(above), mixed = blend(mode, b, s);
  const float ab = static_cast<float>(below >> 24) / 255, as = static_cast<float>(above >> 24) / 255, a = ab + as - ab * as;
  const auto channel = [&](float cb, float cs, float cm) { return byte_of((1 - ab) * as * cs + (1 - as) * ab * cb + ab * as * cm); };
  return byte_of(a) << 24 | channel(b.r, s.r, mixed.r) << 16 | channel(b.g, s.g, mixed.g) << 8 | channel(b.b, s.b, mixed.b);
}
uint32_t scaled(uint32_t pixel, uint32_t by) {
  return multiply_255(pixel >> 24, by) << 24 | multiply_255(pixel >> 16 & 255, by) << 16 | multiply_255(pixel >> 8 & 255, by) << 8 | multiply_255(pixel & 255, by);
}
uint32_t mixed(uint32_t from, uint32_t to, uint32_t how_much) {
  const uint32_t a = scaled(from, 255 - how_much), b = scaled(to, how_much);
  const auto channel = [&](uint32_t shift) {
    const uint32_t v = (a >> shift & 255) + (b >> shift & 255);
    return (v > 255 ? 255 : v) << shift;
  };
  return channel(24) | channel(16) | channel(8) | channel(0);
}

uint64_t area_of(const IRect& r) { return r.empty() ? 0 : static_cast<uint64_t>(r.x1 - r.x0) * static_cast<uint64_t>(r.y1 - r.y0); }

struct MaskSink final : xps::ICoverageSink {
  Mask* mask;
  bool add;   // to what is there; otherwise the row is written
  void row(int32_t y, int32_t x0, int32_t x1, const uint8_t* coverage) override {
    const ArrayView<uint8_t> to = mask->row(y);
    for (int32_t x = x0; x < x1; ++x) {
      uint8_t& v = to[static_cast<uint64_t>(x - mask->rect.x0)];
      const uint32_t c = coverage[x - x0];
      v = static_cast<uint8_t>(add ? v + c - multiply_255(v, c) : c);
    }
  }
};

}  // namespace

Blend blend_named(StringView name) {
  constexpr StringView kNames[] = {"Normal", "Multiply", "Screen", "Overlay", "Darken", "Lighten", "ColorDodge", "ColorBurn", "HardLight", "SoftLight", "Difference", "Exclusion", "Hue", "Saturation", "Color", "Luminosity"};
  for (uint32_t i = 0; i < 16; ++i)
    if (name.equals(kNames[i])) return static_cast<Blend>(i);
  return Blend::Normal;
}

bool Mask::reset(const IRect& area, uint8_t value) {
  rect = area.empty() ? IRect{} : area;
  coverage.clear();
  if (!coverage.resize(area_of(rect))) [[unlikely]] return false;
  if (value != 0) coverage.view().fill(value);
  return true;
}

struct Canvas::Sink final : xps::ICoverageSink {
  Canvas* canvas;
  const PaintState* state;
  uint32_t rgb;
  IPaint* paint;
  void row(int32_t y, int32_t x0, int32_t x1, const uint8_t* coverage) override { canvas->paint_row(*state, y, x0, x1, coverage, rgb, paint); }
};

bool Canvas::begin(int32_t width, int32_t height, uint32_t paper) {
  layers_.clear();
  UniquePointer<Layer> page = UniquePointer<Layer>::make(allocator_, allocator_);
  if (!page || width <= 0 || height <= 0) [[unlikely]] return false;
  page->rect = {0, 0, width, height};
  const uint64_t w = static_cast<uint64_t>(width);
  if (!page->pixels.resize(area_of(page->rect)) || !row_.resize(w) || !colors_.resize(w)) [[unlikely]] return false;
  page->pixels.view().fill(paper);
  return layers_.push_back(static_cast<UniquePointer<Layer>&&>(page));
}

void Canvas::paint_row(const PaintState& state, int32_t y, int32_t x0, int32_t x1, const uint8_t* coverage, uint32_t rgb, IPaint* paint) {
  Layer& layer = *layers_[layers_.count() - 1];
  const IRect limit = state.clip.rect.intersect(layer.rect);
  if (y < limit.y0 || y >= limit.y1) return;
  if (x0 < limit.x0) {
    coverage = coverage ? coverage + (limit.x0 - x0) : nullptr;
    x0 = limit.x0;
  }
  if (x1 > limit.x1) x1 = limit.x1;
  if (x0 >= x1) return;
  const uint64_t n = static_cast<uint64_t>(x1 - x0);
  // How much of the paint reaches each pixel.
  const ArrayView<uint8_t> amount = row_.view().first(n);
  const uint32_t alpha = state.alpha >= 1 ? 255 : state.alpha <= 0 ? 0 : static_cast<uint32_t>(state.alpha * 255 + 0.5);
  if (alpha == 0) return;
  // (a knockout group needs to know the shape and the opacity apart)
  const bool knockout = layer.knockout;
  if (coverage) (void)amount.copy_from(ArrayView<const uint8_t>(coverage, n));
  else amount.fill(255);
  if (alpha != 255 && !knockout)
    for (uint8_t& a : amount) a = static_cast<uint8_t>(multiply_255(a, alpha));
  const auto apply = [&](const Mask& m) {
    const bool inside_y = y >= m.rect.y0 && y < m.rect.y1;
    const ArrayView<const uint8_t> row = inside_y ? m.row(y) : ArrayView<const uint8_t>();
    for (uint64_t i = 0; i < n; ++i) {
      const int32_t x = x0 + static_cast<int32_t>(i);
      const uint32_t v = inside_y && x >= m.rect.x0 && x < m.rect.x1 ? row[static_cast<uint64_t>(x - m.rect.x0)] : m.outside;
      amount[i] = static_cast<uint8_t>(multiply_255(amount[i], v));
    }
  };
  if (state.clip.mask) apply(*state.clip.mask);
  if (state.soft_mask) apply(*state.soft_mask);

  const uint64_t at = static_cast<uint64_t>(y - layer.rect.y0) * static_cast<uint64_t>(layer.rect.x1 - layer.rect.x0) + static_cast<uint64_t>(x0 - layer.rect.x0);
  const ArrayView<uint32_t> to = layer.pixels.view().subview(at, n);
  ArrayView<uint32_t> colors;
  if (paint) {
    colors = colors_.view().first(n);
    paint->colors(y, x0, colors);
  }
  const uint32_t solid = 0xFF000000u | (rgb & 0xFFFFFF);
  if (!knockout && layer.alpha.count() == 0 && state.blend == Blend::Normal) {
    for (uint64_t i = 0; i < n; ++i) {
      const uint32_t a = amount[i];
      if (a == 0) continue;
      const uint32_t source = paint ? colors[i] : solid;
      to[i] = a == 255 && source >> 24 == 255 ? source : over(to[i], a == 255 ? source : scaled(source, a));
    }
    return;
  }
  for (uint64_t i = 0; i < n; ++i) {
    const uint32_t a = amount[i];
    if (a == 0) continue;
    uint32_t source = paint ? colors[i] : solid;
    if (!knockout) {
      source = scaled(source, a);
      to[i] = composite(to[i], source, state.blend);
      if (layer.alpha.count() != 0) {
        uint8_t& group = layer.alpha[at + i];
        group = static_cast<uint8_t>(group + (source >> 24) - multiply_255(group, source >> 24));
      }
      continue;
    }
    // What the group painted here before is replaced, not painted over.
    source = scaled(source, alpha);
    const uint32_t below = layer.backdrop.count() != 0 ? layer.backdrop[at + i] : 0;
    to[i] = mixed(to[i], composite(below, source, state.blend), a);
    if (layer.alpha.count() != 0) {
      uint8_t& group = layer.alpha[at + i];
      group = static_cast<uint8_t>(multiply_255(group, 255 - a) + multiply_255(source >> 24, a));
    }
  }
}

bool Canvas::fill(const xps::Polygons& shape, bool nonzero, const PaintState& state, uint32_t rgb, IPaint* paint) {
  const IRect area = state.clip.rect.intersect(bounds());
  if (area.empty()) return true;
  Sink sink;
  sink.canvas = this;
  sink.state = &state;
  sink.rgb = rgb;
  sink.paint = paint;
  return rasterizer_.fill(shape, nonzero, area, sink);
}

bool Canvas::fill_rect(const IRect& rect, const PaintState& state, uint32_t rgb, IPaint* paint) {
  const IRect area = rect.intersect(state.clip.rect).intersect(bounds());
  for (int32_t y = area.y0; y < area.y1; ++y) paint_row(state, y, area.x0, area.x1, nullptr, rgb, paint);
  return true;
}

bool Canvas::fill_mask(const Mask& mask, int32_t x, int32_t y, const PaintState& state, uint32_t rgb, IPaint* paint) {
  const int32_t w = mask.rect.x1 - mask.rect.x0, h = mask.rect.y1 - mask.rect.y0;
  const IRect area = IRect{x, y, x + w, y + h}.intersect(state.clip.rect).intersect(bounds());
  for (int32_t at = area.y0; at < area.y1; ++at) paint_row(state, at, area.x0, area.x1, mask.row(mask.rect.y0 + at - y).dropped(static_cast<uint64_t>(area.x0 - x)).data(), rgb, paint);
  return true;
}

bool Canvas::rasterize(const xps::Polygons& shape, bool nonzero, Mask* mask) {
  if (mask->rect.empty()) return true;
  MaskSink sink;
  sink.mask = mask;
  sink.add = true;
  return rasterizer_.fill(shape, nonzero, mask->rect, sink);
}

bool Canvas::clip(Clip* clip, const xps::Polygons& shape, bool nonzero) {
  // The pixels it can touch at all.
  if (shape.points.count() == 0) {
    *clip = Clip();
    return true;
  }
  Point low = shape.points[0], high = low;
  for (const Point& p : shape.points) {
    low = {p.x < low.x ? p.x : low.x, p.y < low.y ? p.y : low.y};
    high = {p.x > high.x ? p.x : high.x, p.y > high.y ? p.y : high.y};
  }
  const auto pixel = [](double v, double slack) {
    v += slack;
    v = v < -1e8 ? -1e8 : v > 1e8 ? 1e8 : v;
    const int32_t i = static_cast<int32_t>(v);
    return i > v ? i - 1 : i;
  };
  IRect box{pixel(low.x, 0.001), pixel(low.y, 0.001), pixel(high.x, 0.999), pixel(high.y, 0.999)};
  box.x1 += box.x1 == box.x0;   // (a clip without width still lets the pixel it runs through be painted)
  box.y1 += box.y1 == box.y0;
  clip->rect = clip->rect.intersect(box).intersect(bounds());
  if (clip->rect.empty()) return true;
  // A rectangle along the pixels needs no more than that: whatever touches a pixel may paint it, so that pictures cut into stripes have no seams.
  if (shape.ends.count() == 1 && (shape.points.count() == 4 || shape.points.count() == 5)) {
    bool straight_edges = true;
    const uint64_t n = shape.points.count();
    for (uint64_t i = 0; i < n; ++i) {
      const Point a = shape.points[i], b = shape.points[(i + 1) % n];
      const double dx = a.x - b.x, dy = a.y - b.y;
      straight_edges &= (dx < 0.01 && dx > -0.01) || (dy < 0.01 && dy > -0.01);
    }
    if (straight_edges) return true;
  }
  SharedPointer<Mask> mask = SharedPointer<Mask>::make(allocator_, allocator_);
  if (!mask || !mask->reset(clip->rect, 0)) [[unlikely]] return false;
  MaskSink sink;
  sink.mask = mask.get();
  sink.add = false;
  if (!rasterizer_.fill(shape, nonzero, clip->rect, sink)) [[unlikely]] return false;
  return this->clip(clip, mask);
}

bool Canvas::clip(Clip* clip, const SharedPointer<Mask>& mask) {
  clip->rect = clip->rect.intersect(mask->rect);
  if (!clip->mask) {
    clip->mask = mask;
    return true;
  }
  SharedPointer<Mask> both = SharedPointer<Mask>::make(allocator_, allocator_);
  if (!both || !both->reset(clip->rect, 0)) [[unlikely]] return false;
  for (int32_t y = clip->rect.y0; y < clip->rect.y1; ++y) {
    const ArrayView<uint8_t> to = both->row(y);
    const ArrayView<const uint8_t> a = clip->mask->row(y).dropped(static_cast<uint64_t>(clip->rect.x0 - clip->mask->rect.x0)), b = mask->row(y).dropped(static_cast<uint64_t>(clip->rect.x0 - mask->rect.x0));
    for (uint64_t i = 0; i < to.size(); ++i) to[i] = static_cast<uint8_t>(multiply_255(a[i], b[i]));
  }
  clip->mask = both;
  return true;
}

bool Canvas::push_group(const IRect& area, bool isolated, bool knockout) {
  if (layers_.count() > kMaxGroups) [[unlikely]] return false;
  UniquePointer<Layer> layer = UniquePointer<Layer>::make(allocator_, allocator_);
  if (!layer) [[unlikely]] return false;
  Layer& below = *layers_[layers_.count() - 1];
  layer->rect = area.intersect(below.rect);
  layer->isolated = isolated;
  layer->knockout = knockout;
  const uint64_t size = area_of(layer->rect);
  if (!layer->pixels.resize(size)) [[unlikely]] return false;
  if (!isolated) {
    if (!layer->backdrop.resize(size) || !layer->alpha.resize(size)) [[unlikely]] return false;
    const uint64_t w = static_cast<uint64_t>(layer->rect.x1 - layer->rect.x0), below_w = static_cast<uint64_t>(below.rect.x1 - below.rect.x0);
    for (int32_t y = layer->rect.y0; y < layer->rect.y1; ++y) {
      const ArrayView<const uint32_t> from = below.pixels.view().subview(static_cast<uint64_t>(y - below.rect.y0) * below_w + static_cast<uint64_t>(layer->rect.x0 - below.rect.x0), w);
      const uint64_t at = static_cast<uint64_t>(y - layer->rect.y0) * w;
      (void)layer->pixels.view().subview(at, w).copy_from(from);
      (void)layer->backdrop.view().subview(at, w).copy_from(from);
    }
  }
  return layers_.push_back(static_cast<UniquePointer<Layer>&&>(layer));
}

void Canvas::drop_group() {
  if (layers_.count() > 1) (void)layers_.remove_at(layers_.count() - 1);
}

bool Canvas::pop_group(const PaintState& state) {
  if (layers_.count() < 2) return true;
  UniquePointer<Layer> layer = static_cast<UniquePointer<Layer>&&>(layers_[layers_.count() - 1]);
  (void)layers_.remove_at(layers_.count() - 1);
  if (!layer->isolated) {
    // What the backdrop added to the colours is taken out again (11.4.8), or it would count twice.
    for (uint64_t i = 0; i < layer->pixels.count(); ++i) {
      const uint32_t group = layer->alpha[i];
      uint32_t& p = layer->pixels[i];
      if (group == 0) {
        p = 0;
        continue;
      }
      if (group == 255) {
        const Rgb c = straight(p);
        p = 0xFF000000u | byte_of(c.r) << 16 | byte_of(c.g) << 8 | byte_of(c.b);
        continue;
      }
      const Rgb c = straight(p), c0 = straight(layer->backdrop[i]);
      const float by = static_cast<float>(layer->backdrop[i] >> 24) / 255 * (255.0f / static_cast<float>(group) - 1);
      p = premultiply(byte_of(c.r + (c.r - c0.r) * by) << 16 | byte_of(c.g + (c.g - c0.g) * by) << 8 | byte_of(c.b + (c.b - c0.b) * by), group);
    }
  }
  struct GroupPaint final : IPaint {
    const Layer* from;
    void colors(int32_t y, int32_t x0, ArrayView<uint32_t> out) override {
      const uint64_t w = static_cast<uint64_t>(from->rect.x1 - from->rect.x0);
      (void)out.copy_from(from->pixels.view().subview(static_cast<uint64_t>(y - from->rect.y0) * w + static_cast<uint64_t>(x0 - from->rect.x0), out.size()));
    }
  } paint;
  paint.from = layer.get();
  return fill_rect(layer->rect, state, 0, &paint);
}

bool Canvas::pop_mask(bool by_luminosity, uint32_t backdrop, ArrayView<const uint8_t> transfer, Mask* out) {
  if (layers_.count() < 2) return true;
  const Layer& layer = *layers_[layers_.count() - 1];
  const auto value = [&](uint32_t pixel) {
    uint32_t v = pixel >> 24;
    if (by_luminosity) {
      const uint32_t c = over(0xFF000000u | backdrop, pixel);
      v = (77 * (c >> 16 & 255) + 151 * (c >> 8 & 255) + 28 * (c & 255) + 128) >> 8;
    }
    return v < transfer.size() ? transfer[v] : static_cast<uint8_t>(v);
  };
  const bool ok = out->reset(layer.rect, 0);
  if (ok)
    for (uint64_t i = 0; i < layer.pixels.count(); ++i) out->coverage[i] = value(layer.pixels[i]);
  out->outside = value(0);
  drop_group();
  return ok;
}

}  // namespace document::pdf
