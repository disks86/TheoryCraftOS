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

#include "WordProcessor/DocumentLayout.hpp"
#include "Font/Shaper.hpp"
#include "WordProcessor/Bidi.hpp"

namespace wordprocessor {

namespace {

using font_fixed = int32_t;

constexpr bool is_continuation(char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }

// How many bytes the character that starts at `at` takes (the text is valid UTF-8; a stray byte counts as one).
uint32_t character_length(StringView text, uint32_t at) {
  uint32_t length = 1;
  while (at + length < text.size() && is_continuation(text[at + length]) && length < 4) ++length;
  return length;
}

bool is_line_break(StringView text, uint32_t at) { return text.size() - at >= 3 && text.substr(at, 3).equals(kLineBreak); }

}  // namespace

void DocumentLayout::set_page(const PageSetup& page) {
  PageSetup checked = page;
  // A sheet between one and forty-eight inches, with at least an inch of it left for text.
  checked.width = checked.width < 1440 ? 1440 : checked.width > 69120 ? 69120 : checked.width;
  checked.height = checked.height < 1440 ? 1440 : checked.height > 69120 ? 69120 : checked.height;
  if (uint64_t{checked.margin_left} + checked.margin_right > checked.width - 1440) checked.margin_left = checked.margin_right = (checked.width - 1440) / 2;
  if (uint64_t{checked.margin_top} + checked.margin_bottom > checked.height - 1440) checked.margin_top = checked.margin_bottom = (checked.height - 1440) / 2;
  if (checked == page_) return;
  page_ = checked;
  stale_ = true;
}

void DocumentLayout::set_zoom(uint32_t percent) {
  const uint32_t checked = percent < kMinZoom ? kMinZoom : percent > kMaxZoom ? kMaxZoom : percent;
  if (checked == zoom_) return;
  zoom_ = checked;
  stale_ = true;
}

int32_t DocumentLayout::content_width() const { return to_pixels(page_.width - page_.margin_left - page_.margin_right); }
int32_t DocumentLayout::content_height() const { return to_pixels(page_.height - page_.margin_top - page_.margin_bottom); }

void DocumentLayout::clear() {
  layouts_.clear();
  first_line_.clear();
  numbers_.clear();
  placed_.clear();
  page_first_.clear();
  stale_ = true;
}

UniquePointer<DocumentLayout::ParagraphLayout> DocumentLayout::set_paragraph(const Paragraph& paragraph, ITextMeasurer& measurer) const {
  using Made = UniquePointer<ParagraphLayout>;
  Made made = Made::make(allocator_, allocator_);
  if (!made) [[unlikely]] return Made();
  ParagraphLayout& layout = *made;
  layout.revision = paragraph.revision();
  const StringView text = paragraph.text();
  const uint32_t size = paragraph.size();
  const ParagraphStyle& style = paragraph.style();

  // How wide every character is, and how tall every run.
  if (!layout.advances.reserve(size) || !layout.kinds.reserve(size)) [[unlikely]] return Made();
  for (uint32_t i = 0; i < size; ++i) {
    (void)layout.advances.push_back(0);
    const uint8_t kind = static_cast<uint8_t>((is_continuation(text[i]) ? ParagraphLayout::kContinuation : 0) | (text[i] == ' ' ? ParagraphLayout::kBlank : 0) |
                                              (is_line_break(text, i) ? ParagraphLayout::kBreak : 0));
    (void)layout.kinds.push_back(kind);
  }
  List<FontMetrics> run_metrics(allocator_);
  if (!run_metrics.reserve(paragraph.runs().size())) [[unlikely]] return Made();
  uint32_t run_start = 0;
  for (const Run& run : paragraph.runs()) {
    if (run.end > run_start && !measurer.measure(run.style, zoom_, text.substr(run_start, run.end - run_start), layout.advances.view().subview(run_start, run.end - run_start)))
        [[unlikely]]
      return Made();
    (void)run_metrics.push_back(measurer.metrics(run.style, zoom_));
    run_start = run.end;
  }
  ArrayView<int32_t> advances = layout.advances.view();
  if (has_right_to_left(text)) {
    if (!layout.levels.reserve(size) || !layout.lefts.reserve(size)) [[unlikely]] return Made();
    for (uint32_t i = 0; i < size; ++i) {
      (void)layout.levels.push_back(0);
      (void)layout.lefts.push_back(0);
    }
    if (!resolve_levels(allocator_, text, layout.levels.view(), &layout.base_level)) [[unlikely]] return Made();
  }
  const bool rtl = layout.base_level != 0;

  const bool listed = style.list != ListKind::None;
  const font_fixed full = content_width() * 64;
  const font_fixed left = to_fixed(style.left_indent + (listed ? kListIndent : 0));
  const font_fixed first_left = listed ? left : left + to_fixed(style.first_indent);
  const font_fixed tab = to_fixed(kTabStop) > 64 ? to_fixed(kTabStop) : 64;

  // Ends the line [start, end): its height from the runs on it, its place from the alignment.
  auto finish = [&](uint32_t start, uint32_t end, bool is_first, bool is_last, bool broken) -> bool {
    Line line;
    line.start = start;
    line.end = end;
    const font_fixed origin = is_first ? (first_left > 0 ? first_left : 0) : left;
    const font_fixed available = full - origin > 64 ? full - origin : 64;
    // The text without the blanks (and the line break) it ends in.
    uint32_t text_end = end;
    if (broken) text_end -= 3;
    while (text_end > start && (text[text_end - 1] == ' ' || text[text_end - 1] == '\t')) --text_end;
    font_fixed width = 0;
    uint32_t blanks = 0;
    for (uint32_t i = start; i < text_end; ++i) {
      width += advances[i];
      blanks += text[i] == ' ';
    }
    line.width = width;
    line.x = origin;
    const font_fixed free = available - width;
    if (rtl) {
      // The paragraph starts at the right: so does its indent, and the alignment at its start.
      line.x = free > 0 ? free : 0;
      if (free > 0 && style.alignment == Alignment::Center) line.x = free / 2;
      else if (free > 0 && style.alignment == Alignment::Justify && !is_last && !broken && blanks != 0) {
        line.space_extra = free / static_cast<font_fixed>(blanks);
        line.x = free - line.space_extra * static_cast<font_fixed>(blanks);
      }
    } else if (free > 0) {
      if (style.alignment == Alignment::Center) line.x += free / 2;
      else if (style.alignment == Alignment::Right) line.x += free;
      else if (style.alignment == Alignment::Justify && !is_last && !broken && blanks != 0) line.space_extra = free / static_cast<font_fixed>(blanks);
    }
    font_fixed ascent = 0, descent = 0, gap = 0;
    uint32_t from = 0;
    for (uint32_t r = 0; r < run_metrics.count(); ++r) {
      const uint32_t to = paragraph.runs()[r].end;
      // (an empty line takes the height of the run it stands in)
      const bool on_line = start == end ? (from <= start && (start < to || r + 1 == run_metrics.count())) : (from < end && to > start);
      if (on_line) {
        const FontMetrics& m = run_metrics[r];
        ascent = m.ascent > ascent ? m.ascent : ascent;
        descent = m.descent > descent ? m.descent : descent;
        gap = m.line_gap > gap ? m.line_gap : gap;
      }
      from = to;
    }
    const int64_t natural = int64_t{ascent} + descent + gap;
    const int64_t box = (natural * style.line_spacing / 100 + 63) / 64;
    line.height = static_cast<int32_t>(box < 1 ? 1 : box);
    // The text stands in the middle of its box: half the leading above, half below.
    line.baseline = static_cast<int32_t>((box * 64 - (ascent + descent)) / 2 + ascent + 32) / 64;
    if (layout.levels.count() != 0 && !place_visually(paragraph, line, &layout)) [[unlikely]] return false;
    return layout.lines.push_back(line);
  };

  uint32_t start = 0;        // of the line being filled
  uint32_t at = 0;
  font_fixed width = 0;      // of what is on the line so far
  uint32_t break_at = 0;     // where the line may end (0: nowhere yet)
  bool first = true;
  while (at < size) {
    const font_fixed origin = first ? (first_left > 0 ? first_left : 0) : left;
    const font_fixed available = full - origin > 64 ? full - origin : 64;
    const uint32_t length = character_length(text, at);
    if (is_line_break(text, at)) {
      advances[at] = 0;
      if (!finish(start, at + 3, first, false, true)) [[unlikely]] return Made();
      at += 3;
      start = at;
      width = 0;
      break_at = 0;
      first = false;
      continue;
    }
    const char c = text[at];
    if (c == '\t') advances[at] = tab - (origin + width) % tab;   // to the next stop, counted from the left edge of the text area
    const bool blank = c == ' ' || c == '\t';
    if (!blank && width + advances[at] > available && at > start) {
      // It does not fit: the line ends at the last place it may (after a blank or a hyphen), or right here inside a word too long for a line.
      const uint32_t end = break_at > start ? break_at : at;
      if (!finish(start, end, first, false, false)) [[unlikely]] return Made();
      at = start = end;
      width = 0;
      break_at = 0;
      first = false;
      continue;
    }
    width += advances[at];
    at += length;
    if (blank || c == '-') break_at = at;
  }
  if (!finish(start, size, first, true, false)) [[unlikely]] return Made();
  return made;
}

// Orders the characters of a line of a bidirectional paragraph as they are seen (UAX #9, L1 and L2) and says where each one stands.
bool DocumentLayout::place_visually(const Paragraph& paragraph, const Line& line, ParagraphLayout* layout) const {
  struct Cluster {           // a character with the marks on it
    uint32_t start, end;     // bytes
    font_fixed width;
    uint8_t level;
  };
  const StringView text = paragraph.text();
  List<Cluster> clusters(allocator_);
  uint32_t text_end = line.end;   // without the blanks and the break the line ends in
  while (text_end > line.start) {
    const char c = text[text_end - 1];
    if (c == ' ' || c == '\t') --text_end;
    else if (text_end - line.start >= 3 && is_line_break(text, text_end - 3)) text_end -= 3;
    else break;
  }
  font_fixed trailing = 0;        // how wide those blanks are
  for (uint32_t i = line.start; i < line.end;) {
    uint64_t next = i;
    const uint32_t cp = font::decode_utf8(text, &next);
    const font_fixed width = layout->advances[i] + ((layout->kinds[i] & ParagraphLayout::kBlank) ? line.space_extra : 0);
    const bool joins = clusters.count() != 0 && layout->advances[i] == 0 && is_combining_mark(cp);
    if (joins) {
      clusters[clusters.count() - 1].end = static_cast<uint32_t>(next);
    } else {
      const uint8_t level = i >= text_end ? layout->base_level : layout->levels[i];
      for (uint64_t byte = i; byte < next; ++byte) layout->levels[byte] = level;
      if (i >= text_end) trailing += width;
      if (!clusters.push_back(Cluster{i, static_cast<uint32_t>(next), width, level})) [[unlikely]] return false;
    }
    i = static_cast<uint32_t>(next);
  }
  // L2: turn round every run of a level and above, from the highest down to the lowest odd one (levels go up to 2).
  const uint32_t count = static_cast<uint32_t>(clusters.count());
  for (uint8_t level = 2; level >= 1; --level) {
    for (uint32_t i = 0; i < count;) {
      if (clusters[i].level < level) {
        ++i;
        continue;
      }
      uint32_t end = i;
      while (end < count && clusters[end].level >= level) ++end;
      for (uint32_t a = i, b = end - 1; a < b; ++a, --b) {
        const Cluster held = clusters[a];
        clusters[a] = clusters[b];
        clusters[b] = held;
      }
      i = end;
    }
  }
  // (the blanks at the end of a right-to-left line stand to the left of its text)
  font_fixed pen = line.x - (layout->base_level ? trailing : 0);
  for (const Cluster& cluster : clusters.view()) {
    // Hebrew marks are drawn about their origin: on the middle of the letter, at its corner, or side by side when several share a side.
    uint32_t above = 0, below = 0;
    uint64_t at = cluster.start;
    (void)font::decode_utf8(text, &at);
    const uint32_t marks = static_cast<uint32_t>(at);
    while (at < cluster.end) {
      const MarkPlace place = hebrew_mark_place(font::decode_utf8(text, &at));
      above += place == MarkPlace::Above;
      below += place == MarkPlace::Below;
    }
    for (uint32_t i = cluster.start; i < marks; ++i) layout->lefts[i] = pen;
    uint32_t above_seen = 0, below_seen = 0;
    for (at = marks; at < cluster.end;) {
      const uint32_t start = static_cast<uint32_t>(at);
      font_fixed x = pen + cluster.width;   // (other marks reach back over the letter before the pen)
      switch (hebrew_mark_place(font::decode_utf8(text, &at))) {
        case MarkPlace::Centre: x = pen + cluster.width / 2; break;
        case MarkPlace::Right: x = pen + cluster.width * 7 / 8; break;
        case MarkPlace::Left: x = pen + cluster.width / 8; break;
        case MarkPlace::Above: x = pen + static_cast<font_fixed>(int64_t{cluster.width} * (above - above_seen++) / (above + 1)); break;
        case MarkPlace::Below: x = pen + static_cast<font_fixed>(int64_t{cluster.width} * (below - below_seen++) / (below + 1)); break;
        case MarkPlace::None: break;
      }
      for (uint64_t i = start; i < at; ++i) {
        layout->lefts[i] = x;
        layout->levels[i] = cluster.level;
      }
    }
    pen += cluster.width;
  }
  return true;
}

bool DocumentLayout::stack(const Document& document) {
  placed_.clear();
  page_first_.clear();
  first_line_.clear();
  numbers_.clear();
  const uint32_t count = document.paragraph_count();
  if (!first_line_.reserve(count) || !numbers_.reserve(count) || !page_first_.push_back(0)) [[unlikely]] return false;
  const int32_t page_height = content_height();
  uint32_t page = 0;
  int32_t y = 0;
  uint32_t number = 0;
  uint16_t number_indent = 0;
  for (uint32_t p = 0; p < count; ++p) {
    const ParagraphStyle& style = document.paragraph(p).style();
    number = style.list == ListKind::Number ? (number != 0 && number_indent == style.left_indent ? number + 1 : 1) : 0;
    number_indent = style.left_indent;
    (void)numbers_.push_back(number);
    (void)first_line_.push_back(static_cast<uint32_t>(placed_.count()));
    if (style.page_break_before && y != 0) {
      ++page;
      y = 0;
      if (!page_first_.push_back(static_cast<uint32_t>(placed_.count()))) [[unlikely]] return false;
    }
    const ParagraphLayout& layout = *layouts_[p];
    for (uint32_t l = 0; l < layout.lines.count(); ++l) {
      const int32_t height = layout.lines[l].height;
      if (y != 0 && y + height > page_height) {
        ++page;
        y = 0;
        if (!page_first_.push_back(static_cast<uint32_t>(placed_.count()))) [[unlikely]] return false;
      }
      if (!placed_.push_back(PlacedLine{p, l, page, y})) [[unlikely]] return false;
      y += height;
    }
    y += to_pixels(style.space_after);
  }
  return true;
}

bool DocumentLayout::update(const Document& document, ITextMeasurer& measurer) {
  const uint32_t count = document.paragraph_count();
  if (stale_) layouts_.clear();
  // The paragraphs that did not change keep their lines: those before the change and those after it.
  const uint32_t old_count = static_cast<uint32_t>(layouts_.count());
  uint32_t same_front = 0;
  while (same_front < old_count && same_front < count && layouts_[same_front]->revision == document.paragraph(same_front).revision()) ++same_front;
  uint32_t same_back = 0;
  while (same_back < old_count - same_front && same_back < count - same_front &&
         layouts_[old_count - 1 - same_back]->revision == document.paragraph(count - 1 - same_back).revision())
    ++same_back;
  if (!stale_ && same_front == count && old_count == count && placed_.count() != 0) return true;   // nothing changed

  using Made = UniquePointer<ParagraphLayout>;
  List<Made> next(allocator_);
  bool ok = next.reserve(count);
  for (uint32_t p = 0; ok && p < count; ++p) {
    Made layout;
    if (p < same_front) layout = static_cast<Made&&>(layouts_[p]);
    else if (p >= count - same_back) layout = static_cast<Made&&>(layouts_[old_count - (count - p)]);
    else {
      // In between, a paragraph that did not change stands where it stood, counted from the front or from the back. (A revision is
      // given once in a document, so the same revision is the same paragraph.)
      const uint32_t revision = document.paragraph(p).revision();
      const uint64_t from_back = uint64_t{old_count} + p - count;   // (wraps to a large number when there is no such place)
      if (p < old_count && layouts_[p] && layouts_[p]->revision == revision) layout = static_cast<Made&&>(layouts_[p]);
      else if (old_count + p >= count && from_back < old_count && layouts_[from_back] && layouts_[from_back]->revision == revision)
        layout = static_cast<Made&&>(layouts_[from_back]);
      else layout = set_paragraph(document.paragraph(p), measurer);
    }
    ok = layout && next.push_back(static_cast<Made&&>(layout));
  }
  layouts_.clear();
  ok = ok && layouts_.reserve(count);
  for (uint32_t p = 0; ok && p < count; ++p) (void)layouts_.push_back(static_cast<Made&&>(next[p]));
  if (!ok || !stack(document)) [[unlikely]] {
    clear();
    return false;
  }
  stale_ = false;
  return true;
}

uint32_t DocumentLayout::line_of(Position position) const {
  if (position.paragraph >= first_line_.count()) return line_count() ? line_count() - 1 : 0;
  const ParagraphLayout& layout = *layouts_[position.paragraph];
  const uint32_t first = first_line_[position.paragraph];
  const uint32_t lines = static_cast<uint32_t>(layout.lines.count());
  // The end of a line that was broken is the start of the next one: the caret shows there.
  for (uint32_t l = 0; l < lines; ++l)
    if (position.offset < layout.lines[l].end || l + 1 == lines) return first + l;
  return first;
}

int32_t DocumentLayout::x_of(const PlacedLine& placed, uint32_t offset) const {
  const ParagraphLayout& layout = *layouts_[placed.paragraph];
  const Line& line = layout.lines[placed.line];
  const uint32_t end = offset < line.end ? offset : line.end;
  if (layout.levels.count() != 0) {
    if (line.start == line.end) return line.x;
    const auto edge = [&](uint32_t at, bool trailing) {
      const int32_t advance = layout.advances[at] + ((layout.kinds[at] & ParagraphLayout::kBlank) ? line.space_extra : 0);
      return layout.lefts[at] + (((layout.levels[at] & 1) != 0) != trailing ? advance : 0);
    };
    if (end < line.end) return edge(end, false);
    // After the last character: the far edge of the last one that takes room.
    uint32_t last = line.end - 1;
    while (last > line.start && ((layout.kinds[last] & ParagraphLayout::kContinuation) || (layout.advances[last] == 0 && !(layout.kinds[last] & ParagraphLayout::kBreak)))) --last;
    return edge(last, true);
  }
  int32_t x = line.x;
  // (on a justified line every blank is wider by the line's share)
  for (uint32_t i = line.start; i < end; ++i) x += layout.advances[i] + ((layout.kinds[i] & ParagraphLayout::kBlank) ? line.space_extra : 0);
  return x;
}

Position DocumentLayout::position_on_line(uint32_t line_index, int32_t x) const {
  if (line_index >= placed_.count()) return Position();
  const PlacedLine& placed = placed_[line_index];
  const ParagraphLayout& layout = *layouts_[placed.paragraph];
  const Line& line = layout.lines[placed.line];
  int32_t pen = line.x;
  uint32_t at = line.start;
  if (layout.levels.count() != 0) {
    // The character whose box the point is in, else the end of the line it is nearer to.
    int32_t left_edge = INT32_MAX;
    at = line.end;
    bool found = false;
    for (uint32_t i = line.start; i < line.end && !found; ++i) {
      const int32_t advance = layout.advances[i] + ((layout.kinds[i] & ParagraphLayout::kBlank) ? line.space_extra : 0);
      if (advance <= 0) continue;
      const int32_t left = layout.lefts[i];
      left_edge = left < left_edge ? left : left_edge;
      if (x < left || x >= left + advance) continue;
      found = true;
      const bool first_half = (x < left + advance / 2) != ((layout.levels[i] & 1) != 0);
      at = i;
      if (first_half) break;
      // (past the character with its marks)
      for (++at; at < line.end && ((layout.kinds[at] & ParagraphLayout::kContinuation) || (layout.advances[at] == 0 && !(layout.kinds[at] & ParagraphLayout::kBreak)));) ++at;
    }
    if (!found && (x < left_edge) != (layout.base_level != 0)) at = line.start;
    if (at == line.end && at > line.start && at - line.start >= 3 && (layout.kinds[at - 3] & ParagraphLayout::kBreak)) at -= 3;
  } else {
    while (at < line.end) {
      // (the bytes of one character: the first carries the advance, the rest carry none)
      uint32_t next = at + 1;
      while (next < line.end && (layout.kinds[next] & ParagraphLayout::kContinuation)) ++next;
      const int32_t advance = layout.advances[at] + ((layout.kinds[at] & ParagraphLayout::kBlank) ? line.space_extra : 0);
      if ((layout.kinds[at] & ParagraphLayout::kBreak) || x < pen + advance / 2) break;
      pen += advance;
      at = next;
    }
  }
  // The end of a line that goes on in the next one shows as the start of that one: stay before the blank the line was broken at.
  const bool last = placed.line + 1 == layout.lines.count();
  if (at == line.end && !last && at > line.start) {
    --at;
    while (at > line.start && (layout.kinds[at] & ParagraphLayout::kContinuation)) --at;
  }
  return Position{placed.paragraph, at};
}

DocumentLayout::Caret DocumentLayout::caret(Position position) const {
  Caret caret;
  if (placed_.count() == 0) return caret;
  const PlacedLine& placed = placed_[line_of(position)];
  const Line& where = line(placed);
  caret.page = placed.page;
  caret.x = content_left() + (x_of(placed, position.offset) + 32) / 64;
  caret.y = content_top() + placed.y;
  caret.height = where.height;
  return caret;
}

Position DocumentLayout::hit(uint32_t page, int32_t x, int32_t y) const {
  if (placed_.count() == 0) return Position();
  const uint32_t last_page = page_count() - 1;
  page = page < last_page ? page : last_page;
  const uint32_t first = first_line_of_page(page), end = first_line_of_page(page + 1);
  uint32_t index = first;
  const int32_t local = y - content_top();
  for (uint32_t i = first; i < end; ++i) {
    if (placed_[i].y > local) break;
    index = i;
  }
  return position_on_line(index, (x - content_left()) * 64);
}

}  // namespace wordprocessor
