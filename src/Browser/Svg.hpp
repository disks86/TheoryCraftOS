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
//   shapes      rect (also rounded), circle, ellipse, line, polyline, polygon, path (M L H V C S Q T A Z, absolute and relative), text, tspan and textPath, image
//   structure   g, svg inside svg and symbol (with a viewport of their own), defs and use, title / desc / metadata / style / script are skipped
//   text        tspan with its own style; x, y, dx, dy and rotate (lists of them too), text-anchor, dominant-baseline, alignment-baseline, baseline-shift, letter-spacing,
//               word-spacing, textLength and lengthAdjust of the whole text, white space collapsed or kept (xml:space, white-space); textPath with startOffset and side
//   filters     the filter property: url(#id) of a <filter> with all its primitives, and the functions (SvgFilter.hpp)
//   references  clip-path (url() and the basic shapes), mask (luminance and alpha; the layers of CSS masks: gradients and pictures), pattern, marker
//   painting    fill, stroke, paint-order, stroke-width, -linecap, -linejoin, -miterlimit, -dasharray, -dashoffset, fill-rule, opacity, fill-opacity, stroke-opacity, color and
//               currentColor, opacity of groups as a whole, linearGradient and radialGradient (with their transform and spread, and what href has), display none, visibility hidden
//   geometry    transform (matrix, translate, scale, rotate, skewX, skewY; the CSS properties too, with transform-origin and transform-box), viewBox with preserveAspectRatio (meet, slice, none)
//   styling     presentation attributes, then style sheets (the page's, or those in the file) and the style attribute
// (The HTML reader lowercases the names of tags and attributes, so lineargradient, viewbox ... are what it finds.)
#pragma once
#include "Browser/Canvas.hpp"
#include "Browser/CanvasText.hpp"
#include "Browser/Css.hpp"
#include "Browser/ObjectTypes.hpp"
#include "Dom/Dom.hpp"
#include "Font/FontSet.hpp"
#include "Media/Image.hpp"
#include "Paint/DisplayList.hpp"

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

// Where the pictures of <image> and <feImage> come from: the page, which loads them with its own. False if there is none (yet).
class ISvgPictures {
 public:
  virtual bool svg_picture(const dom::Node* element, StringView address, ImageSource* out) = 0;

 protected:
  ISvgPictures() = default;
  ~ISvgPictures() = default;
};

// What a <foreignObject> holds, laid out and painted by the page: `image` covers (x, y, width, height) in the units of the element's box (its corner is (0, 0); a
// picture larger than the box holds what overflows it). The drawing draws it in the element's place among its shapes, through the clips, masks, filters and
// opacity around it, as often as <use> shows it.
struct SvgPartPicture {
  ImageSource image;
  double x = 0, y = 0, width = 0, height = 0;
};
class ISvgParts {
 public:
  // False if there is no picture of it (not laid out, nothing in it).
  virtual bool svg_part(const dom::Node* foreign_object, SvgPartPicture* out) = 0;

 protected:
  ISvgParts() = default;
  ~ISvgParts() = default;
};

// Draws the content of the <svg> onto `bitmap` (blank, any size): the viewBox is fitted into the bitmap. False if memory ran out.
// `fonts`: for its text (null: the screen font); it hears which glyphs are drawn. `pictures`: null if it shows only those in data: addresses, as a drawing in a file does.
// `parts`: the pictures of its <foreignObject>s (null: they are left empty). `nesting`: how deep in other pictures this drawing is (kMaxSvgNesting).
bool draw_svg(const dom::Node* svg, CanvasBitmap* bitmap, ISvgStyles* styles = nullptr, ICanvasFonts* fonts = nullptr, ISvgPictures* pictures = nullptr, ISvgParts* parts = nullptr,
              uint32_t nesting = 0);
// The effects of the <filter> (with the functions around its url()), <clipPath> and <mask> that the style of an HTML element names, and of the layers of its
// mask-image; `sheet` has the style. The user space is that of the page with its origin at the corner of the border box; the element draws in `drawn`. Null if there are none, or the
// property is to be left alone (an address that leads nowhere).
SharedPointer<const paint::IGroupEffect> make_group_effect(allocators::IAllocator& allocator, const dom::Node* element, const Style& style, const StyleSheet& sheet, const paint::EffectBoxes& boxes,
                                                           const paint::IRect& drawn, ISvgStyles* styles, ICanvasFonts* fonts, ISvgPictures* pictures);
