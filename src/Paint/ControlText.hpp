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

#pragma once

// Where the caret of a text field or text area is, from the laid-out boxes: the painter draws it there, and the page scrolls the field so that it shows.

#include "Dom/Dom.hpp"
#include "Layout/Box.hpp"
#include "Layout/FontMeasurer.hpp"
#include "Paint/Scrolling.hpp"

namespace paint {

struct CaretPlace {
  layout::LayoutUnit x, y, height;   // of its left top corner, relative to the border box of the control
};

// False for a box that is no text control, or has no text boxes; or if memory ran out.
[[nodiscard]] bool caret_place(const layout::BoxTree& tree, layout::BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, CaretPlace* out);

// Changes `offsets` (before apply_scrolling) so that the caret of the control shows in it. False if memory ran out.
[[nodiscard]] bool scroll_to_caret(const layout::BoxTree& tree, const dom::Node* control, layout::FontMeasurer& measurer, ScrollOffsets* offsets);

}  // namespace paint
