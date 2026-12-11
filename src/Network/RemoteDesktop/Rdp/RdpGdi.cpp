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

#include "Network/RemoteDesktop/Rdp/RdpGdi.hpp"

namespace network::remote::rdp::gdi {

namespace {

constexpr int32_t clamp32(int64_t v) { return v < INT32_MIN ? INT32_MIN : (v > INT32_MAX ? INT32_MAX : static_cast<int32_t>(v)); }

// The generic ROP3 evaluator: the OR of the minterms the code's bits select, each mask all ones or all zeros (no branches per pixel).
struct GenericRop {
  uint32_t m[8];
  explicit GenericRop(uint8_t rop) {
    for (uint32_t i = 0; i < 8; ++i) m[i] = 0u - ((rop >> i) & 1u);
  }
  uint32_t operator()(uint32_t d, uint32_t s, uint32_t p) const {
    const uint32_t np = ~p, ns = ~s, nd = ~d;
    return (m[0] & np & ns & nd) | (m[1] & np & ns & d) | (m[2] & np & s & nd) | (m[3] & np & s & d) | (m[4] & p & ns & nd) | (m[5] & p & ns & d) |
           (m[6] & p & s & nd) | (m[7] & p & s & d);
  }
};

// One job of rows: the clipped rectangle of the target, the source pixel for its top left (if any) and the brush.
struct Rows {
  Target* target;
  Rect r;
  ArrayView<const uint32_t> source;   // (empty: no source)
  uint64_t source_offset = 0;
  uint32_t source_pitch = 0;
  const Brush* brush;
};

// The brush's row for target row y, rotated so that entry (i & 7) is the pattern pixel of target column r.left + i; and, for the
// transparent mode, which of those are the brush's background (all ones: keep the destination).
inline void brush_row(const Brush& brush, int32_t y, int32_t left, uint32_t (&pattern)[8], uint32_t (&keep)[8]) {
  const uint32_t py = static_cast<uint32_t>(y - brush.origin_y) & 7, px = static_cast<uint32_t>(left - brush.origin_x) & 7;
  const uint8_t background = brush.background[py];
  for (uint32_t i = 0; i < 8; ++i) {
    const uint32_t column = (px + i) & 7;
    pattern[i] = brush.pixels[py * 8 + column];
    keep[i] = 0u - ((background >> (7 - column)) & 1u);
  }
}

template <bool kTransparent, bool kSource, class Op>
void run(const Rows& job, Op op) {
  const Rect& r = job.r;
  const uint32_t w = static_cast<uint32_t>(r.right - r.left);
  for (int32_t y = r.top; y < r.bottom; ++y) {
    const ArrayView<uint32_t> d = job.target->pixels.subview(uint64_t(uint32_t(y)) * job.target->width + uint32_t(r.left), w);
    ArrayView<const uint32_t> s;
    if constexpr (kSource) s = job.source.subview(job.source_offset + uint64_t(uint32_t(y - r.top)) * job.source_pitch, w);
    uint32_t pattern[8], keep[8];
    brush_row(*job.brush, y, r.left, pattern, keep);
    for (uint32_t x = 0; x < w; ++x) {
      const uint32_t dv = d[x];
      uint32_t v = op(dv, kSource ? s[x] : 0u, pattern[x & 7]) | kOpaque;
      if constexpr (kTransparent) v = (v & ~keep[x & 7]) | (dv & keep[x & 7]);
      d[x] = v;
    }
  }
}

// A loop of its own for each common code (the compiler inlines each operation into its loop); the generic evaluator for the rest.
template <bool kTransparent>
void dispatch(const Rows& job, uint8_t rop, bool have_source) {
  using U = uint32_t;
  switch (rop) {
    case 0x00: return run<kTransparent, false>(job, [](U, U, U) { return 0u; });                    // BLACKNESS
    case 0xFF: return run<kTransparent, false>(job, [](U, U, U) { return ~0u; });                   // WHITENESS
    case 0x55: return run<kTransparent, false>(job, [](U d, U, U) { return ~d; });                  // DSTINVERT
    case 0xF0: return run<kTransparent, false>(job, [](U, U, U p) { return p; });                   // PATCOPY
    case 0x0F: return run<kTransparent, false>(job, [](U, U, U p) { return ~p; });                  // Pn
    case 0x5A: return run<kTransparent, false>(job, [](U d, U, U p) { return p ^ d; });             // PATINVERT
    case 0xA0: return run<kTransparent, false>(job, [](U d, U, U p) { return p & d; });             // DPa
    case 0xFA: return run<kTransparent, false>(job, [](U d, U, U p) { return p | d; });             // DPo
    default: break;
  }
  if (have_source) {
    switch (rop) {
      case 0xCC: return run<kTransparent, true>(job, [](U, U s, U) { return s; });                  // SRCCOPY
      case 0x33: return run<kTransparent, true>(job, [](U, U s, U) { return ~s; });                 // NOTSRCCOPY
      case 0x66: return run<kTransparent, true>(job, [](U d, U s, U) { return s ^ d; });            // SRCINVERT
      case 0x88: return run<kTransparent, true>(job, [](U d, U s, U) { return s & d; });            // SRCAND
      case 0xEE: return run<kTransparent, true>(job, [](U d, U s, U) { return s | d; });            // SRCPAINT
      case 0x44: return run<kTransparent, true>(job, [](U d, U s, U) { return s & ~d; });           // SRCERASE
      case 0x11: return run<kTransparent, true>(job, [](U d, U s, U) { return ~(s | d); });         // NOTSRCERASE
      case 0x22: return run<kTransparent, true>(job, [](U d, U s, U) { return d & ~s; });           // DSna
      case 0xC0: return run<kTransparent, true>(job, [](U, U s, U p) { return p & s; });            // MERGECOPY
      case 0xBB: return run<kTransparent, true>(job, [](U d, U s, U) { return ~s | d; });           // MERGEPAINT
      case 0xFB: return run<kTransparent, true>(job, [](U d, U s, U p) { return p | ~s | d; });     // PATPAINT
      case 0xB8: return run<kTransparent, true>(job, [](U d, U s, U p) { return ((d ^ p) & s) ^ p; });   // PSDPxax
      case 0xE2: return run<kTransparent, true>(job, [](U d, U s, U p) { return ((p ^ d) & s) ^ d; });   // DSPDxax
      default: return run<kTransparent, true>(job, GenericRop(rop));
    }
  }
  return run<kTransparent, false>(job, GenericRop(rop));
}

}  // namespace

Rect intersect(const Rect& a, const Rect& b) {
  Rect r;
  r.left = a.left > b.left ? a.left : b.left;
  r.top = a.top > b.top ? a.top : b.top;
  r.right = a.right < b.right ? a.right : b.right;
  r.bottom = a.bottom < b.bottom ? a.bottom : b.bottom;
  return r;
}

void unite(Rect* into, const Rect& r) {
  if (r.empty()) return;
  if (into->empty()) {
    *into = r;
    return;
  }
  into->left = r.left < into->left ? r.left : into->left;
  into->top = r.top < into->top ? r.top : into->top;
  into->right = r.right > into->right ? r.right : into->right;
  into->bottom = r.bottom > into->bottom ? r.bottom : into->bottom;
}

Brush Brush::solid(uint32_t color) {
  Brush b;
  for (uint32_t& p : b.pixels) p = color | kOpaque;
  return b;
}

uint32_t rop3(uint8_t rop, uint32_t d, uint32_t s, uint32_t p) { return GenericRop(rop)(d, s, p); }

Rasterizer::Rasterizer(allocators::IAllocator& allocator) : scratch_(allocator), columns_(allocator), rows_(allocator), edges_(allocator), crossings_(allocator) {}

bool Rasterizer::blit(Target& target, const Rect& rect, const Rect& clip, uint8_t rop, const Source* source, const Brush& brush, bool transparent,
                      Rect* drawn) {
  if (!target.valid()) [[unlikely]] return true;
  Rect r = intersect(intersect(rect, clip), target.bounds());
  if (!rop3_uses_source(rop)) source = nullptr;
  if (!source) rop = static_cast<uint8_t>((rop & 0x33) | ((rop & 0x33) << 2));   // (S = 0: the bits for S = 1 become those for S = 0)
  int64_t dx = 0, dy = 0;   // source coordinate = destination coordinate + (dx, dy)
  if (source) {
    if (source->pixels.size() < uint64_t{source->width} * source->height) [[unlikely]] return true;
    dx = int64_t{source->x} - rect.left;
    dy = int64_t{source->y} - rect.top;
    r = intersect(r, Rect{clamp32(-dx), clamp32(-dy), clamp32(int64_t{source->width} - dx), clamp32(int64_t{source->height} - dy)});
  }
  if (r.empty() || rop == 0xAA) return true;   // (0xAA, D: nothing changes)
  Rows job{&target, r, {}, 0, 0, &brush};
  if (source) {
    const uint32_t w = static_cast<uint32_t>(r.right - r.left), h = static_cast<uint32_t>(r.bottom - r.top);
    const uint64_t first = uint64_t(r.top + dy) * source->width + uint64_t(r.left + dx);
    if (source->pixels.data() == target.pixels.data()) {
      // The target is its own source: copy what is read first, so the order of the writes does not matter.
      scratch_.clear();
      if (!scratch_.resize(uint64_t{w} * h)) [[unlikely]] return false;
      for (uint32_t y = 0; y < h; ++y) (void)scratch_.view().subview(uint64_t{y} * w, w).copy_from(source->pixels.subview(first + uint64_t{y} * source->width, w));
      job.source = scratch_.view();
      job.source_pitch = w;
    } else {
      job.source = source->pixels;
      job.source_offset = first;
      job.source_pitch = source->width;
    }
  }
  if (transparent) dispatch<true>(job, rop, source != nullptr);
  else dispatch<false>(job, rop, source != nullptr);
  unite(drawn, r);
  return true;
}

void Rasterizer::span(Target& target, int32_t y, int32_t x0, int32_t x1, uint8_t rop, const Brush& brush, bool transparent, Rect* drawn) {
  const Rect r{x0, y, x1, y + 1};
  if (r.empty() || rop == 0xAA) return;
  const Rows job{&target, r, {}, 0, 0, &brush};
  if (transparent) dispatch<true>(job, rop, false);
  else dispatch<false>(job, rop, false);
  unite(drawn, r);
}

void Rasterizer::line(Target& target, Point from, Point to, uint8_t rop2, uint32_t color, const Rect& clip_in, Rect* drawn) {
  const Rect clip = intersect(clip_in, target.bounds());
  if (!target.valid() || clip.empty() || rop2 < 1 || rop2 > 16) return;
  const GenericRop op(rop2_to_rop3(rop2));
  const int64_t dx = int64_t{to.x} - from.x, dy = int64_t{to.y} - from.y;
  const int64_t adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
  // The octant (1 to 8, counter-clockwise from the positive x axis, y downwards) as a bit, as Wine's dibdrv numbers them.
  uint32_t octant;
  if (dy > 0) octant = dx > 0 ? (dx > dy ? 1 : 2) : (-dx > dy ? 4 : 3);
  else octant = dx < 0 ? (-dx > -dy ? 5 : 6) : (dx > -dy ? 8 : 7);
  const uint32_t mask = 1u << (octant - 1);
  const int64_t bias = (mask & 0xB4) ? 1 : 0;          // octants 3, 5, 6 and 8
  const bool x_major = (mask & 0x99) != 0;             // octants 1, 4, 5 and 8
  const int64_t x_step = (mask & 0xC3) ? 1 : -1;       // x increasing: 1, 2, 7 and 8
  const int64_t y_step = (mask & 0x0F) ? 1 : -1;       // y increasing: 1 to 4
  const int64_t major = x_major ? adx : ady, minor = x_major ? ady : adx;
  const int64_t add_step = 2 * minor - 2 * major, add_stay = 2 * minor;
  int64_t err = 2 * minor - major;
  int64_t x = from.x, y = from.y;
  int64_t min_x = INT64_MAX, min_y = INT64_MAX, max_x = INT64_MIN, max_y = INT64_MIN;
  const uint64_t cw = static_cast<uint64_t>(clip.right - clip.left), ch = static_cast<uint64_t>(clip.bottom - clip.top);
  for (int64_t i = 0; i < major; ++i) {   // (the last pixel, `to`, is not drawn)
    if (static_cast<uint64_t>(x - clip.left) < cw && static_cast<uint64_t>(y - clip.top) < ch) {
      uint32_t& p = target.pixels[static_cast<uint64_t>(y) * target.width + static_cast<uint64_t>(x)];
      p = op(p, 0, color) | kOpaque;
      min_x = x < min_x ? x : min_x;
      max_x = x > max_x ? x : max_x;
      min_y = y < min_y ? y : min_y;
      max_y = y > max_y ? y : max_y;
    }
    const bool step = err + bias > 0;
    err += step ? add_step : add_stay;
    if (x_major) {
      y += step ? y_step : 0;
      x += x_step;
    } else {
      x += step ? x_step : 0;
      y += y_step;
    }
  }
  if (min_x <= max_x) unite(drawn, Rect{int32_t(min_x), int32_t(min_y), int32_t(max_x + 1), int32_t(max_y + 1)});
}

bool Rasterizer::polygon(Target& target, ArrayView<const Point> points, bool winding, uint8_t rop2, const Brush& brush, bool transparent, const Rect& clip_in,
                         Rect* drawn) {
  const Rect clip = intersect(clip_in, target.bounds());
  if (!target.valid() || clip.empty() || points.size() < 3 || rop2 < 1 || rop2 > 16) return true;
  const uint8_t rop = rop2_to_rop3(rop2);
  edges_.clear();
  int32_t top = INT32_MAX, bottom = INT32_MIN;
  for (uint64_t i = 0; i < points.size(); ++i) {
    const Point& p = points[i];
    const Point& q = points[i + 1 < points.size() ? i + 1 : 0];
    if (p.y == q.y) continue;   // (a horizontal edge crosses no pixel centre's row)
    const Edge e = p.y < q.y ? Edge{p.x, p.y, q.x, q.y, 1} : Edge{q.x, q.y, p.x, p.y, -1};
    if (!edges_.push_back(e)) [[unlikely]] return false;
    top = e.y0 < top ? e.y0 : top;
    bottom = e.y1 > bottom ? e.y1 : bottom;
  }
  top = top > clip.top ? top : clip.top;
  bottom = bottom < clip.bottom ? bottom : clip.bottom;
  for (int32_t y = top; y < bottom; ++y) {
    crossings_.clear();
    for (const Edge& e : edges_) {
      if (y < e.y0 || y >= e.y1) continue;
      // The first pixel whose centre is at or right of where the edge crosses the row's centre line y + 1/2:
      // ceil(x0 + (y + 1/2 - y0) (x1 - x0) / (y1 - y0) - 1/2), in integers.
      const int64_t d = int64_t{e.y1} - e.y0;
      const int64_t num = 2 * int64_t{e.x0} * d + (2 * int64_t{y} + 1 - 2 * int64_t{e.y0}) * (int64_t{e.x1} - e.x0) - d, den = 2 * d;
      int64_t x = num / den;
      x += (num % den) > 0;
      if (!crossings_.push_back(Crossing{x, e.direction})) [[unlikely]] return false;
    }
    // Insertion sort: a row has few crossings.
    ArrayView<Crossing> c = crossings_.view();
    for (uint64_t i = 1; i < c.size(); ++i) {
      const Crossing v = c[i];
      uint64_t j = i;
      for (; j > 0 && c[j - 1].x > v.x; --j) c[j] = c[j - 1];
      c[j] = v;
    }
    int32_t count = 0;
    for (uint64_t i = 0; i + 1 < c.size(); ++i) {
      count += c[i].direction;
      const bool inside = winding ? count != 0 : (i % 2) == 0;
      if (!inside) continue;
      const int64_t x0 = c[i].x > clip.left ? c[i].x : clip.left, x1 = c[i + 1].x < clip.right ? c[i + 1].x : clip.right;
      if (x0 < x1) span(target, y, int32_t(x0), int32_t(x1), rop, brush, transparent, drawn);
    }
  }
  return true;
}

bool Rasterizer::ellipse_span(const Rect& box, int32_t y, int32_t* x0, int32_t* x1) {
  const int64_t a = int64_t{box.right} - box.left, b = int64_t{box.bottom} - box.top;
  if (a <= 0 || b <= 0) return false;
  // (x, y) is inside if its centre is: with X = 2x + 1 - (left + right) and Y = 2y + 1 - (top + bottom), X^2 b^2 + Y^2 a^2 <= a^2 b^2.
  using U128 = unsigned __int128;
  const int64_t yy = 2 * int64_t{y} + 1 - (int64_t{box.top} + box.bottom);
  const U128 aa = U128(a) * U128(a), bb = U128(b) * U128(b), yy2 = U128(yy < 0 ? -yy : yy) * U128(yy < 0 ? -yy : yy);
  const U128 limit = aa * bb;
  if (yy2 * aa > limit) return false;
  auto inside = [&](int64_t x) {
    const int64_t xx = 2 * x + 1 - (int64_t{box.left} + box.right);
    const U128 m = U128(xx < 0 ? -xx : xx);
    return m * m * bb + yy2 * aa <= limit;
  };
  const int64_t sum = int64_t{box.left} + box.right;
  int64_t hi = sum >> 1;   // (the pixel at the centre, or right of it)
  if (!inside(hi)) return false;
  int64_t lo = box.left;   // the leftmost pixel inside lies in [lo, hi]
  while (lo < hi) {
    const int64_t mid = lo + ((hi - lo) >> 1);
    if (inside(mid)) hi = mid;
    else lo = mid + 1;
  }
  *x0 = int32_t(lo);
  *x1 = int32_t(sum - lo);
  return true;
}

void Rasterizer::ellipse(Target& target, const Rect& box, bool filled, uint8_t rop2, const Brush& brush, bool transparent, const Rect& clip_in, Rect* drawn) {
  const Rect clip = intersect(clip_in, target.bounds());
  if (!target.valid() || clip.empty() || rop2 < 1 || rop2 > 16) return;
  const uint8_t rop = rop2_to_rop3(rop2);
  const int32_t top = box.top > clip.top ? box.top : clip.top, bottom = box.bottom < clip.bottom ? box.bottom : clip.bottom;
  auto draw = [&](int32_t y, int32_t x0, int32_t x1) {
    x0 = x0 > clip.left ? x0 : clip.left;
    x1 = x1 < clip.right ? x1 : clip.right;
    if (x0 < x1) span(target, y, x0, x1, rop, brush, transparent, drawn);
  };
  for (int32_t y = top; y < bottom; ++y) {
    int32_t x0, x1;
    if (!ellipse_span(box, y, &x0, &x1)) continue;
    if (filled) {
      draw(y, x0, x1);
      continue;
    }
    // The outline: the pixels with a neighbour outside (left of x0, right of x1 - 1, or outside the rows above and below).
    int32_t p0, p1, n0, n1;
    const bool up = ellipse_span(box, y - 1, &p0, &p1), down = ellipse_span(box, y + 1, &n0, &n1);
    int32_t i0 = x0 + 1, i1 = x1 - 1;
    if (up && down) {
      i0 = i0 > p0 ? i0 : p0;
      i0 = i0 > n0 ? i0 : n0;
      i1 = i1 < p1 ? i1 : p1;
      i1 = i1 < n1 ? i1 : n1;
    } else {
      i0 = i1 = x1;
    }
    if (i0 >= i1) {
      draw(y, x0, x1);
    } else {
      draw(y, x0, i0);
      draw(y, i1, x1);
    }
  }
}

void Rasterizer::glyph(Target& target, int32_t x, int32_t y, uint32_t cx, uint32_t cy, ConstByteView bits, const Brush& brush, const Rect& clip, Rect* drawn) {
  const uint32_t stride = (cx + 7) / 8;
  if (!target.valid() || uint64_t{stride} * cy > bits.size()) return;
  const Rect r = intersect(intersect(Rect{x, y, clamp32(int64_t{x} + cx), clamp32(int64_t{y} + cy)}, clip), target.bounds());
  if (r.empty()) return;
  const uint32_t w = static_cast<uint32_t>(r.right - r.left), skip = static_cast<uint32_t>(r.left - x);
  for (int32_t row = r.top; row < r.bottom; ++row) {
    const ConstByteView src = bits.subview(uint64_t(uint32_t(row - y)) * stride, stride);
    const ArrayView<uint32_t> d = target.pixels.subview(uint64_t(uint32_t(row)) * target.width + uint32_t(r.left), w);
    uint32_t pattern[8], keep[8];
    brush_row(brush, row, r.left, pattern, keep);
    for (uint32_t i = 0; i < w; ++i) {
      const uint32_t bit = skip + i;
      const uint32_t m = 0u - ((src[bit >> 3] >> (7 - (bit & 7))) & 1u);
      d[i] = (pattern[i & 7] & m) | (d[i] & ~m);
    }
  }
  unite(drawn, r);
}

// --- NineGrid -----------------------------------------------------------------------------------------------------------------------------

bool Rasterizer::nine_grid_axis(List<int32_t>* table, int32_t first, uint32_t source, uint32_t shown, uint32_t before, uint32_t after, bool tile,
                                bool true_size) {
  table->clear();
  if (!table->resize(shown)) [[unlikely]] return false;
  ArrayView<int32_t> t = table->view();
  if (true_size) {
    for (uint32_t i = 0; i < shown; ++i) t[i] = i < source ? first + static_cast<int32_t>(i) : -1;
    return true;
  }
  // Borders wider than the source part, then than the destination, shrink in proportion.
  const uint64_t borders = uint64_t{before} + after;
  if (borders > source) {
    before = static_cast<uint32_t>(uint64_t{source} * before / borders);
    after = source - before;
  }
  uint32_t shown_before = before, shown_after = after;
  if (uint64_t{before} + after > shown) {
    shown_before = static_cast<uint32_t>(uint64_t{shown} * before / (uint64_t{before} + after));
    shown_after = shown - shown_before;
  }
  const uint32_t middle_source = source - before - after, middle_shown = shown - shown_before - shown_after;
  for (uint32_t i = 0; i < shown_before; ++i)   // (the pixel under each shown pixel's centre)
    t[i] = first + static_cast<int32_t>((2 * uint64_t{i} + 1) * before / (2 * uint64_t{shown_before}));
  for (uint32_t j = 0; j < shown_after; ++j)
    t[shown - shown_after + j] = first + static_cast<int32_t>(source - after + (2 * uint64_t{j} + 1) * after / (2 * uint64_t{shown_after}));
  for (uint32_t j = 0; j < middle_shown; ++j) {
    int32_t v = -1;
    if (middle_source != 0)
      v = first + static_cast<int32_t>(before + (tile ? j % middle_source : static_cast<uint32_t>((2 * uint64_t{j} + 1) * middle_source / (2 * uint64_t{middle_shown}))));
    t[shown_before + j] = v;
  }
  return true;
}

bool Rasterizer::nine_grid(Target& target, ArrayView<const uint32_t> bitmap, uint32_t width, uint32_t height, const Rect& part, const Rect& dest,
                           const NineGridInfo& info, const Rect& clip, Rect* drawn) {
  if (!target.valid() || bitmap.size() < uint64_t{width} * height) [[unlikely]] return true;
  const Rect s = intersect(part, Rect{0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height)});
  const Rect r = intersect(intersect(dest, clip), target.bounds());
  if (s.empty() || dest.empty() || r.empty()) return true;
  const uint32_t dw = static_cast<uint32_t>(int64_t{dest.right} - dest.left), dh = static_cast<uint32_t>(int64_t{dest.bottom} - dest.top);
  const bool tile = (info.flags & NineGridInfo::kTile) != 0, true_size = (info.flags & NineGridInfo::kTrueSize) != 0;
  if (!nine_grid_axis(&columns_, s.left, static_cast<uint32_t>(s.right - s.left), dw, info.left_width, info.right_width, tile, true_size) ||
      !nine_grid_axis(&rows_, s.top, static_cast<uint32_t>(s.bottom - s.top), dh, info.top_height, info.bottom_height, tile, true_size)) [[unlikely]]
    return false;
  if (info.flags & NineGridInfo::kMustFlip) {   // (mirrored left to right)
    ArrayView<int32_t> c = columns_.view();
    for (uint32_t i = 0, j = dw - 1; i < j; ++i, --j) {
      const int32_t t = c[i];
      c[i] = c[j];
      c[j] = t;
    }
  }
  // The composition, chosen once (per-pixel alpha first, as GDI's DrvNineGrid checks it first).
  const uint32_t mode = (info.flags & NineGridInfo::kPerPixelAlpha) ? 2u : (info.flags & NineGridInfo::kTransparent) ? 1u : 0u;
  const uint32_t key = info.transparent & 0xFFFFFF;
  const ArrayView<const int32_t> columns = columns_.view().subview(uint64_t(r.left - dest.left), uint64_t(r.right - r.left));
  const ArrayView<const int32_t> rows = rows_.view().subview(uint64_t(r.top - dest.top), uint64_t(r.bottom - r.top));
  Rect touched;
  for (int32_t y = r.top; y < r.bottom; ++y) {
    const int32_t sy = rows[uint64_t(y - r.top)];
    if (sy < 0) continue;
    const ArrayView<const uint32_t> line = bitmap.subview(uint64_t(sy) * width, width);
    ArrayView<uint32_t> out = target.pixels.subview(uint64_t(y) * target.width + uint32_t(r.left), uint64_t(r.right - r.left));
    for (uint64_t i = 0; i < columns.size(); ++i) {
      const int32_t sx = columns[i];
      if (sx < 0) continue;
      const uint32_t p = line[uint32_t(sx)];
      if (mode == 0) {
        out[i] = p | kOpaque;
      } else if (mode == 1) {
        out[i] = (p & 0xFFFFFF) == key ? out[i] : (p | kOpaque);
      } else {
        // AlphaBlend with AC_SRC_ALPHA: D = S + D (255 - As) / 255 per channel (S premultiplied; clamped should it not be).
        const uint32_t inverse = 255 - (p >> 24), d = out[i];
        uint32_t result = kOpaque;
        for (uint32_t shift = 0; shift < 24; shift += 8) {
          const uint32_t t = ((d >> shift) & 0xFF) * inverse + 128;
          const uint32_t v = ((p >> shift) & 0xFF) + ((t + (t >> 8)) >> 8);
          result |= (v < 255 ? v : 255) << shift;
        }
        out[i] = result;
      }
    }
    unite(&touched, Rect{r.left, y, r.right, y + 1});
  }
  unite(drawn, touched);
  return true;
}

}  // namespace network::remote::rdp::gdi
