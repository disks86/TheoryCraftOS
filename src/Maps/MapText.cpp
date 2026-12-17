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

#include "Maps/MapText.hpp"
#include "Font/BidiClass.hpp"
#include "Math/FloatMath.hpp"
#include "Utility/Move.hpp"

namespace maps {

namespace {

constexpr uint32_t kCurvePieces = 3, kMaxOutlines = 4096;
constexpr float kRim = 1.4f;                // units
constexpr float kBreakAfter = 9;            // ems: a longer text goes on two lines
constexpr float kMostTurn = 0.82f;          // the cosine of how much a line may turn from one letter to the next

}  // namespace

TextPainter::TextPainter(allocators::IAllocator& a) : allocator_(a), fonts_(a), coverage_(a), letters_(a), rim_(a), outlines_(a), outline_index_(a), fitted_(a), scratch_(a) { (void)fonts_.add_bundled_fonts(); }

const TextPainter::Outline* TextPainter::outline(uint32_t face, uint32_t glyph) {
  const uint64_t key = uint64_t{face} << 32 | glyph;
  if (const uint32_t* at = outline_index_.find(key)) return outlines_[*at].get();
  if (outlines_.count() >= kMaxOutlines) {
    outlines_.clear();
    outline_index_.clear();
  }
  const font::TrueTypeFont* f = fonts_.font_of(face);
  font::Outline raw(allocator_);
  UniquePointer<Outline> made = UniquePointer<Outline>::make(allocator_, allocator_);
  if (!f || !made || !f->load_outline(glyph, &raw)) return nullptr;
  const float unit = 1.0f / static_cast<float>(f->units_per_em());
  const auto vec = [&](const font::OutlinePoint& p) { return Vec2{static_cast<float>(p.x) * unit, -static_cast<float>(p.y) * unit}; };
  const auto middle = [](Vec2 a, Vec2 b) { return Vec2{(a.x + b.x) * 0.5f, (a.y + b.y) * 0.5f}; };
  bool ok = true;
  uint32_t first = 0;
  for (const uint32_t last : raw.contour_ends.view()) {
    if (last < first || last >= raw.points.count()) [[unlikely]] return nullptr;
    const ArrayView<const font::OutlinePoint> c = static_cast<const List<font::OutlinePoint>&>(raw.points).view().subview(first, last - first + 1);
    first = last + 1;
    // It begins on the curve: at its first point, or between two that are off it.
    const uint64_t n = c.size();
    Vec2 at = c[0].on_curve ? vec(c[0]) : c[n - 1].on_curve ? vec(c[n - 1]) : middle(vec(c[0]), vec(c[n - 1]));
    const Vec2 start = at;
    ok = ok && made->points.push_back(at);
    for (uint64_t i = c[0].on_curve ? 1 : 0; i < n; ++i) {
      if (c[i].on_curve) {
        at = vec(c[i]);
        ok = ok && made->points.push_back(at);
        continue;
      }
      const Vec2 control = vec(c[i]);
      const Vec2 to = i + 1 == n ? start : c[i + 1].on_curve ? vec(c[i + 1]) : middle(control, vec(c[i + 1]));
      for (uint32_t k = 1; k <= kCurvePieces; ++k) {
        const float t = static_cast<float>(k) / kCurvePieces, s = 1 - t;
        ok = ok && made->points.push_back(Vec2{s * s * at.x + 2 * s * t * control.x + t * t * to.x, s * s * at.y + 2 * s * t * control.y + t * t * to.y});
      }
      at = to;
    }
    ok = ok && made->ends.push_back(static_cast<uint32_t>(made->points.count()));
  }
  const uint32_t index = static_cast<uint32_t>(outlines_.count());
  if (!ok || !outlines_.push_back(util::move(made)) || !outline_index_.put(key, index)) [[unlikely]] return nullptr;
  return outlines_[index].get();
}

bool TextPainter::prepare(StringView text, const TextStyle& style, float scale, bool one_line, MapText* out) {
  out->glyphs_.clear();
  out->width_ = out->height_ = 0;
  out->size_ = style.size * scale;
  out->color_ = style.color;
  if (text.empty() || text.size() > 400) return false;
  font::FontQuery q;
  q.families = "sans-serif";
  q.weight = style.weight;
  q.style = style.italic ? font::FontStyle::Italic : font::FontStyle::Normal;
  q.size = static_cast<font::Fixed>(out->size_ * font::kFixedOne);
  q.default_generic = font::GenericFamily::SansSerif;
  const font::FontHandle handle = fonts_.match(q);
  font::ShapeOptions options;
  options.order = font::TextOrder::LineAuto;
  if (!fonts_.shape(handle, text, options, &out->run_)) [[unlikely]] return false;
  const bool rtl = font::bidi::first_strong_direction(text) == 1;
  const font::ScaledMetrics m = fonts_.metrics(handle);
  const float ascent = static_cast<float>(m.ascent) / font::kFixedOne, line_height = static_cast<float>(m.ascent + m.descent) / font::kFixedOne;
  const ArrayView<const font::ShapedGlyph> glyphs = static_cast<const List<font::ShapedGlyph>&>(out->run_.glyphs).view();
  const float all = static_cast<float>(out->run_.width) / font::kFixedOne;
  const uint32_t pieces = one_line || all < kBreakAfter * out->size_ ? 1 : all < 2 * kBreakAfter * out->size_ ? 2 : 3;
  const float wanted = all / static_cast<float>(pieces);
  uint64_t begin = 0;
  for (uint32_t line = 0; begin < glyphs.size(); ++line) {
    // The line ends at the first blank past its share, the last one at the end.
    uint64_t end = begin;
    float width = 0;
    while (end < glyphs.size() && !(line + 1 < pieces && glyphs[end].codepoint == ' ' && width > wanted * 0.75f)) width += static_cast<float>(glyphs[end++].advance) / font::kFixedOne;
    float x = -width / 2;
    const float y = one_line ? 0 : ascent + static_cast<float>(line) * line_height;
    for (const font::ShapedGlyph& g : glyphs.subview(begin, end - begin)) {
      const float advance = static_cast<float>(g.advance) / font::kFixedOne;
      if (!out->glyphs_.push_back(MapText::Glyph{g.face, g.glyph, x, y, advance, static_cast<float>(g.x_offset) / font::kFixedOne, static_cast<float>(g.y_offset) / font::kFixedOne})) [[unlikely]] return false;
      x += advance;
    }
    out->width_ = width > out->width_ ? width : out->width_;
    out->height_ += line_height;
    begin = end < glyphs.size() ? end + 1 : end;
  }
  // (the glyphs are in the order they are seen: of a name from right to left, the first words are the last of them)
  if (rtl && !one_line)
    for (MapText::Glyph& g : out->glyphs_) g.y = 2 * ascent + out->height_ - line_height - g.y;
  return out->width_ > 0;
}

void TextPainter::put(const Outline& shape, const Placed& w, float size, Vec2 shift) {
  uint32_t first = 0;
  for (const uint32_t end : shape.ends.view()) {
    scratch_.clear();
    for (const Vec2& p : shape.points.view().subview(first, end - first)) {
      const float x = p.x * size, y = p.y * size;
      if (!scratch_.push_back(Vec2{w.origin.x + x * w.along.x - y * w.along.y - shift.x, w.origin.y + x * w.along.y + y * w.along.x - shift.y})) [[unlikely]] return;
    }
    coverage_.ring(scratch_.view());
    first = end;
  }
}

void TextPainter::print(const Box& area, float size, uint32_t color, const Canvas& canvas, const MapText& text, bool fitted, Vec2 at) {
  const int32_t reach = static_cast<int32_t>(kRim * (size > 24 ? 2.0f : size > 16 ? 1.4f : 1.0f));
  const float margin = static_cast<float>(reach + 1);
  const float left = area.x0 - margin < 0 ? 0 : area.x0 - margin, top = area.y0 - margin < 0 ? 0 : area.y0 - margin;
  const float right = area.x1 + margin > static_cast<float>(canvas.width) ? static_cast<float>(canvas.width) : area.x1 + margin;
  const float bottom = area.y1 + margin > static_cast<float>(canvas.height) ? static_cast<float>(canvas.height) : area.y1 + margin;
  if (left >= right || top >= bottom) return;
  const uint32_t x0 = static_cast<uint32_t>(left), y0 = static_cast<uint32_t>(top);
  const uint32_t width = static_cast<uint32_t>(right) - x0, height = static_cast<uint32_t>(bottom) - y0;
  if (!coverage_.resize(width, height)) return;
  const Vec2 shift = {static_cast<float>(x0), static_cast<float>(y0)};
  for (uint64_t i = 0; i < text.glyphs_.count(); ++i) {
    const MapText::Glyph& g = text.glyphs_[i];
    const Outline* shape = outline(g.face, g.glyph);
    if (!shape) continue;
    Placed place = fitted ? fitted_[i] : Placed{{at.x + g.x, at.y + g.y}, {1, 0}};
    place.origin = {place.origin.x + g.right * place.along.x + g.up * place.along.y, place.origin.y + g.right * place.along.y - g.up * place.along.x};
    put(*shape, place, size, shift);
  }
  const uint64_t count = uint64_t{width} * height;
  if (!letters_.resize(count) || !rim_.resize(count)) [[unlikely]] return;
  coverage_.take_mask(letters_.view());
  // The rim: every pixel takes the most covered one within reach.
  rim_.view().fill(0);
  for (int32_t dy = -reach; dy <= reach; ++dy)
    for (int32_t dx = -reach; dx <= reach; ++dx) {
      if (dx * dx + dy * dy > reach * reach + 1) continue;
      const uint32_t columns = width - static_cast<uint32_t>(dx < 0 ? -dx : dx);
      if (static_cast<uint32_t>(dx < 0 ? -dx : dx) >= width) continue;
      for (uint32_t y = dy < 0 ? static_cast<uint32_t>(-dy) : 0; y < height && static_cast<int32_t>(y) + dy < static_cast<int32_t>(height); ++y) {
        const ArrayView<const uint8_t> from = static_cast<const List<uint8_t>&>(letters_).view().subview(uint64_t{y + static_cast<uint32_t>(dy)} * width + (dx > 0 ? static_cast<uint32_t>(dx) : 0), columns);
        const ArrayView<uint8_t> to = rim_.view().subview(uint64_t{y} * width + (dx < 0 ? static_cast<uint32_t>(-dx) : 0), columns);
        for (uint32_t x = 0; x < columns; ++x) to[x] = from[x] > to[x] ? from[x] : to[x];
      }
    }
  for (uint32_t y = 0; y < height; ++y) {
    const ArrayView<uint32_t> row = canvas.pixels.subview(uint64_t{y0 + y} * canvas.width + x0, width);
    const ArrayView<const uint8_t> rim = static_cast<const List<uint8_t>&>(rim_).view().subview(uint64_t{y} * width, width), letters = static_cast<const List<uint8_t>&>(letters_).view().subview(uint64_t{y} * width, width);
    for (uint32_t x = 0; x < width; ++x)
      if (rim[x]) row[x] = lay_over(lay_over(row[x], kHaloColor, rim[x]), color, letters[x]);
  }
}

void TextPainter::draw(const MapText& text, Vec2 at, const Canvas& canvas) {
  // (whole pixels: the stems of a text that moves with the map stay as they are)
  at = {static_cast<float>(static_cast<int32_t>(at.x)), static_cast<float>(static_cast<int32_t>(at.y))};
  print({at.x - text.width_ / 2, at.y, at.x + text.width_ / 2, at.y + text.height_}, text.size_, text.color_, canvas, text, false, at);
}

bool TextPainter::fit(const MapText& text, ArrayView<const Vec2> line, List<Box>* boxes) {
  fitted_.clear();
  boxes->clear();
  if (line.size() < 2) return false;
  const auto length_of = [](Vec2 a, Vec2 b) { return static_cast<float>(fmath::sqrt((b.x - a.x) * (b.x - a.x) + (b.y - a.y) * (b.y - a.y))); };
  float length = 0;
  for (uint64_t i = 1; i < line.size(); ++i) length += length_of(line[i - 1], line[i]);
  if (length < text.width_ + text.size_) return false;
  // A point so far along the line.
  uint64_t segment = 1;
  float before = 0, here = length_of(line[0], line[1]);
  const auto go_to = [&](float distance) {
    while (before + here < distance && segment + 1 < line.size()) {
      before += here;
      ++segment;
      here = length_of(line[segment - 1], line[segment]);
    }
    const Vec2 a = line[segment - 1], b = line[segment];
    const float t = here > 0 ? (distance - before) / here : 0;
    return Vec2{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t};
  };
  const float start = (length - text.width_) / 2;
  // Read from left to right: a line that runs the other way is walked backwards.
  const Vec2 from = go_to(start), to = go_to(start + text.width_);
  const bool backwards = to.x < from.x;
  segment = 1, before = 0, here = length_of(line[0], line[1]);
  const uint64_t count = text.glyphs_.count();
  if (!fitted_.resize(count)) [[unlikely]] return false;
  for (uint64_t k = 0; k < count; ++k) {
    const uint64_t i = backwards ? count - 1 - k : k;
    const MapText::Glyph& g = text.glyphs_[i];
    const float offset = g.x + text.width_ / 2;
    const float d0 = backwards ? start + text.width_ - offset - g.advance : start + offset;
    const Vec2 p = go_to(d0), q = go_to(d0 + (g.advance > 0.5f ? g.advance : 0.5f));
    const float chord = length_of(p, q);
    if (chord < 0.01f) return false;
    const Vec2 along = backwards ? Vec2{(p.x - q.x) / chord, (p.y - q.y) / chord} : Vec2{(q.x - p.x) / chord, (q.y - p.y) / chord};
    // (the baseline lies a third of the letters' height below the line, so that they stand in the middle of the road)
    const Vec2 origin = backwards ? q : p;
    const float down = text.size_ * 0.35f;
    fitted_[i] = Placed{{origin.x - along.y * down, origin.y + along.x * down}, along};
    const Vec2 middle = {(p.x + q.x) / 2, (p.y + q.y) / 2};
    const float half = text.size_ * 0.6f;
    if (!boxes->push_back(Box{middle.x - half, middle.y - half, middle.x + half, middle.y + half})) [[unlikely]] return false;
  }
  for (uint64_t i = 1; i < count; ++i)
    if (fitted_[i].along.x * fitted_[i - 1].along.x + fitted_[i].along.y * fitted_[i - 1].along.y < kMostTurn) return false;
  return true;
}

void TextPainter::draw_fitted(const MapText& text, const Canvas& canvas) {
  if (fitted_.count() != text.glyphs_.count() || fitted_.count() == 0) return;
  Box all = {1e9f, 1e9f, -1e9f, -1e9f};
  for (uint64_t i = 0; i < fitted_.count(); ++i) {
    const float reach = text.size_ + text.glyphs_[i].advance;
    const Vec2 o = fitted_[i].origin;
    all = {o.x - reach < all.x0 ? o.x - reach : all.x0, o.y - reach < all.y0 ? o.y - reach : all.y0, o.x + reach > all.x1 ? o.x + reach : all.x1, o.y + reach > all.y1 ? o.y + reach : all.y1};
  }
  print(all, text.size_, text.color_, canvas, text, true, {});
}

}  // namespace maps
