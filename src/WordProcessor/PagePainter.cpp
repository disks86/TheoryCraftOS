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

#include "WordProcessor/PagePainter.hpp"
#include "Font/Shaper.hpp"
#include "WordProcessor/Bidi.hpp"

namespace wordprocessor {

namespace {

constexpr int32_t floor_pixels(int64_t fixed) { return static_cast<int32_t>(fixed >= 0 ? fixed / 64 : -((-fixed + 63) / 64)); }


// The sink of a renderer: a glyph's picture from the font set's cache, at the quarter pixel the pen stands on.
class RendererSink final : public IPageSink {
 public:
  RendererSink(graphics::IRenderer2D& renderer, font::FontSet& fonts) : renderer_(renderer), fonts_(fonts) {}

  void glyph(const PageGlyph& glyph) override {
    const uint32_t subpixel = static_cast<uint32_t>(((glyph.x % 64) + 64) % 64) / 16;
    const font::GlyphBitmap* bitmap = fonts_.glyph_bitmap(glyph.font, glyph.face, glyph.glyph, subpixel);
    if (!bitmap || bitmap->empty()) return;
    graphics::MaskView mask;
    mask.coverage = bitmap->pixels();
    mask.width = bitmap->width;
    mask.height = bitmap->height;
    mask.pitch = bitmap->pitch();
    // (which font set, face, glyph, size and phase: a renderer may keep the picture under this name)
    uint64_t id = fonts_.serial();
    const uint64_t parts[4] = {glyph.face, glyph.glyph, static_cast<uint32_t>(glyph.font.size), subpixel};
    for (const uint64_t part : parts) id = (id ^ part) * 1099511628211ull + 0x9E3779B97F4A7C15ull;
    renderer_.draw_glyph(id, mask, floor_pixels(glyph.x) + bitmap->left, glyph.baseline - bitmap->top, glyph.color);
  }
  void fill_rect(const graphics::Rect2D& rect, uint32_t color) override { renderer_.fill_rect(rect, color); }

