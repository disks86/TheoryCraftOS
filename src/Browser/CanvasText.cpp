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
#include "Browser/CanvasText.hpp"
#include "Hardware/GraphicsProcessingUnit/Font8x16.hpp"

namespace browser {

namespace {

constexpr uint64_t kMaxTextBytes = 65536;

double px(font::Fixed v) { return static_cast<double>(v) / font::kFixedOne; }

bool is_space(char c) { return c == ' ' || c == '\t' || c == '\n' || c == '\r' || c == '\f'; }

// The control characters that count as white space are drawn as spaces, one each.
bool spaces_only(StringView text, String* out) {
  out->clear();
  if (!out->reserve(text.size())) [[unlikely]] return false;
  for (const char c : text) out->push_back(is_space(c) ? ' ' : c);
  return out->size() == text.size();
}

bool shape(const CanvasFont& font, allocators::IAllocator& allocator, StringView text, bool rtl, font::GlyphRun* run) {
  String plain(allocator);
  if (!spaces_only(text.first(text.size() < kMaxTextBytes ? text.size() : kMaxTextBytes), &plain)) [[unlikely]] return false;
  font::ShapeOptions options;
  options.order = rtl ? font::TextOrder::LineRightToLeft : font::TextOrder::LineLeftToRight;
  return font.set->shape(font.handle, plain.view(), options, run);
}

// How far below the given y the alphabetic baseline is.
double baseline_shift(uint8_t baseline, double ascent, double descent) {
  switch (baseline) {
    case 1: return ascent;                    // top
    case 2: return ascent * 0.8;              // hanging
    case 3: return (ascent - descent) / 2;    // middle
    case 4: case 5: return -descent;          // ideographic, bottom
    default: return 0;
  }
}

// How far left of the given x the text starts.
double align_shift(uint8_t align, double width, bool rtl) {
  const bool to_the_right = align == 3 || (align < 2 && (align == 1) != rtl);   // (the start of a right-to-left text is its right end)
  return to_the_right ? width : align == 4 ? width / 2 : 0;
}

// Receives the points of glyphs: adds them to a path, or takes the box around them.
struct Pen {
  Path* path = nullptr;
  double x = 0, y = 0;                 // the origin of the glyph
  double scale_x = 1, scale_y = 1;     // from font units
  double left = 1e30, right = -1e30, top = 1e30, bottom = -1e30;

