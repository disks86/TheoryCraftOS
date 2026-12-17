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

// SVG filters (Filter Effects Module Level 1): the <filter> element with all of its primitives, and the functions of the filter property (blur(), drop-shadow() ...),
// run on the picture of an element.
//
//   primitives  feGaussianBlur, feOffset, feMerge, feFlood, feDropShadow, feColorMatrix, feComponentTransfer, feComposite, feBlend (every mode), feMorphology,
//               feTile, feImage, feTurbulence, feDisplacementMap, feConvolveMatrix, feDiffuseLighting and feSpecularLighting with their three lights
//   graph       in, in2 and result; SourceGraphic and SourceAlpha (the old BackgroundImage, FillPaint ... are empty pictures); primitive subregions; primitiveUnits;
//               color-interpolation-filters
//
// The work is done on premultiplied floating point pixels in the scale the drawing is shown at, so that blurs and noise are as fine as the screen. What a primitive
// says in user units (a blur's deviation, an offset, a light's place) is turned into pixels. A primitive with a kernelUnitLength works on a picture whose pixels are that
// large, made of the other one and turned back into it.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Browser/Canvas.hpp"
#include "Dom/Dom.hpp"
#include "Media/Image.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/AllocatedView.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/String.hpp"

namespace browser {

struct FilterBox {
  double x = 0, y = 0, width = 0, height = 0;
};

// Where the pixels of a filter are: pixel (0, 0) has its corner at (origin_x, origin_y) in the user space of the element, and a user unit is scale_x by scale_y pixels.
struct SvgFilterFrame {
  static constexpr uint64_t kMaxPixels = 1u << 20;   // (a larger picture is filtered at a lower resolution)
  uint32_t width = 0, height = 0;
  double origin_x = 0, origin_y = 0, scale_x = 1, scale_y = 1;
  FilterBox bounds;   // the bounding box of the element, in user space
  double view_width = 0, view_height = 0;   // what percentages are of, where they are not of that box
};

// What a primitive takes from its style.
struct SvgFilterLook {
  uint32_t flood = 0xFF000000u;      // flood-color with flood-opacity
  uint32_t lighting = 0xFFFFFFFFu;   // lighting-color
  bool linear = true;                // color-interpolation-filters: linearRGB (else sRGB)
};

// What the filter needs of the drawing it is in.
class ISvgFilterHost {
 public:
  virtual SvgFilterLook filter_look(const dom::Node* primitive) = 0;
  // feImage: draws the element with that id as <use> would, in the user space `onto` is set to; and reads the picture behind an address. False: there is none.
  virtual bool draw_referenced(StringView id, CanvasBitmap* onto) = 0;
  // (`own`: for the pixels, if they are not kept elsewhere)
  virtual bool read_picture(const dom::Node* element, StringView address, media::Image* own, ImageSource* out) = 0;

 protected:
  ISvgFilterHost() = default;
  ~ISvgFilterHost() = default;
};

// One step of the filter property that is a function.
struct SvgFilterStep {
  enum class Kind : uint8_t { Blur, DropShadow, Brightness, Contrast, Grayscale, HueRotate, Invert, Opacity, Saturate, Sepia };
  Kind kind = Kind::Blur;
  double amount = 0;         // user units (blur, the shadow's blur), degrees (hue-rotate), or a factor
  double dx = 0, dy = 0;     // of the shadow
  uint32_t color = 0xFF000000u;
};

class SvgFilterRun {
 public:
  struct Pixel {   // premultiplied
    float r = 0, g = 0, b = 0, a = 0;
  };
  class Picture {
   public:
    Picture(allocators::IAllocator& allocator, uint32_t width, uint32_t height) : allocator_(allocator), width_(width), pixels_(allocate_view<Pixel>(allocator, uint64_t{width} * height)) {
      pixels_.fill(Pixel());
    }
    ~Picture() { release_view(allocator_, pixels_); }
    Picture(const Picture&) = delete;
    Picture& operator=(const Picture&) = delete;
    bool valid() const { return !pixels_.empty(); }
    ArrayView<Pixel> row(uint32_t y) { return pixels_.subview(uint64_t{y} * width_, width_); }
    ArrayView<const Pixel> row(uint32_t y) const { return pixels_.subview(uint64_t{y} * width_, width_); }
    ArrayView<Pixel> all() { return pixels_; }
    ArrayView<const Pixel> all() const { return pixels_; }

   private:
    allocators::IAllocator& allocator_;
    uint32_t width_;
    ArrayView<Pixel> pixels_;
  };
  // Pixels [x0, x1) by [y0, y1).
  struct Area {
    int32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    bool empty() const { return x1 <= x0 || y1 <= y0; }
  };

