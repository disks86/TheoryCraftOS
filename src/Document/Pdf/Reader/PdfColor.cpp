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

#include "Document/Pdf/Reader/PdfColor.hpp"

#include "Graphics/Metafile/Geometry.hpp"
#include "Math/FloatMath.hpp"

namespace document::pdf {

using graphics::metafile::dclamp;

namespace {

uint32_t channel(double v) { return static_cast<uint32_t>(dclamp(v, 0, 1) * 255 + 0.5); }

// CIE XYZ relative to the white point `w` to sRGB: scaled to the white of sRGB (D65) first.
uint32_t xyz_to_rgb(double x, double y, double z, const double* w) {
  x *= 0.9505 / w[0];
  y /= w[1];
  z *= 1.089 / w[2];
  return pack_rgb(xps::linear_to_srgb(3.2406 * x - 1.5372 * y - 0.4986 * z), xps::linear_to_srgb(-0.9689 * x + 1.8758 * y + 0.0415 * z), xps::linear_to_srgb(0.0557 * x - 0.2040 * y + 1.0570 * z));
}

}  // namespace

uint32_t pack_rgb(double r, double g, double b) { return channel(r) << 16 | channel(g) << 8 | channel(b); }

uint32_t cmyk_to_rgb(double c, double m, double y, double k) {
  c = dclamp(c, 0, 1);
  m = dclamp(m, 0, 1);
  y = dclamp(y, 0, 1);
  k = dclamp(k, 0, 1);
  // Interpolates between the colours that the sixteen full overprints have on a coated sheet (Neugebauer's model with dots that do not know of each other).
  struct Ink {
    double r, g, b;
  };
  static constexpr Ink kPrimaries[16] = {
      // without black: paper, C, M, CM, Y, CY, MY, CMY
      {1, 1, 1}, {0, 0.6784, 0.9373}, {0.9255, 0, 0.5490}, {0.1804, 0.1922, 0.5725}, {1, 0.9490, 0}, {0, 0.6510, 0.3137}, {0.9294, 0.1098, 0.1412}, {0.2119, 0.2119, 0.2235},
      // the same with black
      {0.1373, 0.1216, 0.1255}, {0, 0.0588, 0.1412}, {0.1412, 0, 0.0118}, {0, 0, 0.0392}, {0.1098, 0.1020, 0}, {0, 0.0745, 0}, {0.1333, 0, 0}, {0, 0, 0}};
  double r = 0, g = 0, b = 0;
  for (uint32_t i = 0; i < 16; ++i) {
    const double w = (i & 1 ? c : 1 - c) * (i & 2 ? m : 1 - m) * (i & 4 ? y : 1 - y) * (i & 8 ? k : 1 - k);
    r += w * kPrimaries[i].r;
    g += w * kPrimaries[i].g;
    b += w * kPrimaries[i].b;
  }
  return pack_rgb(r, g, b);
}

SharedPointer<ColorSpace> ColorSpace::device(allocators::IAllocator& allocator, uint32_t components) {
  SharedPointer<ColorSpace> s = SharedPointer<ColorSpace>::make(allocator, allocator);
  if (!s) [[unlikely]] return nullptr;
  s->kind_ = components == 1 ? Kind::Gray : components == 3 ? Kind::Rgb : Kind::Cmyk;
  s->components_ = components == 1 || components == 3 ? components : 4;
  return s;
}

SharedPointer<ColorSpace> ColorSpace::parse(File& file, const Object& object, const Dictionary* resources, uint32_t depth) {
  if (depth > kMaxDepth) return nullptr;
  allocators::IAllocator& allocator = file.allocator();
  const Object o = file.resolve(object);
  const Array* a = o.as_array();
  const Object family = a ? file.get(a, 0) : o;
  if (!family.is_name()) return nullptr;
  const StringView name = family.text_view();
  // (the short names belong to inline images)
  // A device space may be given a meaning of its own by the resources (8.6.5.6).
  if (resources && object.is_name() && name.size() > 6 && name.starts_with("Device")) {
    const Object spaces = file.get(resources, "ColorSpace");
    const Object instead = file.get(spaces.as_dictionary(), name.equals("DeviceGray") ? "DefaultGray" : name.equals("DeviceRGB") ? "DefaultRGB" : name.equals("DeviceCMYK") ? "DefaultCMYK" : "");
    if (!instead.is_null())
      if (SharedPointer<ColorSpace> space = parse(file, instead, nullptr, depth + 1); space && space->components() == (name.equals("DeviceGray") ? 1 : name.equals("DeviceRGB") ? 3 : 4)) return space;
  }
  if (name.equals("DeviceGray") || name.equals("G")) return device(allocator, 1);
  if (name.equals("DeviceRGB") || name.equals("RGB")) return device(allocator, 3);
  if (name.equals("DeviceCMYK") || name.equals("CMYK") || name.equals("CalCMYK")) return device(allocator, 4);
  SharedPointer<ColorSpace> s = SharedPointer<ColorSpace>::make(allocator, allocator);
  if (!s) [[unlikely]] return nullptr;
  if (name.equals("Pattern")) {
    s->kind_ = Kind::Pattern;
    s->components_ = 0;
    if (a && a->count() > 1) s->base_ = parse(file, (*a)[1], resources, depth + 1);
    return s;
  }
  if (!a) {   // a name of the page's
    const Object spaces = file.get(resources, "ColorSpace");
    const Object named = spaces.is_dictionary() ? spaces.as_dictionary()->get(name) : Object();
    return named.is_null() || named.is_name(name) ? nullptr : parse(file, named, resources, depth + 1);
  }
  bool ok = false;
  if (name.equals("CalGray")) ok = s->parse_calibrated(file, a, Kind::CalGray);
  else if (name.equals("CalRGB")) ok = s->parse_calibrated(file, a, Kind::CalRgb);
  else if (name.equals("Lab")) ok = s->parse_calibrated(file, a, Kind::Lab);
  else if (name.equals("ICCBased")) ok = s->parse_icc(file, a, resources, depth);
  else if (name.equals("Indexed") || name.equals("I")) ok = s->parse_indexed(file, a, resources, depth);
  else if (name.equals("Separation")) ok = s->parse_tint(file, a, resources, depth, false);
  else if (name.equals("DeviceN")) ok = s->parse_tint(file, a, resources, depth, true);
  if (!ok) return nullptr;
  return s;
}

bool ColorSpace::parse_calibrated(File& file, const Array* a, Kind kind) {
  kind_ = kind;
  components_ = kind == Kind::CalGray ? 1 : 3;
  const Object held = file.get(a, 1);
  const Dictionary* d = held.as_dictionary();
  const auto numbers = [&](StringView key, double* out, uint32_t count) {
    const Object v = file.get(d, key);
    if (v.is_array() && v.as_array()->count() >= count)
      for (uint32_t i = 0; i < count; ++i) out[i] = file.get(v.as_array(), i).as_number(out[i]);
  };
  numbers("WhitePoint", white_, 3);
  for (double& w : white_)
    if (!(w > 0.01 && w < 100)) w = 1;
  if (kind == Kind::CalGray) gamma_[0] = file.get(d, "Gamma").as_number(1);
  else numbers("Gamma", gamma_, 3);
  numbers("Matrix", matrix_, 9);
  numbers("Range", range_, 4);
  return true;
}

bool ColorSpace::parse_icc(File& file, const Array* a, const Dictionary* resources, uint32_t depth) {
  const Object stream = file.get(a, 1);
  if (!stream.is_stream()) return false;
  const Dictionary* d = stream.as_dictionary();
  const int64_t n = file.get(d, "N").as_int();
  if (n != 1 && n != 3 && n != 4) return false;
  kind_ = Kind::Icc;
  components_ = static_cast<uint32_t>(n);
  ByteBuffer profile(file.allocator());
  if (!file.decode(stream, &profile)) [[unlikely]] return false;
  icc_usable_ = icc_.parse(profile.view()) && icc_.evaluable() && icc_.channels() == components_;
  // sRGB itself, whichever of its many profiles: its colours are the ones wanted.
  if (icc_usable_ && n == 3) {
    icc_srgb_ = true;
    for (uint32_t i = 0; i < 27 && icc_srgb_; ++i) {
      const double v[3] = {i % 3 / 2.0, i / 3 % 3 / 2.0, i / 9 / 2.0};
      const xps::Color c = icc_.to_srgb(v);
      const double worst = graphics::metafile::dmax(graphics::metafile::dabs(c.r - v[0]), graphics::metafile::dmax(graphics::metafile::dabs(c.g - v[1]), graphics::metafile::dabs(c.b - v[2])));
      icc_srgb_ = worst < 0.02;
    }
  }
  const Object alternate = d->get("Alternate");
  if (!icc_usable_ && !alternate.is_null()) base_ = parse(file, alternate, resources, depth + 1);
  if (!base_ || base_->components_ != components_ || base_->kind_ == Kind::Pattern) base_ = device(file.allocator(), components_);
  return static_cast<bool>(base_);
}

bool ColorSpace::parse_indexed(File& file, const Array* a, const Dictionary* resources, uint32_t depth) {
  kind_ = Kind::Indexed;
  components_ = 1;
  base_ = parse(file, (*a)[1], resources, depth + 1);
  if (!base_ || base_->kind_ == Kind::Pattern || base_->kind_ == Kind::Indexed) return false;
  const int64_t last = file.get(a, 2).as_int(-1);
  if (last < 0) return false;
  const uint64_t count = last > 255 ? 256 : static_cast<uint64_t>(last) + 1;
  const Object table = file.get(a, 3);
  ByteBuffer bytes(file.allocator());
  if (table.is_stream() ? !file.decode(table, &bytes) : !bytes.append(table.bytes())) [[unlikely]] return false;
  const uint32_t n = base_->components_;
  for (uint64_t i = 0; i < count; ++i) {
    double v[kMaxComponents];
    for (uint32_t c = 0; c < n; ++c) {
      double low, high;
      base_->default_decode(c, 8, &low, &high);
      const uint64_t at = i * n + c;
      v[c] = low + (at < bytes.size() ? bytes.view()[at] : 0) * (high - low) / 255;
    }
    if (!palette_.push_back(base_->to_rgb(v))) [[unlikely]] return false;
  }
  return true;
}

bool ColorSpace::parse_tint(File& file, const Array* a, const Dictionary* resources, uint32_t depth, bool several) {
  kind_ = Kind::Tint;
  const Object names = file.get(a, 1);
  if (several) {
    const uint64_t count = names.is_array() ? names.as_array()->count() : 0;
    if (count == 0 || count > kMaxComponents) return false;
    components_ = static_cast<uint32_t>(count);
    none_ = true;
    for (uint64_t i = 0; i < count; ++i) none_ &= file.get(names.as_array(), i).is_name("None");
  } else {
    none_ = names.is_name("None");
  }
  base_ = parse(file, (*a)[2], resources, depth + 1);
  tint_ = Function::parse(file, (*a)[3]);
  return base_ && base_->kind_ != Kind::Pattern && base_->kind_ != Kind::Indexed && tint_ && tint_->inputs() == components_ && tint_->outputs() >= base_->components_;
}

void ColorSpace::initial(double* c) const {
  for (uint32_t i = 0; i < components_; ++i) c[i] = kind_ == Kind::Tint ? 1 : 0;
  if (kind_ == Kind::Cmyk || (kind_ == Kind::Icc && components_ == 4)) c[3] = 1;
}

void ColorSpace::default_decode(uint32_t i, uint32_t bits, double* low, double* high) const {
  *low = 0;
  *high = 1;
  if (kind_ == Kind::Indexed) *high = (1u << bits) - 1.0;
  if (kind_ == Kind::Lab) {
    *low = i == 0 ? 0 : range_[2 * i - 2];
    *high = i == 0 ? 100 : range_[2 * i - 1];
  }
}

uint32_t ColorSpace::to_rgb(const double* c) const {
  switch (kind_) {
    case Kind::Gray: return channel(c[0]) * 0x010101u;
    case Kind::Rgb: return pack_rgb(c[0], c[1], c[2]);
    case Kind::Cmyk: return cmyk_to_rgb(c[0], c[1], c[2], c[3]);
    case Kind::CalGray: return channel(xps::linear_to_srgb(fmath::pow(dclamp(c[0], 0, 1), gamma_[0]))) * 0x010101u;
    case Kind::CalRgb: {
      double v[3];
      for (uint32_t i = 0; i < 3; ++i) v[i] = fmath::pow(dclamp(c[i], 0, 1), gamma_[i]);
      const double* m = matrix_;
      return xyz_to_rgb(m[0] * v[0] + m[3] * v[1] + m[6] * v[2], m[1] * v[0] + m[4] * v[1] + m[7] * v[2], m[2] * v[0] + m[5] * v[1] + m[8] * v[2], white_);
    }
    case Kind::Lab: {
      const double l = (dclamp(c[0], 0, 100) + 16) / 116, p = l + dclamp(c[1], range_[0], range_[1]) / 500, q = l - dclamp(c[2], range_[2], range_[3]) / 200;
      const auto g = [](double x) { return x >= 6.0 / 29 ? x * x * x : 108.0 / 841 * (x - 4.0 / 29); };
      return xyz_to_rgb(white_[0] * g(p), white_[1] * g(l), white_[2] * g(q), white_);
    }
    case Kind::Icc: {
      if (icc_srgb_) return pack_rgb(c[0], c[1], c[2]);
      if (!icc_usable_) return base_->to_rgb(c);
      double v[xps::IccProfile::kMaxChannels] = {};
      for (uint32_t i = 0; i < components_; ++i) v[i] = dclamp(c[i], 0, 1);
      const xps::Color s = icc_.to_srgb(v);
      return pack_rgb(s.r, s.g, s.b);
    }
    case Kind::Indexed: {
      const uint64_t last = palette_.count() - 1;
      const double i = dclamp(c[0], 0, static_cast<double>(last));
      return palette_[static_cast<uint64_t>(i)];
    }
    case Kind::Tint: {
      double v[Function::kMaxOutputs];
      tint_->evaluate(c, v);
      return base_->to_rgb(v);
    }
    case Kind::Pattern: break;
  }
  return 0;
}

}  // namespace document::pdf