 private:
  graphics::IRenderer2D& renderer_;
  font::FontSet& fonts_;
};

}  // namespace

void PagePainter::draw_text(IPageSink& sink, font::FontHandle font, StringView text, StringView shown, int64_t pen, int32_t baseline, uint32_t color,
                            ArrayView<const int64_t> xs, uint32_t selected_from, uint32_t selected_to, uint32_t selected_color) {
  font::FontSet& fonts = measurer_.fonts();
  if (!fonts.shape(font, shown, FontMeasurer::shape_options(), &run_)) [[unlikely]] return;
  const ArrayView<const font::ShapedGlyph> glyphs = run_.glyphs.view();
  uint32_t last_cluster = UINT32_MAX;
  for (uint64_t index = 0; index < glyphs.size(); ++index) {
    const font::ShapedGlyph& glyph = glyphs[index];
    // (a character shaped into several glyphs: the first stands where the character does, the others follow it)
    const bool first_of_cluster = glyph.cluster != last_cluster;
    if (first_of_cluster && glyph.cluster < xs.size()) pen = xs[glyph.cluster];
    last_cluster = glyph.cluster;
    const uint8_t first = glyph.cluster < text.size() ? static_cast<uint8_t>(text[glyph.cluster]) : 0;
    // Tabs and soft line breaks are places, not pictures.
    const bool blank = first == '\t' || (first == 0xE2 && text.size() - glyph.cluster >= 3 && text.substr(glyph.cluster, 3).equals(kLineBreak));
    if (!blank && glyph.face != font::FontSet::kFaceNone) {
      // (Hebrew marks have their place from the layout; those of Arabic have it from the font, as the letters that are one shape with the next one do)
      const bool offset = (glyph.flags & font::ShapedGlyph::kMark) && font::hebrew_mark_place(glyph.codepoint) == font::MarkPlace::None;
      if ((glyph.flags & font::ShapedGlyph::kLigature) && first_of_cluster) {
        uint64_t next = index + 1;
        while (next < glyphs.size() && glyphs[next].face != font::FontSet::kFaceNone) ++next;
        if (next < glyphs.size() && glyphs[next].cluster < xs.size() && xs[glyphs[next].cluster] < pen) pen = xs[glyphs[next].cluster];
      }
      PageGlyph placed;
      placed.font = font;
      placed.face = glyph.face;
      placed.glyph = glyph.glyph;
      placed.x = pen + (offset ? glyph.x_offset : 0);
      placed.baseline = baseline - (offset ? font::fixed_round(glyph.y_offset) : 0);
      const bool selected = (glyph.cluster >= selected_from) & (glyph.cluster < selected_to);
      placed.color = selected ? selected_color : color;
      if (first_of_cluster && glyph.cluster < text.size()) {
        // (the cluster runs to where the next one starts)
        uint64_t next = index + 1;
        while (next < glyphs.size() && glyphs[next].cluster == glyph.cluster) ++next;
        uint64_t end = next < glyphs.size() ? glyphs[next].cluster : text.size();
        if (end <= glyph.cluster || end > text.size()) end = text.size();
        placed.text = text.substr(glyph.cluster, end - glyph.cluster);
      }
      sink.glyph(placed);
    }
    pen += glyph.advance;
  }
}

template <typename Emit>
void PagePainter::for_each_span(const DocumentLayout& layout, const PlacedLine& placed, uint32_t from, uint32_t to, Emit&& emit) const {
  const uint32_t start = layout.line(placed).start;
  if (!layout.is_bidirectional(placed.paragraph)) {
    emit(floor_pixels(xs_[from]), floor_pixels(xs_[to]));
    return;
  }
  bool open = false;
  int64_t left = 0, right = 0;
  for (uint32_t i = from; i < to; ++i) {
    const int32_t advance = layout.advance_of(placed, start + i);
    if (advance <= 0) continue;
    const int64_t a = xs_[i], b = a + advance;
    if (open && a == right) {
      right = b;
    } else if (open && b == left) {
      left = a;
    } else {
      if (open) emit(floor_pixels(left), floor_pixels(right));
      open = true;
      left = a;
      right = b;
    }
  }
  if (open) emit(floor_pixels(left), floor_pixels(right));
}

void PagePainter::paint_line(IPageSink& sink, const Document& document, const DocumentLayout& layout, const PlacedLine& placed, int32_t left, int32_t top,
                             const Selection& selection) {
  const Paragraph& paragraph = document.paragraph(placed.paragraph);
  const Line& line = layout.line(placed);
  const StringView text = paragraph.text();
  const uint32_t length = line.end - line.start;
  const int32_t baseline = top + line.baseline;
  const uint32_t zoom = layout.zoom();

  // Where every byte of the line starts.
  xs_.clear();
  if (!xs_.reserve(uint64_t{length} + 1)) [[unlikely]] return;
  int64_t x = int64_t{left} * 64 + line.x;
  for (uint32_t i = line.start; i < line.end; ++i) {
    (void)xs_.push_back(x);
    x += layout.advance_of(placed, i);
  }
  (void)xs_.push_back(x);
  const bool bidirectional = layout.is_bidirectional(placed.paragraph);
  if (bidirectional)
    for (uint32_t i = line.start; i < line.end; ++i) xs_[i - line.start] = int64_t{left} * 64 + layout.visual_x_of(placed, i);
  const ArrayView<const int64_t> xs = xs_.view();

  // The part of the line that is selected, as bytes of the line.
  uint32_t selected_from = 0, selected_to = 0;
  bool selected_past_end = false;
  if (!selection.range.empty()) {
    const Position start = selection.range.start, end = selection.range.end;
    const Position line_start{placed.paragraph, line.start}, line_end{placed.paragraph, line.end};
    if (start < line_end && line_start < end) {
      selected_from = start < line_start ? 0 : start.offset - line.start;
      selected_to = line_end < end ? length : end.offset - line.start;
    }
    // (the end of a paragraph inside the selection shows as a sliver after its last line)
    selected_past_end = line.end == paragraph.size() && start <= line_end && line_end < end;
    const int32_t sliver = selected_past_end ? (line.height / 3 > 4 ? line.height / 3 : 4) : 0;
    const auto fill = [&](int32_t from, int32_t to) {
      if (to > from) sink.fill_rect(graphics::Rect2D{from, top, static_cast<uint32_t>(to - from), static_cast<uint32_t>(line.height)}, selection.color);
    };
    if (bidirectional) {
      for_each_span(layout, placed, selected_from, selected_to, fill);
      if (sliver != 0) {
        const int32_t end_x = left + floor_pixels(layout.x_of(placed, line.end));
        if (layout.is_right_to_left(placed.paragraph)) fill(end_x - sliver, end_x);
        else fill(end_x, end_x + sliver);
      }
    } else {
      fill(floor_pixels(xs[selected_from]), floor_pixels(xs[selected_to]) + sliver);
    }
  }

  // The bullet or the number of a list, before the paragraph's first line.
  const ParagraphStyle& paragraph_style = paragraph.style();
  if (placed.line == 0 && paragraph_style.list != ListKind::None) {
    TextStyle label_style = paragraph.runs()[0].style;
    label_style.flags = 0;
    char label[16];
    uint32_t label_length = 0;
    if (paragraph_style.list == ListKind::Bullet) {
      for (const char c : StringView("\xE2\x80\xA2")) label[label_length++] = c;
    } else {
      char digits[10];
      uint32_t count = 0;
      for (uint32_t number = layout.number_of(placed.paragraph); number != 0 && count < sizeof(digits); number /= 10) digits[count++] = static_cast<char>('0' + number % 10);
      while (count != 0) label[label_length++] = digits[--count];
      label[label_length++] = '.';
    }
    const int64_t indent = int64_t{layout.to_pixels(DocumentLayout::kListIndent)} * 64;
    int64_t label_x = int64_t{left} * 64 + line.x - indent;
    const font::FontHandle label_font = measurer_.font(label_style, zoom);
    const StringView label_text(label, label_length);
    if (layout.is_right_to_left(placed.paragraph)) {   // (on the right, then)
      label_x = int64_t{left} * 64 + layout.x_of(placed, line.start) + indent - measurer_.fonts().measure(label_font, label_text, FontMeasurer::shape_options());
    }
    draw_text(sink, label_font, label_text, label_text, label_x, baseline, label_style.color, ArrayView<const int64_t>(), 0, 0, 0);
  }

  // The text, run by run.
  uint32_t run_start = 0;
  for (const Run& run : paragraph.runs()) {
    const uint32_t from = run_start > line.start ? run_start : line.start, to = run.end < line.end ? run.end : line.end;
    run_start = run.end;
    if (from >= to) continue;
    const TextStyle& style = run.style;
    const font::FontHandle font = measurer_.font(style, zoom);
    const uint32_t first = from - line.start, count = to - from;
    const uint32_t part_selected_from = selected_from > first ? selected_from - first : 0;
    const uint32_t part_selected_to = selected_to > first ? selected_to - first : 0;
    const StringView part = text.substr(from, count);
    StringView shown = part;
    if (bidirectional) {
      // Right-to-left characters that have a mirror image show it.
      mirrored_.clear();
      bool changed = false, ok = true;
      for (uint64_t at = 0; at < part.size() && ok;) {
        const uint64_t start = at;
        const uint32_t cp = font::decode_utf8(part, &at);
        const uint32_t drawn = layout.runs_right_to_left(placed, from + static_cast<uint32_t>(start)) ? mirrored(cp) : cp;
        if (drawn == cp) {
          ok = mirrored_.append(part.substr(start, at - start));
          continue;
        }
        changed = true;
        const uint64_t size = mirrored_.size();
        if (drawn < 0x80) ok = mirrored_.push_back(static_cast<char>(drawn));
        else if (drawn < 0x800) ok = mirrored_.push_back(static_cast<char>(0xC0 | (drawn >> 6))) && mirrored_.push_back(static_cast<char>(0x80 | (drawn & 0x3F)));
        else
          ok = mirrored_.push_back(static_cast<char>(0xE0 | (drawn >> 12))) && mirrored_.push_back(static_cast<char>(0x80 | ((drawn >> 6) & 0x3F))) &&
               mirrored_.push_back(static_cast<char>(0x80 | (drawn & 0x3F)));
        ok = ok && mirrored_.size() - size == at - start;
      }
      if (changed && ok) shown = mirrored_.view();
    }
    draw_text(sink, font, part, shown, xs[first], baseline, style.color, xs.subview(first, uint64_t{count} + 1), part_selected_from, part_selected_to,
              selection.text_color);
    if (style.flags & (TextStyle::kUnderline | TextStyle::kStrike)) {
      // The lines are as thick as the font is heavy: a fourteenth of its size, a pixel at least. (Blanks at the end of a line carry none.)
      uint32_t end = to;
      while (end > from && (text[end - 1] == ' ' || text[end - 1] == '\t')) --end;
      const FontMetrics metrics = measurer_.metrics(style, zoom);
      const int32_t thickness = (metrics.ascent + metrics.descent) / (64 * 14) > 1 ? (metrics.ascent + metrics.descent) / (64 * 14) : 1;
      // (drawn in pieces where the selection changes the colour)
      const uint32_t cuts[4] = {from, selected_from + line.start < from ? from : selected_from + line.start > end ? end : selected_from + line.start,
                                selected_to + line.start < from ? from : selected_to + line.start > end ? end : selected_to + line.start, end};
      for (uint32_t piece = 0; piece < 3; ++piece) {
        if (cuts[piece + 1] <= cuts[piece]) continue;
        const uint32_t color = piece == 1 ? selection.text_color : style.color;
        for_each_span(layout, placed, cuts[piece] - line.start, cuts[piece + 1] - line.start, [&](int32_t x0, int32_t x1) {
          if (x1 <= x0) return;
          const uint32_t width = static_cast<uint32_t>(x1 - x0);
          if (style.underline()) sink.fill_rect(graphics::Rect2D{x0, baseline + thickness, width, static_cast<uint32_t>(thickness)}, color);
          if (style.strike()) sink.fill_rect(graphics::Rect2D{x0, baseline - metrics.ascent * 3 / (64 * 10), width, static_cast<uint32_t>(thickness)}, color);
        });
      }
    }
  }
}

void PagePainter::paint(graphics::IRenderer2D& renderer, const Document& document, const DocumentLayout& layout, uint32_t page, int32_t x, int32_t y, int32_t clip_top,
                        int32_t clip_bottom, const Selection& selection) {
  RendererSink sink(renderer, measurer_.fonts());
  paint(sink, document, layout, page, x, y, clip_top, clip_bottom, selection);
}

void PagePainter::paint(IPageSink& sink, const Document& document, const DocumentLayout& layout, uint32_t page, int32_t x, int32_t y, int32_t clip_top,
                        int32_t clip_bottom, const Selection& selection) {
  const int32_t left = x + layout.content_left(), top = y + layout.content_top();
  const uint32_t first = layout.first_line_of_page(page), end = layout.first_line_of_page(page + 1);
  for (uint32_t index = first; index < end; ++index) {
    const PlacedLine& placed = layout.placed(index);
    const int32_t line_top = top + placed.y;
    // (a glyph may reach a little outside its line's box: lines next to the clip are drawn too)
    const int32_t reach = layout.line(placed).height;
    if (line_top + 2 * reach <= clip_top || line_top - reach >= clip_bottom) continue;
    paint_line(sink, document, layout, placed, left, line_top, selection);
  }
}

}  // namespace wordprocessor
