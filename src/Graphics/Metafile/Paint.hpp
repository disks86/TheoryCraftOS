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

// What fills the pixels a shape covers, evaluated at the pixel centres of a row, as premultiplied 0xAARRGGBB:
//  - Solid colours.
//  - Hatches: the 53 HatchStyle patterns (MS-EMFPLUS 2.1.1.13), 8 x 8 pixels in device space from the rendering origin, the set bits the
//    foreground colour (the most significant bit leftmost).
//  - Textures: a picture through a transform, with the wrap modes (tile, tile flipped in x, y or both, clamp to a colour) and a filter.
//  - Linear gradients: along the x axis of a rectangle in brush space (the brush transform, then world to device), the colour from the
//    start to the end colour through the blend factors or the preset colours, tiled or mirrored beyond the rectangle; with gamma correction
//    the colours are mixed in linear light (sRGB as gamma 2.2). Worked out into a table of 1024 colours once.
//  - Path gradients: from the centre colour at the centre point to the surrounding colours on the boundary (a polygon in brush space; each
//    boundary point has its colour, the last one repeating, and colours between points are interpolated along the edge), the blend applied
//    to the distance from the boundary (0) to the centre (1); focus scales make an inner boundary (the outer one scaled about the centre)
//    inside which the centre colour holds. Outside the boundary nothing is painted with the clamp wrap mode; the other modes tile the
//    boundary's bounding rectangle (mirrored for the flip modes).
// Image sampling: nearest, bilinear, bicubic (Keys, a = -1/2) and, for the high quality modes when the picture is made smaller, a box filter
// over the footprint of the pixel; coordinates outside the picture follow the wrap mode.
#pragma once
#include "Graphics/Metafile/Raster.hpp"

namespace graphics::metafile {

// A picture: premultiplied 0xAARRGGBB, rows of `width` pixels, top row first.
struct ImageView {
  ArrayView<const uint32_t> pixels;
  uint32_t width = 0, height = 0;
  bool valid() const { return width != 0 && height != 0 && pixels.size() >= uint64_t{width} * height; }
};

class Bitmap {
 public:
  explicit Bitmap(allocators::IAllocator& allocator) : pixels(allocator), allocator_(&allocator) {}
  allocators::IAllocator& allocator() const { return *allocator_; }
  [[nodiscard]] bool create(uint32_t w, uint32_t h, uint32_t fill = 0) {
    width = height = 0;
    if (w == 0 || h == 0 || uint64_t{w} * h > kMaxPixels || !pixels.resize(uint64_t{w} * h)) [[unlikely]] return false;
    pixels.view().fill(fill);
    width = w;
    height = h;
    return true;
  }
  ImageView view() const { return ImageView{pixels.view(), width, height}; }
  static constexpr uint64_t kMaxPixels = 1u << 26;
  List<uint32_t> pixels;
  uint32_t width = 0, height = 0;

 private:
  allocators::IAllocator* allocator_;
};

// WrapMode (MS-EMFPLUS 2.1.1.33), and Extend: the edge pixels continue (what a picture drawn without image attributes shows at its edges).
enum class Wrap : uint8_t { Tile = 0, TileFlipX = 1, TileFlipY = 2, TileFlipXY = 3, Clamp = 4, Extend = 5 };
enum class Filter : uint8_t { Nearest, Bilinear, Bicubic, Box };

// The colour of the picture at (u, v) (picture pixels; the centre of pixel (i, j) is (i + 0.5, j + 0.5)). `footprint` is how many picture
// pixels one target pixel spans (for Box). `clamp` is the colour outside the picture with Wrap::Clamp.
uint32_t sample(const ImageView& image, double u, double v, Filter filter, Wrap wrap, uint32_t clamp, double footprint);

// The 8 x 8 pattern of a HatchStyle (0 to 52), a byte per row, top first; null for a style that does not exist.
const uint8_t* hatch_pattern(uint32_t style);

// sRGB (as gamma 2.2) to linear light and back, for the gamma corrected modes.
class GammaTables {
 public:
  void build();
  bool built() const { return built_; }
  float to_linear(uint32_t v) const { return linear_[v & 0xFF]; }
  uint32_t from_linear(float v) const {
    const int32_t i = static_cast<int32_t>(v * 4095.0f + 0.5f);
    return encoded_[i < 0 ? 0 : (i > 4095 ? 4095 : i)];
  }

