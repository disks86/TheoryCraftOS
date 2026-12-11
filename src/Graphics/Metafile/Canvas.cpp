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

#include "Graphics/Metafile/Canvas.hpp"

namespace graphics::metafile {

uint32_t apply_rop2(uint8_t rop2, uint32_t pen, uint32_t dst) {
  // ROP2 code minus one is the truth table over (P << 1) | D.
  const uint32_t t = (rop2 - 1u) & 0x0F, p = pen, d = dst;
  uint32_t r = 0;
  r |= (t & 1) ? (~p & ~d) : 0;
  r |= (t & 2) ? (~p & d) : 0;
  r |= (t & 4) ? (p & ~d) : 0;
  r |= (t & 8) ? (p & d) : 0;
  return (r & 0x00FFFFFFu) | 0xFF000000u;
}

uint32_t apply_rop3(uint8_t rop, uint32_t d, uint32_t s, uint32_t p) {
  // Bit i of the code is the result for the operand bits i = (P << 2) | (S << 1) | D.
  uint32_t r = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (!(rop & (1u << i))) continue;
    r |= ((i & 4) ? p : ~p) & ((i & 2) ? s : ~s) & ((i & 1) ? d : ~d);
  }
  return (r & 0x00FFFFFFu) | 0xFF000000u;
}

class CanvasSink final : public CoverageSink {
 public:
  explicit CanvasSink(Canvas& canvas) : canvas_(canvas) {}
  void row(int32_t y, int32_t x0, ArrayView<const uint8_t> coverage) override { canvas_.compose(y, x0, coverage); }

 private:
  Canvas& canvas_;
};

Canvas::Canvas(allocators::IAllocator& allocator) : allocator_(allocator), raster_(allocator), coverage_(allocator), colors_(allocator) {}

void Canvas::compose(int32_t y, int32_t x0, ArrayView<const uint8_t> coverage) {
  if (y < 0 || uint32_t(y) >= surface_.height || x0 < 0) [[unlikely]] return;
  uint64_t n = coverage.size();
  if (uint64_t(x0) + n > surface_.width) n = surface_.width - uint64_t(x0);
  if (!coverage_.resize(n) || !colors_.resize(n)) [[unlikely]] return;
  ArrayView<uint8_t> cov = coverage_.view();
  (void)cov.copy_from(coverage.first(n));
  if (clip_) {
    const ArrayView<const uint8_t> c = clip_->row(y).subview(uint64_t(x0), n);
    for (uint64_t i = 0; i < n; ++i) cov[i] = static_cast<uint8_t>(div255(uint32_t{cov[i]} * c[i]));
  }
  if (extra_) {
    const ArrayView<const uint8_t> c = extra_->row(y).subview(uint64_t(x0), n);
    for (uint64_t i = 0; i < n; ++i) cov[i] = static_cast<uint8_t>(div255(uint32_t{cov[i]} * c[i]));
  }
  if (mode_.coverage_map)
    for (uint8_t& c : cov) c = mode_.coverage_map[c];
  // The span actually covered.
  uint64_t first = 0, last = n;
  while (first < last && cov[first] == 0) ++first;
  while (last > first && cov[last - 1] == 0) --last;
  if (first == last) return;
  ArrayView<uint32_t> dst = surface_.pixels.subview(uint64_t(y) * surface_.width + uint64_t(x0), n);
  ArrayView<uint32_t> src = colors_.view();
  const int32_t sx = x0 + int32_t(first);
  const ArrayView<uint32_t> span = src.subview(first, last - first);
  switch (job_) {
    case Job::Paint:
      paint_->shade(y, sx, span);
      break;
    case Job::Image:
      for (uint64_t i = 0; i < span.size(); ++i) {
        const PointF p = to_image_.apply(PointF{sx + double(i) + 0.5, y + 0.5});
        span[i] = sample(*image_, p.x, p.y, filter_, wrap_, clamp_, to_image_.scale());
      }
      if (opacity_ != 255)
        for (uint32_t& c : span) c = scale_premultiplied(c, opacity_);
      break;
    case Job::Blit:
      for (uint64_t i = 0; i < span.size(); ++i) {
        uint32_t s = 0;
        if (image_) {
          const PointF p = to_image_.apply(PointF{sx + double(i) + 0.5, y + 0.5});
          const int64_t u = static_cast<int64_t>(dfloor(p.x)), v = static_cast<int64_t>(dfloor(p.y));
          if (u >= 0 && v >= 0 && u < int64_t(image_->width) && v < int64_t(image_->height)) s = image_->pixels[uint64_t(v) * image_->width + uint64_t(u)];
        }
        span[i] = s;
      }
      break;
  }
  if (job_ == Job::Blit) {
    List<uint32_t> pattern(allocator_);
    const bool has_pattern = paint_ && pattern.resize(span.size());
    if (has_pattern) paint_->shade(y, sx, pattern.view());
    for (uint64_t i = first; i < last; ++i) {
      if (cov[i] < 128) continue;   // (raster operations are aliased)
      dst[i] = apply_rop3(rop3_, dst[i], src[i], has_pattern ? pattern[i - first] : 0xFF000000u);
    }
  } else if (mode_.rop2 != kRop2CopyPen) {
    for (uint64_t i = first; i < last; ++i) {
      const uint32_t r = apply_rop2(mode_.rop2, unpremultiply(src[i]) | 0xFF000000u, dst[i]);
      dst[i] = cov[i] == 255 ? r : lerp_premultiplied(dst[i], r, cov[i]);
    }
  } else if (mode_.gamma) {
    for (uint64_t i = first; i < last; ++i) {
      const uint32_t s = mode_.composite == CompositeMode::Copy ? src[i] : scale_premultiplied(src[i], cov[i]);
      const uint32_t d = dst[i];
      // In linear light: the source's straight colour weighted by its alpha over the destination.
      const uint32_t sa = s >> 24;
      const uint32_t keep = mode_.composite == CompositeMode::Copy ? 255 - cov[i] : 255 - sa;
      const uint32_t us = unpremultiply(s);
      const uint32_t ud = unpremultiply(d), da = d >> 24;
      const uint32_t oa = mode_.composite == CompositeMode::Copy ? div255(sa * cov[i]) + div255(da * keep) : sa + div255(da * keep);
      uint32_t out = (oa > 255 ? 255 : oa) << 24;
      if (oa) {
        for (uint32_t shift = 0; shift < 24; shift += 8) {
          const float ws = mode_.composite == CompositeMode::Copy ? float(div255(sa * cov[i])) : float(sa);
          const float wd = float(div255(da * keep));
          const float lin = (gamma_.to_linear((us >> shift) & 0xFF) * ws + gamma_.to_linear((ud >> shift) & 0xFF) * wd) / (ws + wd > 0 ? ws + wd : 1);
          out |= gamma_.from_linear(lin) << shift;
        }
        out = premultiply(out);
      }
      dst[i] = out;
    }
  } else if (mode_.composite == CompositeMode::Copy) {
    for (uint64_t i = first; i < last; ++i) dst[i] = cov[i] == 255 ? src[i] : lerp_premultiplied(dst[i], src[i], cov[i]);
  } else {
    for (uint64_t i = first; i < last; ++i) dst[i] = over(cov[i] == 255 ? src[i] : scale_premultiplied(src[i], cov[i]), dst[i]);
  }
  unite(&damage_, IRect{x0 + int32_t(first), y, x0 + int32_t(last), y + 1});
}

