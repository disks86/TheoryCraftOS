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

#include "WordProcessor/Document.hpp"

#include "Proofing/TextScanner.hpp"

namespace wordprocessor {

namespace {

using UP = UniquePointer<Paragraph>;

void merge_style(TextStyle* into, uint32_t mask, const TextStyle& from) {
  if (mask & text_mask::kFamily) into->family = from.family < FontFamily::Count ? from.family : FontFamily::Sans;
  if (mask & text_mask::kSize) {
    const uint16_t size = from.size < TextStyle::kMinSize ? TextStyle::kMinSize : from.size;
    into->size = size > TextStyle::kMaxSize ? TextStyle::kMaxSize : size;
  }
  const uint8_t bits = static_cast<uint8_t>(((mask & text_mask::kBold) ? TextStyle::kBold : 0) | ((mask & text_mask::kItalic) ? TextStyle::kItalic : 0) |
                                            ((mask & text_mask::kUnderline) ? TextStyle::kUnderline : 0) | ((mask & text_mask::kStrike) ? TextStyle::kStrike : 0));
  into->flags = static_cast<uint8_t>((into->flags & ~bits) | (from.flags & bits));
  if (mask & text_mask::kColor) into->color = from.color | 0xFF000000u;
}

uint32_t style_difference(const TextStyle& a, const TextStyle& b) {
  uint32_t differs = 0;
  differs |= a.family != b.family ? text_mask::kFamily : 0;
  differs |= a.size != b.size ? text_mask::kSize : 0;
  differs |= a.bold() != b.bold() ? text_mask::kBold : 0;
  differs |= a.italic() != b.italic() ? text_mask::kItalic : 0;
  differs |= a.underline() != b.underline() ? text_mask::kUnderline : 0;
  differs |= a.strike() != b.strike() ? text_mask::kStrike : 0;
  differs |= a.color != b.color ? text_mask::kColor : 0;
  return differs;
}

template <class T>
constexpr T clamped(T value, T low, T high) {
  return value < low ? low : value > high ? high : value;
}

void merge_paragraph_style(ParagraphStyle* into, uint32_t mask, const ParagraphStyle& from) {
  if (mask & paragraph_mask::kAlignment) into->alignment = from.alignment;
  if (mask & paragraph_mask::kList) into->list = from.list;
  if (mask & paragraph_mask::kLeftIndent) into->left_indent = clamped<uint16_t>(from.left_indent, 0, ParagraphStyle::kMaxIndent);
  if (mask & paragraph_mask::kFirstIndent)
    into->first_indent = clamped<int16_t>(from.first_indent, -static_cast<int16_t>(ParagraphStyle::kMaxIndent), static_cast<int16_t>(ParagraphStyle::kMaxIndent));
  if (mask & paragraph_mask::kLineSpacing) into->line_spacing = clamped<uint16_t>(from.line_spacing, ParagraphStyle::kMinLineSpacing, ParagraphStyle::kMaxLineSpacing);
  if (mask & paragraph_mask::kSpaceAfter) into->space_after = clamped<uint16_t>(from.space_after, 0, ParagraphStyle::kMaxSpace);
  if (mask & paragraph_mask::kPageBreak) into->page_break_before = from.page_break_before;
}

uint32_t paragraph_difference(const ParagraphStyle& a, const ParagraphStyle& b) {
  uint32_t differs = 0;
  differs |= a.alignment != b.alignment ? paragraph_mask::kAlignment : 0;
  differs |= a.list != b.list ? paragraph_mask::kList : 0;
  differs |= a.left_indent != b.left_indent ? paragraph_mask::kLeftIndent : 0;
  differs |= a.first_indent != b.first_indent ? paragraph_mask::kFirstIndent : 0;
  differs |= a.line_spacing != b.line_spacing ? paragraph_mask::kLineSpacing : 0;
  differs |= a.space_after != b.space_after ? paragraph_mask::kSpaceAfter : 0;
  differs |= a.page_break_before != b.page_break_before ? paragraph_mask::kPageBreak : 0;
  return differs;
}

constexpr bool is_continuation(char c) { return (static_cast<uint8_t>(c) & 0xC0) == 0x80; }

// Letters, digits, the underscore and apostrophes make words.
bool is_word_character(uint32_t code_point) {
  return proofing::is_letter(code_point) || (code_point - '0' < 10u) || code_point == '_' || code_point == '\'' || code_point == proofing::kRightSingleQuote;
}

// The code point that starts at `offset` and how many bytes it takes (a byte that is not UTF-8 counts as one character).
uint32_t character_at(StringView text, uint32_t offset, uint32_t* length) {
  const proofing::CodePoint c = proofing::decode_utf8(text, offset);
  *length = c.valid ? c.length : 1;
  return c.valid ? c.value : 0xFFFD;
}

bool matches_at(StringView text, uint64_t at, StringView needle, bool match_case) {
  if (needle.size() > text.size() - at) return false;
  const StringView part = text.substr(at, needle.size());
  return match_case ? part.equals(needle) : part.equals_ignore_case(needle);
}

// Takes [first, first + count) out of `list` (into `out`, which has room, if given).
void remove_range(List<UP>* list, uint32_t first, uint32_t count, List<UP>* out) {
  if (count == 0) return;
  const uint64_t total = list->count();
  if (out) {
    for (uint32_t i = 0; i < count; ++i) (void)out->push_back(static_cast<UP&&>((*list)[first + i]));
  }
  for (uint64_t i = first + count; i < total; ++i) (*list)[i - count] = static_cast<UP&&>((*list)[i]);
  for (uint32_t i = 0; i < count; ++i) (void)list->remove_at(list->count() - 1);
}

// Moves the paragraphs of `from` into `list` at `first`. False (nothing moved) if memory ran out.
[[nodiscard]] bool insert_range(List<UP>* list, uint32_t first, List<UP>* from) {
  const uint64_t count = from->count(), total = list->count();
  if (count == 0) return true;
  if (!list->reserve(total + count)) [[unlikely]] return false;
  for (uint64_t i = 0; i < count; ++i) (void)list->push_back(UP());
  for (uint64_t i = total; i > first; --i) (*list)[i - 1 + count] = static_cast<UP&&>((*list)[i - 1]);
  for (uint64_t i = 0; i < count; ++i) (*list)[first + i] = static_cast<UP&&>((*from)[i]);
  from->clear();
  return true;
}

}  // namespace

// --- Paragraph ------------------------------------------------------------------------------------------------------------------------

bool Paragraph::init(const TextStyle& style) {
  text_.clear();
  runs_.clear();
  return runs_.push_back(Run{0, style});
}

bool Paragraph::copy_from(const Paragraph& other) {
  runs_.clear();
  if (!text_.assign(other.text()) || !runs_.append(other.runs())) [[unlikely]] return false;
  style_ = other.style_;
  revision_ = other.revision_;
  return true;
}

TextStyle Paragraph::style_at(uint32_t offset) const {
  for (const Run& run : runs_.view())
    if (offset < run.end) return run.style;
  return runs_[runs_.count() - 1].style;
}

bool Paragraph::split_at(uint32_t offset, uint32_t* index) {
  uint32_t start = 0;
  for (uint32_t i = 0; i < runs_.count(); ++i) {
    if (offset == start) {
      *index = i;
      return true;
    }
    if (offset < runs_[i].end) {
      if (!runs_.insert(i, Run{offset, runs_[i].style})) [[unlikely]] return false;
      *index = i + 1;
      return true;
    }
    start = runs_[i].end;
  }
  *index = static_cast<uint32_t>(runs_.count());
  return true;
}

void Paragraph::normalize(const TextStyle& when_empty) {
  uint32_t kept = 0, start = 0;
  for (uint32_t i = 0; i < runs_.count(); ++i) {
    const Run run = runs_[i];
    if (run.end == start) continue;
    start = run.end;
    if (kept != 0 && runs_[kept - 1].style == run.style) {
      runs_[kept - 1].end = run.end;
    } else {
      runs_[kept++] = run;
    }
  }
  while (runs_.count() > kept) (void)runs_.remove_at(runs_.count() - 1);
  if (kept == 0) (void)runs_.push_back(Run{0, when_empty});   // (there was a run before, so there is room for one)
}

bool Paragraph::insert(uint32_t offset, StringView text, const TextStyle& style) {
  if (text.empty()) return true;
  const uint32_t length = static_cast<uint32_t>(text.size());
  const TextStyle before = style_at(0);
  uint32_t index = 0;
  if (!runs_.reserve(runs_.count() + 2) || !split_at(offset, &index)) [[unlikely]] return false;
  const bool grown = offset == text_.size() ? text_.append(text) : text_.insert(offset, text);
  if (!grown) [[unlikely]] {
    normalize(before);
    return false;
  }
  for (uint32_t i = index; i < runs_.count(); ++i) runs_[i].end += length;
  (void)runs_.insert(index, Run{offset + length, style});   // (room was reserved)
  normalize(style);
  return true;
}

bool Paragraph::insert_slice(uint32_t offset, const Paragraph& source, uint32_t from, uint32_t to) {
  uint32_t start = 0, at = offset;
  for (const Run& run : source.runs()) {
    const uint32_t low = start > from ? start : from, high = run.end < to ? run.end : to;
    start = run.end;
    if (low >= high) continue;
    if (!insert(at, source.text().substr(low, high - low), run.style)) [[unlikely]] return false;
    at += high - low;
  }
  return true;
}

void Paragraph::erase(uint32_t from, uint32_t to) {
  if (from >= to) return;
  const TextStyle keep = style_at(from);
  const uint32_t count = to - from;
  for (Run& run : runs_.view()) run.end = run.end <= from ? run.end : run.end >= to ? run.end - count : from;
  (void)text_.erase(from, count);
  normalize(keep);
}

bool Paragraph::apply(uint32_t from, uint32_t to, uint32_t mask, const TextStyle& style) {
  if (text_.empty()) {
    merge_style(&runs_[0].style, mask, style);
    return true;
  }
  if (from >= to) return true;
  uint32_t first = 0, last = 0;
  if (!runs_.reserve(runs_.count() + 2) || !split_at(from, &first) || !split_at(to, &last)) [[unlikely]] return false;
  for (uint32_t i = first; i < last; ++i) merge_style(&runs_[i].style, mask, style);
  normalize(style);
  return true;
}

// --- Document: reading ----------------------------------------------------------------------------------------------------------------

Document::Document(allocators::IAllocator& allocator) : allocator_(allocator), paragraphs_(allocator), undo_(allocator), redo_(allocator) {
  // (a document always has a paragraph; if even that cannot be had the first use of it stops the system, as any bounds violation does)
  (void)reset();
}

UniquePointer<Paragraph> Document::make_paragraph(const TextStyle& style, const ParagraphStyle& paragraph) {
  UP made = UP::make(allocator_, allocator_);
  if (!made || !made->init(style)) [[unlikely]] return UP();
  made->style_ = paragraph;
  touch(*made);
  return made;
}

UniquePointer<Paragraph> Document::clone(const Paragraph& paragraph) {
  UP made = UP::make(allocator_, allocator_);
  if (!made || !made->copy_from(paragraph)) [[unlikely]] return UP();
  return made;
}

Position Document::clamp(Position position) const {
  const uint32_t last = paragraph_count() - 1;
  position.paragraph = position.paragraph < last ? position.paragraph : last;
  const StringView text = paragraph(position.paragraph).text();
  position.offset = position.offset < text.size() ? position.offset : static_cast<uint32_t>(text.size());
  while (position.offset > 0 && position.offset < text.size() && is_continuation(text[position.offset])) --position.offset;
  return position;
}

Range Document::ordered(Range range) const {
  const Position a = clamp(range.start), b = clamp(range.end);
  return b < a ? Range{b, a} : Range{a, b};
}

bool Document::text_of(Range range, String* out) const {
  out->clear();
  const Range r = ordered(range);
  for (uint32_t p = r.start.paragraph; p <= r.end.paragraph; ++p) {
    const StringView text = paragraph(p).text();
    const uint32_t from = p == r.start.paragraph ? r.start.offset : 0;
    const uint32_t to = p == r.end.paragraph ? r.end.offset : static_cast<uint32_t>(text.size());
    if (p != r.start.paragraph && !out->push_back('\n')) [[unlikely]] return false;
    if (!out->append(text.substr(from, to - from))) [[unlikely]] return false;
  }
  return true;
}

TextStyle Document::typing_style(Position position) const {
  const Position at = clamp(position);
  return paragraph(at.paragraph).style_before(at.offset);
}

TextStyle Document::common_style(Range range, uint32_t* same) const {
  const Range r = ordered(range);
  uint32_t differs = 0;
  if (r.empty()) {
    *same = text_mask::kAll;
    return typing_style(r.start);
  }
  const TextStyle first = paragraph(r.start.paragraph).style_at(r.start.offset);
  for (uint32_t p = r.start.paragraph; p <= r.end.paragraph; ++p) {
    const Paragraph& para = paragraph(p);
    const uint32_t from = p == r.start.paragraph ? r.start.offset : 0;
    const uint32_t to = p == r.end.paragraph ? r.end.offset : para.size();
    uint32_t start = 0;
    for (const Run& run : para.runs()) {
      if (run.end > from && start < to) differs |= style_difference(first, run.style);
      start = run.end;
    }
  }
  *same = text_mask::kAll & ~differs;
  return first;
}

ParagraphStyle Document::common_paragraph_style(Range range, uint32_t* same) const {
  const Range r = ordered(range);
  const ParagraphStyle first = paragraph(r.start.paragraph).style();
  uint32_t differs = 0;
  for (uint32_t p = r.start.paragraph + 1; p <= r.end.paragraph; ++p) differs |= paragraph_difference(first, paragraph(p).style());
  *same = paragraph_mask::kAll & ~differs;
  return first;
}

void Document::count(uint64_t* words, uint64_t* characters) const {
  uint64_t word_count = 0, character_count = 0;
  for (const UP& para : paragraphs_.view()) {
    const StringView text = para->text();
    bool inside = false;
    for (uint32_t at = 0; at < text.size();) {
      uint32_t length = 1;
      const bool word = is_word_character(character_at(text, at, &length));
      word_count += word & !inside;
      inside = word;
      ++character_count;
      at += length;
    }
  }
  *words = word_count;
  *characters = character_count;
}

// --- Document: moving about -----------------------------------------------------------------------------------------------------------

uint32_t Document::boundary_before(const Paragraph& para, uint32_t offset) const {
  const StringView text = para.text();
  uint32_t at = offset - 1;
  while (at > 0 && is_continuation(text[at])) --at;
  return at;
}

Position Document::next_character(Position position) const {
  Position at = clamp(position);
  const Paragraph& para = paragraph(at.paragraph);
  if (at.offset < para.size()) {
    uint32_t length = 1;
    (void)character_at(para.text(), at.offset, &length);
    at.offset += length;
    return at;
  }
  return at.paragraph + 1 < paragraph_count() ? Position{at.paragraph + 1, 0} : at;
}

Position Document::previous_character(Position position) const {
  const Position at = clamp(position);
  if (at.offset > 0) return Position{at.paragraph, boundary_before(paragraph(at.paragraph), at.offset)};
  return at.paragraph > 0 ? Position{at.paragraph - 1, paragraph(at.paragraph - 1).size()} : at;
}

Position Document::next_word(Position position) const {
  Position at = clamp(position);
  const StringView text = paragraph(at.paragraph).text();
  if (at.offset >= text.size()) return next_character(at);
  uint32_t length = 1;
  while (at.offset < text.size() && is_word_character(character_at(text, at.offset, &length))) at.offset += length;
  while (at.offset < text.size() && !is_word_character(character_at(text, at.offset, &length))) at.offset += length;
  return at;
}

Position Document::previous_word(Position position) const {
  Position at = clamp(position);
  if (at.offset == 0) return previous_character(at);
  const Paragraph& para = paragraph(at.paragraph);
  const StringView text = para.text();
  uint32_t length = 1;
  for (; at.offset > 0; at.offset = boundary_before(para, at.offset)) {
    if (is_word_character(character_at(text, boundary_before(para, at.offset), &length))) break;
  }
  for (; at.offset > 0; at.offset = boundary_before(para, at.offset)) {
    if (!is_word_character(character_at(text, boundary_before(para, at.offset), &length))) break;
  }
  return at;
}

Range Document::word_at(Position position) const {
  const Position at = clamp(position);
  const Paragraph& para = paragraph(at.paragraph);
  const StringView text = para.text();
  uint32_t length = 1;
  uint32_t from = at.offset, to = at.offset;
  while (to < text.size() && is_word_character(character_at(text, to, &length))) to += length;
  while (from > 0 && is_word_character(character_at(text, boundary_before(para, from), &length))) from = boundary_before(para, from);
  return Range{Position{at.paragraph, from}, Position{at.paragraph, to}};
}

bool Document::find(StringView needle, Position from, bool forward, bool match_case, Range* found) const {
  if (needle.empty()) return false;
  const Position start = clamp(from);
  const uint32_t count = paragraph_count();
  // The paragraph of `from` is looked at twice: first its part on the far side of `from`, last (after wrapping around) the rest of it.
  for (uint32_t step = 0; step <= count; ++step) {
    const uint32_t p = forward ? (start.paragraph + step) % count : (start.paragraph + count - step % count) % count;
    const StringView text = paragraph(p).text();
    if (needle.size() > text.size()) continue;
    const uint64_t last = text.size() - needle.size();
    if (forward) {
      const uint64_t low = step == 0 ? start.offset : 0;
      const uint64_t high = step == count ? (start.offset < last + 1 ? start.offset : last + 1) : last + 1;   // (exclusive)
      for (uint64_t at = low; at < high; ++at) {
        if (is_continuation(text[at]) || !matches_at(text, at, needle, match_case)) continue;
        *found = Range{Position{p, static_cast<uint32_t>(at)}, Position{p, static_cast<uint32_t>(at + needle.size())}};
        return true;
      }
    } else {
      // A match must end at or before `from` in the first look, and start at or after it in the last.
      const uint64_t first_high = start.offset >= needle.size() ? start.offset - needle.size() + 1 : 0;   // (exclusive)
      const uint64_t high = step == 0 ? (first_high < last + 1 ? first_high : last + 1) : last + 1;
      const uint64_t low = step == count ? first_high : 0;
      for (uint64_t at = high; at > low; --at) {
        if (is_continuation(text[at - 1]) || !matches_at(text, at - 1, needle, match_case)) continue;
        *found = Range{Position{p, static_cast<uint32_t>(at - 1)}, Position{p, static_cast<uint32_t>(at - 1 + needle.size())}};
        return true;
      }
    }
  }
  return false;
}

// --- Document: undo -------------------------------------------------------------------------------------------------------------------

Document::Step* Document::begin_step(uint32_t first, uint32_t last, EditKind kind, Range before) {
  UniquePointer<Step> step = UniquePointer<Step>::make(allocator_, allocator_);
  if (!step || !undo_.reserve(undo_.count() + 1) || !step->paragraphs.reserve(last - first + 1)) [[unlikely]] return nullptr;
  for (uint32_t p = first; p <= last; ++p) {
    UP copy = clone(*paragraphs_[p]);
    if (!copy) [[unlikely]] return nullptr;
    step->bytes += copy->size();
    (void)step->paragraphs.push_back(static_cast<UP&&>(copy));
  }
  step->first = first;
  step->count = last - first + 1;
  step->before = before;
  step->state_before = state_;
  step->kind = kind;
  Step* raw = step.get();
  (void)undo_.push_back(static_cast<UniquePointer<Step>&&>(step));   // (room was reserved)
  return raw;
}

void Document::finish_step(Step* step, uint32_t count, Range after) {
  uint64_t now = 0;
  for (uint32_t i = 0; i < count; ++i) now += paragraphs_[step->first + i]->size();
  bytes_ = bytes_ - step->bytes + now;
  step->count = count;
  step->after = after;
  step->state_after = state_ = ++next_state_;
  redo_.clear();
  trim_history();
}

void Document::abandon_step(Step* step) {
  // (the paragraphs that were changed are dropped and the copies take their place: this needs no memory beyond the list's own, which
  // only shrinks or was grown by the change)
  remove_range(&paragraphs_, step->first, step->count, nullptr);
  if (!insert_range(&paragraphs_, step->first, &step->paragraphs)) [[unlikely]] {
    // The list has had this many paragraphs before the change, so it has the room; but never leave it empty.
    if (paragraphs_.count() == 0) (void)reset();
  }
  (void)undo_.remove_at(undo_.count() - 1);
  joinable_ = false;
}

bool Document::swap_step(Step& step) {
  // Everything the swap needs, before anything moves: after this nothing can fail.
  List<UP> incoming(allocator_);
  const uint32_t in_count = static_cast<uint32_t>(step.paragraphs.count());
  if (!incoming.reserve(in_count) || !step.paragraphs.reserve(step.count) || !paragraphs_.reserve(paragraphs_.count() + in_count)) [[unlikely]] return false;
  uint64_t out_bytes = 0;
  for (uint32_t i = 0; i < step.count; ++i) out_bytes += paragraphs_[step.first + i]->size();
  for (uint32_t i = 0; i < in_count; ++i) (void)incoming.push_back(static_cast<UP&&>(step.paragraphs[i]));
  step.paragraphs.clear();
  remove_range(&paragraphs_, step.first, step.count, &step.paragraphs);
  (void)insert_range(&paragraphs_, step.first, &incoming);
  bytes_ = bytes_ - out_bytes + step.bytes;
  step.bytes = out_bytes;
  step.count = in_count;
  return true;
}

bool Document::undo(Range* selection) {
  if (undo_.count() == 0) return false;
  Step& step = *undo_[undo_.count() - 1];
  if (!redo_.reserve(redo_.count() + 1) || !swap_step(step)) [[unlikely]] return false;
  state_ = step.state_before;
  if (selection) *selection = step.before;
  (void)redo_.push_back(static_cast<UniquePointer<Step>&&>(undo_[undo_.count() - 1]));
  (void)undo_.remove_at(undo_.count() - 1);
  joinable_ = false;
  return true;
}

bool Document::redo(Range* selection) {
  if (redo_.count() == 0) return false;
  Step& step = *redo_[redo_.count() - 1];
  if (!undo_.reserve(undo_.count() + 1) || !swap_step(step)) [[unlikely]] return false;
  state_ = step.state_after;
  if (selection) *selection = step.after;
  (void)undo_.push_back(static_cast<UniquePointer<Step>&&>(redo_[redo_.count() - 1]));
  (void)redo_.remove_at(redo_.count() - 1);
  joinable_ = false;
  return true;
}

void Document::trim_history() {
  for (;;) {
    uint64_t bytes = 0;
    for (const UniquePointer<Step>& step : undo_.view()) bytes += step->bytes;
    if (undo_.count() <= 1 || (undo_.count() <= kMaxUndoSteps && bytes <= kMaxUndoBytes)) break;
    (void)undo_.remove_at(0);   // the oldest is forgotten; the newest is always kept
  }
}

void Document::forget_history() {
  undo_.clear();
  redo_.clear();
  joinable_ = false;
}

// --- Document: changing ---------------------------------------------------------------------------------------------------------------

bool Document::sanitize(StringView text, String* out) const {
  out->clear();
  if (!out->reserve(text.size())) [[unlikely]] return false;
  for (uint64_t at = 0; at < text.size();) {
    const proofing::CodePoint c = proofing::decode_utf8(text, at);
    if (!c.valid) {
      if (!out->append("\xEF\xBF\xBD")) [[unlikely]] return false;
      ++at;
      continue;
    }
    const bool control = (c.value < 0x20 && c.value != '\t' && c.value != '\n') || c.value == 0x7F;
    if (!control && !out->append(text.substr(at, c.length))) [[unlikely]] return false;
    at += c.length;
  }
  return true;
}

Status Document::split_paragraph(Position at) {
  Paragraph& para = *paragraphs_[at.paragraph];
  ParagraphStyle style = para.style();
  style.page_break_before = false;
  UP tail = make_paragraph(para.style_before(at.offset), style);
  if (!tail || !tail->insert_slice(0, para, at.offset, para.size())) [[unlikely]] return Status::OutOfMemory;
  List<UP> one(allocator_);
  if (!one.push_back(static_cast<UP&&>(tail)) || !insert_range(&paragraphs_, at.paragraph + 1, &one)) [[unlikely]] return Status::OutOfMemory;
  para.erase(at.offset, para.size());
  touch(para);
  return Status::Ok;
}

Status Document::erase_inside(Range r) {
  if (r.empty()) return Status::Ok;
  Paragraph& first = *paragraphs_[r.start.paragraph];
  if (r.start.paragraph == r.end.paragraph) {
    first.erase(r.start.offset, r.end.offset);
  } else {
    const Paragraph& last = *paragraphs_[r.end.paragraph];
    if (uint64_t{r.start.offset} + (last.size() - r.end.offset) > kMaxParagraphBytes) [[unlikely]] return Status::TooLarge;
    first.erase(r.start.offset, first.size());
    if (!first.insert_slice(r.start.offset, last, r.end.offset, last.size())) [[unlikely]] return Status::OutOfMemory;
    remove_range(&paragraphs_, r.start.paragraph + 1, r.end.paragraph - r.start.paragraph, nullptr);
  }
  touch(first);
  return Status::Ok;
}

Status Document::insert_lines(Position at, StringView text, const TextStyle& style, Position* end) {
  const uint64_t first_break = text.find('\n');
  if (first_break == StringView::npos) {
    Paragraph& para = *paragraphs_[at.paragraph];
    if (text.size() > kMaxParagraphBytes - para.size()) [[unlikely]] return Status::TooLarge;
    if (!para.insert(at.offset, text, style)) [[unlikely]] return Status::OutOfMemory;
    touch(para);
    *end = Position{at.paragraph, at.offset + static_cast<uint32_t>(text.size())};
    return Status::Ok;
  }
  const Status split = split_paragraph(at);
  if (split != Status::Ok) [[unlikely]] return split;
  ParagraphStyle between = paragraphs_[at.paragraph]->style();
  between.page_break_before = false;
  if (first_break > kMaxParagraphBytes - at.offset) [[unlikely]] return Status::TooLarge;
  if (!paragraphs_[at.paragraph]->insert(at.offset, text.first(first_break), style)) [[unlikely]] return Status::OutOfMemory;

  // The lines between the first and the last are paragraphs of their own.
  List<UP> middle(allocator_);
  uint64_t from = first_break + 1;
  for (;;) {
    const uint64_t next = text.find('\n', from);
    if (next == StringView::npos) break;
    if (next - from > kMaxParagraphBytes || paragraphs_.count() + middle.count() >= kMaxParagraphs) [[unlikely]] return Status::TooLarge;
    UP line = make_paragraph(style, between);
    if (!line || !line->insert(0, text.substr(from, next - from), style) || !middle.push_back(static_cast<UP&&>(line))) [[unlikely]] return Status::OutOfMemory;
    from = next + 1;
  }
  const uint32_t added = static_cast<uint32_t>(middle.count());
  if (!insert_range(&paragraphs_, at.paragraph + 1, &middle)) [[unlikely]] return Status::OutOfMemory;
  Paragraph& tail = *paragraphs_[at.paragraph + 1 + added];
  const StringView last = text.substr(from);
  if (last.size() > kMaxParagraphBytes - tail.size()) [[unlikely]] return Status::TooLarge;
  if (tail.size() == 0 && last.empty()) {
    (void)tail.apply(0, 0, text_mask::kAll, style);   // (what is typed on the new line carries on in the style of the text before it)
  } else if (!tail.insert(0, last, style)) [[unlikely]] {
    return Status::OutOfMemory;
  }
  touch(tail);
  *end = Position{at.paragraph + 1 + added, static_cast<uint32_t>(last.size())};
  return Status::Ok;
}

Status Document::insert_fragment(Position at, const Document& fragment, Position* end) {
  const uint32_t count = fragment.paragraph_count();
  const Paragraph& head = fragment.paragraph(0);
  if (count == 1) {
    Paragraph& para = *paragraphs_[at.paragraph];
    if (head.size() > kMaxParagraphBytes - para.size()) [[unlikely]] return Status::TooLarge;
    if (!para.insert_slice(at.offset, head, 0, head.size())) [[unlikely]] return Status::OutOfMemory;
    touch(para);
    *end = Position{at.paragraph, at.offset + head.size()};
    return Status::Ok;
  }
  if (paragraphs_.count() + count > kMaxParagraphs) [[unlikely]] return Status::TooLarge;
  const Status split = split_paragraph(at);
  if (split != Status::Ok) [[unlikely]] return split;
  if (head.size() > kMaxParagraphBytes - at.offset) [[unlikely]] return Status::TooLarge;
  if (!paragraphs_[at.paragraph]->insert_slice(at.offset, head, 0, head.size())) [[unlikely]] return Status::OutOfMemory;
  List<UP> middle(allocator_);
  for (uint32_t i = 1; i + 1 < count; ++i) {
    UP copy = clone(fragment.paragraph(i));
    if (!copy || !middle.push_back(static_cast<UP&&>(copy))) [[unlikely]] return Status::OutOfMemory;
    touch(*middle[middle.count() - 1]);   // (a revision of this document's, not of the one it came from)
  }
  const uint32_t added = static_cast<uint32_t>(middle.count());
  if (!insert_range(&paragraphs_, at.paragraph + 1, &middle)) [[unlikely]] return Status::OutOfMemory;
  Paragraph& tail = *paragraphs_[at.paragraph + 1 + added];
  const Paragraph& last = fragment.paragraph(count - 1);
  if (last.size() > kMaxParagraphBytes - tail.size()) [[unlikely]] return Status::TooLarge;
  if (!tail.insert_slice(0, last, 0, last.size())) [[unlikely]] return Status::OutOfMemory;
  touch(tail);
  *end = Position{at.paragraph + 1 + added, last.size()};
  return Status::Ok;
}

Status Document::replace(Range range, StringView text, const TextStyle* style, EditKind kind, Position* end) {
  const Range r = ordered(range);
  String clean(allocator_);
  if (!sanitize(text, &clean)) [[unlikely]] return Status::OutOfMemory;
  const TextStyle used = style ? *style : r.empty() ? typing_style(r.start) : paragraph(r.start.paragraph).style_at(r.start.offset);
  Position after = r.start;
  if (r.empty() && clean.empty()) {
    if (end) *end = after;
    return Status::Ok;
  }
  const bool one_paragraph = r.start.paragraph == r.end.paragraph && !clean.view().contains('\n');

  // More typing where the last typing ended (or more erasing where the last erasing did) joins that step.
  const bool pure = (kind == EditKind::Typing && r.empty()) || (kind == EditKind::Erasing && clean.empty());
  if (joinable_ && pure && one_paragraph && undo_.count() != 0) {
    Step& top = *undo_[undo_.count() - 1];
    if (top.kind == kind && top.count == 1 && top.first == r.start.paragraph && top.after.empty() && (top.after.end == r.start || top.after.end == r.end)) {
      Paragraph& para = *paragraphs_[r.start.paragraph];
      if (kind == EditKind::Typing) {
        if (clean.size() > kMaxParagraphBytes - para.size() || clean.size() > kMaxBytes - bytes_) [[unlikely]] return Status::TooLarge;
        if (!para.insert(r.start.offset, clean.view(), used)) [[unlikely]] return Status::OutOfMemory;
        bytes_ += clean.size();
        after.offset += static_cast<uint32_t>(clean.size());
      } else {
        para.erase(r.start.offset, r.end.offset);
        bytes_ -= r.end.offset - r.start.offset;
      }
      touch(para);
      top.after = Range{after, after};
      top.state_after = state_ = ++next_state_;
      if (end) *end = after;
      return Status::Ok;
    }
  }

  Step* step = begin_step(r.start.paragraph, r.end.paragraph, kind, r);
  if (!step) [[unlikely]] return Status::OutOfMemory;
  const uint32_t before_count = paragraph_count();
  const uint32_t touched = r.end.paragraph - r.start.paragraph + 1;
  Status status = erase_inside(r);
  if (status == Status::Ok && !clean.empty()) status = insert_lines(r.start, clean.view(), used, &after);
  // (the paragraphs of the range, less those that went, plus those that came)
  step->count = touched + paragraph_count() - before_count;
  if (status == Status::Ok) {
    uint64_t now = 0;
    for (uint32_t i = 0; i < step->count; ++i) now += paragraphs_[step->first + i]->size();
    if (bytes_ - step->bytes + now > kMaxBytes || paragraph_count() > kMaxParagraphs) status = Status::TooLarge;
  }
  if (status != Status::Ok) [[unlikely]] {
    abandon_step(step);
    return status;
  }
  finish_step(step, step->count, Range{after, after});
  joinable_ = pure && one_paragraph;
  if (end) *end = after;
  return Status::Ok;
}

Status Document::replace_with(Range range, const Document& fragment, Position* end) {
  const Range r = ordered(range);
  Position after = r.start;
  Step* step = begin_step(r.start.paragraph, r.end.paragraph, EditKind::Other, r);
  if (!step) [[unlikely]] return Status::OutOfMemory;
  const uint32_t before_count = paragraph_count();
  const uint32_t touched = r.end.paragraph - r.start.paragraph + 1;
  Status status = erase_inside(r);
  if (status == Status::Ok) status = insert_fragment(r.start, fragment, &after);
  step->count = touched + paragraph_count() - before_count;
  if (status == Status::Ok) {
    uint64_t now = 0;
    for (uint32_t i = 0; i < step->count; ++i) now += paragraphs_[step->first + i]->size();
    if (bytes_ - step->bytes + now > kMaxBytes || paragraph_count() > kMaxParagraphs) status = Status::TooLarge;
  }
  if (status != Status::Ok) [[unlikely]] {
    abandon_step(step);
    return status;
  }
  finish_step(step, step->count, Range{after, after});
  joinable_ = false;
  if (end) *end = after;
  return Status::Ok;
}

Status Document::copy_range(Range range, Document* out) const {
  const Range r = ordered(range);
  const Paragraph& head = paragraph(r.start.paragraph);
  Status status = out->reset(head.style_at(r.start.offset), head.style());
  for (uint32_t p = r.start.paragraph; status == Status::Ok && p <= r.end.paragraph; ++p) {
    const Paragraph& para = paragraph(p);
    const uint32_t from = p == r.start.paragraph ? r.start.offset : 0;
    const uint32_t to = p == r.end.paragraph ? r.end.offset : para.size();
    if (p != r.start.paragraph) status = out->append_paragraph(para.style_at(from), para.style());
    if (status != Status::Ok) [[unlikely]] break;
    Paragraph& copy = *out->paragraphs_[out->paragraphs_.count() - 1];
    if (!copy.insert_slice(0, para, from, to)) [[unlikely]] status = Status::OutOfMemory;
    out->bytes_ += to - from;
  }
  if (status != Status::Ok) [[unlikely]] (void)out->reset();
  return status;
}

Status Document::replace_all(StringView needle, StringView with, bool match_case, uint32_t* count, Position* end) {
  *count = 0;
  String clean(allocator_);
  if (!sanitize(with, &clean)) [[unlikely]] return Status::OutOfMemory;
  if (clean.view().contains('\n')) return Status::InvalidData;
  if (needle.empty()) return Status::Ok;
  // The first place `needle` stands in a paragraph's text at or after `from` (its size if nowhere).
  auto next_match = [&](StringView text, uint64_t from) -> uint64_t {
    if (needle.size() > text.size()) return text.size();
    for (uint64_t at = from; at <= text.size() - needle.size(); ++at)
      if (!is_continuation(text[at]) && matches_at(text, at, needle, match_case)) return at;
    return text.size();
  };
  // The paragraphs it stands in: the step covers from the first to the last of them.
  uint32_t first = UINT32_MAX, last = 0;
  for (uint32_t p = 0; p < paragraph_count(); ++p) {
    const StringView text = paragraph(p).text();
    if (next_match(text, 0) == text.size()) continue;
    first = first == UINT32_MAX ? p : first;
    last = p;
  }
  if (first == UINT32_MAX) return Status::Ok;
  const Position top{first, 0};
  Step* step = begin_step(first, last, EditKind::Other, Range{top, top});
  if (!step) [[unlikely]] return Status::OutOfMemory;
  Status status = Status::Ok;
  uint32_t replaced = 0;
  uint64_t bytes = bytes_;
  Position after = top;
  for (uint32_t p = first; p <= last && status == Status::Ok; ++p) {
    Paragraph& para = *paragraphs_[p];
    bool changed = false;
    for (uint64_t at = next_match(para.text(), 0); at < para.size(); at = next_match(para.text(), at)) {
      const uint32_t offset = static_cast<uint32_t>(at);
      const TextStyle style = para.style_at(offset);
      para.erase(offset, offset + static_cast<uint32_t>(needle.size()));
      bytes -= needle.size();
      if (clean.size() > kMaxParagraphBytes - para.size() || clean.size() > kMaxBytes - bytes) [[unlikely]] {
        status = Status::TooLarge;
        break;
      }
      if (!clean.empty() && !para.insert(offset, clean.view(), style)) [[unlikely]] {
        status = Status::OutOfMemory;
        break;
      }
      bytes += clean.size();
      at += clean.size();   // (what was put in is not searched: "a" for "aa" ends)
      after = Position{p, static_cast<uint32_t>(at)};
      changed = true;
      ++replaced;
    }
    if (changed) touch(para);
  }
  if (status != Status::Ok) [[unlikely]] {
    abandon_step(step);
    return status;
  }
  finish_step(step, step->count, Range{after, after});
  joinable_ = false;
  *count = replaced;
  if (end) *end = after;
  return Status::Ok;
}

Status Document::set_text_style(Range range, uint32_t mask, const TextStyle& style) {
  const Range r = ordered(range);
  if (r.empty() || (mask & text_mask::kAll) == 0) return Status::Ok;
  Step* step = begin_step(r.start.paragraph, r.end.paragraph, EditKind::Other, r);
  if (!step) [[unlikely]] return Status::OutOfMemory;
  for (uint32_t p = r.start.paragraph; p <= r.end.paragraph; ++p) {
    Paragraph& para = *paragraphs_[p];
    const uint32_t from = p == r.start.paragraph ? r.start.offset : 0;
    const uint32_t to = p == r.end.paragraph ? r.end.offset : para.size();
    if (!para.apply(from, to, mask, style)) [[unlikely]] {
      abandon_step(step);
      return Status::OutOfMemory;
    }
    touch(para);
  }
  finish_step(step, step->count, r);
  joinable_ = false;
  return Status::Ok;
}

Status Document::set_paragraph_style(Range range, uint32_t mask, const ParagraphStyle& style) {
  const Range r = ordered(range);
  if ((mask & paragraph_mask::kAll) == 0) return Status::Ok;
  Step* step = begin_step(r.start.paragraph, r.end.paragraph, EditKind::Other, r);
  if (!step) [[unlikely]] return Status::OutOfMemory;
  for (uint32_t p = r.start.paragraph; p <= r.end.paragraph; ++p) {
    Paragraph& para = *paragraphs_[p];
    merge_paragraph_style(&para.style_, mask, style);
    touch(para);
  }
  finish_step(step, step->count, r);
  joinable_ = false;
  return Status::Ok;
}

// --- Document: building ---------------------------------------------------------------------------------------------------------------

Status Document::reset(const TextStyle& style, const ParagraphStyle& paragraph) {
  forget_history();
  bytes_ = 0;
  state_ = saved_state_ = ++next_state_;
  UP first = make_paragraph(style, paragraph);
  if (!first && paragraphs_.count() != 0) [[unlikely]] {
    // No memory for a new paragraph: the first one there is emptied instead (which needs none), so that the document still has its one
    // paragraph - every reader resets the document when it fails, and memory having run out is the usual reason.
    while (paragraphs_.count() > 1) (void)paragraphs_.remove_at(paragraphs_.count() - 1);
    Paragraph& kept = *paragraphs_[0];
    kept.erase(0, kept.size());
    kept.runs_[0].style = style;
    kept.style_ = paragraph;
    touch(kept);
    return Status::OutOfMemory;
  }
  paragraphs_.clear();
  if (!first || !paragraphs_.push_back(static_cast<UP&&>(first))) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

Status Document::append_text(StringView text, const TextStyle& style) {
  String clean(allocator_);
  if (!sanitize(text, &clean)) [[unlikely]] return Status::OutOfMemory;
  Paragraph& last = *paragraphs_[paragraphs_.count() - 1];
  uint64_t from = 0;
  // (line breaks have no place here: what is between them is kept)
  for (;;) {
    const uint64_t next = clean.view().find('\n', from);
    const StringView piece = next == StringView::npos ? clean.view().substr(from) : clean.view().substr(from, next - from);
    if (piece.size() > kMaxParagraphBytes - last.size() || piece.size() > kMaxBytes - bytes_) [[unlikely]] return Status::TooLarge;
    if (!last.insert(last.size(), piece, style)) [[unlikely]] return Status::OutOfMemory;
    bytes_ += piece.size();
    if (next == StringView::npos) break;
    from = next + 1;
  }
  touch(last);
  return Status::Ok;
}

Status Document::append_paragraph(const TextStyle& style, const ParagraphStyle& paragraph) {
  if (paragraphs_.count() >= kMaxParagraphs) [[unlikely]] return Status::TooLarge;
  UP made = make_paragraph(style, paragraph);
  if (!made || !paragraphs_.push_back(static_cast<UP&&>(made))) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

void Document::set_last_paragraph_style(const ParagraphStyle& paragraph) {
  Paragraph& last = *paragraphs_[paragraphs_.count() - 1];
  merge_paragraph_style(&last.style_, paragraph_mask::kAll, paragraph);
  touch(last);
}

void Document::set_last_empty_style(const TextStyle& style) {
  Paragraph& last = *paragraphs_[paragraphs_.count() - 1];
  if (last.size() != 0) return;
  (void)last.apply(0, 0, text_mask::kAll, style);
  touch(last);
}

void Document::drop_empty_last_paragraph() {
  if (paragraphs_.count() > 1 && paragraphs_[paragraphs_.count() - 1]->size() == 0) (void)paragraphs_.remove_at(paragraphs_.count() - 1);
}

}  // namespace wordprocessor
