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
#include "Layout/Layout.hpp"

namespace paint {

using layout::Box;
using layout::BoxId;
using layout::ControlLook;
using layout::Fragment;
using layout::LayoutUnit;

namespace {

// The characters of what is typed in a control and where they are in its text as it was laid out.
struct Characters {
  explicit Characters(allocators::IAllocator& allocator) : starts(allocator), places(allocator), lines(allocator) {}
  List<uint32_t> starts;   // in the value (a date field: in what it shows), with its end as the last
  List<uint32_t> places;   // in the text of the box
  List<uint32_t> lines;    // the line ends before it
  // The last one that does not start after `at`.
  uint64_t of(uint32_t at) const {
    uint64_t low = 0, high = starts.count();
    while (high - low > 1) {
      const uint64_t middle = low + (high - low) / 2;
      if (starts[middle] <= at) low = middle;
      else high = middle;
    }
    return low;
  }
};

const Box* text_box(const layout::BoxTree& tree, const Box& control) {
  for (const Fragment& f : control.fragments.view())
    if (f.box != layout::kNoBox && tree.box(f.box).kind == layout::BoxKind::Text) return &tree.box(f.box);
  return nullptr;
}

bool find_characters(const layout::BoxTree& tree, const Box& control, const dom::Node* node, Characters* out) {
  String value(tree.allocator());
  const dom::InputType type = node->is_tag("input") ? dom::input_type(node) : dom::InputType::Text;
  if (dom::is_date_type(type)) {
    if (!dom::date_shown(node, &value)) [[unlikely]] return false;
  } else {
    dom::get_value(node, &value);
  }
  bool ok = true;
  uint32_t ends = 0, count = 0;
  const bool dots = type == dom::InputType::Password;   // (each character is shown as a dot of three bytes)
  for (uint32_t i = 0; i <= value.size(); ++i) {
    if (i < value.size() && (static_cast<uint8_t>(value[i]) & 0xC0) == 0x80) continue;
    ok = out->starts.push_back(i) && out->places.push_back(dots ? count * 3 : i) && out->lines.push_back(ends) && ok;
    ends += i < value.size() && value[i] == '\n' && control.look == ControlLook::Area;
    ++count;
  }
  const Box* text = text_box(tree, control);
  if (!ok) [[unlikely]] return false;
  if (dots || !text || value.empty()) return true;
  String laid_out(tree.allocator());
  return layout::collapse_text(text->style, value.view(), text->text.size() > 0 && text->text[0] == ' ', out->places.view(), &laid_out);
}

// How far from the left edge of the piece of text the place `before` bytes into it is.
bool place_in_piece(const layout::BoxTree& tree, const Fragment& piece, layout::FontMeasurer& measurer, uint64_t before, LayoutUnit* x) {
  const Box& text = tree.box(piece.box);
  StringView words;
  if (!text.text.view().try_substr(piece.text_offset, piece.text_length, &words)) [[unlikely]] return false;
  before = before < words.size() ? before : words.size();
  if (piece.right_to_left || font::bidi::may_run_right_to_left(words)) {   // where the character is seen, not how wide what is before it is
    font::GlyphRun run(tree.allocator());
    if (!measurer.shape_line(text.style, words, &run)) [[unlikely]] return false;
    *x = LayoutUnit::from_raw(font::caret_position(run, before));
  } else {
    *x = measurer.width(text.style, words.first(before));
  }
  return true;
}

bool is_typed_in(const Box& b) { return (b.look == ControlLook::Field || b.look == ControlLook::Area) && b.lines.count() > 0; }

// The first line after `ends` line ends of the text.
uint64_t line_after(const Box& b, uint32_t ends) {
  uint64_t line = 0;
  for (; ends > 0 && line + 1 < b.lines.count(); ++line) ends -= b.lines[line].broken;
  return line;
}

}  // namespace

bool caret_place(const layout::BoxTree& tree, BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, CaretPlace* out) {
  uint32_t start = 0, end = 0, caret = 0;
  dom::get_selection(node, &start, &end, &caret);
  return place_of(tree, control, node, measurer, caret, out);
}

bool place_of(const layout::BoxTree& tree, BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, uint32_t caret, CaretPlace* out) {
  const Box& b = tree.box(control);
  if (!is_typed_in(b)) return false;
  Characters all(tree.allocator());
  if (!find_characters(tree, b, node, &all)) [[unlikely]] return false;
  const uint64_t character = all.of(caret);
  const uint32_t at = all.places[character];
  // the piece of text: the last one of the lines up to the next line end that does not start after it
  const uint64_t line = line_after(b, all.lines[character]);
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
  LayoutUnit x;
  if (!place_in_piece(tree, *in, measurer, at - in->text_offset, &x)) [[unlikely]] return false;
  *out = {in->x + x, in->y, in->height};
  return true;
}

bool caret_at(const layout::BoxTree& tree, BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, LayoutUnit x, LayoutUnit y, uint32_t* at) {
  const Box& b = tree.box(control);
  if (!is_typed_in(b)) return false;
  Characters all(tree.allocator());
  if (!find_characters(tree, b, node, &all)) [[unlikely]] return false;
  uint64_t line = 0;
  uint32_t ends = 0;
  for (; line + 1 < b.lines.count() && y >= b.lines[line].y + b.lines[line].height; ++line) ends += b.lines[line].broken;
  // the characters between the line ends around it
  uint64_t low = 0, high = all.starts.count() - 1;
  while (low < high && all.lines[low] < ends) ++low;
  while (high > low && all.lines[high] > ends) --high;
  // the piece of text of the line that is nearest
  const layout::LineInfo& info = b.lines[line];
  const Fragment* in = nullptr;
  LayoutUnit away;
  for (uint64_t i = info.first_fragment; i < uint64_t{info.first_fragment} + info.fragment_count && i < b.fragments.count(); ++i) {
    const Fragment& f = b.fragments[i];
    if (tree.box(f.box).kind != layout::BoxKind::Text) continue;
    const LayoutUnit outside = x < f.x ? f.x - x : x > f.x + f.width ? x - f.x - f.width : LayoutUnit();
    if (!in || outside < away) in = &f, away = outside;
  }
  *at = all.starts[low];
  if (!in) return true;
  while (low < high && all.places[low] < in->text_offset) ++low;
  while (high > low && all.places[high] > in->text_offset + in->text_length) --high;
  if (!info.broken && line + 1 < b.lines.count() && high > low) {   // (the end of a line that is full is the start of the next one, where its caret shows: the last place on this one is before it)
    const layout::LineInfo& next = b.lines[line + 1];
    if (next.fragment_count > 0 && next.first_fragment < b.fragments.count() && all.places[high] >= b.fragments[next.first_fragment].text_offset) --high;
  }
  const auto place = [&](uint64_t character) {
    LayoutUnit px;
    (void)place_in_piece(tree, *in, measurer, all.places[character] > in->text_offset ? all.places[character] - in->text_offset : 0, &px);
    return in->x + px;
  };
  const Box& text = tree.box(in->box);
  if (in->right_to_left || font::bidi::may_run_right_to_left(text.text.view())) {   // (the places do not follow one another from left to right)
    LayoutUnit nearest;
    for (uint64_t i = low; i <= high; ++i) {
      const LayoutUnit px = place(i), far = px < x ? x - px : px - x;
      if (i == low || far < nearest) nearest = far, *at = all.starts[i];
    }
    return true;
  }
  while (high - low > 1) {
    const uint64_t middle = low + (high - low) / 2;
    if (place(middle) <= x) low = middle;
    else high = middle;
  }
  *at = all.starts[low == high || x - place(low) < place(high) - x ? low : high];
  return true;
}

bool caret_by_line(const layout::BoxTree& tree, BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, LineMove move, LayoutUnit* along, uint32_t* at) {
  const Box& b = tree.box(control);
  CaretPlace now;
  if (!caret_place(tree, control, node, measurer, &now)) return false;
  if (*along < LayoutUnit()) *along = now.x;
  const LayoutUnit middle = now.y + now.height / 2;
  uint64_t line = 0;
  while (line + 1 < b.lines.count() && middle >= b.lines[line].y + b.lines[line].height) ++line;
  const auto on = [&](uint64_t which, LayoutUnit x) { return caret_at(tree, control, node, measurer, x, b.lines[which].y + b.lines[which].height / 2, at); };
  const bool rtl = b.style.direction == browser::Direction::Rtl;
  switch (move) {
    case LineMove::Up: return line == 0 ? (*at = 0, true) : on(line - 1, *along);
    case LineMove::Down: return line + 1 < b.lines.count() ? on(line + 1, *along) : caret_at(tree, control, node, measurer, rtl ? LayoutUnit::from_px(-100000) : LayoutUnit::from_px(100000), b.lines[line].y, at);
    case LineMove::Start: return on(line, rtl ? LayoutUnit::from_px(100000) : LayoutUnit::from_px(-100000));
    case LineMove::End: return on(line, rtl ? LayoutUnit::from_px(-100000) : LayoutUnit::from_px(100000));
  }
  return false;
}

bool selected_places(const layout::BoxTree& tree, BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, List<SelectedPlace>* out) {
  const Box& b = tree.box(control);
  uint32_t start = 0, end = 0, caret = 0;
  dom::get_selection(node, &start, &end, &caret);
  if (start == end || !is_typed_in(b)) return true;
  Characters all(tree.allocator());
  if (!find_characters(tree, b, node, &all)) [[unlikely]] return false;
  const uint64_t from = all.of(start), to = all.of(end);
  const uint32_t first = all.places[from], last = all.places[to];
  for (const Fragment& f : b.fragments.view()) {
    if (f.box == layout::kNoBox || tree.box(f.box).kind != layout::BoxKind::Text) continue;
    const uint32_t a = first > f.text_offset ? first - f.text_offset : 0, stop = last > f.text_offset ? last - f.text_offset : 0;
    const uint32_t z = stop < f.text_length ? stop : f.text_length;
    if (a >= z) continue;
    LayoutUnit left, right;
    if (!place_in_piece(tree, f, measurer, a, &left) || !place_in_piece(tree, f, measurer, z, &right)) [[unlikely]] return false;
    const LayoutUnit x = left < right ? left : right, width = left < right ? right - left : left - right;
    if (!out->push_back({f.x + x, f.y, width, f.height})) [[unlikely]] return false;
  }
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