bool Canvas::fill(const Polygons& polygons, FillRule rule, bool antialias, const Paint& paint, const DrawMode& mode, const Mask* extra) {
  if (!surface_.valid()) [[unlikely]] return true;
  if (mode.gamma) gamma_.build();
  job_ = Job::Paint;
  paint_ = &paint;
  extra_ = extra;
  mode_ = mode;
  IRect box = bounds();
  if (clip_) box = intersect(box, clip_->box());
  if (extra) box = intersect(box, extra->box());
  CanvasSink sink(*this);
  const bool ok = raster_.fill(polygons, rule, antialias, box, sink);
  extra_ = nullptr;
  return ok;
}

bool Canvas::draw_image(const Polygons& area, bool antialias, const ImageView& image, const Matrix& to_image, Filter filter, Wrap wrap, uint32_t clamp,
                        uint32_t opacity, const DrawMode& mode) {
  if (!surface_.valid() || !image.valid()) [[unlikely]] return true;
  if (mode.gamma) gamma_.build();
  job_ = Job::Image;
  image_ = &image;
  to_image_ = to_image;
  filter_ = filter;
  wrap_ = wrap;
  clamp_ = clamp;
  opacity_ = opacity;
  mode_ = mode;
  extra_ = nullptr;
  IRect box = bounds();
  if (clip_) box = intersect(box, clip_->box());
  CanvasSink sink(*this);
  const bool ok = raster_.fill(area, FillRule::Winding, antialias, box, sink);
  image_ = nullptr;
  return ok;
}

bool Canvas::blit(const Polygons& area, const ImageView* source, const Matrix& to_source, const Paint* pattern, uint8_t rop3) {
  if (!surface_.valid()) [[unlikely]] return true;
  job_ = Job::Blit;
  image_ = source && source->valid() ? source : nullptr;
  to_image_ = to_source;
  paint_ = pattern;
  rop3_ = rop3;
  mode_ = DrawMode{};
  extra_ = nullptr;
  IRect box = bounds();
  if (clip_) box = intersect(box, clip_->box());
  CanvasSink sink(*this);
  const bool ok = raster_.fill(area, FillRule::Winding, false, box, sink);
  image_ = nullptr;
  paint_ = nullptr;
  return ok;
}

void Canvas::clear(uint32_t argb) {
  if (!surface_.valid()) return;
  const uint32_t c = premultiply(argb);
  IRect box = bounds();
  if (clip_) box = intersect(box, clip_->box());
  for (int32_t y = box.top; y < box.bottom; ++y) {
    ArrayView<uint32_t> row = surface_.pixels.subview(uint64_t(y) * surface_.width, surface_.width);
    for (int32_t x = box.left; x < box.right; ++x) {
      const uint32_t k = clip_ ? clip_->at(x, y) : 255;
      if (k) row[uint32_t(x)] = k == 255 ? c : lerp_premultiplied(row[uint32_t(x)], c, k);
    }
  }
  unite(&damage_, box);
}

}  // namespace graphics::metafile