  SvgFilterRun(allocators::IAllocator& allocator, const SvgFilterFrame& frame, ISvgFilterHost& host);
  ~SvgFilterRun();
  SvgFilterRun(const SvgFilterRun&) = delete;
  SvgFilterRun& operator=(const SvgFilterRun&) = delete;

  // Each false if memory ran out. The picture of the element, as big as the frame; then the steps; then what came out, as straight sRGB pixels.
  [[nodiscard]] bool begin(const ImageSource& drawn);
  [[nodiscard]] bool run_element(const dom::Node* filter, const FilterBox& region);
  [[nodiscard]] bool run_function(const SvgFilterStep& step);
  [[nodiscard]] bool finish(ArrayView<uint32_t> pixels) const;

 private:
  using Shared = SharedPointer<Picture>;
  struct Result {
    explicit Result(allocators::IAllocator& allocator) : name(allocator) {}
    String name;
    Shared picture;
    Area area;
    bool linear = false;
  };
  struct Input {
    Shared picture;
    Area area;
    bool standard = true;   // SourceGraphic and the like, not a primitive's result
    bool linear = false;    // what it was made in
  };
  struct Primitive;

  Shared make_picture() const;
  Shared in_space(const Shared& picture, bool from_linear, bool to_linear) const;
  bool input(const dom::Node* primitive, const char* name, bool linear, Input* out);
  Area area_of(const FilterBox& user) const;
  Area subregion(const dom::Node* primitive, const Area& fallback) const;
  double number(const dom::Node* n, const char* name, double fallback) const;
  // Lengths and places as primitiveUnits has them, in pixels.
  double length_x(double v) const { return v * (by_box_ ? frame_.bounds.width : 1) * frame_.scale_x; }
  double length_y(double v) const { return v * (by_box_ ? frame_.bounds.height : 1) * frame_.scale_y; }
  double place_x(double v) const { return ((by_box_ ? frame_.bounds.x + v * frame_.bounds.width : v) - frame_.origin_x) * frame_.scale_x; }
  double place_y(double v) const { return ((by_box_ ? frame_.bounds.y + v * frame_.bounds.height : v) - frame_.origin_y) * frame_.scale_y; }
  double depth(double v) const;

  Shared run_primitive(const dom::Node* n, const SvgFilterLook& look, Area* area);
  Shared blur(const Picture& in, const Area& from, double sigma_x, double sigma_y, uint8_t edge) const;
  Shared offset(const Picture& in, double dx, double dy) const;
  Shared drop_shadow(const Shared& in, double dx, double dy, double sigma_x, double sigma_y, uint32_t color, bool linear) const;
  Shared color_matrix(const Picture& in, const double (&m)[20]) const;
  Shared component_transfer(const dom::Node* n, const Picture& in) const;
  Shared composite(const dom::Node* n, const Picture& top, const Picture& bottom) const;
  Shared blend(StringView mode, const Picture& top, const Picture& bottom) const;
  Shared morphology(const dom::Node* n, const Shared& in) const;
  Shared tile(const Picture& in, const Area& from, const Area& to) const;
  Shared image(const dom::Node* n, bool linear, const Area& to);
  Shared turbulence(const dom::Node* n, const Area& to) const;
  Shared displacement(const dom::Node* n, const Picture& in, const Picture& map) const;
  Shared convolve(const dom::Node* n, const Shared& in, const Area& from, const Area& to) const;
  Shared lighting(const dom::Node* n, const Picture& in, const Area& from, const SvgFilterLook& look, bool specular) const;
  Pixel premultiplied(uint32_t color, bool linear) const;
  float converted(float v, bool to_linear) const;
  // The picture as one whose pixels are `across` by `down` pixels of it, for a filter whose frame is `to`.
  Shared resampled(const Picture& in, const SvgFilterRun& to, double across, double down) const;
  // Runs a primitive on pixels as large as its kernelUnitLength says. Null if it says nothing (or memory ran out: `*failed`).
  Shared in_kernel_units(const dom::Node* n, const SvgFilterLook& look, const Input& in, const Area& area, bool* failed) const;

  allocators::IAllocator& allocator_;
  SvgFilterFrame frame_;
  ISvgFilterHost& host_;
  ArrayView<float> to_linear_, to_srgb_;   // (tables)
  Shared source_, last_;
  Area region_, last_area_;
  bool last_linear_ = false, first_ = true, by_box_ = false;
  List<Result> results_;
};

// A step of the filter property: `name` and what is between its parentheses. False if it is not a function of it. `em` is what em means.
[[nodiscard]] bool parse_filter_function(StringView name, StringView arguments, uint32_t current_color, double em, SvgFilterStep* out);

}  // namespace browser
