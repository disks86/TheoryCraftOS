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

// What the renderer, the layout and the page view need to know about the pictures, videos and canvases of a page (PageObjects, in Objects.hpp, is what
// answers).
#pragma once
#include "Dom/Dom.hpp"
#include "Graphics/Graphics2D/IRenderer2D.hpp"
#include "ObjectContainer/List.hpp"

namespace browser {

using graphics::Rect2D;

enum class ObjectKind : uint8_t { None = 0, Image = 1, Video = 2, Canvas = 3, Audio = 4, Svg = 5 };   // (an Audio is the control bar of an <audio controls>)

struct ObjectInfo {
  ObjectKind kind = ObjectKind::None;
  uint32_t width = 0, height = 0;   // the natural size in pixels
  bool ready = false;               // the picture is there (an image that is not shows its alternative text)
  bool pending = false;             // a picture with loading="lazy" that is not loaded yet: an empty box, not its alternative text
  bool shape_only = false;          // the size above is a guess that keeps the shape: the object is as wide as its container when the page gives no width (an svg with only a viewBox)
};

// A <foreignObject> in a drawing: a piece of the page inside of it. It is laid out in a box of its own (width by height, in the units of the drawing there), and
// `matrix` (a b c d e f) takes the places in that box to those on the drawing at its natural size.
struct DrawingPart {
  uint32_t element = 0;             // its serial
  double matrix[6] = {1, 0, 0, 1, 0, 0};
  double width = 0, height = 0;
  double opacity = 1;               // of the groups around it in the drawing
  bool clips = true;                // what goes past its edges is cut off ...
  bool drawing_clips = true;        // ... and what goes past those of the drawing
};

// Where an element of a drawing is (SvgDrawer::locate). The matrices (a b c d e f) are to the drawing at its natural size.
struct SvgPlace {
  uint32_t drawing = 0;             // the <svg> on the page it is in (PageObjects::place_in_svg)
  uint32_t width = 0, height = 0;   // ... and its natural size
  double matrix[6] = {1, 0, 0, 1, 0, 0};     // from the user space of the element
  double viewport[6] = {1, 0, 0, 1, 0, 0};   // from the outside of the nearest viewport around it
  bool has_box = false;             // its shapes take up (x, y, box_width, box_height) in its user space, strokes and markers not counted
  double x = 0, y = 0, box_width = 0, box_height = 0;
};

// What the renderer asks about an element that may be an object.
class IObjectSource {
 public:
  virtual bool object_info(const dom::Node* element, ObjectInfo* out) = 0;
  // The pieces of the page in a drawing (<svg>), in their order. False if memory ran out.
  [[nodiscard]] virtual bool drawing_parts(const dom::Node* svg, List<DrawingPart>* out) { (void)svg; (void)out; return true; }

 protected:
  IObjectSource() = default;
  ~IObjectSource() = default;
};

// What the page view asks for when a run is an object.
class IObjectPainter {
 public:
  // (A `node` says which frame of the page it is in: dom::frame_tag_of, 0 none.)
  // Draws the object of the element with this serial into the rectangle (absolute coordinates) on `r`; nothing outside `clip` may change, and the painter must leave `r`'s
  // clip (set_clip and the pushed entries) as it found it: `clip` is only the part to draw, not a clip to install.
  virtual void paint_object(graphics::IRenderer2D& r, uint32_t node, ObjectKind kind, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) = 0;

  // CSS url() pictures: background-image layers and list-style-image markers. `url` is the address as the style wrote it (unquoted, not resolved: the page
  // resolves it against its base address); of `node` only dom::frame_tag_of counts, which says whose style. The defaults draw nothing.
  // The natural size of the picture in pixels; false if it is not (yet) available, in which case the layer is not drawn.
  virtual bool background_image_size(uint32_t node, StringView url, int32_t* width, int32_t* height) { (void)node; (void)url; (void)width; (void)height; return false; }
  // Draws the picture stretched over the rectangle (x, y, w, h) (one tile of the layer); nothing outside `clip` may change (push it with push_clip_rect and pop it).
  virtual void paint_background_image(graphics::IRenderer2D& r, uint32_t node, StringView url, int32_t x, int32_t y, uint32_t w, uint32_t h, const Rect2D& clip) {
    (void)r; (void)node; (void)url; (void)x; (void)y; (void)w; (void)h; (void)clip;
  }

 protected:
  IObjectPainter() = default;
  ~IObjectPainter() = default;
};

}  // namespace browser
