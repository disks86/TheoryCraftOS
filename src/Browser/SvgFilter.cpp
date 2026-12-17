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

#include "Browser/SvgFilter.hpp"
#include "Browser/Css.hpp"
#include "Math/FloatMath.hpp"

namespace browser {

namespace {

using Pixel = SvgFilterRun::Pixel;
using Picture = SvgFilterRun::Picture;
using Area = SvgFilterRun::Area;

constexpr uint32_t kTableSteps = 4096;
constexpr double kPi = 3.14159265358979323846;

constexpr float clamp01(float v) { return v > 0 ? (v < 1 ? v : 1) : 0; }   // (not a number: 0)
constexpr int32_t clamp_int(int32_t v, int32_t low, int32_t high) { return v < low ? low : v > high ? high : v; }
constexpr int32_t least(int32_t a, int32_t b) { return a < b ? a : b; }
constexpr int32_t most(int32_t a, int32_t b) { return a > b ? a : b; }

// A rounded coordinate that fits (a script may ask for anything).
int32_t to_int(double v) { return v >= 1e8 ? 100000000 : v > -1e8 ? static_cast<int32_t>(v < 0 ? v - 0.5 : v + 0.5) : -100000000; }
int32_t floor_int(double v) {
  const int32_t i = v >= 1e8 ? 100000000 : v > -1e8 ? static_cast<int32_t>(v) : -100000000;
  return i - (v < i);
}

// The pixels that a length covers any of: from the one its start is in to the one its end is in. (A hair over an edge is a rounding error.)
int32_t first_pixel(double v) { return floor_int(v + 1.0 / 1024); }
int32_t last_pixel(double v) { return -floor_int(-v + 1.0 / 1024); }

StringView attr(const dom::Node* n, const char* name) {
  StringView v;
  return dom::get_attribute(n, name, &v) ? v.trimmed() : StringView();
}

// Reads the next number of a list (with an exponent; commas and white space between them). False at the end or at something else.
bool next_number(StringView s, uint64_t* at, double* out) {
  uint64_t i = *at;
  while (i < s.size() && (s[i] == ' ' || s[i] == ',' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r' || s[i] == '\f')) ++i;
  const bool negative = i < s.size() && s[i] == '-';
  if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
  double v = 0, part = 1;
  bool digits = false;
  for (; i < s.size() && static_cast<uint8_t>(s[i] - '0') < 10; ++i, digits = true) v = v * 10 + (s[i] - '0');
  if (i < s.size() && s[i] == '.')
    for (++i; i < s.size() && static_cast<uint8_t>(s[i] - '0') < 10; ++i, digits = true) v += (s[i] - '0') * (part /= 10);
  if (!digits) return false;
  if (i + 1 < s.size() && (s[i] == 'e' || s[i] == 'E')) {
    uint64_t k = i + 1;
    const bool down = s[k] == '-';
    if (s[k] == '-' || s[k] == '+') ++k;
    uint32_t power = 0;
    const uint64_t first = k;
    for (; k < s.size() && static_cast<uint8_t>(s[k] - '0') < 10; ++k) power = power < 1000 ? power * 10 + static_cast<uint32_t>(s[k] - '0') : power;
    if (k != first) {
      for (uint32_t p = 0; p < power && p < 320; ++p) v = down ? v / 10 : v * 10;
      i = k;
    }
  }
  *at = i;
  *out = negative ? -v : v;
  return v - v == 0;   // (not infinite)
}

// One or two numbers, as in stdDeviation; the second is the first if there is none.
void number_pair(StringView s, double fallback, double* x, double* y) {
  uint64_t at = 0;
  if (!next_number(s, &at, x)) *x = fallback;
  if (!next_number(s, &at, y)) *y = *x;
}

Pixel scaled(const Pixel& p, float by) { return {p.r * by, p.g * by, p.b * by, p.a * by}; }
Pixel sum(const Pixel& a, const Pixel& b) { return {a.r + b.r, a.g + b.g, a.b + b.b, a.a + b.a}; }
Pixel difference(const Pixel& a, const Pixel& b) { return {a.r - b.r, a.g - b.g, a.b - b.b, a.a - b.a}; }
// `top` over `bottom`.
Pixel over(const Pixel& top, const Pixel& bottom) { return sum(top, scaled(bottom, 1 - top.a)); }
// The colour without the alpha in it.
Pixel plain(const Pixel& p) {
  if (!(p.a > 1.0f / 4096)) return Pixel();
  const float by = 1 / p.a;
  return {clamp01(p.r * by), clamp01(p.g * by), clamp01(p.b * by), clamp01(p.a)};
}
Pixel multiplied(const Pixel& p) { return {p.r * p.a, p.g * p.a, p.b * p.a, p.a}; }
// What arithmetic made of a premultiplied pixel, as one again: alpha is in range, and no colour is above it.
Pixel legal(const Pixel& p) {
  const float a = clamp01(p.a);
  const auto within = [a](float v) { return v > 0 ? (v < a ? v : a) : 0; };
  return {within(p.r), within(p.g), within(p.b), a};
}

float table_at(ArrayView<const float> table, float v) {
  const float at = clamp01(v) * kTableSteps;
  const uint32_t i = static_cast<uint32_t>(at);
  return table[i] + (table[i + 1] - table[i]) * (at - static_cast<float>(i));
}

// How an edge of a picture goes on: nothing is there, the last pixel again, or the other side.
enum : uint8_t { kEdgeNone, kEdgeDuplicate, kEdgeWrap };
uint8_t edge_mode(const dom::Node* n, uint8_t fallback) {
  const StringView v = attr(n, "edgemode");
  if (v.equals("duplicate")) return kEdgeDuplicate;
  if (v.equals("wrap")) return kEdgeWrap;
  return v.equals("none") ? uint8_t{kEdgeNone} : fallback;
}

// Averages over `size` pixels, of which `before` are in front of the pixel. Outside the line there is nothing.
void box_line(ArrayView<const Pixel> in, ArrayView<Pixel> out, int32_t before, int32_t size) {
  const int32_t n = static_cast<int32_t>(in.size());
  const float share = 1.0f / static_cast<float>(size);
  Pixel total;
  for (int32_t i = 0; i < size - before && i < n; ++i) total = sum(total, in[static_cast<uint32_t>(i)]);
  for (int32_t i = 0; i < n; ++i) {
    out[static_cast<uint32_t>(i)] = scaled(total, share);
    const int32_t enters = i - before + size, leaves = i - before;
    if (enters >= 0 && enters < n) total = sum(total, in[static_cast<uint32_t>(enters)]);
    if (leaves >= 0 && leaves < n) total = difference(total, in[static_cast<uint32_t>(leaves)]);
  }
}

// --- Noise: the reference code of the specification (feTurbulence), which every browser follows to the digit.
class Noise {
 public:
  explicit Noise(int64_t seed) {
    int64_t s = seed;
    if (s <= 0) s = -(s % (kM - 1)) + 1;
    if (s > kM - 1) s = kM - 1;
    for (uint32_t k = 0; k < 4; ++k)
      for (uint32_t i = 0; i < kSize; ++i) {
        lattice_[i] = i;
        double v[2];
        for (double& part : v) part = static_cast<double>((s = next(s)) % (2 * kSize) - static_cast<int64_t>(kSize)) / kSize;
        const double length = fmath::sqrt(v[0] * v[0] + v[1] * v[1]);
        for (uint32_t j = 0; j < 2; ++j) gradient_[k][i][j] = length > 0 ? v[j] / length : 0;
      }
    for (uint32_t i = kSize - 1; i > 0; --i) {
      const uint32_t k = lattice_[i], j = static_cast<uint32_t>((s = next(s)) % kSize);
      lattice_[i] = lattice_[j];
      lattice_[j] = k;
    }
    for (uint32_t i = 0; i < kSize + 2; ++i) {
      lattice_[kSize + i] = lattice_[i];
      for (auto& channel : gradient_)
        for (uint32_t j = 0; j < 2; ++j) channel[kSize + i][j] = channel[i][j];
    }
  }

  struct Stitch {
    int32_t width = 0, height = 0, wrap_x = 0, wrap_y = 0;
  };
  double at(uint32_t channel, double x, double y, const Stitch* stitch) const {
    constexpr double kOffset = 4096;
    const double tx = x + kOffset, ty = y + kOffset;
    int32_t bx0 = static_cast<int32_t>(tx), by0 = static_cast<int32_t>(ty);
    int32_t bx1 = bx0 + 1, by1 = by0 + 1;
    const double rx0 = tx - bx0, rx1 = rx0 - 1, ry0 = ty - by0, ry1 = ry0 - 1;
    if (stitch) {
      if (bx0 >= stitch->wrap_x) bx0 -= stitch->width;
      if (bx1 >= stitch->wrap_x) bx1 -= stitch->width;
      if (by0 >= stitch->wrap_y) by0 -= stitch->height;
      if (by1 >= stitch->wrap_y) by1 -= stitch->height;
    }
    const uint32_t i = lattice_[static_cast<uint32_t>(bx0) & 255], j = lattice_[static_cast<uint32_t>(bx1) & 255];
    const uint32_t y0 = static_cast<uint32_t>(by0) & 255, y1 = static_cast<uint32_t>(by1) & 255;
    const auto slope = [&](uint32_t corner, double dx, double dy) { return dx * gradient_[channel][corner][0] + dy * gradient_[channel][corner][1]; };
    const double sx = rx0 * rx0 * (3 - 2 * rx0), sy = ry0 * ry0 * (3 - 2 * ry0);
    const double u0 = slope(lattice_[i + y0], rx0, ry0), v0 = slope(lattice_[j + y0], rx1, ry0);
    const double u1 = slope(lattice_[i + y1], rx0, ry1), v1 = slope(lattice_[j + y1], rx1, ry1);
    const double a = u0 + sx * (v0 - u0), b = u1 + sx * (v1 - u1);
    return a + sy * (b - a);
  }

 private:
  static constexpr uint32_t kSize = 256;
  static constexpr int64_t kM = 2147483647;
  static int64_t next(int64_t s) {
    const int64_t r = 16807 * (s % 127773) - 2836 * (s / 127773);
    return r <= 0 ? r + kM : r;
  }
  uint32_t lattice_[2 * kSize + 2];
  double gradient_[4][2 * kSize + 2][2];
};

// --- Blend modes (Compositing and Blending Level 1): B(backdrop, source) on plain colours.
enum class Blend : uint8_t {
  Normal, Multiply, Screen, Overlay, Darken, Lighten, ColorDodge, ColorBurn, HardLight, SoftLight, Difference, Exclusion, Hue, Saturation, Color, Luminosity
};
Blend blend_mode(StringView v) {
  static constexpr struct {
    StringView name;
    Blend mode;
  } kModes[] = {{"multiply", Blend::Multiply}, {"screen", Blend::Screen}, {"overlay", Blend::Overlay}, {"darken", Blend::Darken}, {"lighten", Blend::Lighten}, {"color-dodge", Blend::ColorDodge},
                {"color-burn", Blend::ColorBurn}, {"hard-light", Blend::HardLight}, {"soft-light", Blend::SoftLight}, {"difference", Blend::Difference}, {"exclusion", Blend::Exclusion},
                {"hue", Blend::Hue}, {"saturation", Blend::Saturation}, {"color", Blend::Color}, {"luminosity", Blend::Luminosity}};
  for (const auto& m : kModes)
    if (v.equals(m.name)) return m.mode;
  return Blend::Normal;
}

float blend_channel(Blend mode, float b, float s) {
  switch (mode) {
    case Blend::Multiply: return b * s;
    case Blend::Screen: return b + s - b * s;
    case Blend::Overlay: return blend_channel(Blend::HardLight, s, b);
    case Blend::Darken: return b < s ? b : s;
    case Blend::Lighten: return b > s ? b : s;
    case Blend::ColorDodge: return b <= 0 ? 0 : s >= 1 ? 1 : clamp01(b / (1 - s));
    case Blend::ColorBurn: return b >= 1 ? 1 : s <= 0 ? 0 : 1 - clamp01((1 - b) / s);
    case Blend::HardLight: return s <= 0.5f ? b * 2 * s : b + (2 * s - 1) - b * (2 * s - 1);
    case Blend::SoftLight: {
      if (s <= 0.5f) return b - (1 - 2 * s) * b * (1 - b);
      const float d = b <= 0.25f ? ((16 * b - 12) * b + 4) * b : static_cast<float>(fmath::sqrt(b));
      return b + (2 * s - 1) * (d - b);
    }
    case Blend::Difference: return b > s ? b - s : s - b;
    case Blend::Exclusion: return b + s - 2 * b * s;
    default: return s;
  }
}

float luminosity(const Pixel& c) { return 0.3f * c.r + 0.59f * c.g + 0.11f * c.b; }
float smallest(const Pixel& c) { return c.r < c.g ? (c.r < c.b ? c.r : c.b) : (c.g < c.b ? c.g : c.b); }
float largest(const Pixel& c) { return c.r > c.g ? (c.r > c.b ? c.r : c.b) : (c.g > c.b ? c.g : c.b); }
Pixel with_luminosity(const Pixel& c, float wanted) {
  const float d = wanted - luminosity(c);
  Pixel p{c.r + d, c.g + d, c.b + d, 1};
  const float l = luminosity(p), low = smallest(p), high = largest(p);
  const auto squeeze = [&](float by) { p = {l + (p.r - l) * by, l + (p.g - l) * by, l + (p.b - l) * by, 1}; };
  if (low < 0 && l > low) squeeze(l / (l - low));
  if (high > 1 && high > l) squeeze((1 - l) / (high - l));
  return p;
}
Pixel with_saturation(const Pixel& c, float wanted) {
  const float low = smallest(c), range = largest(c) - low;
  if (!(range > 0)) return {0, 0, 0, 1};
  const float by = wanted / range;
  return {(c.r - low) * by, (c.g - low) * by, (c.b - low) * by, 1};
}
float saturation(const Pixel& c) { return largest(c) - smallest(c); }

Pixel blend_colors(Blend mode, const Pixel& b, const Pixel& s) {
  switch (mode) {
    case Blend::Hue: return with_luminosity(with_saturation(s, saturation(b)), luminosity(b));
    case Blend::Saturation: return with_luminosity(with_saturation(b, saturation(s)), luminosity(b));
    case Blend::Color: return with_luminosity(s, luminosity(b));
    case Blend::Luminosity: return with_luminosity(b, luminosity(s));
    default: return {blend_channel(mode, b.r, s.r), blend_channel(mode, b.g, s.g), blend_channel(mode, b.b, s.b), 1};
  }
}

// The matrices of the colour functions (Filter Effects, "Filter primitives representing shorthand functions"), rows of r g b a and a constant.
void identity_matrix(double (&m)[20]) {
  for (uint32_t i = 0; i < 20; ++i) m[i] = i % 6 == 0 ? 1 : 0;
}
void set_colors(double (&m)[20], const double (&c)[9]) {
  identity_matrix(m);
  for (uint32_t row = 0; row < 3; ++row)
    for (uint32_t k = 0; k < 3; ++k) m[row * 5 + k] = c[row * 3 + k];
}
void saturate_matrix(double s, double (&m)[20]) {
  set_colors(m, {0.213 + 0.787 * s, 0.715 - 0.715 * s, 0.072 - 0.072 * s, 0.213 - 0.213 * s, 0.715 + 0.285 * s, 0.072 - 0.072 * s, 0.213 - 0.213 * s, 0.715 - 0.715 * s, 0.072 + 0.928 * s});
}
void hue_matrix(double degrees, double (&m)[20]) {
  const double c = fmath::cos(degrees * kPi / 180), s = fmath::sin(degrees * kPi / 180);
  set_colors(m, {0.213 + c * 0.787 - s * 0.213, 0.715 - c * 0.715 - s * 0.715, 0.072 - c * 0.072 + s * 0.928, 0.213 - c * 0.213 + s * 0.143, 0.715 + c * 0.285 + s * 0.140,
                 0.072 - c * 0.072 - s * 0.283, 0.213 - c * 0.213 - s * 0.787, 0.715 - c * 0.715 + s * 0.715, 0.072 + c * 0.928 + s * 0.072});
}

}  // namespace

// --- The run ------------------------------------------------------------------------------------------------------------------------

SvgFilterRun::SvgFilterRun(allocators::IAllocator& allocator, const SvgFilterFrame& frame, ISvgFilterHost& host)
    : allocator_(allocator), frame_(frame), host_(host), to_linear_(allocate_view<float>(allocator, kTableSteps + 2)), to_srgb_(allocate_view<float>(allocator, kTableSteps + 2)), results_(allocator) {
  if (to_linear_.empty() || to_srgb_.empty()) return;
  for (uint32_t i = 0; i <= kTableSteps; ++i) {
    const double v = static_cast<double>(i) / kTableSteps;
    to_linear_[i] = static_cast<float>(v <= 0.04045 ? v / 12.92 : fmath::pow((v + 0.055) / 1.055, 2.4));
    to_srgb_[i] = static_cast<float>(v <= 0.0031308 ? v * 12.92 : 1.055 * fmath::pow(v, 1 / 2.4) - 0.055);
  }
  to_linear_[kTableSteps + 1] = to_srgb_[kTableSteps + 1] = 1;   // (so that the top value has one after it)
}

SvgFilterRun::~SvgFilterRun() {
  release_view(allocator_, to_linear_);
  release_view(allocator_, to_srgb_);
}

float SvgFilterRun::converted(float v, bool to_linear) const { return table_at(to_linear ? to_linear_ : to_srgb_, v); }

SvgFilterRun::Shared SvgFilterRun::make_picture() const {
  Shared picture = Shared::make(allocator_, allocator_, frame_.width, frame_.height);
  return picture && picture->valid() ? picture : Shared();
}

SvgFilterRun::Shared SvgFilterRun::in_space(const Shared& picture, bool from_linear, bool to_linear) const {
  if (!picture || from_linear == to_linear) return picture;
  Shared out = make_picture();
  if (!out) [[unlikely]] return out;
  const ArrayView<const Pixel> in = static_cast<const Picture&>(*picture).all();
  const ArrayView<Pixel> to = out->all();
  for (uint64_t i = 0; i < in.size(); ++i) {
    if (!(in[i].a > 0)) continue;
    const Pixel c = plain(in[i]);
    to[i] = multiplied({converted(c.r, to_linear), converted(c.g, to_linear), converted(c.b, to_linear), c.a});
  }
  return out;
}

Pixel SvgFilterRun::premultiplied(uint32_t color, bool linear) const {
  const auto channel = [&](uint32_t shift) {
    const float v = static_cast<float>((color >> shift) & 255) / 255;
    return linear ? converted(v, true) : v;
  };
  return multiplied({channel(16), channel(8), channel(0), static_cast<float>(color >> 24) / 255});
}

bool SvgFilterRun::begin(const ImageSource& drawn) {
  if (to_linear_.empty() || to_srgb_.empty() || !drawn.valid() || drawn.width != frame_.width || drawn.height != frame_.height) [[unlikely]] return false;
  source_ = make_picture();
  if (!source_) [[unlikely]] return false;
  for (uint32_t y = 0; y < frame_.height; ++y) {
    const ArrayView<const uint32_t> in = drawn.pixels.subview(uint64_t{y} * drawn.pitch, drawn.width);
    const ArrayView<Pixel> out = source_->row(y);
    for (uint32_t x = 0; x < frame_.width; ++x)
      if (in[x] >> 24) out[x] = premultiplied(in[x], false);
  }
  last_ = source_;
  last_linear_ = false;
  return true;
}

bool SvgFilterRun::finish(ArrayView<uint32_t> pixels) const {
  const Shared shown = in_space(last_, last_linear_, false);
  if (!shown || pixels.size() < shown->all().size()) [[unlikely]] return false;
  const ArrayView<const Pixel> in = static_cast<const Picture&>(*shown).all();
  for (uint64_t i = 0; i < in.size(); ++i) {
    const Pixel c = plain(in[i]);
    const auto byte = [](float v) { return static_cast<uint32_t>(v * 255 + 0.5f); };
    pixels[i] = byte(c.a) << 24 | byte(c.r) << 16 | byte(c.g) << 8 | byte(c.b);
  }
  return true;
}

double SvgFilterRun::number(const dom::Node* n, const char* name, double fallback) const {
  uint64_t at = 0;
  double v;
  return next_number(attr(n, name), &at, &v) ? v : fallback;
}

double SvgFilterRun::depth(double v) const {
  const double size = by_box_ ? fmath::sqrt((frame_.bounds.width * frame_.bounds.width + frame_.bounds.height * frame_.bounds.height) / 2) : 1;
  return v * size * (frame_.scale_x + frame_.scale_y) / 2;
}

Area SvgFilterRun::area_of(const FilterBox& user) const {
  const double x0 = (user.x - frame_.origin_x) * frame_.scale_x, y0 = (user.y - frame_.origin_y) * frame_.scale_y;
  const Area a{first_pixel(x0), first_pixel(y0), last_pixel(x0 + user.width * frame_.scale_x), last_pixel(y0 + user.height * frame_.scale_y)};
  const int32_t w = static_cast<int32_t>(frame_.width), h = static_cast<int32_t>(frame_.height);
  return {clamp_int(a.x0, 0, w), clamp_int(a.y0, 0, h), clamp_int(a.x1, 0, w), clamp_int(a.y1, 0, h)};
}

// Where the primitive draws: its x, y, width and height; what it does not say is as in `fallback`. Never outside the region of the filter.
Area SvgFilterRun::subregion(const dom::Node* n, const Area& fallback) const {
  const auto value = [&](const char* name, double view, double box, double box_start, double* out) {
    const StringView v = attr(n, name);
    uint64_t at = 0;
    if (!next_number(v, &at, out)) return false;
    if (v.ends_with('%')) *out *= by_box_ ? 0.01 : view / 100;
    if (by_box_) *out = box_start + *out * box;
    return true;
  };
  double x, y, w, h;
  const FilterBox& b = frame_.bounds;
  const bool has_x = value("x", frame_.view_width, b.width, b.x, &x), has_y = value("y", frame_.view_height, b.height, b.y, &y);
  const double left = has_x ? (x - frame_.origin_x) * frame_.scale_x : fallback.x0, top = has_y ? (y - frame_.origin_y) * frame_.scale_y : fallback.y0;
  const double width = value("width", frame_.view_width, b.width, 0, &w) ? w * frame_.scale_x : fallback.x1 - fallback.x0;
  const double height = value("height", frame_.view_height, b.height, 0, &h) ? h * frame_.scale_y : fallback.y1 - fallback.y0;
  const Area a{first_pixel(left), first_pixel(top), last_pixel(left + width), last_pixel(top + height)};
  return {most(a.x0, region_.x0), most(a.y0, region_.y0), least(a.x1, region_.x1), least(a.y1, region_.y1)};
}

// The picture `in` or `in2` names, in the colour space asked for. False if memory ran out.
bool SvgFilterRun::input(const dom::Node* n, const char* name, bool linear, Input* out) {
  const StringView wanted = attr(n, name);
  out->area = region_;
  out->standard = true;
  const bool alpha = wanted.equals("SourceAlpha");
  if (alpha || wanted.equals("BackgroundImage") || wanted.equals("BackgroundAlpha") || wanted.equals("FillPaint") || wanted.equals("StrokePaint")) {
    out->picture = make_picture();
    out->linear = linear;
    if (!out->picture) [[unlikely]] return false;
    if (!alpha) return true;
    const ArrayView<const Pixel> from = static_cast<const Picture&>(*source_).all();
    const ArrayView<Pixel> to = out->picture->all();
    for (uint64_t i = 0; i < from.size(); ++i) to[i].a = from[i].a;
    return true;
  }
  bool made_linear = false;
  Shared found;
  if (!wanted.equals("SourceGraphic")) {
    for (uint64_t i = results_.count(); i-- > 0 && !found;) {   // (the last one of that name)
      if (wanted.empty() || !results_[i].name.view().equals(wanted)) continue;
      found = results_[i].picture;
      out->area = results_[i].area;
      made_linear = results_[i].linear;
      out->standard = false;
    }
    if (!found && !first_) {   // (no name, or one that is not there: what the primitive before made)
      found = last_;
      out->area = last_area_;
      made_linear = last_linear_;
      out->standard = false;
    }
  }
  if (!found) found = source_;
  out->linear = made_linear;
  out->picture = in_space(found, made_linear, linear);
  return static_cast<bool>(out->picture);
}

bool SvgFilterRun::run_element(const dom::Node* filter, const FilterBox& region) {
  if (!source_) [[unlikely]] return false;
  source_ = in_space(last_, last_linear_, false);   // (what the functions before it in the list made)
  if (!source_) [[unlikely]] return false;
  results_.clear();
  first_ = true;
  by_box_ = attr(filter, "primitiveunits").equals("objectBoundingBox");
  region_ = last_area_ = area_of(region);
  if (region.x > frame_.origin_x || region.y > frame_.origin_y || region_.x1 < static_cast<int32_t>(frame_.width) || region_.y1 < static_cast<int32_t>(frame_.height)) {
    const Shared cut = make_picture();   // (the filter sees what is in its region)
    if (!cut) [[unlikely]] return false;
    for (int32_t y = region_.y0; y < region_.y1 && region_.x1 > region_.x0; ++y) {
      const Slice part(static_cast<uint64_t>(region_.x0), static_cast<uint64_t>(region_.x1 - region_.x0));
      (void)cut->row(static_cast<uint32_t>(y)).subview(part).copy_from(static_cast<const Picture&>(*source_).row(static_cast<uint32_t>(y)).subview(part));
    }
    source_ = cut;
  }
  const auto used_after = [](const dom::Node* primitive, StringView name) {
    for (const dom::Node* n = primitive->next; n; n = n->next) {
      if (!n->is_element()) continue;
      if (attr(n, "in").equals(name) || attr(n, "in2").equals(name)) return true;
      for (const dom::Node* m = n->first_child; m; m = m->next)
        if (m->is_element() && attr(m, "in").equals(name)) return true;
    }
    return false;
  };
  for (const dom::Node* n = filter->first_child; n; n = n->next) {
    if (!n->is_element() || !n->name.view().starts_with("fe")) continue;
    const SvgFilterLook look = host_.filter_look(n);
    Area area;
    Shared made = run_primitive(n, look, &area);
    if (!made) [[unlikely]] return false;
    // only what is in the subregion is kept
    for (int32_t y = 0; y < static_cast<int32_t>(frame_.height); ++y) {
      const ArrayView<Pixel> row = made->row(static_cast<uint32_t>(y));
      if (y < area.y0 || y >= area.y1 || area.x1 <= area.x0) {
        row.fill(Pixel());
        continue;
      }
      row.first(static_cast<uint32_t>(area.x0)).fill(Pixel());
      row.subview(static_cast<uint32_t>(area.x1), row.size() - static_cast<uint32_t>(area.x1)).fill(Pixel());
    }
    last_ = made;
    last_area_ = area;
    last_linear_ = look.linear;
    first_ = false;
    for (uint64_t i = results_.count(); i-- > 0;)
      if (!used_after(n, results_[i].name.view())) results_.remove_at(i);   // (its memory is needed for the next ones)
    const StringView name = attr(n, "result");
    if (name.empty() || !used_after(n, name)) continue;
    Result result(allocator_);
    if (!result.name.assign(name)) [[unlikely]] return false;
    result.picture = made;
    result.area = area;
    result.linear = look.linear;
    if (!results_.push_back(util::move(result))) [[unlikely]] return false;
  }
  if (first_) {   // (a filter without primitives: the element is not there)
    last_ = make_picture();
    last_linear_ = false;
  }
  results_.clear();
  return static_cast<bool>(last_);
}

SvgFilterRun::Shared SvgFilterRun::run_primitive(const dom::Node* n, const SvgFilterLook& look, Area* area) {
  const StringView tag = n->name.view();
  const bool linear = look.linear;
  *area = subregion(n, region_);
  // the ones that make a picture from nothing
  if (tag.equals("feflood")) {
    Shared out = make_picture();
    if (out) out->all().fill(premultiplied(look.flood, linear));
    return out;
  }
  if (tag.equals("feturbulence")) return turbulence(n, *area);
  if (tag.equals("feimage")) return image(n, linear, *area);
  if (tag.equals("femerge")) {
    Shared out = make_picture();
    Area all{1 << 30, 1 << 30, 0, 0};
    bool standard = true, any = false;
    for (const dom::Node* m = n->first_child; m && out; m = m->next) {
      if (!m->is_tag("femergenode")) continue;
      Input in;
      if (!input(m, "in", linear, &in)) [[unlikely]] return Shared();
      standard = any ? standard || in.standard : in.standard;
      any = true;
      all = {least(all.x0, in.area.x0), least(all.y0, in.area.y0), most(all.x1, in.area.x1), most(all.y1, in.area.y1)};
      const ArrayView<const Pixel> top = static_cast<const Picture&>(*in.picture).all();
      const ArrayView<Pixel> to = out->all();
      for (uint64_t i = 0; i < to.size(); ++i) to[i] = over(top[i], to[i]);
    }
    *area = subregion(n, standard ? region_ : all);
    return out;
  }
  Input in, in2;
  if (!input(n, "in", linear, &in)) [[unlikely]] return Shared();
  const bool two = tag.equals("feblend") || tag.equals("fecomposite") || tag.equals("fedisplacementmap");
  if (two && !input(n, "in2", linear, &in2)) [[unlikely]] return Shared();
  // without x, y, width and height a primitive covers what its inputs do; the pictures given to the filter are everywhere in it, and so is what is tiled
  Area covered = in.standard || (two && in2.standard) || tag.equals("fetile") ? region_ : in.area;
  if (two && !in.standard && !in2.standard) covered = {least(in.area.x0, in2.area.x0), least(in.area.y0, in2.area.y0), most(in.area.x1, in2.area.x1), most(in.area.y1, in2.area.y1)};
  *area = subregion(n, covered);
  const Picture& picture = *in.picture;
  if (tag.equals("fegaussianblur")) {
    double x, y;
    number_pair(attr(n, "stddeviation"), 0, &x, &y);
    if (x < 0 || y < 0 || (x == 0 && y == 0)) return blur(picture, in.area, 0, 0, kEdgeNone);
    return blur(picture, in.area, length_x(x), length_y(y), edge_mode(n, kEdgeNone));
  }
  if (tag.equals("feoffset")) return offset(picture, length_x(number(n, "dx", 0)), length_y(number(n, "dy", 0)));
  if (tag.equals("fedropshadow")) {
    double x, y;
    number_pair(attr(n, "stddeviation"), 2, &x, &y);
    return drop_shadow(in.picture, length_x(number(n, "dx", 2)), length_y(number(n, "dy", 2)), x < 0 || y < 0 ? 0 : length_x(x), x < 0 || y < 0 ? 0 : length_y(y), look.flood, linear);
  }
  if (tag.equals("fecolormatrix")) {
    double m[20];
    identity_matrix(m);
    const StringView type = attr(n, "type"), values = attr(n, "values");
    uint64_t at = 0;
    double v;
    if (type.equals("saturate")) saturate_matrix(next_number(values, &at, &v) ? v : 1, m);
    else if (type.equals("hueRotate")) hue_matrix(next_number(values, &at, &v) ? v : 0, m);
    else if (type.equals("luminanceToAlpha")) {
      for (double& x : m) x = 0;
      m[15] = 0.2126, m[16] = 0.7152, m[17] = 0.0722;
    } else {
      double given[20];
      uint32_t count = 0;
      while (count < 20 && next_number(values, &at, &given[count])) ++count;
      for (uint32_t i = 0; i < 20 && count == 20; ++i) m[i] = given[i];
    }
    return color_matrix(picture, m);
  }
  if (tag.equals("fecomponenttransfer")) return component_transfer(n, picture);
  if (tag.equals("fecomposite")) return composite(n, picture, *in2.picture);
  if (tag.equals("feblend")) return blend(attr(n, "mode"), picture, *in2.picture);
  if (tag.equals("femorphology")) return morphology(n, in.picture);
  if (tag.equals("fetile")) return tile(picture, in.area, *area);
  if (tag.equals("fedisplacementmap")) {
    // (the colour space is for the map only: the picture stays in the one it has)
    const Shared own = in_space(in.picture, linear, in.linear);
    if (!own) [[unlikely]] return Shared();
    const Shared moved = displacement(n, *own, *in2.picture);
    return in_space(moved, in.linear, linear);
  }
  if (tag.equals("feconvolvematrix") || tag.equals("fediffuselighting") || tag.equals("fespecularlighting")) {
    bool failed = false;
    Shared out = in_kernel_units(n, look, in, *area, &failed);
    if (out || failed) return out;
  }
  if (tag.equals("feconvolvematrix")) return convolve(n, in.picture, in.area, *area);
  if (tag.equals("fediffuselighting")) return lighting(n, picture, in.area, look, false);
  if (tag.equals("fespecularlighting")) return lighting(n, picture, in.area, look, true);
  return offset(picture, 0, 0);   // (a primitive that is not known does nothing)
}

SvgFilterRun::Shared SvgFilterRun::resampled(const Picture& in, const SvgFilterRun& to, double across, double down) const {
  // What the pixel `i` of the result is made of: the pixels under it, or (where those are larger) the two its middle is between.
  const auto parts = [](uint32_t i, double by, uint32_t size, auto&& use) {
    const auto inside = [size](int32_t k) { return static_cast<uint32_t>(clamp_int(k, 0, static_cast<int32_t>(size) - 1)); };
    if (by > 1) {
      const double start = i * by, end = start + by;
      for (int32_t k = floor_int(start); k < end; ++k) {
        const double from = k > start ? k : start, until = k + 1 < end ? k + 1 : end;
        use(inside(k), static_cast<float>((until - from) / by));
      }
    } else {
      const double middle = (i + 0.5) * by - 0.5;
      const int32_t k = floor_int(middle);
      use(inside(k), static_cast<float>(1 - (middle - k)));
      use(inside(k + 1), static_cast<float>(middle - k));
    }
  };
  const uint32_t w = to.frame_.width, h = to.frame_.height;
  Picture rows(allocator_, w, frame_.height);   // (its rows first, then its columns)
  Shared out = to.make_picture();
  if (!rows.valid() || !out) [[unlikely]] return Shared();
  for (uint32_t y = 0; y < frame_.height; ++y) {
    const ArrayView<const Pixel> from = in.row(y);
    const ArrayView<Pixel> row = rows.row(y);
    for (uint32_t x = 0; x < w; ++x) parts(x, across, frame_.width, [&](uint32_t k, float weight) { row[x] = sum(row[x], scaled(from[k], weight)); });
  }
  for (uint32_t y = 0; y < h; ++y) {
    const ArrayView<Pixel> row = out->row(y);
    parts(y, down, frame_.height, [&](uint32_t k, float weight) {
      const ArrayView<const Pixel> from = static_cast<const Picture&>(rows).row(k);
      for (uint32_t x = 0; x < w; ++x) row[x] = sum(row[x], scaled(from[x], weight));
    });
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::in_kernel_units(const dom::Node* n, const SvgFilterLook& look, const Input& in, const Area& area, bool* failed) const {
  const StringView given = attr(n, "kernelunitlength");
  if (given.empty()) return Shared();
  double x, y;
  number_pair(given, 0, &x, &y);
  const double across = length_x(x), down = length_y(y);   // (pixels of this picture in one of the others)
  const auto same = [](double v) { return v > 1 - 1.0 / 64 && v < 1 + 1.0 / 64; };
  if (!(across > 0) || !(down > 0) || (same(across) && same(down))) return Shared();   // (zero and less: as if it was not there)
  const double w = frame_.width / across, h = frame_.height / down;
  if (!(w * h < static_cast<double>(SvgFilterFrame::kMaxPixels))) return Shared();   // (finer than can be worked with)
  SvgFilterFrame frame = frame_;
  frame.scale_x = frame_.scale_x / across;
  frame.scale_y = frame_.scale_y / down;
  frame.width = static_cast<uint32_t>(-floor_int(-w));
  frame.height = static_cast<uint32_t>(-floor_int(-h));
  if (frame.width == 0) frame.width = 1;
  if (frame.height == 0) frame.height = 1;
  SvgFilterRun coarse(allocator_, frame, host_);
  coarse.by_box_ = by_box_;
  const auto smaller = [&](const Area& a) {
    return Area{clamp_int(floor_int(a.x0 / across), 0, static_cast<int32_t>(frame.width)), clamp_int(floor_int(a.y0 / down), 0, static_cast<int32_t>(frame.height)),
                clamp_int(-floor_int(-a.x1 / across), 0, static_cast<int32_t>(frame.width)), clamp_int(-floor_int(-a.y1 / down), 0, static_cast<int32_t>(frame.height))};
  };
  const Shared small = coarse.to_linear_.empty() || coarse.to_srgb_.empty() ? Shared() : resampled(*in.picture, coarse, across, down);
  Shared made;
  if (small) made = n->is_tag("feconvolvematrix") ? coarse.convolve(n, small, smaller(in.area), smaller(area)) : coarse.lighting(n, *small, smaller(in.area), look, n->is_tag("fespecularlighting"));
  Shared out = made ? coarse.resampled(*made, *this, 1 / across, 1 / down) : Shared();
  *failed = !out;
  return out;
}

bool SvgFilterRun::run_function(const SvgFilterStep& step) {
  by_box_ = false;
  const Shared in = in_space(last_, last_linear_, false);   // (the functions work in sRGB)
  if (!in) [[unlikely]] return false;
  const int32_t w = static_cast<int32_t>(frame_.width), h = static_cast<int32_t>(frame_.height);
  double m[20];
  identity_matrix(m);
  const double keep = 1 - (step.amount < 1 ? step.amount : 1), by = step.amount;
  using Kind = SvgFilterStep::Kind;
  switch (step.kind) {
    case Kind::Blur: last_ = blur(*in, {0, 0, w, h}, length_x(by), length_y(by), kEdgeNone); break;
    case Kind::DropShadow: last_ = drop_shadow(in, length_x(step.dx), length_y(step.dy), length_x(by), length_y(by), step.color, false); break;
    case Kind::Brightness: m[0] = m[6] = m[12] = by; break;
    case Kind::Contrast: m[0] = m[6] = m[12] = by, m[4] = m[9] = m[14] = 0.5 - 0.5 * by; break;
    case Kind::Invert: m[0] = m[6] = m[12] = 1 - 2 * (1 - keep), m[4] = m[9] = m[14] = 1 - keep; break;
    case Kind::Opacity: m[18] = 1 - keep; break;
    case Kind::Saturate: saturate_matrix(by, m); break;
    case Kind::HueRotate: hue_matrix(by, m); break;
    case Kind::Grayscale:
      set_colors(m, {0.2126 + 0.7874 * keep, 0.7152 - 0.7152 * keep, 0.0722 - 0.0722 * keep, 0.2126 - 0.2126 * keep, 0.7152 + 0.2848 * keep, 0.0722 - 0.0722 * keep,
                     0.2126 - 0.2126 * keep, 0.7152 - 0.7152 * keep, 0.0722 + 0.9278 * keep});
      break;
    case Kind::Sepia:
      set_colors(m, {0.393 + 0.607 * keep, 0.769 - 0.769 * keep, 0.189 - 0.189 * keep, 0.349 - 0.349 * keep, 0.686 + 0.314 * keep, 0.168 - 0.168 * keep, 0.272 - 0.272 * keep,
                     0.534 - 0.534 * keep, 0.131 + 0.869 * keep});
      break;
  }
  if (step.kind != Kind::Blur && step.kind != Kind::DropShadow) last_ = color_matrix(*in, m);
  last_linear_ = false;
  return static_cast<bool>(last_);
}

// --- Primitives ---------------------------------------------------------------------------------------------------------------------

// A Gaussian blur, one direction after the other (each pass turns the picture on its side, so that both walk along rows): the true curve for small deviations, and
// three boxes for larger ones, as the specification allows and browsers do.
SvgFilterRun::Shared SvgFilterRun::blur(const Picture& in, const Area& from, double sigma_x, double sigma_y, uint8_t edge) const {
  constexpr double kMostSigma = 1000;
  const double sigmas[2] = {sigma_x < kMostSigma ? sigma_x : kMostSigma, sigma_y < kMostSigma ? sigma_y : kMostSigma};
  Shared out = make_picture();
  Shared turned = Shared::make(allocator_, allocator_, frame_.height, frame_.width);
  if (!out || !turned || !turned->valid()) [[unlikely]] return Shared();
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const Picture& source = pass == 0 ? in : *turned;
    Picture& target = pass == 0 ? *turned : *out;
    const uint32_t length = pass == 0 ? frame_.width : frame_.height, lines = pass == 0 ? frame_.height : frame_.width;
    const double sigma = sigmas[pass] > 0.05 ? sigmas[pass] : 0;
    const int32_t first = pass == 0 ? from.x0 : from.y0, last = pass == 0 ? from.x1 : from.y1;
    const uint32_t pad = sigma > 0 ? static_cast<uint32_t>(3 * sigma) + 4 : 0;
    const uint64_t n = uint64_t{length} + 2 * pad;
    ArrayView<Pixel> memory = allocate_view<Pixel>(allocator_, n * 2);
    if (memory.empty()) [[unlikely]] return Shared();
    ArrayView<Pixel> line = memory.first(n), next = memory.subview(n, n);
    constexpr uint32_t kMostWeights = 8;
    float weights[kMostWeights] = {1};
    const uint32_t reach = sigma > 0 && sigma < 2 ? least(static_cast<int32_t>(3 * sigma) + 1, kMostWeights - 1) : 0;
    if (reach) {
      double total = 1, w[kMostWeights] = {1};
      for (uint32_t i = 1; i <= reach; ++i) total += 2 * (w[i] = fmath::exp(-static_cast<double>(i * i) / (2 * sigma * sigma)));
      for (uint32_t i = 0; i <= reach; ++i) weights[i] = static_cast<float>(w[i] / total);
    }
    for (uint32_t y = 0; y < lines; ++y) {
      const ArrayView<const Pixel> row = source.row(y);
      line.fill(Pixel());
      (void)line.subview(pad, length).copy_from(row);
      if (edge != kEdgeNone && last > first)
        for (uint64_t i = 0; i < n; ++i) {
          const int64_t at = static_cast<int64_t>(i) - pad;
          if (at >= first && at < last) continue;
          const int64_t size = last - first, turn = ((at - first) % size + size) % size;
          line[i] = row[static_cast<uint64_t>(edge == kEdgeWrap ? first + turn : at < first ? first : last - 1)];
        }
      if (reach) {
        for (uint64_t i = pad; i < pad + uint64_t{length}; ++i) {
          Pixel p = scaled(line[i], weights[0]);
          for (uint32_t k = 1; k <= reach; ++k) p = sum(p, scaled(sum(line[i - k], line[i + k]), weights[k]));
          next[i] = p;
        }
        const ArrayView<Pixel> other = line;
        line = next;
        next = other;
      } else if (sigma > 0) {
        const int32_t d = static_cast<int32_t>(sigma * 3 * fmath::sqrt(2 * kPi) / 4 + 0.5), half = d / 2;
        const bool odd = d & 1;
        box_line(line, next, half, d);
        box_line(next, line, odd ? half : half - 1, d);
        box_line(line, next, half, odd ? d : d + 1);
        const ArrayView<Pixel> other = line;
        line = next;
        next = other;
      }
      for (uint32_t x = 0; x < length; ++x) target.row(x)[y] = legal(line[pad + uint64_t{x}]);
    }
    release_view(allocator_, memory);
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::offset(const Picture& in, double dx, double dy) const {
  Shared out = make_picture();
  if (!out) [[unlikely]] return out;
  const int32_t w = static_cast<int32_t>(frame_.width), h = static_cast<int32_t>(frame_.height);
  const int32_t whole_x = floor_int(dx + 1.0 / 512), whole_y = floor_int(dy + 1.0 / 512);
  const float part_x = clamp01(static_cast<float>(dx - whole_x)), part_y = clamp01(static_cast<float>(dy - whole_y));
  const bool exact = part_x < 1.0f / 256 && part_y < 1.0f / 256;
  const auto at = [&](int32_t x, int32_t y) { return x >= 0 && x < w && y >= 0 && y < h ? in.row(static_cast<uint32_t>(y))[static_cast<uint32_t>(x)] : Pixel(); };
  for (int32_t y = 0; y < h; ++y) {
    const ArrayView<Pixel> to = out->row(static_cast<uint32_t>(y));
    for (int32_t x = 0; x < w; ++x) {
      const int32_t sx = x - whole_x, sy = y - whole_y;
      if (sx < 0 || sx > w || sy < 0 || sy > h) continue;
      if (exact) {
        to[static_cast<uint32_t>(x)] = at(sx, sy);
        continue;
      }
      const Pixel upper = sum(scaled(at(sx - 1, sy - 1), part_x), scaled(at(sx, sy - 1), 1 - part_x)), lower = sum(scaled(at(sx - 1, sy), part_x), scaled(at(sx, sy), 1 - part_x));
      to[static_cast<uint32_t>(x)] = sum(scaled(upper, part_y), scaled(lower, 1 - part_y));
    }
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::drop_shadow(const Shared& in, double dx, double dy, double sigma_x, double sigma_y, uint32_t color, bool linear) const {
  const int32_t w = static_cast<int32_t>(frame_.width), h = static_cast<int32_t>(frame_.height);
  const Shared moved = offset(*in, dx, dy);
  if (!moved) [[unlikely]] return moved;
  const Shared soft = blur(*moved, {0, 0, w, h}, sigma_x, sigma_y, kEdgeNone);
  if (!soft) [[unlikely]] return soft;
  const Pixel c = premultiplied(color, linear);
  const ArrayView<Pixel> to = soft->all();
  const ArrayView<const Pixel> top = static_cast<const Picture&>(*in).all();
  for (uint64_t i = 0; i < to.size(); ++i) to[i] = over(top[i], scaled(c, to[i].a));
  return soft;
}

SvgFilterRun::Shared SvgFilterRun::color_matrix(const Picture& in, const double (&m)[20]) const {
  Shared out = make_picture();
  if (!out) [[unlikely]] return out;
  float f[20];
  for (uint32_t i = 0; i < 20; ++i) f[i] = static_cast<float>(m[i]);
  const ArrayView<const Pixel> from = in.all();
  const ArrayView<Pixel> to = out->all();
  const bool nothing_stays = !(f[19] > 0);   // (a transparent pixel stays one)
  for (uint64_t i = 0; i < from.size(); ++i) {
    if (nothing_stays && !(from[i].a > 0)) continue;
    const Pixel c = plain(from[i]);
    const auto row = [&](uint32_t k) { return clamp01(f[k] * c.r + f[k + 1] * c.g + f[k + 2] * c.b + f[k + 3] * c.a + f[k + 4]); };
    to[i] = multiplied({row(0), row(5), row(10), row(15)});
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::component_transfer(const dom::Node* n, const Picture& in) const {
  constexpr uint32_t kSteps = 1024, kMostValues = 256;
  // Every channel's function as a table of its values; a staircase (discrete) is looked up as it is.
  struct Function {
    ArrayView<float> table;
    float steps[kMostValues];
    uint32_t step_count = 0;
    float operator()(float v) const {
      if (step_count) return steps[least(static_cast<int32_t>(v * static_cast<float>(step_count)), static_cast<int32_t>(step_count) - 1)];
      const float at = v * kSteps;
      const uint32_t i = static_cast<uint32_t>(at);
      return table[i] + (table[i + 1] - table[i]) * (at - static_cast<float>(i));
    }
  };
  Shared out = make_picture();
  ArrayView<float> memory = allocate_view<float>(allocator_, 4 * (kSteps + 2));
  UniquePointer<Function> functions[4];
  bool ok = out && !memory.empty();
  static constexpr const char* kNames[4] = {"fefuncr", "fefuncg", "fefuncb", "fefunca"};
  for (uint32_t c = 0; c < 4 && ok; ++c) {
    functions[c] = UniquePointer<Function>::make(allocator_);
    if (!functions[c]) [[unlikely]] {
      ok = false;
      break;
    }
    Function& f = *functions[c];
    f.table = memory.subview(uint64_t{c} * (kSteps + 2), kSteps + 2);
    const dom::Node* e = nullptr;
    for (const dom::Node* k = n->first_child; k; k = k->next)
      if (k->is_tag(kNames[c])) e = k;   // (the last one counts)
    const StringView type = e ? attr(e, "type") : StringView();
    float values[kMostValues];
    uint32_t count = 0;
    if (type.equals("table") || type.equals("discrete")) {
      uint64_t at = 0;
      double v;
      const StringView list = attr(e, "tablevalues");
      while (count < kMostValues && next_number(list, &at, &v)) values[count++] = clamp01(static_cast<float>(v));
    }
    if (type.equals("discrete") && count) {
      f.step_count = count;
      for (uint32_t i = 0; i < count; ++i) f.steps[i] = values[i];
      continue;
    }
    const double slope = e ? number(e, "slope", 1) : 1, intercept = e ? number(e, "intercept", 0) : 0, amplitude = e ? number(e, "amplitude", 1) : 1, exponent = e ? number(e, "exponent", 1) : 1,
                 add = e ? number(e, "offset", 0) : 0;
    for (uint32_t i = 0; i < kSteps + 2; ++i) {
      const double v = i < kSteps ? static_cast<double>(i) / kSteps : 1;
      double y = v;
      if (type.equals("table") && count > 1) {
        const double at = v * (count - 1);
        const uint32_t k = least(static_cast<int32_t>(at), static_cast<int32_t>(count) - 2);
        y = values[k] + (at - k) * (values[k + 1] - values[k]);
      } else if (type.equals("table") && count == 1) {
        y = values[0];
      } else if (type.equals("linear")) {
        y = slope * v + intercept;
      } else if (type.equals("gamma")) {
        y = amplitude * (v > 0 ? fmath::pow(v, exponent) : exponent == 0 ? 1 : exponent > 0 ? 0 : 1e6) + add;
      }
      f.table[i] = clamp01(static_cast<float>(y));
    }
  }
  if (ok) {
    const ArrayView<const Pixel> from = in.all();
    const ArrayView<Pixel> to = out->all();
    for (uint64_t i = 0; i < from.size(); ++i) {
      const Pixel c = plain(from[i]);
      to[i] = multiplied({(*functions[0])(c.r), (*functions[1])(c.g), (*functions[2])(c.b), (*functions[3])(c.a)});
    }
  }
  release_view(allocator_, memory);
  return ok ? out : Shared();
}

SvgFilterRun::Shared SvgFilterRun::composite(const dom::Node* n, const Picture& top, const Picture& bottom) const {
  Shared out = make_picture();
  if (!out) [[unlikely]] return out;
  const StringView op = attr(n, "operator");
  const ArrayView<const Pixel> a = top.all(), b = bottom.all();
  const ArrayView<Pixel> to = out->all();
  if (op.equals("arithmetic")) {
    const float k1 = static_cast<float>(number(n, "k1", 0)), k2 = static_cast<float>(number(n, "k2", 0)), k3 = static_cast<float>(number(n, "k3", 0)), k4 = static_cast<float>(number(n, "k4", 0));
    const auto mix = [=](float x, float y) { return k1 * x * y + k2 * x + k3 * y + k4; };
    for (uint64_t i = 0; i < to.size(); ++i) to[i] = legal({mix(a[i].r, b[i].r), mix(a[i].g, b[i].g), mix(a[i].b, b[i].b), mix(a[i].a, b[i].a)});
    return out;
  }
  // Porter and Duff: how much of each counts is a constant plus a multiple of the other's alpha.
  float top_fixed = 1, top_by = 0, bottom_fixed = 1, bottom_by = -1;   // over
  if (op.equals("in")) top_fixed = 0, top_by = 1, bottom_fixed = 0, bottom_by = 0;
  else if (op.equals("out")) top_by = -1, bottom_fixed = 0, bottom_by = 0;
  else if (op.equals("atop")) top_fixed = 0, top_by = 1;
  else if (op.equals("xor")) top_by = -1;
  else if (op.equals("lighter")) bottom_by = 0;
  for (uint64_t i = 0; i < to.size(); ++i) to[i] = legal(sum(scaled(a[i], top_fixed + top_by * b[i].a), scaled(b[i], bottom_fixed + bottom_by * a[i].a)));
  return out;
}

SvgFilterRun::Shared SvgFilterRun::blend(StringView name, const Picture& top, const Picture& bottom) const {
  Shared out = make_picture();
  if (!out) [[unlikely]] return out;
  const Blend mode = blend_mode(name);
  const ArrayView<const Pixel> s = top.all(), b = bottom.all();
  const ArrayView<Pixel> to = out->all();
  for (uint64_t i = 0; i < to.size(); ++i) {
    to[i] = over(s[i], b[i]);
    if (mode == Blend::Normal || !(s[i].a > 0) || !(b[i].a > 0)) continue;
    const Pixel mixed = blend_colors(mode, plain(b[i]), plain(s[i]));
    const float both = s[i].a * b[i].a;
    const auto channel = [&](float source, float backdrop, float m) { return source * (1 - b[i].a) + backdrop * (1 - s[i].a) + both * m; };
    to[i] = legal({channel(s[i].r, b[i].r, mixed.r), channel(s[i].g, b[i].g, mixed.g), channel(s[i].b, b[i].b, mixed.b), to[i].a});
  }
  return out;
}

// The least (erode) or the most (dilate) of the pixels around each, whose cost does not grow with the radius: every line is cut into pieces as long as the
// window, and a window is the end of one piece and the start of the next.
SvgFilterRun::Shared SvgFilterRun::morphology(const dom::Node* n, const Shared& in) const {
  double rx, ry;
  number_pair(attr(n, "radius"), 0, &rx, &ry);
  if (rx < 0 || ry < 0 || (rx == 0 && ry == 0)) return offset(*in, 0, 0);
  const bool dilate = attr(n, "operator").equals("dilate");
  const auto pick = [dilate](const Pixel& a, const Pixel& b) {
    const auto one = [dilate](float x, float y) { return (x > y) == dilate ? x : y; };
    return Pixel{one(a.r, b.r), one(a.g, b.g), one(a.b, b.b), one(a.a, b.a)};
  };
  Shared out = make_picture(), turned = Shared::make(allocator_, allocator_, frame_.height, frame_.width);
  if (!out || !turned || !turned->valid()) [[unlikely]] return Shared();
  for (uint32_t pass = 0; pass < 2; ++pass) {
    const Picture& source = pass == 0 ? static_cast<const Picture&>(*in) : *turned;
    Picture& target = pass == 0 ? *turned : *out;
    const uint32_t length = pass == 0 ? frame_.width : frame_.height, lines = pass == 0 ? frame_.height : frame_.width;
    const uint32_t r = static_cast<uint32_t>(clamp_int(to_int(pass == 0 ? length_x(rx) : length_y(ry)), 0, static_cast<int32_t>(length)));
    const uint64_t window = 2 * uint64_t{r} + 1, total = length + 2 * uint64_t{r};
    ArrayView<Pixel> memory = allocate_view<Pixel>(allocator_, total * 3);
    if (memory.empty()) [[unlikely]] return Shared();
    const ArrayView<Pixel> line = memory.first(total), head = memory.subview(total, total), tail = memory.subview(2 * total, total);
    line.fill(Pixel());
    for (uint32_t y = 0; y < lines; ++y) {
      (void)line.subview(r, length).copy_from(source.row(y));
      for (uint64_t i = 0; i < total; ++i) head[i] = i % window == 0 ? line[i] : pick(head[i - 1], line[i]);
      for (uint64_t i = total; i-- > 0;) tail[i] = i + 1 == total || (i + 1) % window == 0 ? line[i] : pick(tail[i + 1], line[i]);
      for (uint32_t x = 0; x < length; ++x) target.row(x)[y] = pick(tail[x], head[x + window - 1]);
    }
    release_view(allocator_, memory);
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::tile(const Picture& in, const Area& from, const Area& to) const {
  Shared out = make_picture();
  if (!out || from.empty()) return out;
  const int32_t w = from.x1 - from.x0, h = from.y1 - from.y0;
  for (int32_t y = to.y0; y < to.y1; ++y) {
    const ArrayView<const Pixel> row = in.row(static_cast<uint32_t>(from.y0 + ((y - from.y0) % h + h) % h));
    const ArrayView<Pixel> target = out->row(static_cast<uint32_t>(y));
    for (int32_t x = to.x0; x < to.x1; ++x) target[static_cast<uint32_t>(x)] = row[static_cast<uint32_t>(from.x0 + ((x - from.x0) % w + w) % w)];
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::image(const dom::Node* n, bool linear, const Area& to) {
  Shared out = make_picture();
  StringView address = attr(n, "href");
  if (address.empty()) address = attr(n, "xlink:href");
  if (!out || address.empty() || to.empty()) return out;
  CanvasBitmap bitmap(allocator_, frame_.width, frame_.height);
  if (!bitmap.valid()) [[unlikely]] return Shared();
  if (address.starts_with('#')) {
    // (its user space starts at the corner of the subregion, as in other browsers)
    bitmap.set_transform(make_transform(frame_.scale_x, 0, 0, frame_.scale_y, to.x0, to.y0));
    if (!host_.draw_referenced(address.substr(1), &bitmap)) return out;
  } else {
    media::Image picture(allocator_);
    ImageSource source;
    if (!host_.read_picture(n, address, &picture, &source) || !source.valid()) return out;
    double w = to.x1 - to.x0, h = to.y1 - to.y0, x = to.x0, y = to.y0, sx = 0, sy = 0, sw = source.width, sh = source.height;
    const StringView aspect = attr(n, "preserveaspectratio");
    if (!aspect.starts_with("none")) {
      const double left = aspect.contains("xMin") ? 0 : aspect.contains("xMax") ? 1 : 0.5, top = aspect.contains("YMin") ? 0 : aspect.contains("YMax") ? 1 : 0.5;
      const double by_w = w / sw, by_h = h / sh;
      if (aspect.contains("slice")) {
        const double by = by_w > by_h ? by_w : by_h, seen_w = w / by, seen_h = h / by;
        sx = (sw - seen_w) * left, sy = (sh - seen_h) * top, sw = seen_w, sh = seen_h;
      } else {
        const double by = by_w < by_h ? by_w : by_h;
        x += (w - sw * by) * left, y += (h - sh * by) * top, w = sw * by, h = sh * by;
      }
    }
    if (!bitmap.draw_image(source, sx, sy, sw, sh, x, y, w, h)) [[unlikely]] return Shared();
  }
  const ImageSource drawn = bitmap.snapshot();
  if (!drawn.valid()) return out;
  for (uint32_t y = 0; y < frame_.height; ++y) {
    const ArrayView<const uint32_t> from = drawn.pixels.subview(uint64_t{y} * drawn.pitch, frame_.width);
    const ArrayView<Pixel> row = out->row(y);
    for (uint32_t x = 0; x < frame_.width; ++x)
      if (from[x] >> 24) row[x] = premultiplied(from[x], linear);
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::turbulence(const dom::Node* n, const Area& to) const {
  Shared out = make_picture();
  if (!out) [[unlikely]] return out;
  double fx, fy;
  number_pair(attr(n, "basefrequency"), 0, &fx, &fy);
  const double seed = number(n, "seed", 0);
  const int32_t octaves = clamp_int(to_int(number(n, "numoctaves", 1)), 0, 16);   // (each one halves: more than that change nothing)
  const bool fractal = attr(n, "type").equals("fractalNoise"), stitch = attr(n, "stitchtiles").equals("stitch");
  if (fx < 0 || fy < 0) return out;
  if (by_box_) {   // (what it is measured in is the box)
    fx = frame_.bounds.width > 0 ? fx / frame_.bounds.width : 0;
    fy = frame_.bounds.height > 0 ? fy / frame_.bounds.height : 0;
  }
  const UniquePointer<Noise> noise = UniquePointer<Noise>::make(allocator_, static_cast<int64_t>(clamp_int(static_cast<int32_t>(seed >= 1e8 ? 1e8 : seed > -1e8 ? seed : -1e8), -100000000, 100000000)));
  if (!noise) [[unlikely]] return Shared();
  const double tile_x = frame_.origin_x + to.x0 / frame_.scale_x, tile_y = frame_.origin_y + to.y0 / frame_.scale_y;
  const double tile_w = (to.x1 - to.x0) / frame_.scale_x, tile_h = (to.y1 - to.y0) / frame_.scale_y;
  Noise::Stitch first;
  if (stitch) {   // (frequencies that fit the tile a whole number of times)
    const auto fit = [](double f, double size) {
      if (f == 0 || size <= 0) return f;
      const double low = floor_int(size * f) / size, high = (floor_int(size * f) + (size * f > floor_int(size * f))) / size;
      return low > 0 && f / low < high / f ? low : high;
    };
    fx = fit(fx, tile_w);
    fy = fit(fy, tile_h);
    first.width = to_int(tile_w * fx);
    first.wrap_x = to_int(tile_x * fx) + 4096 + first.width;
    first.height = to_int(tile_h * fy);
    first.wrap_y = to_int(tile_y * fy) + 4096 + first.height;
  }
  const double most_place = 1e6;   // (beyond it the lattice repeats anyway, and the numbers must fit)
  for (int32_t y = to.y0; y < to.y1; ++y) {
    const ArrayView<Pixel> row = out->row(static_cast<uint32_t>(y));
    for (int32_t x = to.x0; x < to.x1; ++x) {
      const double px = frame_.origin_x + (x + 0.5) / frame_.scale_x, py = frame_.origin_y + (y + 0.5) / frame_.scale_y;
      float channel[4];
      for (uint32_t c = 0; c < 4; ++c) {
        double total = 0, vx = px * fx, vy = py * fy, ratio = 1;
        Noise::Stitch at = first;
        for (int32_t octave = 0; octave < octaves; ++octave) {
          if (!(vx < most_place && vx > -4096 && vy < most_place && vy > -4096)) break;
          const double v = noise->at(c, vx, vy, stitch ? &at : nullptr);
          total += (fractal || v >= 0 ? v : -v) / ratio;
          vx *= 2, vy *= 2, ratio *= 2;
          at.width *= 2, at.wrap_x = 2 * at.wrap_x - 4096, at.height *= 2, at.wrap_y = 2 * at.wrap_y - 4096;
        }
        channel[c] = clamp01(static_cast<float>(fractal ? (total + 1) / 2 : total));
      }
      row[static_cast<uint32_t>(x)] = multiplied({channel[0], channel[1], channel[2], channel[3]});
    }
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::displacement(const dom::Node* n, const Picture& in, const Picture& map) const {
  Shared out = make_picture();
  if (!out) [[unlikely]] return out;
  const double scale = number(n, "scale", 0), by_x = length_x(scale), by_y = length_y(scale);
  const auto selector = [&](const char* name) {
    const StringView v = attr(n, name);
    return v.equals("R") ? 0 : v.equals("G") ? 1 : v.equals("B") ? 2 : 3;
  };
  const auto channel = [](const Pixel& p, int which) { return which == 0 ? p.r : which == 1 ? p.g : which == 2 ? p.b : p.a; };
  const int in_x = selector("xchannelselector"), in_y = selector("ychannelselector");
  const int32_t w = static_cast<int32_t>(frame_.width), h = static_cast<int32_t>(frame_.height);
  for (int32_t y = 0; y < h; ++y) {
    const ArrayView<const Pixel> guide = map.row(static_cast<uint32_t>(y));
    const ArrayView<Pixel> to = out->row(static_cast<uint32_t>(y));
    for (int32_t x = 0; x < w; ++x) {
      const Pixel m = plain(guide[static_cast<uint32_t>(x)]);
      const int32_t sx = to_int(x + by_x * (static_cast<double>(channel(m, in_x)) - 0.5)), sy = to_int(y + by_y * (static_cast<double>(channel(m, in_y)) - 0.5));
      if (sx >= 0 && sx < w && sy >= 0 && sy < h) to[static_cast<uint32_t>(x)] = in.row(static_cast<uint32_t>(sy))[static_cast<uint32_t>(sx)];
    }
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::convolve(const dom::Node* n, const Shared& in, const Area& from, const Area& to) const {
  constexpr int32_t kMostOrder = 16;
  double ox, oy;
  number_pair(attr(n, "order"), 3, &ox, &oy);
  const int32_t columns = to_int(ox), rows = to_int(oy);
  const auto as_it_is = [&] { return offset(*in, 0, 0); };   // (a mistake in the attributes turns the primitive off)
  if (columns < 1 || rows < 1 || columns > kMostOrder || rows > kMostOrder || columns != ox || rows != oy) return as_it_is();
  float kernel[kMostOrder * kMostOrder];
  const uint32_t wanted = static_cast<uint32_t>(columns * rows);
  uint32_t count = 0;
  uint64_t at = 0;
  double v, total = 0;
  const StringView list = attr(n, "kernelmatrix");
  while (count <= wanted && next_number(list, &at, &v)) {
    if (count < wanted) kernel[count] = static_cast<float>(v);
    total += v;
    ++count;
  }
  if (count != wanted) return as_it_is();
  double divisor = number(n, "divisor", 0);
  if (divisor == 0) divisor = total != 0 ? total : 1;
  const float bias = static_cast<float>(number(n, "bias", 0));
  const int32_t target_x = to_int(number(n, "targetx", columns / 2)), target_y = to_int(number(n, "targety", rows / 2));
  if (target_x < 0 || target_x >= columns || target_y < 0 || target_y >= rows) return as_it_is();
  for (uint32_t i = 0; i < wanted; ++i) kernel[i] = static_cast<float>(kernel[i] / divisor);
  const bool keep_alpha = attr(n, "preservealpha").equals("true");
  const uint8_t edge = edge_mode(n, kEdgeDuplicate);
  Shared out = make_picture();
  if (!out || from.empty()) return out;
  const int32_t w = from.x1 - from.x0, h = from.y1 - from.y0;
  const Picture& source = *in;
  const auto pixel = [&](int32_t x, int32_t y) {
    if (x < from.x0 || x >= from.x1 || y < from.y0 || y >= from.y1) {
      if (edge == kEdgeNone) return Pixel();
      x = edge == kEdgeDuplicate ? clamp_int(x, from.x0, from.x1 - 1) : from.x0 + ((x - from.x0) % w + w) % w;
      y = edge == kEdgeDuplicate ? clamp_int(y, from.y0, from.y1 - 1) : from.y0 + ((y - from.y0) % h + h) % h;
    }
    const Pixel p = source.row(static_cast<uint32_t>(y))[static_cast<uint32_t>(x)];
    return keep_alpha ? plain(p) : p;
  };
  for (int32_t y = to.y0; y < to.y1; ++y) {
    const ArrayView<Pixel> row = out->row(static_cast<uint32_t>(y));
    for (int32_t x = to.x0; x < to.x1; ++x) {
      Pixel p;
      for (int32_t i = 0; i < rows; ++i)
        for (int32_t j = 0; j < columns; ++j) {
          const float k = kernel[(rows - 1 - i) * columns + (columns - 1 - j)];
          if (k != 0) p = sum(p, scaled(pixel(x - target_x + j, y - target_y + i), k));
        }
      const float own = source.row(static_cast<uint32_t>(y))[static_cast<uint32_t>(x)].a;
      if (keep_alpha) {
        row[static_cast<uint32_t>(x)] = multiplied({clamp01(p.r + bias * own), clamp01(p.g + bias * own), clamp01(p.b + bias * own), own});
      } else {
        const float add = bias * own;
        row[static_cast<uint32_t>(x)] = legal({p.r + add, p.g + add, p.b + add, p.a + add});
      }
    }
  }
  return out;
}

SvgFilterRun::Shared SvgFilterRun::lighting(const dom::Node* n, const Picture& in, const Area& from, const SvgFilterLook& look, bool specular) const {
  struct Vector {
    double x = 0, y = 0, z = 0;
    double dot(const Vector& o) const { return x * o.x + y * o.y + z * o.z; }
    Vector unit() const {
      const double length = fmath::sqrt(x * x + y * y + z * z);
      return length > 0 ? Vector{x / length, y / length, z / length} : Vector();
    }
  };
  Shared out = make_picture();
  if (!out || from.empty()) return out;
  const dom::Node* source = nullptr;
  for (const dom::Node* k = n->first_child; k && !source; k = k->next)
    if (k->is_tag("fedistantlight") || k->is_tag("fepointlight") || k->is_tag("fespotlight")) source = k;
  if (!source) {   // (no light: diffuse light is black, specular light is nothing)
    if (!specular) out->all().fill({0, 0, 0, 1});
    return out;
  }
  const bool distant = source->is_tag("fedistantlight"), spot = source->is_tag("fespotlight");
  const double surface = number(n, "surfacescale", 1) * (frame_.scale_x + frame_.scale_y) / 2, constant = number(n, specular ? "specularconstant" : "diffuseconstant", 1);
  const double exponent = number(n, "specularexponent", 1);
  Vector place, aim;
  double focus = 1, cone = -2;
  if (distant) {
    const double azimuth = number(source, "azimuth", 0) * kPi / 180, elevation = number(source, "elevation", 0) * kPi / 180;
    place = {fmath::cos(azimuth) * fmath::cos(elevation), fmath::sin(azimuth) * fmath::cos(elevation), fmath::sin(elevation)};
  } else {
    place = {place_x(number(source, "x", 0)), place_y(number(source, "y", 0)), depth(number(source, "z", 0))};
  }
  if (spot) {
    const Vector at{place_x(number(source, "pointsatx", 0)), place_y(number(source, "pointsaty", 0)), depth(number(source, "pointsatz", 0))};
    aim = Vector{at.x - place.x, at.y - place.y, at.z - place.z}.unit();
    focus = number(source, "specularexponent", 1);
    uint64_t start = 0;
    double angle;
    if (next_number(attr(source, "limitingconeangle"), &start, &angle)) cone = fmath::cos((angle < 0 ? -angle : angle) * kPi / 180);
  }
  const uint32_t opaque = look.lighting | 0xFF000000u;
  const Pixel color = premultiplied(opaque, look.linear);
  for (int32_t y = from.y0; y < from.y1; ++y) {
    const int32_t above = most(y - 1, from.y0), below = least(y + 1, from.y1 - 1);
    const ArrayView<const Pixel> rows[3] = {in.row(static_cast<uint32_t>(above)), in.row(static_cast<uint32_t>(y)), in.row(static_cast<uint32_t>(below))};
    const ArrayView<Pixel> to = out->row(static_cast<uint32_t>(y));
    const double weight_above = above < y, weight_below = below > y, span_y = below - above;
    for (int32_t x = from.x0; x < from.x1; ++x) {
      const uint32_t left = static_cast<uint32_t>(most(x - 1, from.x0)), right = static_cast<uint32_t>(least(x + 1, from.x1 - 1)), here = static_cast<uint32_t>(x);
      const double weight_left = left < here, weight_right = right > here, span_x = right - left;
      const auto h = [&](uint32_t row, uint32_t column) { return static_cast<double>(rows[row][column].a); };
      // The slope of the surface by Sobel's weights; at an edge, with the pixels there are. (The specification's table of nine cases in one formula.)
      Vector normal{0, 0, 1};
      if (span_x > 0)
        normal.x = -surface * 2 / ((2 + weight_above + weight_below) * span_x) *
                   (weight_above * (h(0, right) - h(0, left)) + 2 * (h(1, right) - h(1, left)) + weight_below * (h(2, right) - h(2, left)));
      if (span_y > 0)
        normal.y = -surface * 2 / ((2 + weight_left + weight_right) * span_y) *
                   (weight_left * (h(2, left) - h(0, left)) + 2 * (h(2, here) - h(0, here)) + weight_right * (h(2, right) - h(0, right)));
      normal = normal.unit();
      const Vector light = distant ? place : Vector{place.x - (x + 0.5), place.y - (y + 0.5), place.z - surface * h(1, here)}.unit();
      double strength = constant;
      if (spot) {
        const double toward = -light.dot(aim);
        constexpr double kSoftEdge = 0.016;   // (of the cone, as in other browsers: the specification asks for a smooth one)
        const double inside = (toward - cone) / kSoftEdge;
        strength *= toward <= 0 || inside <= 0 ? 0 : fmath::pow(toward, focus) * (inside < 1 ? inside : 1);
      }
      if (specular) {
        const double facing = normal.dot(Vector{light.x, light.y, light.z + 1}.unit());
        strength *= facing > 0 ? fmath::pow(facing, exponent) : 0;
      } else {
        const double facing = normal.dot(light);
        strength *= facing > 0 ? facing : 0;
      }
      const float by = static_cast<float>(strength < 1e6 ? strength : 1e6);
      const Pixel lit{clamp01(color.r * by), clamp01(color.g * by), clamp01(color.b * by), 1};
      to[here] = specular ? Pixel{lit.r, lit.g, lit.b, largest(lit)} : lit;
    }
  }
  return out;
}

// --- The filter property ------------------------------------------------------------------------------------------------------------

bool parse_filter_function(StringView name, StringView arguments, uint32_t current_color, double em, SvgFilterStep* out) {
  using Kind = SvgFilterStep::Kind;
  const StringView args = arguments.trimmed();
  const auto length = [em](StringView text, double* v) {
    uint64_t at = 0;
    if (!next_number(text, &at, v)) return false;
    const StringView unit = text.substr(at);
    static constexpr struct {
      StringView unit;
      double pixels;
    } kUnits[] = {{"", 1}, {"px", 1}, {"pt", 4.0 / 3}, {"pc", 16}, {"in", 96}, {"cm", 96 / 2.54}, {"mm", 96 / 25.4}, {"rem", 16}};
    if (unit.equals_ignore_case("em")) return *v *= em, true;
    for (const auto& u : kUnits)
      if (unit.equals_ignore_case(u.unit)) return *v *= u.pixels, true;
    return false;
  };
  *out = SvgFilterStep();
  if (name.equals_ignore_case("blur")) {
    out->kind = Kind::Blur;
    return args.empty() || (length(args, &out->amount) && out->amount >= 0);
  }
  if (name.equals_ignore_case("drop-shadow")) {
    out->kind = Kind::DropShadow;
    out->color = current_color;
    double lengths[3] = {0, 0, 0};
    uint32_t count = 0;
    for (uint64_t i = 0; i < args.size();) {   // (lengths and a colour, which may be a function with spaces in it)
      while (i < args.size() && args[i] == ' ') ++i;
      const uint64_t start = i;
      uint32_t open = 0;
      for (; i < args.size() && (args[i] != ' ' || open); ++i) open += (args[i] == '(') - (args[i] == ')' && open);
      const StringView word = args.substr(start, i - start);
      double v;
      if (word.empty() || word.equals_ignore_case("currentcolor")) continue;
      if (count < 3 && length(word, &v)) lengths[count++] = v;
      else if (!parse_css_color_alpha(word, &out->color)) return false;
    }
    out->dx = lengths[0], out->dy = lengths[1], out->amount = lengths[2];
    return count >= 2 && out->amount >= 0;
  }
  if (name.equals_ignore_case("hue-rotate")) {
    out->kind = Kind::HueRotate;
    if (args.empty()) return true;
    uint64_t at = 0;
    if (!next_number(args, &at, &out->amount)) return false;
    const StringView unit = args.substr(at);
    if (unit.equals_ignore_case("rad")) out->amount *= 180 / kPi;
    else if (unit.equals_ignore_case("grad")) out->amount *= 0.9;
    else if (unit.equals_ignore_case("turn")) out->amount *= 360;
    else if (!unit.equals_ignore_case("deg") && !(unit.empty() && out->amount == 0)) return false;
    return true;
  }
  static constexpr struct {
    StringView name;
    Kind kind;
  } kAmounts[] = {{"brightness", Kind::Brightness}, {"contrast", Kind::Contrast}, {"grayscale", Kind::Grayscale}, {"invert", Kind::Invert}, {"opacity", Kind::Opacity}, {"saturate", Kind::Saturate}, {"sepia", Kind::Sepia}};
  for (const auto& k : kAmounts) {
    if (!name.equals_ignore_case(k.name)) continue;
    out->kind = k.kind;
    out->amount = 1;
    if (args.empty()) return true;
    uint64_t at = 0;
    if (!next_number(args, &at, &out->amount) || out->amount < 0) return false;
    const StringView unit = args.substr(at);
    if (unit.equals("%")) out->amount /= 100;
    return unit.empty() || unit.equals("%");
  }
  return false;
}

}  // namespace browser
