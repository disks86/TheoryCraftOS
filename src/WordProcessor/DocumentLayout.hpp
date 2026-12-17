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

// Sets a document on pages: breaks its paragraphs into lines, aligns them, and stacks the lines on pages. The word processor's view draws
// from it and asks it where the caret is and what is under the pointer; printing draws the same pages. It knows nothing of fonts: an
// ITextMeasurer says how wide characters are (WordProcessor/FontMeasurer.hpp for the system's fonts; tests use a fixed-pitch one).
//
// Lengths are pixels at 96 to the inch times the zoom. Horizontal ones are 26.6 fixed point (1/64 pixel), as the fonts measure; vertical
// ones are whole pixels. A paragraph's lines are kept until the paragraph changes (Paragraph::revision), so typing sets one paragraph
// again and only restacks the rest.
#pragma once
#include "ObjectContainer/List.hpp"
#include "Utility/UniquePointer.hpp"
#include "WordProcessor/Document.hpp"

namespace wordprocessor {

// The sheet, in twips. US Letter with one-inch margins.
struct PageSetup {
  uint32_t width = 12240, height = 15840;
  uint32_t margin_left = 1440, margin_right = 1440, margin_top = 1440, margin_bottom = 1440;
  constexpr bool operator==(const PageSetup&) const = default;
};

struct FontMetrics {
  int32_t ascent = 0, descent = 0, line_gap = 0;   // 26.6 pixels
};

class ITextMeasurer {
 public:
  virtual FontMetrics metrics(const TextStyle& style, uint32_t zoom_percent) = 0;
  // Writes to advances[i] how far the pen moves for the character that starts at byte i of `text` (26.6 pixels), and 0 for the other
  // bytes. `advances` is as long as the text. False if it could not be measured (out of memory).
  [[nodiscard]] virtual bool measure(const TextStyle& style, uint32_t zoom_percent, StringView text, ArrayView<int32_t> advances) = 0;

 protected:
  constexpr ITextMeasurer() = default;
  ~ITextMeasurer() = default;
};

// One line of a paragraph.
struct Line {
  uint32_t start = 0, end = 0;   // bytes of the paragraph's text (a soft line break at the end is inside)
  int32_t x = 0;                 // 26.6: where its text starts, from the left edge of the page's text area
  int32_t width = 0;             // 26.6: of its text without the blanks at its end
  int32_t space_extra = 0;       // 26.6: added to each blank (a justified line)
  int32_t height = 0;            // pixels: the line's box
  int32_t baseline = 0;          // pixels: from the top of the box
};

// A line where it stands.
struct PlacedLine {
  uint32_t paragraph = 0, line = 0;
  uint32_t page = 0;
  int32_t y = 0;                 // pixels: the top of its box, from the top of the page's text area
};

class DocumentLayout {
 public:
  static constexpr uint32_t kMinZoom = 25, kMaxZoom = 400;
  static constexpr uint32_t kListIndent = 360;   // twips: how far a list's text stands from its bullet
  static constexpr uint32_t kTabStop = 720;      // twips

  explicit DocumentLayout(allocators::IAllocator& allocator)
      : allocator_(allocator), layouts_(allocator), first_line_(allocator), numbers_(allocator), placed_(allocator), page_first_(allocator) {}

  // Changing either sets everything again at the next update().
  void set_page(const PageSetup& page);
  const PageSetup& page() const { return page_; }
  void set_zoom(uint32_t percent);
  uint32_t zoom() const { return zoom_; }

  // Another document was read into the one this layout is of: nothing of the old one is kept.
  void forget() { stale_ = true; }

  // Brings the layout up to date with the document. False if memory ran out (the layout is then empty: update again).
  [[nodiscard]] bool update(const Document& document, ITextMeasurer& measurer);

  // --- Geometry, in pixels
  int32_t to_pixels(uint32_t twips) const { return static_cast<int32_t>(uint64_t{twips} * zoom_ / 1500); }
  int32_t page_width() const { return to_pixels(page_.width); }
  int32_t page_height() const { return to_pixels(page_.height); }
  int32_t content_left() const { return to_pixels(page_.margin_left); }
  int32_t content_top() const { return to_pixels(page_.margin_top); }
  int32_t content_width() const;
  int32_t content_height() const;

