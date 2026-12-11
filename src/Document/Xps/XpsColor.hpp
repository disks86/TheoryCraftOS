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

// The colours of XPS (ECMA-388 chapter 11): sRGB ("#RRGGBB", "#AARRGGBB"), scRGB ("sc#A,R,G,B" or "sc#R,G,B": linear light, values
// outside 0..1 allowed and clipped when drawn) and ContextColor ("ContextColor <profile> A,C1,...,Cn": n channels in the colour space of an
// ICC profile in the package).
//
// ContextColor is converted to sRGB through the profile (IccProfile): its A2B0 table (lut8 'mft1', lut16 'mft2' and lutAtoB 'mAB '), or
// the matrix and tone curves of an RGB profile, or the gray tone curve of a gray profile, to the profile connection space (XYZ or L*a*b*,
// D50), then by the Bradford-adapted XYZ to sRGB matrix. A profile with none of those (a named colour or device link profile) cannot be
// evaluated: its colours are converted the naive way by channel count (1 gray, 3 RGB, 4 CMYK with K applied to each of C, M, Y), which is
// what a printer does with device colours.
#pragma once
#include "Document/Xps/XpsTypes.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"

namespace document::xps {

struct Color {
  double a = 1, r = 0, g = 0, b = 0;   // straight alpha, sRGB encoded, 0..1
};

double srgb_to_linear(double v);
double linear_to_srgb(double v);
// 0xAARRGGBB, premultiplied, with the alpha multiplied by `opacity`.
uint32_t premultiplied(const Color& c, double opacity = 1);

class IccProfile {
 public:
  static constexpr uint32_t kMaxChannels = 8;
  explicit IccProfile(allocators::IAllocator& allocator) : data_(allocator) {}
  // Takes a copy of the profile. False if it is not an ICC profile (too short, a size or tag table that does not fit).
  [[nodiscard]] bool parse(ConstByteView profile);
  uint32_t channels() const { return channels_; }
  // `in` (channels() values, 0..1) to sRGB.
  Color to_srgb(const double* in) const;
  bool evaluable() const { return kind_ != Kind::None; }

 private:
  enum class Kind : uint8_t { None, Lut8, Lut16, LutAtoB, Matrix, Gray };
  struct Curve {
    uint32_t offset = 0, size = 0;   // a 'curv' or 'para' element in data_
  };
  double curve(const Curve& c, double x) const;
  bool to_pcs(const double* in, double* pcs) const;
  ConstByteView bytes() const { return data_.view(); }

  ByteBuffer data_;
  Kind kind_ = Kind::None;
  uint32_t channels_ = 0;
  bool lab_pcs_ = false;
  uint32_t lut_ = 0, lut_size_ = 0;       // the A2B0 element
  Curve trc_[3];                           // matrix / gray
  double matrix_[9] = {};                  // matrix profile: rgb -> XYZ
};

// The colour a value means. Context colours need their profile: `profile_bytes` reads one (the part `uri` names, relative to the part the
// colour is in); it may be null, and the colour then fails. Damaged if the text is no colour.
class IProfileSource {
 public:
  virtual const IccProfile* profile(StringView uri) = 0;

 protected:
  ~IProfileSource() = default;
};
[[nodiscard]] Status parse_color(StringView text, IProfileSource* profiles, Color* out);

}  // namespace document::xps
