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

#include "Paint/ControlText.hpp"
#include "Dom/Form.hpp"
#include "Font/BidiClass.hpp"

namespace paint {

using layout::Box;
using layout::BoxId;
using layout::ControlLook;
using layout::Fragment;
using layout::LayoutUnit;

bool caret_place(const layout::BoxTree& tree, BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, CaretPlace* out) {
  const Box& b = tree.box(control);
  if ((b.look != ControlLook::Field && b.look != ControlLook::Area) || b.lines.count() == 0) return false;
  uint32_t start = 0, end = 0, caret = 0;
  dom::get_selection(node, &start, &end, &caret);
  String value(tree.allocator());
  dom::get_value(node, &value);
  uint64_t at = caret < value.size() ? caret : value.size();
  if (node->is_tag("input") && dom::input_type(node) == dom::InputType::Password) {   // (each character is shown as a dot of three bytes)
    uint64_t dots = 0;
    for (uint64_t i = 0; i < at; ++i) dots += (static_cast<uint8_t>(value[i]) & 0xC0) != 0x80;
    at = dots * 3;
  }
  if (value.empty()) at = 0;   // (a hint is shown: the caret is before it)
  // Laid-out text has no line ends in it: the line the caret is on comes after as many that were ended by one as there are before the caret.
  uint64_t ends = 0;
  for (uint64_t i = 0; b.look == ControlLook::Area && i < at; ++i) ends += value[i] == '\n';
  at -= ends;
  uint64_t line = 0;
  for (uint64_t left = ends; left > 0 && line + 1 < b.lines.count(); ++line) left -= b.lines[line].broken;
  // and the piece of text: the last one from there on that does not start after it
  const Fragment* in = nullptr;
  for (uint64_t l = line; l < b.lines.count(); ++l) {
    const layout::LineInfo& info = b.lines[l];
    for (uint64_t i = info.first_fragment; i < uint64_t{info.first_fragment} + info.fragment_count && i < b.fragments.count(); ++i)
      if (tree.box(b.fragments[i].box).kind == layout::BoxKind::Text && b.fragments[i].text_offset <= at) in = &b.fragments[i];
    if (info.broken) break;
  }
  if (!in) {
    *out = {b.lines[line].x, b.lines[line].y, b.lines[line].height};
    return true;
  }
  const Box& text = tree.box(in->box);
  const StringView words = text.text.view().substr(in->text_offset, in->text_length);
  const uint64_t before = at - in->text_offset < words.size() ? at - in->text_offset : words.size();
  LayoutUnit x;
  if (in->right_to_left || font::bidi::may_run_right_to_left(words)) {   // where the character is seen, not how wide what is before it is
    font::GlyphRun run(tree.allocator());
    if (!measurer.shape_line(text.style, words, &run)) [[unlikely]] return false;
    x = LayoutUnit::from_raw(font::caret_position(run, before));
  } else {
    x = measurer.width(text.style, words.first(before));
  }
  *out = {in->x + x, in->y, in->height};
  return true;
}

bool scroll_to_caret(const layout::BoxTree& tree, const dom::Node* control, layout::FontMeasurer& measurer, ScrollOffsets* offsets) {
  for (uint64_t i = 0; i < tree.count(); ++i) {
    const Box& b = tree.box(static_cast<BoxId>(i));
    if (b.node != control->serial || (b.look != ControlLook::Field && b.look != ControlLook::Area)) continue;
    CaretPlace caret;
    if (!caret_place(tree, static_cast<BoxId>(i), control, measurer, &caret)) return true;
    const ScrollOffset* known = offsets->find(b.node);
    ScrollOffset now = known ? *known : ScrollOffset();
    // (just far enough; the room it shows in is the one inside the paddings)
    const auto nearest = [](int32_t offset, LayoutUnit from, LayoutUnit size, LayoutUnit origin, LayoutUnit shown) {
      const int32_t first = (from - origin).floor(), last = (from + size - origin - shown).ceil();
      return offset > first ? first : offset < last ? last : offset;
    };
    now.x = nearest(now.x, caret.x, LayoutUnit::from_px(1), b.content_left(), b.content_width());
    now.y = nearest(now.y, caret.y, caret.height, b.content_top(), b.content_height());
    if (now.x < 0) now.x = 0;
    if (now.y < 0 || b.look == ControlLook::Field) now.y = 0;
    if (!known && now.x == 0 && now.y == 0) return true;
    return offsets->put(b.node, now);
  }
  return true;
}

}  // namespace paint
