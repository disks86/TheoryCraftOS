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

// Boxes with content larger than they are (overflow: auto, scroll or hidden): how far each can scroll, and the box tree as it looks when they are scrolled.
// Layout puts everything where it is unscrolled; apply_scrolling() then moves what is inside the scrolled boxes, so the painter, the hit test and what scripts
// measure all see it in its place. A box out of the flow whose containing block is outside of a scrolled box stays where it is; a sticky one is held at
// the edge it asks for. What is fixed to the window keeps its place in the window, as if the page were at its top: the display list says so (kWindowTransform), so
// that the page need not be laid out again when it scrolls.
#pragma once
#include "Layout/Box.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Paint/DisplayList.hpp"

namespace browser {
class StyleSheet;
}

namespace paint {

struct FramePicture;   // (PaintBuilder.hpp)

using ScrollOffsets = Dictionary<uint32_t, ScrollOffset>;   // by the serial of the element

// One box that can scroll, in page pixels.
struct ScrollArea {
  uint32_t node = 0;
  layout::BoxId box = layout::kNoBox;
  IRect view;                          // its padding box: what its content scrolls in
  IRect visible;                       // the part of it that the boxes around it let show
  int32_t x = 0, y = 0;                // where it is
  int32_t max_x = 0, max_y = 0;        // how far it goes (0: no further than the start)
  int32_t min_x = 0;                   // ... and to the left (0 or less): a box whose content runs from right to left starts at its right end
  bool user_x = false, user_y = false; // the wheel, the keys and a scroll bar move it there (overflow: hidden only moves for scripts)
  bool has_bar_x() const { return user_x && max_x > min_x; }
  bool has_bar_y() const { return user_y && max_y > 0; }
  bool fixed = false;                  // it is in a box that is fixed to the window: `view` and `visible` are places in the window, not on the page
  // The scroll bars lie over the end of the box, `thickness` wide: the strip, and the part of it that shows where the box is.
  IRect track(bool vertical, int32_t thickness) const;
  IRect thumb(bool vertical, int32_t thickness) const;
  // Where the box is when the thumb starts at `at` (a page coordinate along the strip).
  int32_t offset_for_thumb(bool vertical, int32_t thickness, int32_t at) const;
  void zoom(uint32_t percent);
};
constexpr int32_t kScrollBarThickness = 10;

// How the page of the <iframe> with that serial scrolls: it is shown in `view`.
ScrollArea frame_scroll_area(uint32_t iframe, const IRect& view, const FramePicture& page);

// Finds the boxes of `tree` (laid out, in page order: one inside another comes after it) and moves their content by `offsets`, which are held to what there is
// (a box that is not there any more keeps its entry: it can come back). overflow on <html> and <body> belongs to the window, which scrolls the page: they are
// not areas. False if memory ran out.
// `window`: the part of the page it shows (none for a picture of the whole page): what the sticky boxes that are in no area are held in. `sticks` becomes true if
// there are any, whose place then depends on how far the page is scrolled.
// The root box gets as large as what is on the page, which is how far that scrolls. `sheet` works out the transforms: what a transform moves counts where it is
// drawn (none: where it is laid out).
[[nodiscard]] bool apply_scrolling(layout::BoxTree& tree, uint32_t html, uint32_t body, ScrollOffsets* offsets, List<ScrollArea>* areas, const IRect& window = IRect(), bool* sticks = nullptr,
                                   const browser::StyleSheet* sheet = nullptr);

// Changes `offsets` (before apply_scrolling) so that the box of `node` shows in every box it is inside of: at the top of each (`to_start`), or just far enough.
// False if memory ran out.
[[nodiscard]] bool scroll_into_view(const layout::BoxTree& tree, uint32_t node, bool to_start, ScrollOffsets* offsets, const browser::StyleSheet* sheet = nullptr);

}  // namespace paint
