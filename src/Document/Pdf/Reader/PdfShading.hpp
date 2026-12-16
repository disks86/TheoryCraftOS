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

// Shadings (ISO 32000-1, 8.7.4.5): colours that change smoothly from place to place - by a function of the place, along a line, between two circles, over
// triangles, and over patches with curved sides.
#pragma once
#include "Document/Pdf/Reader/PdfCanvas.hpp"
#include "Document/Pdf/Reader/PdfColor.hpp"

namespace document::pdf {

class Shading final : public IPaint {
 public:
  explicit Shading(allocators::IAllocator& allocator) : allocator_(allocator), ramp_(allocator), mesh_(allocator), values_(allocator) {}

  // Null if it is none, or memory ran out.
  static SharedPointer<Shading> parse(File& file, const Object& object, const Dictionary* resources);

  // Gets ready to paint the pixels of `area`; `to_device` takes the shading's space to pixels. False if memory ran out. Nothing is painted if the matrix is flat.
  [[nodiscard]] bool prepare(File& file, const Matrix& to_device, const IRect& area);
  // The colour behind the shading where it is used as a pattern.
  void use_background() { background_used_ = has_background_; }
  // /BBox. False if there is none.
  bool box(Point* low, Point* high) const;

  void colors(int32_t y, int32_t x0, ArrayView<uint32_t> out) override;

 private:
  static constexpr uint32_t kRamp = 1024;
  struct Vertex {
    Point at;        // in pixels
    float v[3];      // red, green and blue, 0 to 255; or the function's parameter 0 to kRamp - 1
  };
  struct Bits;
  uint32_t color_of(const double* components) const { return space_->to_rgb(components); }
  uint32_t ramp(double t) const;   // 0 to 1
  uint32_t axial(Point p) const;
  uint32_t radial(Point p) const;
  uint32_t by_function(Point p) const;
  [[nodiscard]] bool draw_mesh(File& file);
  void triangle(const Vertex& a, const Vertex& b, const Vertex& c);
  void patch(const Point* boundary, const Point* inner, const Vertex* corners);
  bool read_vertex(Bits& bits, Vertex* out, bool point, bool color);

  allocators::IAllocator& allocator_;
  Object object_;
  uint32_t type_ = 0;
  SharedPointer<ColorSpace> space_;
  SharedPointer<Function> function_;
  double coords_[6] = {}, domain_[4] = {0, 1, 0, 1};
  bool extend_[2] = {false, false};
  Matrix matrix_;
  bool has_background_ = false, background_used_ = false, has_box_ = false;
  uint32_t background_ = 0;
  double box_[4] = {};
  List<uint32_t> ramp_;
  // For the area that is painted.
  Matrix to_device_, from_device_;
  bool flat_ = true;
  IRect area_;
  List<uint32_t> mesh_;
  List<double> values_;   // /Decode
};

}  // namespace document::pdf
