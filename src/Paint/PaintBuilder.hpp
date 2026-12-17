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

// Turns a laid out box tree into a display list, in the order CSS 2.1 appendix E paints things. Every stacking context (the root, positioned boxes,
// boxes with opacity below 1) paints, in this order: its own background and border; the contexts with a negative z-index; the backgrounds and
// borders of its in-flow blocks, tree order; its floats, each as a unit; its inline content (text, inline boxes' backgrounds, inline-blocks and
// pictures as units); the positioned boxes with z-index 0 or auto in tree order; the contexts with a positive z-index. overflow other than
// visible clips what is inside a box to its padding box (rounded with border-radius); opacity below 1 draws a box and what is in it as one group.
//
// Beyond that: box-shadow (blurred, spread, inset) and text-shadow, transform (2D; 3D is flattened) and filter as groups of operations, clip-path
// basic shapes, conic / repeating gradients with colour hints, url() background layers (the painter asks the object painter), list-style-image,
// outlines with offsets and every border style. The filters, clips and masks of
// a drawing, and clip-path: path(), are IGroupEffects. Not painted: backdrop-filter, background-clip: text, background-attachment and the selection.
#pragma once
#include "Dom/Dom.hpp"
#include "Layout/Box.hpp"
#include "Layout/FontMeasurer.hpp"
#include "Paint/DisplayList.hpp"
#include "Paint/Scrolling.hpp"

namespace browser {
class ColorPanel;
class DatePicker;
}

namespace paint {

// The page of an <iframe>, drawn already.
struct FramePicture {
  const DisplayList* list = nullptr;
  ScrollOffset scroll;        // how far it is scrolled
  bool user_x = true, user_y = true;   // the wheel and a scroll bar scroll it, if it is larger than the frame
  uint32_t root = 0;          // the element that answers where no other is (its <html>)
};
class IFramePictures {
 public:
  // False if the element shows none.
  virtual bool frame_picture(uint32_t iframe, FramePicture* out) = 0;
  // The number the element `node` of that page has in the list being built.
  virtual uint32_t frame_node(uint32_t iframe, uint32_t node) = 0;

 protected:
  IFramePictures() = default;
  ~IFramePictures() = default;
};

// Makes the effects of the <filter>, <clipPath> and <mask> elements that the style of an element names, and of a mask of gradients. It draws in `drawn` (in page
// coordinates). Null: they change nothing, or are not there.
class IGroupEffects {
 public:
  virtual SharedPointer<const IGroupEffect> group_effect(uint32_t node, const browser::Style& style, const EffectBoxes& boxes, const IRect& drawn) = 0;

 protected:
  IGroupEffects() = default;
  ~IGroupEffects() = default;
};

constexpr int32_t kResizeHandle = 15;   // the handle in the corner of a box with `resize`: that wide and high, inside the border

struct PaintOptions {
  layout::FontMeasurer* measurer = nullptr;       // required: the fonts of the text
  const browser::StyleSheet* sheet = nullptr;     // gradients, shadows (without it only colours and borders are drawn)
  uint32_t focus = 0;                             // the node serial of the control that has the focus (0 none): a text field shows its caret
  uint32_t open_select = 0;                       // the node serial of the select whose list is open (0 none): it is drawn over the page
  browser::DatePicker* picker = nullptr;          // the calendar or clock that is open (DatePicker::open_for): drawn over the page, and told where that is
  browser::ColorPanel* colors = nullptr;          // the open panel of a colour field
  ScrollOffset window;                            // the part of the page the window shows: from here ...
  int32_t window_width = 0, window_height = 0;    // ... and this large (0: not known)
  bool caret_hidden = false;                      // the caret is in the hidden half of its blink: it is left out (nothing else moves)
  ArrayView<const ScrollArea> scroll_areas;       // the boxes that scroll (apply_scrolling): they get scroll bars
  const dom::Document* doc = nullptr;             // finds the links (their text is blue when the page does not say) and form controls
  IGroupEffects* effects = nullptr;               // filter: url(), clip-path: url() and mask: url(#...) (nullptr: they do nothing)
  IFramePictures* frames = nullptr;               // the pages of the <iframe>s (nullptr: they stay empty)
};

// Builds the list for `tree` (replacing what `out` had). The page's extent is that of the root box. False if memory ran out or no measurer was given.
bool build_display_list(const layout::BoxTree& tree, const PaintOptions& options, DisplayList* out);

// What the transform, translate, rotate and scale of a box whose border box is at (x, y) do to it and to what is in it, as it is drawn: the 3D parts are flattened.
// False if it has none (an inline box is not transformed).
[[nodiscard]] bool box_transform(const layout::Box& box, layout::LayoutUnit x, layout::LayoutUnit y, const browser::StyleSheet& sheet, Affine* out);

}  // namespace paint