  void note(double px_x, double px_y) {
    left = px_x < left ? px_x : left;
    right = px_x > right ? px_x : right;
    top = px_y < top ? px_y : top;
    bottom = px_y > bottom ? px_y : bottom;
  }
};

// One contour: TrueType's quadratic curves, where two control points in a row have a point of the curve halfway between them.
void add_contour(ArrayView<const font::OutlinePoint> points, Pen& pen) {
  const uint64_t n = points.size();
  if (n < 2) return;
  const auto place = [&](const font::OutlinePoint& p) { return CanvasPoint{pen.x + p.x * pen.scale_x, pen.y - p.y * pen.scale_y}; };
  const auto middle = [](const CanvasPoint& a, const CanvasPoint& b) { return CanvasPoint{(a.x + b.x) / 2, (a.y + b.y) / 2}; };
  uint64_t first = 0;
  while (first < n && !points[first].on_curve) ++first;
  const bool none = first == n;   // (only control points)
  const CanvasPoint start = none ? middle(place(points[0]), place(points[n - 1])) : place(points[first]);
  pen.path->move_to(start.x, start.y);
  CanvasPoint control{};
  bool has_control = false;
  for (uint64_t k = none ? 0 : 1; k <= (none ? n - 1 : n); ++k) {
    const font::OutlinePoint& p = points[((none ? 0 : first) + k) % n];
    const CanvasPoint at = place(p);
    if (p.on_curve) {
      if (has_control) pen.path->quad_to(control.x, control.y, at.x, at.y);
      else pen.path->line_to(at.x, at.y);
      has_control = false;
      continue;
    }
    if (has_control) {
      const CanvasPoint m = middle(control, at);
      pen.path->quad_to(control.x, control.y, m.x, m.y);
    }
    control = at;
    has_control = true;
  }
  if (has_control) pen.path->quad_to(control.x, control.y, start.x, start.y);
  pen.path->close();
}

// Goes over the glyphs from the pen's place: adds them to its path, or (without one) to its box. `squeeze` is what widths are multiplied with.
void walk(const CanvasFont& font, allocators::IAllocator& allocator, const font::GlyphRun& run, double squeeze, Pen& pen) {
  font::Outline outline(allocator);
  double at = pen.x;
  const double base = pen.y;
  for (const font::ShapedGlyph& g : run.glyphs) {
    pen.x = at + px(g.x_offset) * squeeze;
    pen.y = base - px(g.y_offset);
    at += px(g.advance) * squeeze;
    if (g.face == font::FontSet::kFaceNone) continue;
    if (g.face == font::FontSet::kFaceTofu || g.face == font::FontSet::kFaceBitmap) {
      const double width = px(g.advance) * squeeze, cell = font.size / 16;
      const double above = font.size * 0.75;   // (the screen font's baseline is 12 of its 16 rows down)
      if (!pen.path) {
        pen.note(pen.x, pen.y - above);
        pen.note(pen.x + width, pen.y);
      } else if (g.face == font::FontSet::kFaceTofu || g.codepoint > 0x7E) {   // an empty box: the outline of a rectangle, as two that run the other way round
        const double line = font.size / 16, x0 = pen.x + line, x1 = pen.x + width - line, y0 = pen.y - above, y1 = pen.y;
        if (x1 - x0 < 3 * line) continue;
        pen.path->rect(x0, y0, x1 - x0, y1 - y0);
        pen.path->rect(x1 - line, y0 + line, -(x1 - x0 - 2 * line), y1 - y0 - 2 * line);
      } else {
        const ConstByteView rows = hardware::Font8x16::glyph(static_cast<char>(g.codepoint));
        for (uint32_t row = 0; row < rows.size(); ++row)
          for (uint32_t column = 0; column < 8; ++column)
            if (rows[row] & (0x80u >> column)) pen.path->rect(pen.x + column * width / 8, pen.y + (static_cast<double>(row) - 12) * cell, width / 8, cell);
      }
      continue;
    }
    const font::TrueTypeFont* face = font.set->font_of(g.face);
    if (!face) continue;
    const double scale = font.size / (face->metrics().units_per_em ? face->metrics().units_per_em : 1000);
    pen.scale_x = scale * squeeze;
    pen.scale_y = scale;
    if (!pen.path) {
      font::GlyphBox box;
      if (!face->glyph_box(g.glyph, &box)) continue;
      pen.note(pen.x + box.left * pen.scale_x, pen.y - box.top * pen.scale_y);
      pen.note(pen.x + box.right * pen.scale_x, pen.y - box.bottom * pen.scale_y);
      continue;
    }
    if (!face->load_outline(g.glyph, &outline)) continue;
    uint64_t begin = 0;
    for (const uint32_t end : outline.contour_ends) {
      if (end < begin || end >= outline.points.count()) break;
      add_contour(outline.points.view().subview(begin, end - begin + 1), pen);
      begin = uint64_t{end} + 1;
    }
  }
}

double width_of(const font::GlyphRun& run) {
  double width = 0;
  for (const font::ShapedGlyph& g : run.glyphs) width += px(g.advance);
  return width;
}

// Reads a number at `*i`; false if there is none.
bool read_number(StringView t, uint64_t* i, double* out) {
  double v = 0, scale = 0.1;
  bool any = false;
  uint64_t p = *i;
  for (; p < t.size() && static_cast<uint8_t>(t[p] - '0') < 10; ++p, any = true) v = v * 10 + (t[p] - '0');
  if (p < t.size() && t[p] == '.')
    for (++p; p < t.size() && static_cast<uint8_t>(t[p] - '0') < 10; ++p, any = true, scale /= 10) v += (t[p] - '0') * scale;
  *i = p;
  *out = v;
  return any;
}

// A font size with its unit; false if it is none.
bool read_size(StringView t, double em, double* out) {
  static constexpr struct {
    const char* unit;
    double pixels;
  } kUnits[] = {{"px", 1}, {"pt", 4.0 / 3}, {"pc", 16}, {"in", 96}, {"cm", 96 / 2.54}, {"mm", 96 / 25.4}, {"q", 96 / 101.6}, {"rem", 16}};
  static constexpr struct {
    const char* name;
    double pixels;
  } kNamed[] = {{"xx-small", 9}, {"x-small", 10}, {"small", 13}, {"medium", 16}, {"large", 18}, {"x-large", 24}, {"xx-large", 32}, {"xxx-large", 48}};
  for (const auto& n : kNamed)
    if (t.equals_ignore_case(n.name)) return *out = n.pixels, true;
  uint64_t i = 0;
  double v;
  if (!read_number(t, &i, &v)) return false;
  const StringView unit = t.substr(i);
  if (unit.equals_ignore_case("em")) return *out = v * em, true;
  if (unit.equals_ignore_case("ex") || unit.equals_ignore_case("ch")) return *out = v * em / 2, true;
  if (unit.equals("%")) return *out = v * em / 100, true;
  for (const auto& u : kUnits)
    if (unit.equals_ignore_case(u.unit)) return *out = v * u.pixels, true;
  return false;
}

}  // namespace

bool parse_canvas_font(StringView text, double em, CanvasFontSpec* out) {
  CanvasFontSpec spec;
  const StringView t = text.trimmed();
  uint64_t i = 0;
  while (i < t.size()) {
    while (i < t.size() && is_space(t[i])) ++i;
    const uint64_t start = i;
    while (i < t.size() && !is_space(t[i]) && t[i] != '/') ++i;
    const StringView word = t.substr(start, i - start);
    if (word.empty()) return false;
    const uint8_t digit = static_cast<uint8_t>(word[0] - '0');
    uint64_t after = 0;
    double number = 0;
    if (word.equals_ignore_case("normal") || word.equals_ignore_case("small-caps")) continue;
    if (word.equals_ignore_case("italic") || word.equals_ignore_case("oblique")) spec.italic = true;
    else if (word.equals_ignore_case("bold") || word.equals_ignore_case("bolder")) spec.weight = 700;
    else if (word.equals_ignore_case("lighter")) spec.weight = 300;
    else if (word.equals_ignore_case("condensed")) spec.stretch = 75;
    else if (word.equals_ignore_case("expanded")) spec.stretch = 125;
    else if (digit < 10 && read_number(word, &after, &number) && after == word.size() && number >= 1 && number <= 1000) spec.weight = static_cast<uint16_t>(number);
    else {
      if (!read_size(word, em, &spec.size) || !(spec.size >= 0)) return false;
      while (i < t.size() && is_space(t[i])) ++i;
      if (i < t.size() && t[i] == '/') {   // (the line height says nothing here)
        ++i;
        while (i < t.size() && is_space(t[i])) ++i;
        const uint64_t line = i;
        while (i < t.size() && !is_space(t[i])) ++i;
        if (i == line) return false;
      }
      spec.families = t.substr(i).trimmed();
      if (spec.families.empty()) return false;
      *out = spec;
      return true;
    }
  }
  return false;
}

bool measure_canvas_text(allocators::IAllocator& allocator, const CanvasFont& font, StringView text, uint8_t align, uint8_t baseline, CanvasTextMetrics* out, bool rtl) {
  font::GlyphRun run(allocator);
  if (!shape(font, allocator, text, rtl, &run)) [[unlikely]] return false;
  *out = CanvasTextMetrics();
  const font::ScaledMetrics m = font.set->metrics(font.handle);
  const double ascent = px(m.ascent), descent = px(m.descent), shift = baseline_shift(baseline, ascent, descent);
  out->width = width_of(run);
  out->font_ascent = ascent - shift;
  out->font_descent = descent + shift;
  Pen pen;
  pen.x = -align_shift(align, out->width, rtl);
  pen.y = shift;
  walk(font, allocator, run, 1, pen);
  if (pen.right < pen.left) return true;   // (nothing but spaces)
  out->left = -pen.left;
  out->right = pen.right;
  out->ascent = -pen.top;
  out->descent = pen.bottom;
  return true;
}

bool draw_canvas_text(CanvasBitmap& bitmap, allocators::IAllocator& allocator, const CanvasFont& font, StringView text, double x, double y, double max_width, bool stroke, bool rtl) {
  if (!bitmap.valid() || !(max_width > 0) || x - x != 0 || y - y != 0 || !(font.size > 0)) return true;
  font::GlyphRun run(allocator);
  if (!shape(font, allocator, text, rtl, &run)) [[unlikely]] return false;
  const CanvasState& state = bitmap.state();
  const font::ScaledMetrics m = font.set->metrics(font.handle);
  double width = width_of(run);
  const double squeeze = width > max_width ? max_width / width : 1;
  width *= squeeze;
  Path path(allocator);
  Pen pen;
  pen.path = &path;
  pen.x = x - align_shift(state.text_align, width, rtl);
  pen.y = y + baseline_shift(state.text_baseline, px(m.ascent), px(m.descent));
  walk(font, allocator, run, squeeze, pen);
  if (path.failed()) [[unlikely]] return false;
  if (path.empty()) return true;
  return stroke ? bitmap.stroke_path(&path) : bitmap.fill_path(&path, false);
}

}  // namespace browser
