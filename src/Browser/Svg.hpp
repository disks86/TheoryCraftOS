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

// SVG: an <svg> element (inline in a page, or a .svg file used as a picture) drawn onto a CanvasBitmap, which is how it is shown.
//
//   shapes      rect (also rounded), circle, ellipse, line, polyline, polygon, path (M L H V C S Q T A Z, absolute and relative), text and tspan, no image
//   structure   g, svg inside svg, defs and use, symbol (through use), title / desc / metadata / style / script are skipped
//   text        tspan with its own style; x, y, dx, dy and rotate (lists of them too), text-anchor, dominant-baseline, alignment-baseline, baseline-shift, letter-spacing,
//               word-spacing, textLength and lengthAdjust of the whole text, white space collapsed or kept (xml:space, white-space); textPath runs straight on
//   filters     the filter property: url(#id) of a <filter> with all its primitives, and the functions (SvgFilter.hpp)
//   painting    fill, stroke, stroke-width, -linecap, -linejoin, -miterlimit, -dasharray, -dashoffset, fill-rule, opacity, fill-opacity, stroke-opacity, color and
//               currentColor, opacity of groups as a whole, linearGradient and radialGradient (objectBoundingBox or userSpaceOnUse, stops from href too), display none, visibility hidden
//   geometry    transform (matrix, translate, scale, rotate, skewX, skewY), viewBox with preserveAspectRatio (meet; "none" stretches), x / y of nested svg
//   styling     presentation attributes, then style sheets (the page's, or those in the file) and the style attribute
// (The HTML reader lowercases the names of tags and attributes, so lineargradient, viewbox ... are what it finds.)
#pragma once
#include "Browser/Canvas.hpp"
#include "Browser/CanvasText.hpp"
#include "Browser/Css.hpp"
#include "Dom/Dom.hpp"
#include "Font/FontSet.hpp"
#include "Media/Image.hpp"

namespace browser {

// The size an <svg> asks for: its width and height attributes (pixels), else the shape of its viewBox at 300 wide, else 300 x 150.
void svg_natural_size(const dom::Node* svg, uint32_t* width, uint32_t* height, bool* shape_only = nullptr);
// Where the styles of the elements come from: the sheet that applies to them, and their computed styles (what var() and currentColor mean).
class ISvgStyles {
 public:
  virtual const StyleSheet& svg_sheet() = 0;
  virtual bool svg_style(const dom::Node* element, Style* out) = 0;

 protected:
  ISvgStyles() = default;
  ~ISvgStyles() = default;
};

// Draws the content of the <svg> onto `bitmap` (blank, any size): the viewBox is fitted into the bitmap. False if memory ran out.
// `fonts`: for its text (null: the screen font); it hears which glyphs are drawn.
bool draw_svg(const dom::Node* svg, CanvasBitmap* bitmap, ISvgStyles* styles = nullptr, ICanvasFonts* fonts = nullptr);
// Does this file look like an SVG (an <svg> element within its first bytes)?
bool looks_like_svg(StringView text);
// Reads an SVG file and draws it as a picture of its natural size (at most 2048 x 2048). False if it is not one.
bool rasterize_svg(allocators::IAllocator& allocator, StringView text, media::Image* out, font::FontSet* fonts = nullptr);

}  // namespace browser
