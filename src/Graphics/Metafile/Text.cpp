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

#include "Graphics/Metafile/Text.hpp"
#include "Font/FontSet.hpp"
#include "Font/Shaper.hpp"
#include "Font/TrueType.hpp"

namespace graphics::metafile {

namespace {

constexpr font::Fixed kShapeSize = 1024 * font::kFixedOne;   // the size text is shaped at (advances come from the font's units)
constexpr uint32_t kEllipsis = 0x2026;

bool contains_word(StringView haystack, const char* word) {
  const StringView w(word);
  for (uint64_t i = 0; i + w.size() <= haystack.size(); ++i) {
    bool same = true;
    for (uint64_t k = 0; k < w.size() && same; ++k) {
      char a = haystack[i + k], b = w[k];
      if (a >= 'A' && a <= 'Z') a = static_cast<char>(a + 32);
      if (b >= 'A' && b <= 'Z') b = static_cast<char>(b + 32);
      same = a == b;
    }
    if (same) return true;
  }
  return false;
}

}  // namespace

TextEngine::TextEngine(allocators::IAllocator& allocator, font::FontSet* fonts) : allocator_(allocator), fonts_(fonts) {}

bool TextEngine::select(StringView family, bool bold, bool italic) {
  selected_ = false;
  if (!fonts_) [[unlikely]] return false;
  // A CSS family list: the name quoted, then the generic family its name suggests.
  String families(allocator_);
  font::GenericFamily generic = font::GenericFamily::SansSerif;
  if (contains_word(family, "courier") || contains_word(family, "mono") || contains_word(family, "consol") || contains_word(family, "console"))
    generic = font::GenericFamily::Monospace;
  else if (contains_word(family, "times") || contains_word(family, "serif") || contains_word(family, "georgia") || contains_word(family, "cambria") ||
           contains_word(family, "garamond") || contains_word(family, "roman"))
    generic = font::GenericFamily::Serif;
  if (contains_word(family, "sans")) generic = font::GenericFamily::SansSerif;
  bool ok = families.push_back('"');
  for (uint64_t i = 0; i < family.size() && ok; ++i)
    if (family[i] != '"' && family[i] != '\\') ok = families.push_back(family[i]);
  ok = ok && families.append(generic == font::GenericFamily::Monospace ? "\", monospace" : generic == font::GenericFamily::Serif ? "\", serif" : "\", sans-serif");
  if (!ok) [[unlikely]] return false;
  font::FontQuery q;
  q.families = families.view();
  q.weight = bold ? 700 : 400;
  q.style = italic ? font::FontStyle::Italic : font::FontStyle::Normal;
  q.size = kShapeSize;
  q.default_generic = generic;
  const font::FontHandle handle = fonts_->match(q);
  instance_ = handle.instance;
  selected_ = true;
  // The main face: the one that has 'x'.
  font::GlyphRun run(allocator_);
  primary_face_ = font::FontSet::kFaceTofu;
  if (fonts_->shape(font::FontHandle{instance_, kShapeSize}, StringView("x"), font::ShapeOptions(), &run) && run.glyphs.count() > 0)
    primary_face_ = run.glyphs[0].face;
  metrics_ = FaceMetrics{};
  if (const font::TrueTypeFont* f = fonts_->font_of(primary_face_)) {
    const double upem = f->units_per_em() ? f->units_per_em() : 1000;
    metrics_.ascent = f->metrics().ascent / upem;
    metrics_.descent = f->metrics().descent / upem;
    metrics_.line_gap = f->metrics().line_gap / upem;
  }
  return true;
}

double TextEngine::glyph_advance(uint32_t face, uint32_t glyph) const {
  if (!fonts_) return 0.5;
  const font::TrueTypeFont* f = fonts_->font_of(face);
  if (!f || !f->units_per_em()) return 0.5;   // (the missing-glyph box)
  return static_cast<double>(f->advance_units(glyph)) / f->units_per_em();
}

uint32_t TextEngine::glyph_for(uint32_t face, uint32_t codepoint) const {
  const font::TrueTypeFont* f = fonts_ ? fonts_->font_of(face) : nullptr;
  return f ? f->glyph_for_codepoint(codepoint) : 0;
}

bool TextEngine::shape(StringView utf8, List<ShapedChar>* out) {
  out->clear();
  if (!fonts_ || !selected_) [[unlikely]] return false;
  font::GlyphRun run(allocator_);
  font::ShapeOptions options;
  options.kerning = false;   // (kerning is added below, in font units)
  if (!fonts_->shape(font::FontHandle{instance_, kShapeSize}, utf8, options, &run)) [[unlikely]] return false;
  if (!out->reserve(run.glyphs.count())) [[unlikely]] return false;
  for (uint64_t i = 0; i < run.glyphs.count(); ++i) {
    const font::ShapedGlyph& g = run.glyphs[i];
    ShapedChar c;
    c.face = g.face;
    c.glyph = g.glyph;
    c.codepoint = g.codepoint;
    c.advance = glyph_advance(g.face, g.glyph);
    c.x_offset = static_cast<double>(g.x_offset) / kShapeSize;
    c.y_offset = static_cast<double>(g.y_offset) / kShapeSize;
    if (g.flags || g.face == font::FontSet::kFaceNone) {   // (marks and the two halves of a lam-alef: the shaper's word counts, not the font's)
      c.advance = static_cast<double>(g.advance) / kShapeSize;
    } else if (i + 1 < run.glyphs.count() && run.glyphs[i + 1].face == g.face) {
      if (const font::TrueTypeFont* f = fonts_->font_of(g.face))
        if (f->units_per_em()) c.advance += static_cast<double>(f->kerning_units(g.glyph, run.glyphs[i + 1].glyph)) / f->units_per_em();
    }
    if (!out->push_back(c)) [[unlikely]] return false;
  }
  return true;
}

bool TextEngine::outline(uint32_t face, uint32_t glyph, const Matrix& m, double tolerance, Polygons* out) {
  if (face == font::FontSet::kFaceNone) return true;   // (the letter before it shows it)
  const font::TrueTypeFont* f = fonts_ ? fonts_->font_of(face) : nullptr;
  if (!f || !f->units_per_em()) {
    // The missing glyph: a box of the em's lower half and a half em wide.
    const PointF box[4] = {m.apply(PointF{0.05, 0}), m.apply(PointF{0.45, 0}), m.apply(PointF{0.45, -0.7}), m.apply(PointF{0.05, -0.7})};
    const PointF inner[4] = {m.apply(PointF{0.1, -0.05}), m.apply(PointF{0.1, -0.65}), m.apply(PointF{0.4, -0.65}), m.apply(PointF{0.4, -0.05})};
    return out->add_contour(box, true) && out->add_contour(inner, true);
  }
  font::Outline o(allocator_);
  if (!f->load_outline(glyph, &o)) return true;   // (a blank glyph, or one the font cannot give: nothing to draw)
  const double k = 1.0 / f->units_per_em();
  const auto at = [&](const font::OutlinePoint& p) { return m.apply(PointF{p.x * k, -p.y * k}); };
  uint32_t start = 0;
  for (uint32_t end : o.contour_ends) {
    if (end < start || end >= o.points.count()) [[unlikely]] break;
    const uint32_t n = end - start + 1;
    if (n < 2) {
      start = end + 1;
      continue;
    }
    // Start on an on-curve point (or between two off-curve ones).
    uint32_t first = 0;
    while (first < n && !o.points[start + first].on_curve) ++first;
    PointF origin;
    if (first == n) {
      origin = lerp(at(o.points[start]), at(o.points[start + 1]), 0.5);
      first = 0;
    } else {
      origin = at(o.points[start + first]);
    }
    if (!out->contours.push_back(Polygons::Contour{static_cast<uint32_t>(out->points.count()), 0, false}) || !out->add(origin)) [[unlikely]] return false;
    PointF current = origin;
    bool have_control = false;
    PointF control;
    for (uint32_t i = 1; i <= n; ++i) {
      const font::OutlinePoint& p = o.points[start + (first + i) % n];
      const PointF q = at(p);
      if (p.on_curve) {
        if (have_control) {
          if (!add_quadratic(out, current, control, q, tolerance)) [[unlikely]] return false;
        } else if (!out->add(q)) [[unlikely]] {
          return false;
        }
        current = q;
        have_control = false;
      } else {
        if (have_control) {
          const PointF mid = lerp(control, q, 0.5);
          if (!add_quadratic(out, current, control, mid, tolerance)) [[unlikely]] return false;
          current = mid;
        }
        control = q;
        have_control = true;
      }
    }
    if (have_control && !add_quadratic(out, current, control, origin, tolerance)) [[unlikely]] return false;
    out->close();
    start = end + 1;
  }
  return true;
}

// --- layout -------------------------------------------------------------------------------------------------------------------------

bool TextEngine::layout(StringView text, const LayoutParams& p, List<PlacedGlyph>* glyphs, List<LayoutLine>* lines) {
  glyphs->clear();
  lines->clear();
  // The hot key prefix: '&' marks the next character (underlined when shown), "&&" is an ampersand.
  String clean(allocator_);
  List<uint32_t> marked(allocator_);   // byte offsets in `clean` of the characters to underline
  for (uint64_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (p.hotkey != 0 && c == '&') {
      if (i + 1 < text.size() && text[i + 1] == '&') {
        if (!clean.push_back('&')) [[unlikely]] return false;
        ++i;
        continue;
      }
      if (p.hotkey == 1 && i + 1 < text.size() && !marked.push_back(static_cast<uint32_t>(clean.size()))) [[unlikely]] return false;
      continue;
    }
    if (!clean.push_back(c)) [[unlikely]] return false;
  }
  List<ShapedChar> chars(allocator_);
  if (!shape(clean.view(), &chars)) [[unlikely]] return false;
  // Mark the hot keys (by counting characters: shape() gives one glyph per character).
  {
    uint64_t offset = 0, index = 0, mark = 0;
    while (offset < clean.size() && index < chars.count()) {
      if (mark < marked.count() && marked[mark] == offset) {
        chars[index].underline = true;
        ++mark;
      }
      const uint8_t b = static_cast<uint8_t>(clean.view()[offset]);
      offset += b < 0x80 ? 1 : b < 0xE0 ? 2 : b < 0xF0 ? 3 : 4;
      ++index;
    }
  }
  const double available = p.width > 0 ? p.width - p.leading - p.trailing : 0;
  const double line_height = metrics_.line_spacing();
  const auto is_space = [](uint32_t c) { return c == ' ' || c == 0x3000 || c == 0xA0; };
  const auto advance_of = [&](uint64_t i, double x) {
    const ShapedChar& c = chars[i];
    if (c.codepoint == '\t') {   // the next tab stop
      double stop = p.first_tab;
      uint64_t k = 0;
      double step = p.tabs.size() ? p.tabs[0] : 0;
      while (step > 0 && stop <= x + 1e-9) {
        step = p.tabs.size() ? p.tabs[k < p.tabs.size() ? k : p.tabs.size() - 1] : 0;
        if (step <= 0) break;
        stop += step;
        ++k;
      }
      return stop > x ? stop - x : 0.0;
    }
    return c.advance * p.tracking;
  };
  // Break into lines: [start, end) of chars per line.
  struct Line {
    uint64_t start, end;
    double width;
  };
  List<Line> broken(allocator_);
  uint64_t i = 0;
  const uint64_t n = chars.count();
  while (i <= n) {
    const uint64_t start = i;
    double x = 0;
    uint64_t last_break = UINT64_MAX;
    double width_at_break = 0;
    uint64_t end = start;
    bool hard = false;
    while (end < n) {
      const uint32_t c = chars[end].codepoint;
      if (c == '\n' || c == '\r') {
        hard = true;
        break;
      }
      const double a = advance_of(end, x);
      if (!p.no_wrap && available > 0 && x + a > available + 1e-9 && !is_space(c) && end > start) {
        if (last_break != UINT64_MAX) end = last_break;
        break;
      }
      x += a;
      ++end;
      if (is_space(c) || c == '-' || c == 0x2010) {
        last_break = end;
        width_at_break = x;
      }
    }
    (void)width_at_break;
    // The width without trailing spaces (unless they are measured).
    uint64_t visible = end;
    if (!p.measure_trailing_spaces)
      while (visible > start && is_space(chars[visible - 1].codepoint)) --visible;
    double w = 0;
    for (uint64_t k = start; k < visible; ++k) w += advance_of(k, w);
    if (!broken.push_back(Line{start, visible, w})) [[unlikely]] return false;
    i = end;
    if (hard) {
      if (i < n && chars[i].codepoint == '\r' && i + 1 < n && chars[i + 1].codepoint == '\n') ++i;
      ++i;
      if (i > n) break;
      continue;
    }
    if (i >= n) break;
    while (i < n && is_space(chars[i].codepoint)) ++i;   // spaces at a soft break vanish
    if (i >= n) break;
  }
  // How many lines fit (all of them without a height; with the line limit only whole lines).
  uint64_t shown = broken.count();
  bool overflow = false;
  if (p.height > 0) {
    const double room = p.height;
    uint64_t fit = 0;
    while (fit < broken.count() && (fit + 1) * line_height <= room + 1e-9) ++fit;
    if (!p.line_limit && fit < broken.count() && fit * line_height < room) ++fit;   // a partial line shows, clipped
    if (fit < broken.count()) {
      overflow = true;
      shown = fit;
    }
  }
  if (available > 0)
    for (uint64_t k = 0; k < shown; ++k)
      if (broken[k].width > available + 1e-9) overflow = true;
  const double total = shown * line_height;
  double top = 0;
  if (p.height > 0) top = p.line_alignment == 1 ? (p.height - total) / 2 : p.line_alignment == 2 ? p.height - total : 0;
  for (uint64_t k = 0; k < shown; ++k) {
    Line line = broken[k];
    bool ellipsis = false;
    // Trimming of the last line shown when the text does not fit.
    if (overflow && p.trimming != 0 && available > 0 && (k + 1 == shown)) {
      const bool word = p.trimming == 2 || p.trimming == 4;
      ellipsis = p.trimming >= 3;
      double limit = available;
      double dots = 0;
      if (ellipsis) {
        const uint32_t g = glyph_for(primary_face_, kEllipsis);
        dots = g ? glyph_advance(primary_face_, g) * p.tracking : 0.75;
        limit -= dots;
      }
      const bool cut = line.width > available + 1e-9 || k + 1 < broken.count();
      if (cut) {
        double w = 0;
        uint64_t e = line.start, last_space = line.start;
        while (e < line.end) {
          const double a = advance_of(e, w);
          if (w + a > limit + 1e-9) break;
          w += a;
          ++e;
          if (is_space(chars[e - 1].codepoint)) last_space = e;
        }
        if (word && last_space > line.start && e < line.end) e = last_space;
        while (e > line.start && is_space(chars[e - 1].codepoint)) --e;
        line.end = e;
        line.width = 0;
        for (uint64_t q = line.start; q < line.end; ++q) line.width += advance_of(q, line.width);
        if (ellipsis) line.width += dots;
      } else {
        ellipsis = false;
      }
    }
    double x = p.leading;
    uint32_t align = p.alignment;
    if (p.right_to_left && align != 1) align = 2 - align;
    if (available > 0) x += align == 1 ? (available - line.width) / 2 : align == 2 ? available - line.width : 0;
    else if (p.width <= 0) x = align == 1 ? -line.width / 2 : align == 2 ? -line.width : 0;   // point layout: aligned on the point
    const double baseline = top + k * line_height + metrics_.ascent;
    if (!lines->push_back(LayoutLine{baseline, x, line.width})) [[unlikely]] return false;
    double pen = 0;
    for (uint64_t q = line.start; q < line.end; ++q) {
      const double a = advance_of(q, pen);
      const ShapedChar& c = chars[q];
      if (c.codepoint != '\t' && !is_space(c.codepoint) && c.codepoint >= 0x20)
        if (!glyphs->push_back(PlacedGlyph{c.face, c.glyph, x + pen + c.x_offset, baseline - c.y_offset, a, c.underline})) [[unlikely]] return false;
      pen += a;
    }
    if (ellipsis) {
      const uint32_t g = glyph_for(primary_face_, kEllipsis);
      if (g) {
        if (!glyphs->push_back(PlacedGlyph{primary_face_, g, x + pen, baseline, 0, false})) [[unlikely]] return false;
      } else {   // three full stops
        const uint32_t dot = glyph_for(primary_face_, '.');
        const double a = glyph_advance(primary_face_, dot) * p.tracking;
        for (int d = 0; d < 3; ++d)
          if (!glyphs->push_back(PlacedGlyph{primary_face_, dot, x + pen + d * a, baseline, a, false})) [[unlikely]] return false;
      }
    }
  }
  return true;
}

}  // namespace graphics::metafile
