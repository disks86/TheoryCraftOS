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

#include "Gui/Controls/Paragraph.hpp"

namespace gui {

namespace {
bool continuation(char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }
}  // namespace

uint32_t Paragraph::wrap(StringView text, uint32_t columns, uint32_t max_lines, void (*line)(void* context, StringView piece), void* context) {
  if (columns == 0) columns = 1;
  uint32_t count = 0;
  uint64_t at = 0;
  const uint64_t n = text.size();
  while (at < n) {
    // From `at`: as many characters as fit, up to a line break.
    uint64_t end = at, last_space = StringView::npos;
    uint32_t chars = 0;
    while (end < n && text[end] != '\n') {
      if (!continuation(text[end])) {
        if (chars == columns) break;
        ++chars;
      }
      if (text[end] == ' ') last_space = end;
      ++end;
    }
    uint64_t next = end;
    if (end < n && text[end] == '\n') {
      next = end + 1;
    } else if (end < n && text[end] == ' ') {
      next = end + 1;
    } else if (end < n && last_space != StringView::npos && last_space > at) {
      end = last_space;
      next = last_space + 1;
    }
    if (count < max_lines && line) line(context, text.substr(at, end - at));
    ++count;
    at = next;
    while (at < n && text[at] == ' ') ++at;   // (no line starts with blanks the wrap left)
  }
  return count;
}

void Paragraph::paint(Painter& painter) {
  struct Drawing {
    Painter* painter;
    uint32_t color;
    int32_t y;
  } d{&painter, enabled() ? painter.theme().text : painter.theme().disabled_text, 1};
  const int32_t width = static_cast<int32_t>(bounds_.width) - 8;
  const uint32_t columns = width > Painter::kGlyphWidth ? static_cast<uint32_t>(width / Painter::kGlyphWidth) : 1;
  const uint32_t fit = static_cast<uint32_t>(bounds_.height) / kLineHeight;
  wrap(text_.view(), columns, fit,
       [](void* context, StringView piece) {
         Drawing& draw = *static_cast<Drawing*>(context);
         draw.painter->text(4, draw.y, piece, draw.color);
         draw.y += kLineHeight;
       },
       &d);
}

}  // namespace gui
