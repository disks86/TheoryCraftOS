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

#include "Paint/DisplayPainter.hpp"

namespace paint {

void DisplayPainter::draw_text(graphics::IRenderer2D& r, font::FontHandle font, StringView text, int32_t x64, int32_t baseline, uint32_t color,
                               const font::ShapeOptions& options) {
  font::GlyphRun& run = run_;
  if (!fonts_.shape(font, text, options, &run)) return;
  int32_t pen = x64;
  for (uint64_t i = 0; i < run.glyphs.count(); ++i) {
    const font::ShapedGlyph& g = run.glyphs[i];
    const int32_t at = pen + g.x_offset;
    const uint32_t subpixel = static_cast<uint32_t>(((at % 64) + 64) % 64) / 16;
    const font::GlyphBitmap* bitmap = fonts_.glyph_bitmap(font, g.face, g.glyph, subpixel);
    if (bitmap && !bitmap->empty()) {
      graphics::MaskView mask;
      mask.coverage = bitmap->pixels();
      mask.width = bitmap->width;
      mask.height = bitmap->height;
      mask.pitch = bitmap->pitch();
      const int32_t whole = (at >= 0 ? at / 64 : -((-at + 63) / 64));
      // (the glyph's identity - which font set, face, glyph, size, phase - lets a renderer keep its picture)
      uint64_t id = fonts_.serial();
      const uint64_t parts[4] = {g.face, g.glyph, static_cast<uint32_t>(font.size), subpixel};
      for (const uint64_t part : parts) id = (id ^ part) * 1099511628211ull + 0x9E3779B97F4A7C15ull;
      r.draw_glyph(id, mask, whole + bitmap->left, baseline - font::fixed_round(g.y_offset) - bitmap->top, color);
    }
    pen += g.advance;
  }
}

font::FontHandle DisplayPainter::font_of(const DisplayList& list, uint32_t index) {
  if (index >= list.font_count()) return fonts_.match(font::FontQuery());
  while (resolved_.count() < list.font_count()) {
    resolved_.push_back(font::FontHandle());
    have_.push_back(0);
  }
  if (!have_[index]) {
    resolved_[index] = fonts_.match(list.font_spec(index).query());
    have_[index] = 1;
  }
  return resolved_[index];
}

bool DisplayPainter::paint(graphics::IRenderer2D& r, const DisplayList& list, int32_t dx, int32_t dy, const graphics::Rect2D& view, ScrollOffset window) {
  window_ = window;
  resolved_.clear();   // (the font table belongs to this list: match its fonts again)
  have_.clear();
  r.set_blend(graphics::BlendMode::Alpha);
  r.set_clip(view);
  const IRect view_rect{view.x, view.y, static_cast<int32_t>(view.width), static_cast<int32_t>(view.height)};
  return run(r, list, 0, list.count(), dx, dy, view_rect, 0);
}

bool DisplayPainter::paint_part(graphics::IRenderer2D& r, const DisplayList& list, uint64_t push, int32_t dx, int32_t dy, const graphics::Rect2D& view) {
  if (push >= list.count() || list.op(push).kind != OpKind::PushTransform || list.op(push).part == 0) [[unlikely]] return false;
  window_ = ScrollOffset();
  resolved_.clear();
  have_.clear();
  r.set_blend(graphics::BlendMode::Alpha);
  r.set_clip(view);
  const IRect view_rect{view.x, view.y, static_cast<int32_t>(view.width), static_cast<int32_t>(view.height)};
  const uint64_t close = list.group_end(push);
  return run(r, list, push + 1, close < list.count() ? close : list.count(), dx, dy, view_rect, 0);
}

}  // namespace paint
