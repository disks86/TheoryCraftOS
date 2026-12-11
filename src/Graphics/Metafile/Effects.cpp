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

#include "Graphics/Metafile/Effects.hpp"

namespace graphics::metafile {

namespace {

struct Guid {
  uint32_t a;
  uint16_t b, c;
  uint8_t d[8];
};
constexpr struct {
  Guid guid;
  EffectKind kind;
} kEffects[] = {
    {{0x633C80A4, 0x1843, 0x482B, {0x9E, 0xF2, 0xBE, 0x28, 0x34, 0xC5, 0xFD, 0xD4}}, EffectKind::Blur},
    {{0xD3A1DBE1, 0x8EC4, 0x4C17, {0x9F, 0x4C, 0xEA, 0x97, 0xAD, 0x1C, 0x34, 0x3D}}, EffectKind::BrightnessContrast},
    {{0x537E597D, 0x251E, 0x48DA, {0x96, 0x64, 0x29, 0xCA, 0x49, 0x6B, 0x70, 0xF8}}, EffectKind::ColorBalance},
    {{0xDD6A0022, 0x58E4, 0x4A67, {0x9D, 0x9B, 0xD4, 0x8E, 0xB8, 0x81, 0xA5, 0x3D}}, EffectKind::ColorCurve},
    {{0xA7CE72A9, 0x0F7F, 0x40D7, {0xB3, 0xCC, 0xD0, 0xC0, 0x2D, 0x5C, 0x32, 0x12}}, EffectKind::ColorLookupTable},
    {{0x718F2615, 0x7933, 0x40E3, {0xA5, 0x11, 0x5F, 0x68, 0xFE, 0x14, 0xDD, 0x74}}, EffectKind::ColorMatrix},
    {{0x8B2DD6C3, 0xEB07, 0x4D87, {0xA5, 0xF0, 0x71, 0x08, 0xE2, 0x6A, 0x9C, 0x5F}}, EffectKind::HueSaturationLightness},
    {{0x99C354EC, 0x2A31, 0x4F3A, {0x8C, 0x34, 0x17, 0xA8, 0x03, 0xB3, 0x3A, 0x25}}, EffectKind::Levels},
    {{0x74D29D05, 0x69A4, 0x4266, {0x95, 0x49, 0x3C, 0xC5, 0x28, 0x36, 0xB6, 0x32}}, EffectKind::RedEyeCorrection},
    {{0x63CBF3EE, 0xC526, 0x402C, {0x8F, 0x71, 0x62, 0xC5, 0x40, 0xBF, 0x51, 0x42}}, EffectKind::Sharpen},
    {{0x1077AF00, 0x2848, 0x4441, {0x94, 0x89, 0x44, 0xAD, 0x4C, 0x2D, 0x7A, 0x2C}}, EffectKind::Tint},
};

double read_f(ByteReader& r) {
  const float f = __builtin_bit_cast(float, r.le32());
  return f == f ? double(f) : 0;
}

uint32_t clamp8(double v) { return v <= 0 ? 0 : v >= 255 ? 255 : static_cast<uint32_t>(v + 0.5); }

// Every pixel's straight colour through `f(r, g, b, a)` (values 0 to 255, changed in place).
template <typename F>
void each_pixel(Bitmap* image, F f) {
  for (uint32_t& p : image->pixels) {
    const uint32_t s = unpremultiply(p);
    double c[4] = {double((s >> 16) & 0xFF), double((s >> 8) & 0xFF), double(s & 0xFF), double(s >> 24)};
    f(c);
    p = premultiply(clamp8(c[3]) << 24 | clamp8(c[0]) << 16 | clamp8(c[1]) << 8 | clamp8(c[2]));
  }
}

// One box blur pass of radius `r` along rows (horizontal) or columns, premultiplied channels.
bool box_pass(Bitmap* image, uint32_t r, bool horizontal, List<uint32_t>& line) {
  const uint32_t w = image->width, h = image->height;
  const uint32_t length = horizontal ? w : h, lines = horizontal ? h : w;
  if (!line.resize(length)) [[unlikely]] return false;
  ArrayView<uint32_t> px = image->pixels.view();
  for (uint32_t l = 0; l < lines; ++l) {
    const auto at = [&](uint32_t i) -> uint32_t& { return horizontal ? px[uint64_t{l} * w + i] : px[uint64_t{i} * w + l]; };
    for (uint32_t i = 0; i < length; ++i) line[i] = at(i);
    uint32_t sum[4] = {0, 0, 0, 0};
    const auto add = [&](int64_t i, int32_t sign) {
      if (i < 0 || i >= int64_t(length)) return;
      const uint32_t v = line[uint64_t(i)];
      for (int c = 0; c < 4; ++c) sum[c] += static_cast<uint32_t>(sign) * ((v >> (8 * c)) & 0xFF);
    };
    for (int64_t i = -int64_t(r); i <= int64_t(r); ++i) add(i, 1);
    const uint32_t n = 2 * r + 1;
    for (uint32_t i = 0; i < length; ++i) {
      uint32_t out = 0;
      for (int c = 0; c < 4; ++c) out |= ((sum[c] + n / 2) / n) << (8 * c);
      at(i) = out;
      add(int64_t(i) + r + 1, 1);
      add(int64_t(i) - int64_t(r), -1);
    }
  }
  return true;
}

bool blur(Bitmap* image, double radius) {
  // Three box passes of width w approximate a Gaussian of variance (w^2 - 1) / 4 each: sigma = radius / 2.
  const double sigma = radius / 2;
  const uint32_t r = static_cast<uint32_t>(dsqrt(4 * sigma * sigma + 1) / 2);
  if (r == 0) return true;
  List<uint32_t> line(image->allocator());
  for (int pass = 0; pass < 3; ++pass)
    if (!box_pass(image, r, true, line) || !box_pass(image, r, false, line)) [[unlikely]] return false;
  return true;
}

void rgb_to_hsl(const double* c, double* h, double* s, double* l) {
  const double r = c[0] / 255, g = c[1] / 255, b = c[2] / 255;
  const double mx = dmax(r, dmax(g, b)), mn = dmin(r, dmin(g, b));
  *l = (mx + mn) / 2;
  if (mx - mn < 1e-12) {
    *h = 0, *s = 0;
    return;
  }
  const double d = mx - mn;
  *s = *l > 0.5 ? d / (2 - mx - mn) : d / (mx + mn);
  if (mx == r) *h = (g - b) / d + (g < b ? 6 : 0);
  else if (mx == g) *h = (b - r) / d + 2;
  else *h = (r - g) / d + 4;
  *h *= 60;
}

void hsl_to_rgb(double h, double s, double l, double* c) {
  const auto hue = [](double p, double q, double t) {
    t = dmod(t, 1);
    if (t < 1.0 / 6) return p + (q - p) * 6 * t;
    if (t < 0.5) return q;
    if (t < 2.0 / 3) return p + (q - p) * (2.0 / 3 - t) * 6;
    return p;
  };
  if (s <= 0) {
    c[0] = c[1] = c[2] = l * 255;
    return;
  }
  const double q = l < 0.5 ? l * (1 + s) : l + s - l * s, p = 2 * l - q, hh = h / 360;
  c[0] = hue(p, q, hh + 1.0 / 3) * 255, c[1] = hue(p, q, hh) * 255, c[2] = hue(p, q, hh - 1.0 / 3) * 255;
}

}  // namespace

EffectKind effect_from_guid(ConstByteView g) {
  if (g.size() < 16) return EffectKind::None;
  ByteReader r(g);
  Guid v;
  v.a = r.le32(), v.b = r.le16(), v.c = r.le16();
  for (uint8_t& b : v.d) b = r.u8();
  for (const auto& e : kEffects) {
    bool same = e.guid.a == v.a && e.guid.b == v.b && e.guid.c == v.c;
    for (int i = 0; i < 8 && same; ++i) same = e.guid.d[i] == v.d[i];
    if (same) return e.kind;
  }
  return EffectKind::None;
}

bool apply_effect(EffectKind kind, ConstByteView params, Bitmap* image, uint32_t* grown) {
  *grown = 0;
  if (!image->view().valid()) [[unlikely]] return false;
  ByteReader r(params);
  switch (kind) {
    case EffectKind::Blur: {
      const double radius = read_f(r);
      const uint32_t expand = r.le32();
      if (!r.ok() || !(radius >= 0) || radius > 255) [[unlikely]] return false;
      if (expand) {
        const uint32_t g = static_cast<uint32_t>(dceil(radius));
        Bitmap bigger(image->allocator());
        if (!bigger.create(image->width + 2 * g, image->height + 2 * g)) [[unlikely]] return false;
        for (uint32_t y = 0; y < image->height; ++y)
          (void)bigger.pixels.view().subview(uint64_t(y + g) * bigger.width + g, image->width).copy_from(image->pixels.view().subview(uint64_t{y} * image->width, image->width));
        image->pixels.clear();
        if (!image->pixels.append(bigger.pixels.view())) [[unlikely]] return false;
        image->width = bigger.width;
        image->height = bigger.height;
        *grown = g;
      }
      return blur(image, radius);
    }
    case EffectKind::Sharpen: {
      const double radius = read_f(r), amount = read_f(r);
      if (!r.ok() || !(radius >= 0) || radius > 255 || !(amount >= 0) || amount > 100) [[unlikely]] return false;
      Bitmap soft(image->allocator());
      if (!soft.create(image->width, image->height) || !(void(soft.pixels.view().copy_from(image->pixels.view())), blur(&soft, radius))) [[unlikely]]
        return false;
      const double k = amount / 100;
      ArrayView<uint32_t> px = image->pixels.view();
      for (uint64_t i = 0; i < px.size(); ++i) {
        const uint32_t a = px[i], b = soft.pixels[i];
        uint32_t out = a & 0xFF000000u;
        const uint32_t alpha = a >> 24;
        for (int c = 0; c < 3; ++c) {
          const double va = (a >> (8 * c)) & 0xFF, vb = (b >> (8 * c)) & 0xFF;
          out |= static_cast<uint32_t>(dclamp(va + (va - vb) * k, 0, alpha) + 0.5) << (8 * c);
        }
        px[i] = out;
      }
      return true;
    }
    case EffectKind::Tint: {
      const int32_t hue = static_cast<int32_t>(r.le32()), amount = static_cast<int32_t>(r.le32());
      if (!r.ok() || hue < -180 || hue > 180 || amount < -100 || amount > 100) [[unlikely]] return false;
      double tint[3];
      hsl_to_rgb(dmod(hue + (amount < 0 ? 180 : 0), 360), 1, 0.5, tint);
      const double k = (amount < 0 ? -amount : amount) / 100.0;
      each_pixel(image, [&](double* c) {
        const double luma = 0.299 * c[0] + 0.587 * c[1] + 0.114 * c[2];
        const double tl = 0.299 * tint[0] + 0.587 * tint[1] + 0.114 * tint[2];
        for (int i = 0; i < 3; ++i) c[i] += (tint[i] - tl + luma - c[i]) * k;
      });
      return true;
    }
    case EffectKind::BrightnessContrast: {
      const int32_t brightness = static_cast<int32_t>(r.le32()), contrast = static_cast<int32_t>(r.le32());
      if (!r.ok() || brightness < -255 || brightness > 255 || contrast < -100 || contrast > 100) [[unlikely]] return false;
      const double k = 1 + contrast / 100.0;
      each_pixel(image, [&](double* c) {
        for (int i = 0; i < 3; ++i) c[i] = (c[i] + brightness - 127.5) * k + 127.5;
      });
      return true;
    }
    case EffectKind::HueSaturationLightness: {
      const int32_t hue = static_cast<int32_t>(r.le32()), sat = static_cast<int32_t>(r.le32()), light = static_cast<int32_t>(r.le32());
      if (!r.ok() || hue < -180 || hue > 180 || sat < -100 || sat > 100 || light < -100 || light > 100) [[unlikely]] return false;
      each_pixel(image, [&](double* c) {
        double h, s, l;
        rgb_to_hsl(c, &h, &s, &l);
        h = dmod(h + hue, 360);
        s = sat >= 0 ? s + (1 - s) * sat / 100.0 : s * (1 + sat / 100.0);
        l = light >= 0 ? l + (1 - l) * light / 100.0 : l * (1 + light / 100.0);
        hsl_to_rgb(h, dclamp(s, 0, 1), dclamp(l, 0, 1), c);
      });
      return true;
    }
    case EffectKind::ColorMatrix: {
      double m[25];
      for (double& v : m) v = read_f(r);
      if (!r.ok()) [[unlikely]] return false;
      each_pixel(image, [&](double* c) {
        const double in[5] = {c[0] / 255, c[1] / 255, c[2] / 255, c[3] / 255, 1};
        double out[4];
        for (int j = 0; j < 4; ++j) {
          out[j] = 0;
          for (int i = 0; i < 5; ++i) out[j] += in[i] * m[i * 5 + j];
        }
        for (int j = 0; j < 4; ++j) c[j] = out[j] * 255;
      });
      return true;
    }
    case EffectKind::ColorLookupTable: {
      const ConstByteView t = r.take(1024);
      if (!r.ok()) [[unlikely]] return false;
      each_pixel(image, [&](double* c) {   // tables: blue, green, red, alpha
        c[2] = t[uint32_t(c[2])], c[1] = t[256 + uint32_t(c[1])], c[0] = t[512 + uint32_t(c[0])], c[3] = t[768 + uint32_t(c[3])];
      });
      return true;
    }
    case EffectKind::ColorBalance: {
      const int32_t cr = static_cast<int32_t>(r.le32()), mg = static_cast<int32_t>(r.le32()), yb = static_cast<int32_t>(r.le32());
      if (!r.ok() || cr < -100 || cr > 100 || mg < -100 || mg > 100 || yb < -100 || yb > 100) [[unlikely]] return false;
      each_pixel(image, [&](double* c) {
        c[0] += cr * 2.55, c[1] += mg * 2.55, c[2] += yb * 2.55;
      });
      return true;
    }
    case EffectKind::Levels: {
      const int32_t highlight = static_cast<int32_t>(r.le32()), midtone = static_cast<int32_t>(r.le32()), shadow = static_cast<int32_t>(r.le32());
      if (!r.ok() || highlight < 0 || highlight > 100 || midtone < -100 || midtone > 100 || shadow < 0 || shadow > 100) [[unlikely]] return false;
      const double lo = shadow * 2.55, hi = highlight * 2.55;
      const double gamma = fmath::pow(2.0, -midtone / 100.0);
      uint8_t table[256];
      for (uint32_t v = 0; v < 256; ++v) {
        const double t = hi > lo ? dclamp((v - lo) / (hi - lo), 0, 1) : (v >= hi ? 1 : 0);
        table[v] = static_cast<uint8_t>(clamp8(fmath::pow(t > 0 ? t : 1e-12, gamma) * 255 * (t > 0)));
      }
      each_pixel(image, [&](double* c) {
        for (int i = 0; i < 3; ++i) c[i] = table[clamp8(c[i])];
      });
      return true;
    }
    case EffectKind::ColorCurve: {
      const uint32_t adjustment = r.le32(), channel = r.le32();
      const int32_t intensity = static_cast<int32_t>(r.le32());
      if (!r.ok() || adjustment > 7 || channel > 3) [[unlikely]] return false;
      // The range of the intensity: exposure, density, contrast, highlight, shadow, midtone -100..100 (exposure -255..255), saturations 0..255.
      const int32_t lo = adjustment == 0 ? -255 : adjustment >= 6 ? 0 : -100, hi = adjustment == 0 ? 255 : adjustment >= 6 ? 255 : 100;
      if (intensity < lo || intensity > hi) [[unlikely]] return false;
      uint8_t table[256];
      for (uint32_t v = 0; v < 256; ++v) {
        const double x = v / 255.0;
        double y = x;
        switch (adjustment) {
          case 0: y = x * fmath::pow(2.0, intensity / 85.0); break;                       // exposure (stops)
          case 1: y = fmath::pow(x > 0 ? x : 1e-12, fmath::pow(2.0, intensity / 50.0)) * (x > 0); break;   // density
          case 2: y = (x - 0.5) * (1 + intensity / 100.0) + 0.5; break;                   // contrast
          case 3: y = x + (x > 0.5 ? (x - 0.5) * 2 : 0) * intensity / 200.0; break;      // highlight
          case 4: y = x + (x < 0.5 ? (0.5 - x) * 2 : 0) * intensity / 200.0; break;      // shadow
          case 5: y = fmath::pow(x > 0 ? x : 1e-12, fmath::pow(2.0, -intensity / 100.0)) * (x > 0); break;   // midtone
          case 6: y = dmin(1, x * 255.0 / (intensity > 0 ? intensity : 1)); break;        // white saturation: intensity maps to white
          default: y = intensity >= 255 ? 0 : dmax(0, (x * 255.0 - intensity) / (255.0 - intensity)); break;   // black saturation
        }
        table[v] = static_cast<uint8_t>(clamp8(y * 255));
      }
      each_pixel(image, [&](double* c) {
        for (int i = 0; i < 3; ++i)
          if (channel == 0 || channel == uint32_t(i + 1)) c[i] = table[clamp8(c[i])];
      });
      return true;
    }
    case EffectKind::RedEyeCorrection: {
      const uint32_t areas = r.le32();
      if (!r.ok() || areas > (1u << 16) || uint64_t{areas} * 16 > r.remaining()) [[unlikely]] return false;
      for (uint32_t k = 0; k < areas; ++k) {
        const int32_t left = int32_t(r.le32()), top = int32_t(r.le32()), right = int32_t(r.le32()), bottom = int32_t(r.le32());
        for (int32_t y = top < 0 ? 0 : top; y < bottom && y < int32_t(image->height); ++y) {
          for (int32_t x = left < 0 ? 0 : left; x < right && x < int32_t(image->width); ++x) {
            uint32_t& p = image->pixels[uint64_t(y) * image->width + uint32_t(x)];
            const uint32_t s = unpremultiply(p);
            const uint32_t red = (s >> 16) & 0xFF, green = (s >> 8) & 0xFF, blue = s & 0xFF;
            if (red > green + 40 && red > blue + 40) p = premultiply((s & 0xFF00FFFFu) | (((green + blue) / 2) << 16));
          }
        }
      }
      return r.ok();
    }
    default:
      return false;
  }
}

}  // namespace graphics::metafile
