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
#include "Gui/Controls/PageText.hpp"
#include "Font/Shaper.hpp"
#include "Script/UnicodeText.hpp"

namespace gui {

namespace {

namespace ut = script::unicode_text;
using paint::IRect;
using paint::Op;
using paint::OpKind;

constexpr uint32_t kMaxNesting = 64;

// The box around a rectangle that went through a matrix. False if it is nowhere that could be shown.
bool transformed(const paint::Affine& m, const IRect& r, IRect* out) {
  const double xs[4] = {m.x_of(r.x, r.y), m.x_of(r.right(), r.y), m.x_of(r.x, r.bottom()), m.x_of(r.right(), r.bottom())};
  const double ys[4] = {m.y_of(r.x, r.y), m.y_of(r.right(), r.y), m.y_of(r.x, r.bottom()), m.y_of(r.right(), r.bottom())};
  double left = xs[0], right = xs[0], top = ys[0], bottom = ys[0];
  for (uint32_t i = 1; i < 4; ++i) {
    left = xs[i] < left ? xs[i] : left, right = xs[i] > right ? xs[i] : right;
    top = ys[i] < top ? ys[i] : top, bottom = ys[i] > bottom ? ys[i] : bottom;
  }
  if (!(left > -1e8 && top > -1e8 && right < 1e8 && bottom < 1e8)) return false;
  out->x = static_cast<int32_t>(left), out->y = static_cast<int32_t>(top);
  out->width = static_cast<int32_t>(right - left), out->height = static_cast<int32_t>(bottom - top);
  return true;
}

constexpr bool is_space(uint32_t c) { return c == ' ' || (c >= '\t' && c <= '\r') || c == 0xA0 || (c >= 0x2000 && c <= 0x200A) || c == 0x202F || c == 0x3000; }
constexpr bool is_invisible(uint32_t c) { return c == 0xAD || (c >= 0x200B && c <= 0x200F) || (c >= 0x202A && c <= 0x202E) || (c >= 0x2060 && c <= 0x206F) || c == 0xFEFF; }
constexpr bool in_word(uint32_t c) {
  if (c < 0x80) return c - '0' < 10 || (c | 0x20) - 'a' < 26 || c == '_';
  return !is_space(c) && c >= 0xAA && c != 0xAB && c != 0xBB && c != 0xB7 && c != 0xBF && c != 0x60C && c != 0x61B && c != 0x61F && c != 0x6D4 && !(c >= 0x2010 && c <= 0x206F) && !(c >= 0x3001 && c <= 0x3020);
}

uint32_t lower(uint32_t c) {
  if (c < 0x80) return c - 'A' < 26 ? c + 32 : c;
  const uint32_t* row = ut::find_row(ut::t::kLower, ut::t::kLowerCount, c);
  return row ? row[1] : c;
}

// Calls fn(character) with what `c` is looked for as: small, apart from its accents (none for an accent or a character that is not seen).
template <class Fn>
[[nodiscard]] bool fold_character(uint32_t c, List<uint32_t>* parts, Fn&& fn) {
  if (c < 0x80) return fn(lower(c));
  if (is_invisible(c)) return true;
  parts->clear();
  if (!ut::decompose_into(c, /*compatibility=*/true, parts)) [[unlikely]] return false;
  for (const uint32_t p : *parts)
    if (ut::combining_class(p) == 0 && !fn(p == 0x2019 || p == 0x2018 ? uint32_t{'\''} : lower(p))) [[unlikely]] return false;
  return true;
}

}  // namespace

void PageText::clear() {
  text_.clear();
  runs_.clear();
  folded_.clear();
  places_.clear();
  is_folded_ = any_fixed_ = false;
  window_y_ = 0;
}

void PageText::set_window(int32_t y) {
  const int32_t by = y - window_y_;
  window_y_ = y;
  if (!any_fixed_ || by == 0) return;
  for (Run& r : runs_) r.area.y += r.fixed ? by : 0;
}

bool PageText::build(const paint::DisplayList& list) {
  clear();
  // The transforms and clips around what is being read: page coordinates.
  struct Around {
    paint::Affine matrix;
    IRect clip;
    bool moved = false, clipped = false, fixed = false;
  };
  Around stack[kMaxNesting];
  uint32_t depth = 0, skipped = 0;      // (skipped: levels below the deepest one that is kept)
  const Run* last = nullptr;
  int32_t last_baseline = 0;
  for (uint64_t i = 0; i < list.count(); ++i) {
    const Op& op = list.op(i);
    switch (op.kind) {
      case OpKind::PushClip: case OpKind::PushClipPath: case OpKind::PushMask: case OpKind::PushLayer: case OpKind::PushTransform: case OpKind::PushFilter: {
        if (depth + 1 >= kMaxNesting) {
          ++skipped;
          continue;
        }
        Around next = stack[depth];
        if (op.kind == OpKind::PushTransform) {
          next.matrix = next.matrix * list.transform(op.data, 0);
          next.moved = true;
          next.fixed = next.fixed || op.data == paint::kWindowTransform;
        } else if (op.kind == OpKind::PushClip) {
          IRect area = op.rect;
          if (next.moved && !transformed(next.matrix, op.rect, &area)) area = IRect();
          next.clip = next.clipped ? next.clip.intersection(area) : area;
          next.clipped = true;
        }
        stack[++depth] = next;
        continue;
      }
      case OpKind::PopClip: case OpKind::PopLayer: case OpKind::PopTransform: case OpKind::PopFilter:
        if (skipped) --skipped;
        else depth -= depth > 0;
        continue;
      case OpKind::Text: break;
      default: continue;
    }
    if (op.node == 0 || op.blur > 0 || skipped) continue;      // (a shadow, a list marker)
    Run r;
    r.op = static_cast<uint32_t>(i);
    r.area = op.rect;
    const Around& around = stack[depth];
    if (around.moved && !transformed(around.matrix, op.rect, &r.area)) continue;
    if (around.clipped && !around.clip.intersects(r.area)) continue;
    const StringView words = list.text(op);
    if (text_.size() + words.size() >= UINT32_MAX / 2) break;
    if (last) {
      const bool same_row = op.baseline - last_baseline < 3 && last_baseline - op.baseline < 3 && (r.area.x >= last->area.right() || r.area.right() <= last->area.x);
      StringView between = "\n";
      if (op.joint == paint::TextJoint::Same) between = StringView();
      else if (op.joint == paint::TextJoint::Space) between = text_.view().ends_with(" ") || words.starts_with(" ") ? StringView() : StringView(" ");
      else if (same_row) between = "\t";      // (the next cell of a table)
      if (!text_.append(between)) [[unlikely]] return clear(), false;
    }
    r.fixed = around.fixed;
    any_fixed_ = any_fixed_ || r.fixed;
    r.from = size();
    r.length = static_cast<uint32_t>(words.size());
    if (!text_.append(words) || !runs_.push_back(r)) [[unlikely]] return clear(), false;
    last = &runs_[runs_.count() - 1];
    last_baseline = op.baseline;
  }
  return true;
}

// ---- finding --------------------------------------------------------------------------------------------------------------------

bool PageText::fold() {
  if (is_folded_) return true;
  List<uint32_t> parts(text_.allocator());
  bool spaced = true;      // (a row of white space is one space)
  for (uint64_t at = 0; at < text_.size();) {
    const uint32_t place = static_cast<uint32_t>(at), c = font::decode_utf8(text_.view(), &at);
    const bool space = is_space(c);
    const auto add = [&](uint32_t f) { return folded_.push_back(f) && places_.push_back(place); };
    if (space ? !spaced && !add(' ') : !fold_character(c, &parts, add)) [[unlikely]] {
      folded_.clear();
      places_.clear();
      return false;
    }
    spaced = space || (spaced && is_invisible(c));
  }
  is_folded_ = true;
  return true;
}

bool PageText::find(StringView words, List<TextRange>* out) {
  out->clear();
  List<uint32_t> wanted(text_.allocator()), parts(text_.allocator());
  bool spaced = true;
  for (uint64_t at = 0; at < words.size();) {
    const uint32_t c = font::decode_utf8(words, &at);
    const bool space = is_space(c);
    const auto add = [&](uint32_t f) { return wanted.push_back(f); };
    if (space ? !spaced && !add(' ') : !fold_character(c, &parts, add)) [[unlikely]] return false;
    spaced = space;
  }
  if (wanted.empty()) return true;
  if (!fold()) [[unlikely]] return false;
  const uint64_t n = wanted.count(), all = folded_.count();
  if (n > all) return true;
  const ArrayView<const uint32_t> page = folded_.view(), looked_for = wanted.view();
  for (uint64_t i = 0; i <= all - n && out->count() < kMaxMatches;) {
    uint64_t same = 0;
    while (same < n && page[i + same] == looked_for[same]) ++same;
    if (same < n) {
      ++i;
      continue;
    }
    // (to the end of the last character, with the accents that stand behind it)
    const TextRange range{places_[i], i + n < all ? places_[i + n] : size()};
    if (!out->push_back(range)) [[unlikely]] return false;
    i += n;
  }
  return true;
}

// ---- places ---------------------------------------------------------------------------------------------------------------------

uint64_t PageText::run_at(uint32_t position) const {
  uint64_t low = 0, high = runs_.count();
  while (low < high) {
    const uint64_t middle = low + (high - low) / 2;
    if (runs_[middle].from + runs_[middle].length <= position) low = middle + 1;
    else high = middle;
  }
  return low;
}

bool PageText::shape(const paint::DisplayList& list, font::FontSet& fonts, const Op& op) {
  font::FontQuery q;
  if (op.font < list.font_count()) {
    const paint::FontSpec& spec = list.font_spec(op.font);
    q.families = spec.families.view();
    q.weight = spec.weight;
    q.style = spec.style;
    q.stretch = spec.stretch;
    q.size = spec.size;
    q.default_generic = spec.default_generic;
  }
  return fonts.shape(fonts.match(q), list.text(op), op.shape_options(), &shaped_) && shaped_.width > 0;
}

int32_t PageText::offset_in(const paint::DisplayList& list, font::FontSet& fonts, const Run& run, uint32_t bytes) {
  if (!shape(list, fonts, list.op(run.op))) return 0;
  const int64_t x = font::caret_position(shaped_, bytes);
  return static_cast<int32_t>(x * run.area.width / shaped_.width);      // (the area may be larger or smaller than the run: it can be under a transform)
}

bool PageText::area_of(const paint::DisplayList& list, font::FontSet& fonts, TextRange range, IRect* out) {
  bool any = false;
  areas(list, fonts, range, INT32_MIN, INT32_MAX, [&](const IRect& area) {
    if (!any) *out = area;
    any = true;
  });
  return any;
}

bool PageText::position_at(const paint::DisplayList& list, font::FontSet& fonts, int32_t x, int32_t y, uint32_t* position) {
  const Run* best = nullptr;
  int64_t best_row = 0, best_column = 0;
  for (const Run& r : runs_) {
    const int64_t row = y < r.area.y ? int64_t{r.area.y} - y : y >= r.area.bottom() ? int64_t{y} - r.area.bottom() + 1 : 0;
    const int64_t column = x < r.area.x ? int64_t{r.area.x} - x : x >= r.area.right() ? int64_t{x} - r.area.right() + 1 : 0;
    if (best && (row > best_row || (row == best_row && column >= best_column))) continue;
    best = &r, best_row = row, best_column = column;
  }
  if (!best) return false;
  const bool behind = right_to_left(list, *best) ? x <= best->area.x : x >= best->area.right();
  *position = best->from + (behind ? best->length : 0);
  if (x <= best->area.x || x >= best->area.right() || !shape(list, fonts, list.op(best->op))) return true;
  const int64_t wanted = int64_t{x - best->area.x} * shaped_.width / best->area.width;
  *position = best->from + static_cast<uint32_t>(font::offset_at(shaped_, static_cast<font::Fixed>(wanted), best->length));
  return true;
}

bool PageText::runs_left(const paint::DisplayList& list, uint32_t position) const {
  const uint64_t at = run_at(position);
  return at < runs_.count() ? runs_[at].from <= position && right_to_left(list, runs_[at]) : runs_.count() > 0 && right_to_left(list, runs_[runs_.count() - 1]);
}

uint32_t PageText::step(uint32_t position, bool forward, bool word) const {
  const StringView text = text_.view();
  uint64_t at = position < text.size() ? position : text.size();
  const auto continues = [&](uint64_t i) { return i < text.size() && (static_cast<uint8_t>(text[i]) & 0xC0) == 0x80; };
  const auto next = [&] { for (++at; continues(at); ++at) {} };
  const auto back = [&] { for (--at; at > 0 && continues(at); --at) {} };
  const auto word_here = [&](uint64_t i) { return in_word(font::decode_utf8(text, &i)); };
  if (forward) {
    if (at < text.size()) next();
    if (word) {      // to the beginning of the next word
      while (at < text.size() && word_here(at)) next();
      while (at < text.size() && !word_here(at)) next();
    }
  } else if (at > 0) {
    back();
    if (word) {
      while (at > 0 && !word_here(at)) back();
      while (at > 0) {
        const uint64_t here = at;
        back();
        if (word_here(at)) continue;
        at = here;
        break;
      }
    }
  }
  return static_cast<uint32_t>(at);
}

TextRange PageText::word_at(uint32_t position) const {
  const StringView text = text_.view();
  if (text.empty()) return {};
  const auto kind = [&](uint64_t i) {
    const uint32_t c = font::decode_utf8(text, &i);
    return in_word(c) ? 2 : is_space(c) ? 1 : 0;
  };
  uint32_t from = position < size() ? position : step(size(), false, false);
  const int wanted = kind(from);
  uint32_t to = step(from, true, false);
  if (wanted == 0) return {from, to};      // (a sign of its own)
  for (uint32_t before; from > 0 && kind(before = step(from, false, false)) == wanted;) from = before;
  while (to < size() && kind(to) == wanted) to = step(to, true, false);
  while (wanted == 2 && to < size() && text[to] == ' ') ++to;
  return {from, to};
}

}  // namespace gui
