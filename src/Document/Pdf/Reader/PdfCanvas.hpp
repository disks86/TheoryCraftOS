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

// What a page is painted on: layers of pixels with the clipping, masks, blend modes and transparency groups of ISO 32000-1, clause 11. Colours come in as
// sRGB, and everything is blended there.
//
// Pixels are 0xAARRGGBB, multiplied by their alpha. The bottom layer is the page, which is opaque paper from the start.
#pragma once
#include "Document/Pdf/Reader/PdfObject.hpp"
#include "Document/Xps/XpsRaster.hpp"
#include "Utility/UniquePointer.hpp"

namespace document::pdf {

using xps::IRect;
using xps::Matrix;
using xps::Point;

enum class Blend : uint8_t {
  Normal, Multiply, Screen, Overlay, Darken, Lighten, ColorDodge, ColorBurn, HardLight, SoftLight, Difference, Exclusion, Hue, Saturation, Color, Luminosity
};
// Normal for a name that is none of them.
Blend blend_named(StringView name);

constexpr uint32_t multiply_255(uint32_t a, uint32_t b) {
  const uint32_t p = a * b + 128;
  return (p + (p >> 8)) >> 8;
}
// 0x00RRGGBB multiplied by an alpha.
constexpr uint32_t premultiply(uint32_t rgb, uint32_t alpha) {
  return alpha << 24 | multiply_255(rgb >> 16 & 255, alpha) << 16 | multiply_255(rgb >> 8 & 255, alpha) << 8 | multiply_255(rgb & 255, alpha);
}

// How much of each pixel something covers.
struct Mask {
  explicit Mask(allocators::IAllocator& allocator) : coverage(allocator) {}
  [[nodiscard]] bool reset(const IRect& area, uint8_t value);
  ArrayView<uint8_t> row(int32_t y) { return coverage.view().subview(static_cast<uint64_t>(y - rect.y0) * width(), width()); }
  ArrayView<const uint8_t> row(int32_t y) const { return coverage.view().subview(static_cast<uint64_t>(y - rect.y0) * width(), width()); }
  uint64_t width() const { return rect.empty() ? 0 : static_cast<uint64_t>(rect.x1 - rect.x0); }
  IRect rect;
  List<uint8_t> coverage;
  uint8_t outside = 0;   // what it is everywhere else
};

// Where painting goes: a rectangle, and what the paths that were clipped to leave of it.
struct Clip {
  IRect rect;
  SharedPointer<Mask> mask;   // null: the whole rectangle; otherwise it covers at least that
};

struct PaintState {
  Clip clip;
  SharedPointer<Mask> soft_mask;
  double alpha = 1;
  Blend blend = Blend::Normal;
};

// Paint that is not the same everywhere.
class IPaint {
 public:
  // The colours of pixels [x0, x0 + out.size()) of row y, multiplied by their alpha.
  virtual void colors(int32_t y, int32_t x0, ArrayView<uint32_t> out) = 0;

 protected:
  ~IPaint() = default;
};

class Canvas {
 public:
  static constexpr uint32_t kMaxGroups = 32;
  explicit Canvas(allocators::IAllocator& allocator) : allocator_(allocator), layers_(allocator), rasterizer_(allocator), row_(allocator), colors_(allocator) {}

  // `paper`: 0xAARRGGBB, multiplied by its alpha; 0 to begin with nothing (a pattern's cell, a glyph).
  [[nodiscard]] bool begin(int32_t width, int32_t height, uint32_t paper);
  // The page's pixels, row after row.
  List<uint32_t>& pixels() { return layers_[0]->pixels; }
  IRect bounds() const { return layers_[layers_.count() - 1]->rect; }

  // Everything below returns false if memory ran out.
  // Fills with `rgb`, or with `paint` if it is not null.
  [[nodiscard]] bool fill(const xps::Polygons& shape, bool nonzero, const PaintState& state, uint32_t rgb, IPaint* paint);
  [[nodiscard]] bool fill_rect(const IRect& area, const PaintState& state, uint32_t rgb, IPaint* paint);
  // A shape that was rasterized before, with its top left corner at (x, y).
  [[nodiscard]] bool fill_mask(const Mask& mask, int32_t x, int32_t y, const PaintState& state, uint32_t rgb, IPaint* paint);
  // Leaves of `clip` what is inside the shape too.
  [[nodiscard]] bool clip(Clip* clip, const xps::Polygons& shape, bool nonzero);
  [[nodiscard]] bool clip(Clip* clip, const SharedPointer<Mask>& mask);
  // Adds the shape to a mask (text that is clipped to, glyphs that are kept).
  [[nodiscard]] bool rasterize(const xps::Polygons& shape, bool nonzero, Mask* mask);

  // A transparency group: painting goes to a layer of its own until pop_group() puts it on the one below.
  [[nodiscard]] bool push_group(const IRect& area, bool isolated, bool knockout);
  [[nodiscard]] bool pop_group(const PaintState& state);
  // The group as a soft mask instead: by its alpha, or by the luminosity of its colours on `backdrop` (0x00RRGGBB). `transfer` maps each value (256 entries; empty: none).
  [[nodiscard]] bool pop_mask(bool luminosity, uint32_t backdrop, ArrayView<const uint8_t> transfer, Mask* out);
  void drop_group();
  uint64_t depth() const { return layers_.count(); }

 private:
  struct Layer {
    explicit Layer(allocators::IAllocator& allocator) : pixels(allocator), backdrop(allocator), alpha(allocator) {}
    IRect rect;
    List<uint32_t> pixels;
    List<uint32_t> backdrop;   // what was there when the group began; empty if nothing needs it (an isolated group's is transparent)
    List<uint8_t> alpha;       // non-isolated: of the group alone
    bool isolated = true, knockout = false;
  };
  struct Sink;
  void paint_row(const PaintState& state, int32_t y, int32_t x0, int32_t x1, const uint8_t* coverage, uint32_t rgb, IPaint* paint);

  allocators::IAllocator& allocator_;
  List<UniquePointer<Layer>> layers_;
  xps::Rasterizer rasterizer_;
  List<uint8_t> row_;
  List<uint32_t> colors_;
};

}  // namespace document::pdf
