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
// The text of a page that is shown as a picture, for selecting in it and finding words: the runs of text of its display list in the order they are drawn,
// with the line ends, spaces and tabs between them that the reader sees. Places in it are byte offsets in text(); areas() and position_at() go from a
// place to where it is on the page and back.
#pragma once
#include "Font/FontSet.hpp"
#include "ObjectContainer/List.hpp"
#include "Paint/DisplayList.hpp"
#include "Utility/String.hpp"

namespace gui {

struct TextRange {
  uint32_t from = 0, to = 0;
  bool empty() const { return from >= to; }
  bool operator==(const TextRange& o) const { return from == o.from && to == o.to; }
};

class PageText {
 public:
  static constexpr uint64_t kMaxMatches = 5000;

  explicit PageText(allocators::IAllocator& allocator) : text_(allocator), runs_(allocator), folded_(allocator), places_(allocator), shaped_(allocator) {}
  PageText(const PageText&) = delete;
  PageText& operator=(const PageText&) = delete;

  void clear();
  // Reads `list` (what is clipped away or only a shadow is left out). False if memory ran out: there is no text then.
  [[nodiscard]] bool build(const paint::DisplayList& list);
  // The page is scrolled to `to`: the text that is fixed to the window is there now.
  void set_window(paint::ScrollOffset to);
  StringView text() const { return text_.view(); }
  uint32_t size() const { return static_cast<uint32_t>(text_.size()); }

  // Every place of `words`, whatever the case, the accents and the white space between them; at most kMaxMatches. False if memory ran out.
  [[nodiscard]] bool find(StringView words, List<TextRange>* out);

  // Calls fn(const paint::IRect&) with the parts of the page the range covers that are between the rows `top` and `bottom`, one for each run of text.
  template <class Fn>
  void areas(const paint::DisplayList& list, font::FontSet& fonts, TextRange range, int32_t top, int32_t bottom, Fn&& fn) {
    for (uint64_t i = run_at(range.from); i < runs_.count() && runs_[i].from < range.to; ++i) {
      const Run& r = runs_[i];
      const uint32_t from = range.from > r.from ? range.from - r.from : 0, to = range.to - r.from < r.length ? range.to - r.from : r.length;
      if (from >= to || r.area.bottom() <= top || r.area.y >= bottom) continue;
      paint::IRect part = r.area;
      const bool rtl = right_to_left(list, r);   // (it begins at its right edge)
      const int32_t first = from ? offset_in(list, fonts, r, from) : rtl ? r.area.width : 0, last = to < r.length ? offset_in(list, fonts, r, to) : rtl ? 0 : r.area.width;
      part.x += first < last ? first : last;
      part.width = first < last ? last - first : first - last;
      if (!part.empty()) fn(static_cast<const paint::IRect&>(part));
    }
  }
  // Where the range begins: false if it has no text.
  bool area_of(const paint::DisplayList& list, font::FontSet& fonts, TextRange range, paint::IRect* out);
  // The place nearest to a point of the page. False if there is no text.
  bool position_at(const paint::DisplayList& list, font::FontSet& fonts, int32_t x, int32_t y, uint32_t* position);
  // The word at a place, with the space behind it.
  TextRange word_at(uint32_t position) const;
  // Does the text at a place run from right to left? (What is further on in it is then to the left.)
  bool runs_left(const paint::DisplayList& list, uint32_t position) const;
  // The place a character (or a word) further or back.
  uint32_t step(uint32_t position, bool forward, bool word) const;

 private:
  struct Run {
    uint32_t op = 0, from = 0, length = 0;      // the operation, and where its characters are in the text
    paint::IRect area;                          // on the page
    bool fixed = false;                         // it is fixed to the window
  };
  static bool right_to_left(const paint::DisplayList& list, const Run& run) { return list.op(run.op).order == font::TextOrder::RightToLeft; }
  uint64_t run_at(uint32_t position) const;      // the first run that ends behind it
  [[nodiscard]] bool shape(const paint::DisplayList& list, font::FontSet& fonts, const paint::Op& op);
  int32_t offset_in(const paint::DisplayList& list, font::FontSet& fonts, const Run& run, uint32_t bytes);      // pixels from the left of its area
  [[nodiscard]] bool fold();

  String text_;
  List<Run> runs_;
  // For finding: the characters in small letters without accents, and where each one is in the text. Made when something is looked for.
  List<uint32_t> folded_, places_;
  bool is_folded_ = false;
  bool any_fixed_ = false;
  paint::ScrollOffset window_;
  font::GlyphRun shaped_;
};

}  // namespace gui
