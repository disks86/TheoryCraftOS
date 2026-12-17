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

// The colour spaces of PDF (ISO 32000-1, 8.6), as ways to sRGB: the device spaces, CalGray, CalRGB and Lab, ICC profiles, and Indexed, Separation, DeviceN and
// Pattern on top of them.
//
// DeviceCMYK has no definition of its own in terms of light. It is converted by mixing the colours that the overprints of four inks have on a coated sheet, so that a page
// looks as it does in other PDF programs; a plain inversion gives colours that are far too bright. An ICC profile that cannot be evaluated is taken for the
// device space with as many components, as the standard says.
#pragma once
#include "Document/Pdf/Reader/PdfFunction.hpp"
#include "Document/Xps/XpsColor.hpp"

namespace document::pdf {

// 0x00RRGGBB from components 0 to 1.
uint32_t pack_rgb(double r, double g, double b);
uint32_t cmyk_to_rgb(double c, double m, double y, double k);

class ColorSpace {
 public:
  static constexpr uint32_t kMaxComponents = 32;
  enum class Kind : uint8_t { Gray, Rgb, Cmyk, CalGray, CalRgb, Lab, Icc, Indexed, Tint, Pattern };

  explicit ColorSpace(allocators::IAllocator& allocator) : icc_(allocator), palette_(allocator) {}

  // `resources` is where names other than the device spaces' are looked up (its /ColorSpace); may be null. Null if it is no colour space, or memory ran out.
  static SharedPointer<ColorSpace> parse(File& file, const Object& object, const Dictionary* resources, uint32_t depth = 0);
  static SharedPointer<ColorSpace> device(allocators::IAllocator& allocator, uint32_t components);   // 1, 3 or 4

  Kind kind() const { return kind_; }
  uint32_t components() const { return components_; }
  // Pattern: the space of the colour an uncoloured pattern is painted with; null if there is none.
  const SharedPointer<ColorSpace>& base() const { return base_; }
  // The colour a page starts with after this space was chosen.
  void initial(double* components) const;
  // The values an image's samples stand for, unless it says otherwise (Table 90): the lowest and the highest of component `i`, for samples of `bits` bits.
  void default_decode(uint32_t i, uint32_t bits, double* low, double* high) const;
  // 0x00RRGGBB.
  uint32_t to_rgb(const double* components) const;
  // Nothing is ever painted with it (the colorant /None).
  bool paints_nothing() const { return none_; }

 private:
  static constexpr uint32_t kMaxDepth = 8;
  bool parse_calibrated(File& file, const Array* a, Kind kind);
  bool parse_icc(File& file, const Array* a, const Dictionary* resources, uint32_t depth);
  bool parse_indexed(File& file, const Array* a, const Dictionary* resources, uint32_t depth);
  bool parse_tint(File& file, const Array* a, const Dictionary* resources, uint32_t depth, bool several);

  Kind kind_ = Kind::Gray;
  uint32_t components_ = 1;
  bool none_ = false;
  SharedPointer<ColorSpace> base_;       // Indexed, Tint, Pattern; Icc: what it is converted as when the profile cannot be evaluated
  double white_[3] = {0.9505, 1, 1.089}, gamma_[3] = {1, 1, 1}, matrix_[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
  double range_[4] = {-100, 100, -100, 100};   // Lab: of a* and b*
  xps::IccProfile icc_;
  bool icc_usable_ = false, icc_srgb_ = false;
  List<uint32_t> palette_;               // Indexed: the colours themselves
  SharedPointer<Function> tint_;
};

}  // namespace document::pdf
