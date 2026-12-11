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

// The scan converter of the metafile library: polygons in device space (pixel (x, y) covers [x, x + 1) x [y, y + 1)) to coverage.
//  - Polygons: contours of points, open or closed; a fill closes every contour.
//  - Rasterizer::fill(): the coverage of the polygons under the non-zero or the alternate (even-odd) rule, row by row, to a CoverageSink.
//    Antialiased, each pixel row is sampled on 16 sub-scanlines and every sub-scanline's spans are added with their exact horizontal
//    coverage (the fractions at both ends), so the result is exact across and within 1/16 down; aliased, a pixel is in when its centre is
//    (the top and left edges in, the bottom and right ones out), as GDI and GDI+ without antialiasing draw.
//  - Mask: a coverage byte per pixel of a frame (the target), for clipping and regions; masks combine with the region operations
//    (intersect, union, xor, exclude, complement) pixel by pixel.
#pragma once
#include "Allocators/IAllocator.hpp"
#include "Graphics/Metafile/Geometry.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace graphics::metafile {

enum class FillRule : uint8_t { Alternate, Winding };

class Polygons {
 public:
  struct Contour {
    uint32_t first = 0, count = 0;
    bool closed = false;
  };
  explicit Polygons(allocators::IAllocator& allocator) : points(allocator), contours(allocator) {}
  void clear() {
    points.clear();
    contours.clear();
  }
  bool empty() const { return contours.count() == 0; }
  // Starts a contour (an empty one in progress is reused). False if memory ran out.
  [[nodiscard]] bool begin();
  [[nodiscard]] bool add(PointF p);
  void close();
  // A whole contour.
  [[nodiscard]] bool add_contour(ArrayView<const PointF> p, bool closed);
  // A contour oriented with a positive area (so that the non-zero rule unites overlapping ones).
  [[nodiscard]] bool add_positive(ArrayView<const PointF> p);
  [[nodiscard]] bool append(const Polygons& other);
  void transform(const Matrix& m);
  // The bounding box of the points (empty when there are none).
  bool bounds(double* x0, double* y0, double* x1, double* y1) const;
  ArrayView<const PointF> contour(const Contour& c) const { return points.view().subview(c.first, c.count); }

  List<PointF> points;
  List<Contour> contours;
};

// Adds the curves of the metafiles to a contour in progress, flattened to within `tolerance` device pixels.
[[nodiscard]] bool add_bezier(Polygons* out, PointF p0, PointF p1, PointF p2, PointF p3, double tolerance);
[[nodiscard]] bool add_quadratic(Polygons* out, PointF p0, PointF p1, PointF p2, double tolerance);

class CoverageSink {
 public:
  // The coverage (0 to 255) of pixels [x0, x0 + coverage.size()) of row y; rows come in increasing order, at most once each.
  virtual void row(int32_t y, int32_t x0, ArrayView<const uint8_t> coverage) = 0;

 protected:
  ~CoverageSink() = default;
};

class Rasterizer {
 public:
  explicit Rasterizer(allocators::IAllocator& allocator);
  static constexpr uint32_t kSubScanlines = 16;
  // The coverage of `polygons` within `box`. False if memory ran out (some rows may have been emitted).
  [[nodiscard]] bool fill(const Polygons& polygons, FillRule rule, bool antialias, const IRect& box, CoverageSink& sink);

 private:
  struct Edge {
    double x0, y0, y1, slope;
    int32_t direction;
  };
  struct Crossing {
    double x;
    int32_t direction;
  };
  allocators::IAllocator& allocator_;
  List<Edge> edges_;
  List<uint32_t> active_;
  List<Crossing> crossings_;
  List<float> accumulator_;
  List<uint8_t> row_;
};

// One coverage byte per pixel of a frame of width x height pixels; `box` bounds the pixels that are not zero.
class Mask {
 public:
  explicit Mask(allocators::IAllocator& allocator) : data_(allocator) {}
  [[nodiscard]] bool create(uint32_t width, uint32_t height, uint8_t value);
  [[nodiscard]] bool copy_from(const Mask& other);
  uint32_t width() const { return width_; }
  uint32_t height() const { return height_; }
  bool valid() const { return width_ != 0 && height_ != 0; }
  const IRect& box() const { return box_; }
  ArrayView<const uint8_t> row(int32_t y) const { return data_.view().subview(uint64_t(y) * width_, width_); }
  ArrayView<uint8_t> writable_row(int32_t y) { return data_.view().subview(uint64_t(y) * width_, width_); }
  uint8_t at(int32_t x, int32_t y) const {
    return (static_cast<uint32_t>(x) < width_ && static_cast<uint32_t>(y) < height_) ? data_[uint64_t(y) * width_ + uint32_t(x)] : 0;
  }
  // Fills the mask with `polygons` (everything else 0). False if memory ran out.
  [[nodiscard]] bool set_polygons(Rasterizer& raster, const Polygons& polygons, FillRule rule, bool antialias);
  void set_rect(const IRect& r);
  enum class Op : uint8_t { Replace, Intersect, Union, Xor, Exclude, Complement };
  // this = this op other (frames of the same size).
  void combine(const Mask& other, Op op);
  void offset(int32_t dx, int32_t dy);
  // Keeps only the pixels whose every neighbour within `rx` across and `ry` down is set (outside the mask counts as not set): the
  // erosion by a (2rx + 1) x (2ry + 1) box, in time proportional to the mask's size whatever the radii. False if memory ran out.
  [[nodiscard]] bool erode(allocators::IAllocator& allocator, uint32_t rx, uint32_t ry);
  void recompute_box();

 private:
  List<uint8_t> data_;
  uint32_t width_ = 0, height_ = 0;
  IRect box_;
};

}  // namespace graphics::metafile