// The outline of a shape (or the path data `d`, when there is any) as a line through points; `corners` are those where a part of the path ends. False if memory ran out.
[[nodiscard]] bool svg_outline(allocators::IAllocator& allocator, const dom::Node* shape, StringView d, List<CanvasPoint>* points, List<uint32_t>* corners);
// The elements of a drawing that are at a place of it, the one in front first: shapes where they are painted (pointer-events says otherwise), text in its cells,
// pictures. (fx, fy): how far across and down the drawing, from 0 to 1. An element that a <use> shows counts as that <use>. False if memory ran out.
[[nodiscard]] bool svg_elements_at(allocators::IAllocator& allocator, const dom::Node* svg, double fx, double fy, List<uint32_t>* serials, ISvgStyles* styles = nullptr,
                                   ICanvasFonts* fonts = nullptr, ISvgPictures* pictures = nullptr);
// Where an element of a drawing is. False if it is not shown in it (display: none, in <defs>), or if memory ran out.
[[nodiscard]] bool svg_place(allocators::IAllocator& allocator, const dom::Node* svg, const dom::Node* element, SvgPlace* out, ISvgStyles* styles = nullptr, ICanvasFonts* fonts = nullptr);
// The pieces of the page in a drawing (<foreignObject>). False if memory ran out.
[[nodiscard]] bool svg_parts(allocators::IAllocator& allocator, const dom::Node* svg, List<DrawingPart>* out, ISvgStyles* styles = nullptr, ICanvasFonts* fonts = nullptr);
// Does this file look like an SVG (an <svg> element within its first bytes)?
bool looks_like_svg(StringView text);
// Reads an SVG file and draws it as a picture of its natural size (at most 2048 x 2048), with what its <foreignObject>s hold (laid out with `fonts`; none
// without). False if it is not one. (Defined in DrawingParts.cpp, which has the page's layout.)
bool rasterize_svg(allocators::IAllocator& allocator, StringView text, media::Image* out, font::FontSet* fonts = nullptr);
// How deep pictures may lie in pictures (an .svg in the <image> of a drawing, or in an <img> of a file's <foreignObject>, in another ...): deeper ones are not
// drawn, so a file that holds itself many times over cannot use up the stack or the memory.
constexpr uint32_t kMaxSvgNesting = 8;
// rasterize_svg for a picture `nesting` deep in others; false past kMaxSvgNesting.
bool rasterize_nested_svg(allocators::IAllocator& allocator, StringView text, media::Image* out, font::FontSet* fonts, uint32_t nesting);

// The drawing of a .svg file that is used as a picture, for as long as its animations run.
class SvgFile {
 public:
  explicit SvgFile(allocators::IAllocator& allocator);
  ~SvgFile();
  SvgFile(const SvgFile&) = delete;
  SvgFile& operator=(const SvgFile&) = delete;

  // Reads the file. False if it holds no drawing.
  [[nodiscard]] bool open(StringView text, font::FontSet* fonts);
  // The document of the drawing (after open()): its <foreignObject>s are laid out by whoever has the page's layout (SvgFileParts, DrawingParts.hpp).
  dom::Document* document();
  const dom::Node* root() const;
  // The pictures of its <foreignObject>s; null: they are left empty. Kept, not owned.
  void set_parts(ISvgParts* parts);
  // How deep in other pictures it is (kMaxSvgNesting); 0 by default.
  void set_nesting(uint32_t nesting) { nesting_ = nesting; }
  uint32_t nesting() const { return nesting_; }
  // Its style sheets and fonts, for drawings in the HTML of its <foreignObject>s (after open(); null before).
  ISvgStyles* styles();
  ICanvasFonts* canvas_fonts();
  bool moves() const;
  // Puts what it looks like so many seconds after its start into `out`, which is made as large as the drawing if it is not.
  [[nodiscard]] bool draw(double seconds, media::Image* out);
  // When it looks different from what was drawn last (now or before: all the time; 1e300: never).
  double due() const;

 private:
  struct Parts;
  allocators::IAllocator& allocator_;
  UniquePointer<Parts> parts_;
  uint32_t nesting_ = 0;
};

}  // namespace browser