 private:
  float linear_[256] = {};
  uint8_t encoded_[4096] = {};
  bool built_ = false;
};

struct BlendStop {
  double position = 0;
  double factor = 0;     // blend factors: the share of the end colour
  uint32_t color = 0;    // preset colours: the colour (straight 0xAARRGGBB)
};

class Paint {
 public:
  enum class Kind : uint8_t { Solid, Hatch, Texture, Linear, Path };
  explicit Paint(allocators::IAllocator& allocator) : boundary_(allocator), surround_(allocator), blend_(allocator) {}
  Paint(const Paint&) = delete;
  Paint& operator=(const Paint&) = delete;

  void set_solid(uint32_t argb);
  void set_hatch(uint32_t style, uint32_t fore, uint32_t back, int32_t origin_x, int32_t origin_y);
  // `to_image` maps device space to the picture's pixels.
  void set_texture(const ImageView& image, const Matrix& to_image, Wrap wrap, Filter filter);
  // `to_brush` maps device space to brush space. `blend` holds blend factors (presets false) or preset colours; empty: a straight blend.
  [[nodiscard]] bool set_linear(const Matrix& to_brush, const RectF& rect, uint32_t start, uint32_t end, ArrayView<const BlendStop> blend, bool presets, Wrap wrap,
                                bool gamma);
  // The boundary and centre in brush space, `surround` its colours (straight), `to_brush` from device space.
  [[nodiscard]] bool set_path(const Matrix& to_brush, ArrayView<const PointF> boundary, PointF centre, uint32_t centre_color, ArrayView<const uint32_t> surround,
                              ArrayView<const BlendStop> blend, bool presets, double focus_x, double focus_y, Wrap wrap, bool gamma);
  // The whole paint multiplied by an opacity (0 to 255).
  void set_opacity(uint32_t alpha) { opacity_ = alpha; }

  Kind kind() const { return kind_; }
  bool opaque_solid() const { return kind_ == Kind::Solid && (solid_ >> 24) == 255 && opacity_ == 255; }
  uint32_t solid() const { return solid_; }   // premultiplied
  // The paint at the centres of pixels [x0, x0 + out.size()) of row y.
  void shade(int32_t y, int32_t x0, ArrayView<uint32_t> out) const;

 private:
  uint32_t path_color(PointF p) const;
  uint32_t mix(uint32_t a, uint32_t b, double t) const;   // straight colours, t of b; premultiplied result

  Kind kind_ = Kind::Solid;
  uint32_t solid_ = 0, fore_ = 0, back_ = 0, opacity_ = 255;
  const uint8_t* hatch_ = nullptr;
  int32_t origin_x_ = 0, origin_y_ = 0;
  ImageView image_;
  Matrix to_;
  Wrap wrap_ = Wrap::Tile;
  Filter filter_ = Filter::Bilinear;
  double footprint_ = 1;
  RectF rect_;
  uint32_t table_[1024] = {};   // linear gradients: premultiplied, over t in [0, 1]
  // path gradients
  List<PointF> boundary_;
  List<uint32_t> surround_;
  List<BlendStop> blend_;
  bool presets_ = false, gamma_ = false;
  PointF centre_;
  uint32_t centre_color_ = 0;
  double focus_x_ = 0, focus_y_ = 0;
  double box_x0_ = 0, box_y0_ = 0, box_x1_ = 0, box_y1_ = 0;
  GammaTables gamma_tables_;
};

}  // namespace graphics::metafile
