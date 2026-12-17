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

// The same for a place in what is typed that the caret is not at.
[[nodiscard]] bool place_of(const layout::BoxTree& tree, layout::BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, uint32_t caret, CaretPlace* out);

// The other way round: the place in what is typed (a date field: in what it shows, dom::date_shown) that is nearest to a point. False as above.
[[nodiscard]] bool caret_at(const layout::BoxTree& tree, layout::BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, layout::LayoutUnit x, layout::LayoutUnit y, uint32_t* at);

// Where the caret of a text area goes by lines as they are seen. `along` is how far along the line it keeps to when it goes up or down (negative: where it is now,
// which is put there), so that it comes back to its column after a short line. False as above.
enum class LineMove : uint8_t { Up, Down, Start, End };
[[nodiscard]] bool caret_by_line(const layout::BoxTree& tree, layout::BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, LineMove move, layout::LayoutUnit* along, uint32_t* at);

// Where the selected text is, piece by piece. False if memory ran out.
struct SelectedPlace {
  layout::LayoutUnit x, y, width, height;
};
[[nodiscard]] bool selected_places(const layout::BoxTree& tree, layout::BoxId control, const dom::Node* node, layout::FontMeasurer& measurer, List<SelectedPlace>* out);

// Changes `offsets` (before apply_scrolling) so that the caret of the control shows in it. False if memory ran out.
[[nodiscard]] bool scroll_to_caret(const layout::BoxTree& tree, const dom::Node* control, layout::FontMeasurer& measurer, ScrollOffsets* offsets);

}  // namespace paint