  uint32_t page_count() const { return static_cast<uint32_t>(page_first_.count()); }
  uint32_t line_count() const { return static_cast<uint32_t>(placed_.count()); }
  const PlacedLine& placed(uint32_t index) const { return placed_[index]; }
  const Line& line(const PlacedLine& placed) const { return layouts_[placed.paragraph]->lines[placed.line]; }
  // The lines of a page are [first_line_of_page(page), first_line_of_page(page + 1)).
  uint32_t first_line_of_page(uint32_t page) const { return page < page_first_.count() ? page_first_[page] : line_count(); }
  // The placed line a position is on.
  uint32_t line_of(Position position) const;
  // 26.6, from the left edge of the text area: where the character at `offset` of the line's paragraph starts (its right edge, if it runs
  // from right to left).
  int32_t x_of(const PlacedLine& placed, uint32_t offset) const;
  // Whether the paragraph holds text that runs from right to left: its characters are then not in the order of their bytes, and the
  // functions below say where each one is.
  bool is_bidirectional(uint32_t paragraph) const { return layouts_[paragraph]->levels.count() != 0; }
  // Whether the paragraph itself reads from right to left (it starts at the right edge).
  bool is_right_to_left(uint32_t paragraph) const { return layouts_[paragraph]->base_level != 0; }
  // In a bidirectional paragraph. Whether the character at `offset` runs right to left, and (26.6, from the left edge of the text area)
  // where the pen stands to draw it: the left edge of its box, or the middle of its place on the letter for a Hebrew mark.
  bool runs_right_to_left(const PlacedLine& placed, uint32_t offset) const { return (layouts_[placed.paragraph]->levels[offset] & 1) != 0; }
  int32_t visual_x_of(const PlacedLine& placed, uint32_t offset) const { return layouts_[placed.paragraph]->lefts[offset]; }
  // 26.6: how far the pen moves for the character that starts at `offset` (0 for the other bytes of a character).
  int32_t advance_of(const PlacedLine& placed, uint32_t offset) const {
    const ParagraphLayout& layout = *layouts_[placed.paragraph];
    return layout.advances[offset] + ((layout.kinds[offset] & ParagraphLayout::kBlank) ? layout.lines[placed.line].space_extra : 0);
  }
  // The lines of a paragraph are [first_line_of(paragraph), first_line_of(paragraph) + line_count_of(paragraph)).
  uint32_t first_line_of(uint32_t paragraph) const { return paragraph < first_line_.count() ? first_line_[paragraph] : line_count(); }
  uint32_t line_count_of(uint32_t paragraph) const { return paragraph < layouts_.count() ? static_cast<uint32_t>(layouts_[paragraph]->lines.count()) : 0; }
  // The position on a line nearest to x (26.6, from the left edge of the text area).
  Position position_on_line(uint32_t line_index, int32_t x) const;

  // Where the caret stands, in pixels from the page's top left corner.
  struct Caret {
    uint32_t page = 0;
    int32_t x = 0, y = 0, height = 0;
  };
  Caret caret(Position position) const;
  // The position under a point of a page (pixels from its top left corner; points outside the text go to the nearest line).
  Position hit(uint32_t page, int32_t x, int32_t y) const;

  // The number a numbered paragraph shows (0: it is not numbered).
  uint32_t number_of(uint32_t paragraph) const { return paragraph < numbers_.count() ? numbers_[paragraph] : 0; }

 private:
  struct ParagraphLayout {
    static constexpr uint8_t kContinuation = 1 << 0, kBlank = 1 << 1, kBreak = 1 << 2;
    explicit ParagraphLayout(allocators::IAllocator& allocator) : advances(allocator), kinds(allocator), lines(allocator), levels(allocator), lefts(allocator) {}
    List<int32_t> advances;   // per byte of the text: see ITextMeasurer::measure
    List<uint8_t> kinds;      // per byte: not the first of its character, a blank (stretched on a justified line), a soft line break
    List<Line> lines;
    // Only for a paragraph with right-to-left text (empty otherwise), per byte: its direction (WordProcessor/Bidi.hpp) and visual_x_of().
    List<uint8_t> levels;
    List<int32_t> lefts;
    uint8_t base_level = 0;
    uint32_t revision = 0;
  };

  int32_t to_fixed(int64_t twips) const { return static_cast<int32_t>(twips * 64 * zoom_ / 1500); }
  UniquePointer<ParagraphLayout> set_paragraph(const Paragraph& paragraph, ITextMeasurer& measurer) const;
  [[nodiscard]] bool place_visually(const Paragraph& paragraph, const Line& line, ParagraphLayout* layout) const;
  [[nodiscard]] bool stack(const Document& document);
  void clear();

  allocators::IAllocator& allocator_;
  PageSetup page_;
  uint32_t zoom_ = 100;
  bool stale_ = true;   // the page or the zoom changed: no paragraph's lines can be kept
  List<UniquePointer<ParagraphLayout>> layouts_;   // one per paragraph
  List<uint32_t> first_line_;                      // per paragraph: its first line in placed_
  List<uint32_t> numbers_;                         // per paragraph
  List<PlacedLine> placed_;
  List<uint32_t> page_first_;                      // per page: its first line in placed_
};

}  // namespace wordprocessor
