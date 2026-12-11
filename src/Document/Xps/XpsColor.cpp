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

#include "Document/Xps/XpsColor.hpp"
#include "Document/Xps/XpsRaster.hpp"
#include "Math/FloatMath.hpp"
#include "Utility/ByteStream.hpp"

namespace document::xps {

namespace {

double clamp01(double v) { return !(v > 0) ? 0 : v > 1 ? 1 : v; }   // NaN -> 0

constexpr uint32_t tag(const char (&s)[5]) {
  return (uint32_t(uint8_t(s[0])) << 24) | (uint32_t(uint8_t(s[1])) << 16) | (uint32_t(uint8_t(s[2])) << 8) | uint32_t(uint8_t(s[3]));
}

uint32_t be32_at(ConstByteView d, uint64_t at) {
  ConstByteView v;
  if (!d.try_subview(at, 4, &v)) return 0;
  return (uint32_t(v[0]) << 24) | (uint32_t(v[1]) << 16) | (uint32_t(v[2]) << 8) | v[3];
}
uint32_t be16_at(ConstByteView d, uint64_t at) {
  ConstByteView v;
  if (!d.try_subview(at, 2, &v)) return 0;
  return (uint32_t(v[0]) << 8) | v[1];
}
uint32_t u8_at(ConstByteView d, uint64_t at) {
  uint8_t v = 0;
  return d.try_get(at, &v) ? v : 0;
}
double s15_at(ConstByteView d, uint64_t at) { return static_cast<int32_t>(be32_at(d, at)) / 65536.0; }

uint32_t space_channels(uint32_t space) {
  switch (space) {
    case tag("GRAY"): return 1;
    case tag("RGB "): case tag("CMY "): case tag("Lab "): case tag("XYZ "): case tag("Luv "): case tag("YCbr"): case tag("Yxy "): case tag("HSV "):
    case tag("HLS "): return 3;
    case tag("CMYK"): return 4;
    default: break;
  }
  // "2CLR" .. "FCLR"
  const uint32_t n = space >> 24;
  if ((space & 0x00FFFFFF) == ((uint32_t('C') << 16) | (uint32_t('L') << 8) | 'R')) {
    if (n >= '2' && n <= '9') return n - '0';
    if (n >= 'A' && n <= 'F') return n - 'A' + 10;
  }
  return 0;
}

// D50 XYZ to linear sRGB (Bradford adapted to D65).
void xyz_to_srgb(const double* xyz, Color* out) {
  const double r = 3.1338561 * xyz[0] - 1.6168667 * xyz[1] - 0.4906146 * xyz[2];
  const double g = -0.9787684 * xyz[0] + 1.9161415 * xyz[1] + 0.0334540 * xyz[2];
  const double b = 0.0719453 * xyz[0] - 0.2289914 * xyz[1] + 1.4052427 * xyz[2];
  out->r = linear_to_srgb(clamp01(r));
  out->g = linear_to_srgb(clamp01(g));
  out->b = linear_to_srgb(clamp01(b));
}

void lab_to_xyz(const double* lab, double* xyz) {
  const double fy = (lab[0] + 16) / 116, fx = fy + lab[1] / 500, fz = fy - lab[2] / 200;
  auto f = [](double t) { return t > 6.0 / 29 ? t * t * t : 3 * (6.0 / 29) * (6.0 / 29) * (t - 4.0 / 29); };
  xyz[0] = 0.9642 * f(fx);
  xyz[1] = 1.0 * f(fy);
  xyz[2] = 0.8249 * f(fz);
}

// Multilinear interpolation in a grid of `in` dimensions (grid[i] points each) with `out` values per point; `sample(index, k)` reads one.
template <class Sample>
void interpolate(uint32_t in, const uint32_t* grid, uint32_t out, const double* x, Sample&& sample, double* result) {
  uint32_t base[IccProfile::kMaxChannels];
  double frac[IccProfile::kMaxChannels];
  uint64_t stride[IccProfile::kMaxChannels];
  uint64_t s = 1;
  for (uint32_t i = in; i > 0; --i) {   // the first input varies slowest
    stride[i - 1] = s;
    s *= grid[i - 1];
  }
  for (uint32_t i = 0; i < in; ++i) {
    const double p = clamp01(x[i]) * (grid[i] - 1);
    uint32_t b = static_cast<uint32_t>(p);
    if (b >= grid[i] - 1) b = grid[i] > 1 ? grid[i] - 2 : 0;
    base[i] = b;
    frac[i] = grid[i] > 1 ? p - b : 0;
  }
  for (uint32_t k = 0; k < out; ++k) result[k] = 0;
  for (uint32_t corner = 0; corner < (1u << in); ++corner) {
    double w = 1;
    uint64_t index = 0;
    for (uint32_t i = 0; i < in; ++i) {
      const bool hi = (corner >> i) & 1;
      if (hi && grid[i] < 2) {
        w = 0;
        break;
      }
      w *= hi ? frac[i] : 1 - frac[i];
      index += (base[i] + (hi ? 1 : 0)) * stride[i];
    }
    if (w == 0) continue;
    for (uint32_t k = 0; k < out; ++k) result[k] += w * sample(index * out + k);
  }
}

double table_lookup(ConstByteView d, uint64_t at, uint32_t entries, bool wide, double x) {
  if (entries < 2) return x;
  const double p = clamp01(x) * (entries - 1);
  uint32_t i = static_cast<uint32_t>(p);
  if (i >= entries - 1) i = entries - 2;
  const double f = p - i;
  const double a = wide ? be16_at(d, at + 2ull * i) / 65535.0 : u8_at(d, at + i) / 255.0;
  const double b = wide ? be16_at(d, at + 2ull * (i + 1)) / 65535.0 : u8_at(d, at + i + 1) / 255.0;
  return a + (b - a) * f;
}

// The size of a 'curv' or 'para' element (0 if it is neither or does not fit).
uint32_t curve_size(ConstByteView d, uint32_t at) {
  const uint32_t type = be32_at(d, at);
  if (type == tag("curv")) {
    const uint64_t n = be32_at(d, uint64_t{at} + 8);
    const uint64_t size = 12 + 2 * n;
    return size <= d.size() - (at < d.size() ? at : d.size()) && size < 0x7FFFFFFF ? static_cast<uint32_t>(size) : 0;
  }
  if (type == tag("para")) {
    static const uint8_t kParams[5] = {1, 3, 4, 5, 7};
    const uint32_t f = be16_at(d, uint64_t{at} + 8);
    if (f > 4) return 0;
    const uint32_t size = 12 + 4u * kParams[f];
    return uint64_t{at} + size <= d.size() ? size : 0;
  }
  return 0;
}

}  // namespace

double srgb_to_linear(double v) {
  v = clamp01(v);
  return v <= 0.04045 ? v / 12.92 : fmath::pow((v + 0.055) / 1.055, 2.4);
}
double linear_to_srgb(double v) {
  v = clamp01(v);
  return v <= 0.0031308 ? v * 12.92 : 1.055 * fmath::pow(v, 1 / 2.4) - 0.055;
}

uint32_t premultiplied(const Color& c, double opacity) {
  const double a = clamp01(c.a) * clamp01(opacity);
  const uint32_t A = static_cast<uint32_t>(a * 255 + 0.5);
  const uint32_t R = static_cast<uint32_t>(clamp01(c.r) * a * 255 + 0.5), G = static_cast<uint32_t>(clamp01(c.g) * a * 255 + 0.5),
                 B = static_cast<uint32_t>(clamp01(c.b) * a * 255 + 0.5);
  return (A << 24) | (R << 16) | (G << 8) | B;
}

double IccProfile::curve(const Curve& c, double x) const {
  const ConstByteView d = bytes();
  if (c.size == 0) return x;
  const uint32_t type = be32_at(d, c.offset);
  x = clamp01(x);
  if (type == tag("curv")) {
    const uint32_t n = be32_at(d, uint64_t{c.offset} + 8);
    if (n == 0) return x;
    if (n == 1) return x > 0 ? fmath::pow(x, be16_at(d, uint64_t{c.offset} + 12) / 256.0) : 0;
    return table_lookup(d, uint64_t{c.offset} + 12, n, true, x);
  }
  const uint32_t f = be16_at(d, uint64_t{c.offset} + 8);
  double p[7] = {};
  static const uint8_t kParams[5] = {1, 3, 4, 5, 7};
  for (uint32_t i = 0; i < kParams[f > 4 ? 0 : f]; ++i) p[i] = s15_at(d, uint64_t{c.offset} + 12 + 4 * i);
  auto powr = [](double b, double e) { return b > 0 ? fmath::pow(b, e) : 0.0; };
  switch (f) {
    case 0: return clamp01(powr(x, p[0]));
    case 1: return clamp01(p[1] != 0 && x >= -p[2] / p[1] ? powr(p[1] * x + p[2], p[0]) : 0);
    case 2: return clamp01(p[1] != 0 && x >= -p[2] / p[1] ? powr(p[1] * x + p[2], p[0]) + p[3] : p[3]);
    case 3: return clamp01(x >= p[4] ? powr(p[1] * x + p[2], p[0]) : p[3] * x);
    case 4: return clamp01(x >= p[4] ? powr(p[1] * x + p[2], p[0]) + p[5] : p[3] * x + p[6]);
    default: return x;
  }
}

bool IccProfile::parse(ConstByteView profile) {
  kind_ = Kind::None;
  data_.clear();
  if (profile.size() < 132 || profile.size() > (64u << 20)) [[unlikely]] return false;
  if (!data_.append(profile)) [[unlikely]] return false;
  const ConstByteView d = bytes();
  const uint32_t size = be32_at(d, 0);
  if (size < 132 || size > d.size() || be32_at(d, 36) != tag("acsp")) [[unlikely]] return false;
  channels_ = space_channels(be32_at(d, 16));
  if (channels_ == 0 || channels_ > kMaxChannels) [[unlikely]] return false;
  const uint32_t pcs = be32_at(d, 20);
  lab_pcs_ = pcs == tag("Lab ");
  if (!lab_pcs_ && pcs != tag("XYZ ")) [[unlikely]] return false;
  const uint32_t count = be32_at(d, 128);
  if (count > 1000 || 132ull + 12ull * count > size) [[unlikely]] return false;
  auto find = [&](uint32_t sig, uint32_t* offset, uint32_t* length) {
    for (uint32_t i = 0; i < count; ++i) {
      const uint64_t e = 132ull + 12ull * i;
      if (be32_at(d, e) != sig) continue;
      const uint32_t o = be32_at(d, e + 4), l = be32_at(d, e + 8);
      if (o < 128 || l < 12 || uint64_t{o} + l > size) return false;
      *offset = o;
      *length = l;
      return true;
    }
    return false;
  };
  uint32_t o = 0, l = 0;
  if (find(tag("A2B0"), &o, &l)) {
    const uint32_t type = be32_at(d, o);
    const uint32_t in = u8_at(d, uint64_t{o} + 8), out = u8_at(d, uint64_t{o} + 9);
    if (in != channels_ || out != 3) [[unlikely]] return false;
    if (type == tag("mft1") || type == tag("mft2")) {
      const bool wide = type == tag("mft2");
      const uint64_t grid = u8_at(d, uint64_t{o} + 10);
      const uint64_t n = wide ? be16_at(d, uint64_t{o} + 48) : 256, m = wide ? be16_at(d, uint64_t{o} + 50) : 256;
      uint64_t points = 1;
      for (uint32_t i = 0; i < in; ++i) {
        points *= grid;
        if (points > (16u << 20)) [[unlikely]] return false;
      }
      const uint64_t w = wide ? 2 : 1;
      const uint64_t need = (wide ? 52 : 48) + w * (in * n + points * out + out * m);
      if (grid < 2 || n < 2 || m < 2 || need > l) [[unlikely]] return false;
      kind_ = wide ? Kind::Lut16 : Kind::Lut8;
    } else if (type == tag("mAB ")) {
      // Each of the offsets must point at what it names inside the element.
      for (uint32_t k = 0; k < 5; ++k)
        if (be32_at(d, uint64_t{o} + 12 + 4 * k) >= l) [[unlikely]] return false;
      if (be32_at(d, uint64_t{o} + 12) == 0) [[unlikely]] return false;   // B curves are required
      const uint32_t clut = be32_at(d, uint64_t{o} + 24);
      if (clut) {
        uint64_t points = 1;
        for (uint32_t i = 0; i < in; ++i) {
          const uint32_t g = u8_at(d, uint64_t{o} + clut + i);
          if (g < 1) [[unlikely]] return false;
          points *= g;
          if (points > (16u << 20)) [[unlikely]] return false;
        }
        const uint32_t precision = u8_at(d, uint64_t{o} + clut + 16);
        if ((precision != 1 && precision != 2) || clut + 20ull + points * out * precision > l) [[unlikely]] return false;
      } else if (in != out) [[unlikely]] {
        return false;
      }
      kind_ = Kind::LutAtoB;
    } else {
      return true;   // (a table type this cannot evaluate: the naive conversion is used)
    }
    lut_ = o;
    lut_size_ = l;
    return true;
  }
  if (channels_ == 3 && be32_at(d, 16) == tag("RGB ")) {
    static const uint32_t kXyz[3] = {tag("rXYZ"), tag("gXYZ"), tag("bXYZ")}, kTrc[3] = {tag("rTRC"), tag("gTRC"), tag("bTRC")};
    for (uint32_t i = 0; i < 3; ++i) {
      if (!find(kXyz[i], &o, &l) || l < 20 || be32_at(d, o) != tag("XYZ ")) return true;
      for (uint32_t k = 0; k < 3; ++k) matrix_[3 * k + i] = s15_at(d, uint64_t{o} + 8 + 4 * k);
      if (!find(kTrc[i], &o, &l) || curve_size(d, o) == 0 || curve_size(d, o) > l) return true;
      trc_[i] = Curve{o, curve_size(d, o)};
    }
    kind_ = Kind::Matrix;
    return true;
  }
  if (channels_ == 1 && find(tag("kTRC"), &o, &l) && curve_size(d, o) != 0 && curve_size(d, o) <= l) {
    trc_[0] = Curve{o, curve_size(d, o)};
    kind_ = Kind::Gray;
  }
  return true;
}

bool IccProfile::to_pcs(const double* in, double* pcs) const {
  const ConstByteView d = bytes();
  const uint64_t o = lut_;
  if (kind_ == Kind::Lut8 || kind_ == Kind::Lut16) {
    const bool wide = kind_ == Kind::Lut16;
    const uint32_t ni = channels_, no = 3, grid = u8_at(d, o + 10);
    const uint32_t n = wide ? be16_at(d, o + 48) : 256, m = wide ? be16_at(d, o + 50) : 256;
    const uint64_t w = wide ? 2 : 1;
    const uint64_t in_tables = o + (wide ? 52 : 48);
    uint64_t points = 1;
    for (uint32_t i = 0; i < ni; ++i) points *= grid;
    const uint64_t clut = in_tables + w * ni * n, out_tables = clut + w * points * no;
    double x[kMaxChannels];
    for (uint32_t i = 0; i < ni; ++i) x[i] = table_lookup(d, in_tables + w * i * n, n, wide, in[i]);
    uint32_t grids[kMaxChannels];
    for (uint32_t i = 0; i < ni; ++i) grids[i] = grid;
    double y[3];
    interpolate(ni, grids, no, x, [&](uint64_t k) { return wide ? be16_at(d, clut + 2 * k) / 65535.0 : u8_at(d, clut + k) / 255.0; }, y);
    for (uint32_t k = 0; k < 3; ++k) y[k] = table_lookup(d, out_tables + w * k * m, m, wide, y[k]);
    if (lab_pcs_) {
      const double s = wide ? 65535.0 / 65280.0 : 1.0;
      pcs[0] = y[0] * s * 100;
      pcs[1] = y[1] * s * 255 - 128;
      pcs[2] = y[2] * s * 255 - 128;
    } else {
      for (uint32_t k = 0; k < 3; ++k) pcs[k] = y[k] * 65535.0 / 32768.0;
    }
    return true;
  }
  if (kind_ == Kind::LutAtoB) {
    const uint32_t ni = channels_, no = 3;
    double v[kMaxChannels];
    for (uint32_t i = 0; i < ni; ++i) v[i] = clamp01(in[i]);
    auto run_curves = [&](uint32_t offset, uint32_t count) {
      uint32_t at = lut_ + offset;
      for (uint32_t i = 0; i < count; ++i) {
        const uint32_t size = curve_size(d, at);
        if (size == 0 || at + uint64_t{size} > uint64_t{lut_} + lut_size_) return false;
        v[i] = curve(Curve{at, size}, v[i]);
        at += (size + 3) & ~3u;
      }
      return true;
    };
    const uint32_t b = be32_at(d, o + 12), mat = be32_at(d, o + 16), mc = be32_at(d, o + 20), clut = be32_at(d, o + 24), a = be32_at(d, o + 28);
    if (a && !run_curves(a, ni)) return false;
    if (clut) {
      uint32_t grids[kMaxChannels];
      for (uint32_t i = 0; i < ni; ++i) grids[i] = u8_at(d, o + clut + i);
      const uint32_t precision = u8_at(d, o + clut + 16);
      const uint64_t data = o + clut + 20;
      double y[3];
      interpolate(ni, grids, no, v, [&](uint64_t k) { return precision == 2 ? be16_at(d, data + 2 * k) / 65535.0 : u8_at(d, data + k) / 255.0; }, y);
      for (uint32_t k = 0; k < 3; ++k) v[k] = y[k];
    }
    if (mc && !run_curves(mc, no)) return false;
    if (mat) {
      double y[3];
      for (uint32_t r = 0; r < 3; ++r)
        y[r] = s15_at(d, o + mat + 4 * (3 * r)) * v[0] + s15_at(d, o + mat + 4 * (3 * r + 1)) * v[1] + s15_at(d, o + mat + 4 * (3 * r + 2)) * v[2] + s15_at(d, o + mat + 36 + 4 * r);
      for (uint32_t k = 0; k < 3; ++k) v[k] = clamp01(y[k]);
    }
    if (!run_curves(b, no)) return false;
    if (lab_pcs_) {
      pcs[0] = v[0] * 100;
      pcs[1] = v[1] * 255 - 128;
      pcs[2] = v[2] * 255 - 128;
    } else {
      for (uint32_t k = 0; k < 3; ++k) pcs[k] = v[k] * 65535.0 / 32768.0;
    }
    return true;
  }
  if (kind_ == Kind::Matrix) {
    double lin[3];
    for (uint32_t i = 0; i < 3; ++i) lin[i] = curve(trc_[i], in[i]);
    for (uint32_t r = 0; r < 3; ++r) pcs[r] = matrix_[3 * r] * lin[0] + matrix_[3 * r + 1] * lin[1] + matrix_[3 * r + 2] * lin[2];
    return true;
  }
  if (kind_ == Kind::Gray) {
    const double y = curve(trc_[0], in[0]);
    pcs[0] = 0.9642 * y;
    pcs[1] = y;
    pcs[2] = 0.8249 * y;
    return true;
  }
  return false;
}

Color IccProfile::to_srgb(const double* in) const {
  Color c;
  double pcs[3];
  if (kind_ != Kind::None && to_pcs(in, pcs)) {
    double xyz[3];
    if (lab_pcs_ && kind_ != Kind::Matrix && kind_ != Kind::Gray) lab_to_xyz(pcs, xyz);
    else for (uint32_t k = 0; k < 3; ++k) xyz[k] = pcs[k];
    xyz_to_srgb(xyz, &c);
    return c;
  }
  // The naive conversion of device colours.
  if (channels_ == 1) {
    c.r = c.g = c.b = clamp01(in[0]);
  } else if (channels_ == 4) {
    const double k = clamp01(in[3]);
    c.r = (1 - clamp01(in[0])) * (1 - k);
    c.g = (1 - clamp01(in[1])) * (1 - k);
    c.b = (1 - clamp01(in[2])) * (1 - k);
  } else if (channels_ >= 3) {
    c.r = clamp01(in[0]);
    c.g = clamp01(in[1]);
    c.b = clamp01(in[2]);
  }
  return c;
}

Status parse_color(StringView text, IProfileSource* profiles, Color* out) {
  text = text.trimmed();
  if (text.starts_with("sc#")) {
    StringView rest = text.substr(3);
    double v[4];
    uint32_t n = 0;
    while (n < 4 && parse_number(&rest, &v[n])) ++n;
    if (!rest.trimmed().empty() || (n != 3 && n != 4)) [[unlikely]] return Status::Damaged;
    const double* rgb = n == 4 ? v + 1 : v;
    out->a = n == 4 ? clamp01(v[0]) : 1;
    out->r = linear_to_srgb(rgb[0]);
    out->g = linear_to_srgb(rgb[1]);
    out->b = linear_to_srgb(rgb[2]);
    return Status::Ok;
  }
  if (text.starts_with('#')) {
    const StringView hex = text.substr(1);
    if (hex.size() != 6 && hex.size() != 8) [[unlikely]] return Status::Damaged;
    uint32_t value = 0;
    for (const char c : hex) {
      const char l = static_cast<char>(c | 0x20);
      const int dgt = uint32_t(c - '0') < 10 ? c - '0' : uint32_t(l - 'a') < 6 ? l - 'a' + 10 : -1;
      if (dgt < 0) [[unlikely]] return Status::Damaged;
      value = value << 4 | static_cast<uint32_t>(dgt);
    }
    if (hex.size() == 6) value |= 0xFF000000u;
    out->a = (value >> 24) / 255.0;
    out->r = ((value >> 16) & 255) / 255.0;
    out->g = ((value >> 8) & 255) / 255.0;
    out->b = (value & 255) / 255.0;
    return Status::Ok;
  }
  if (text.starts_with("ContextColor ")) {
    StringView rest = text.substr(13).trimmed();
    const uint64_t space = rest.find(' ');
    if (space == StringView::npos) [[unlikely]] return Status::Damaged;
    const StringView uri = rest.first(space);
    rest = rest.substr(space + 1);
    double v[1 + IccProfile::kMaxChannels];
    uint32_t n = 0;
    while (n < 1 + IccProfile::kMaxChannels && parse_number(&rest, &v[n])) ++n;
    if (!rest.trimmed().empty() || n < 2) [[unlikely]] return Status::Damaged;
    const IccProfile* profile = profiles ? profiles->profile(uri) : nullptr;
    if (!profile || profile->channels() != n - 1) [[unlikely]] return Status::Damaged;
    *out = profile->to_srgb(v + 1);
    out->a = clamp01(v[0]);
    return Status::Ok;
  }
  return Status::Damaged;
}

}  // namespace document::xps
