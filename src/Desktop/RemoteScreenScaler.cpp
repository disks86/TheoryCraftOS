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

#include "Desktop/RemoteScreenScaler.hpp"

namespace desktop {

namespace {

constexpr uint32_t kOpaque = 0xFF000000u;

// (1 - f/256) * p + f/256 * q for 0xRRGGBB pixels, red and blue together in one word and green in another (each channel's product stays
// below 2^16 in its own lane), rounded.
inline uint32_t lerp(uint32_t p, uint32_t q, uint32_t f) {
  const uint32_t g = 256 - f;
  const uint32_t rb = (((p & 0x00FF00FFu) * g + (q & 0x00FF00FFu) * f + 0x00800080u) >> 8) & 0x00FF00FFu;
  const uint32_t gg = (((p & 0x0000FF00u) * g + (q & 0x0000FF00u) * f + 0x00008000u) >> 8) & 0x0000FF00u;
  return rb | gg;
}

inline int64_t clamp64(int64_t v, int64_t low, int64_t high) {
  v = v < low ? low : v;
  return v > high ? high : v;
}

}  // namespace

RemoteScreenScaler::RemoteScreenScaler(allocators::IAllocator& allocator)
    : columns_(allocator), rows_(allocator), sum_r_(allocator), sum_g_(allocator), sum_b_(allocator) {}

void RemoteScreenScaler::fit(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height, uint32_t* out_width, uint32_t* out_height) {
  *out_width = *out_height = 0;
  if (!source_width || !source_height || !width || !height) return;
  const uint64_t sw = source_width, sh = source_height, w = width, h = height;
  uint64_t ow = w, oh = h;
  if (w * sh <= h * sw) {   // (the width is what limits it)
    oh = (2 * sh * w + sw) / (2 * sw);
  } else {
    ow = (2 * sw * h + sh) / (2 * sh);
  }
  *out_width = static_cast<uint32_t>(clamp64(static_cast<int64_t>(ow), 1, static_cast<int64_t>(w)));
  *out_height = static_cast<uint32_t>(clamp64(static_cast<int64_t>(oh), 1, static_cast<int64_t>(h)));
}

bool RemoteScreenScaler::build(Axis* axis, uint32_t source, uint32_t shown, bool averaging) {
  if (!axis->first.resize(shown) || !axis->second.resize(shown) || !axis->weight.resize(shown)) [[unlikely]] return false;
  ArrayView<uint32_t> first = axis->first.view(), second = axis->second.view(), weight = axis->weight.view();
  const uint64_t s = source, d = shown;
  const uint32_t last = source - 1;
  for (uint32_t i = 0; i < shown; ++i) {
    if (averaging) {
      // The source pixels [i * s / d, (i + 1) * s / d): at least one (s >= d).
      const uint32_t start = static_cast<uint32_t>(i * s / d), end = static_cast<uint32_t>((i + 1) * s / d);
      uint32_t count = end - start;
      count += count == 0;
      first[i] = start;
      second[i] = count;
      weight[i] = (1u << 24) / count;
    } else {
      // The centre of shown pixel i, in source pixels (8 fraction bits), less half a pixel: between source pixels a and a + 1.
      int64_t position = static_cast<int64_t>((2 * uint64_t{i} + 1) * s * 256 / (2 * d)) - 128;
      position = position < 0 ? 0 : position;
      uint32_t a = static_cast<uint32_t>(position >> 8), f = static_cast<uint32_t>(position & 255);
      const bool at_end = a >= last;
      a = at_end ? last : a;
      f = at_end ? 0 : f;
      first[i] = a;
      second[i] = a + (a < last);
      weight[i] = f;
    }
  }
  return true;
}

bool RemoteScreenScaler::configure(uint32_t source_width, uint32_t source_height, uint32_t width, uint32_t height) {
  width_ = height_ = 0;
  if (!source_width || !source_height || !width || !height) [[unlikely]] return false;
  averaging_ = width <= source_width && height <= source_height;
  if (!build(&columns_, source_width, width, averaging_) || !build(&rows_, source_height, height, averaging_)) [[unlikely]] return false;
  if (averaging_ && (!sum_r_.resize(width) || !sum_g_.resize(width) || !sum_b_.resize(width))) [[unlikely]] return false;
  source_width_ = source_width;
  source_height_ = source_height;
  width_ = width;
  height_ = height;
  return true;
}

graphics::Rect2D RemoteScreenScaler::affected(const graphics::Rect2D& source) const {
  if (!width_) return {};
  const int64_t x0 = clamp64(source.x, 0, source_width_), y0 = clamp64(source.y, 0, source_height_);
  const int64_t x1 = clamp64(int64_t{source.x} + source.width, 0, source_width_), y1 = clamp64(int64_t{source.y} + source.height, 0, source_height_);
  if (x1 <= x0 || y1 <= y0) return {};
  // A source pixel reaches the shown pixels whose average or blend takes it in: within a source pixel's distance of where it is shown, with a
  // shown pixel to spare for the rounding of the tables.
  const int64_t sw = source_width_, sh = source_height_, w = width_, h = height_;
  const int64_t left = clamp64((x0 - 1) * w / sw - 1, 0, w), right = clamp64(((x1 + 1) * w + sw - 1) / sw + 1, 0, w);
  const int64_t top = clamp64((y0 - 1) * h / sh - 1, 0, h), bottom = clamp64(((y1 + 1) * h + sh - 1) / sh + 1, 0, h);
  return {static_cast<int32_t>(left), static_cast<int32_t>(top), static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top)};
}

void RemoteScreenScaler::source_pixel(int32_t x, int32_t y, int32_t* source_x, int32_t* source_y) const {
  *source_x = *source_y = 0;
  if (!width_) return;
  const uint64_t cx = static_cast<uint64_t>(clamp64(x, 0, int64_t{width_} - 1)), cy = static_cast<uint64_t>(clamp64(y, 0, int64_t{height_} - 1));
  *source_x = static_cast<int32_t>((2 * cx + 1) * source_width_ / (2 * uint64_t{width_}));
  *source_y = static_cast<int32_t>((2 * cy + 1) * source_height_ / (2 * uint64_t{height_}));
}

bool RemoteScreenScaler::scale(ArrayView<const uint32_t> source, uint32_t source_pitch, ArrayView<uint32_t> out, const graphics::Rect2D& area) {
  if (!width_) return false;
  if (source_pitch < source_width_ || source.size() < uint64_t{source_pitch} * (source_height_ - 1) + source_width_ || out.size() < uint64_t{width_} * height_) [[unlikely]]
    return false;
  const uint32_t x0 = static_cast<uint32_t>(clamp64(area.x, 0, width_)), y0 = static_cast<uint32_t>(clamp64(area.y, 0, height_));
  const uint32_t x1 = static_cast<uint32_t>(clamp64(int64_t{area.x} + area.width, 0, width_)), y1 = static_cast<uint32_t>(clamp64(int64_t{area.y} + area.height, 0, height_));
  if (x1 <= x0 || y1 <= y0) return true;
  if (averaging_) average(source, source_pitch, out, x0, x1, y0, y1);
  else blend(source, source_pitch, out, x0, x1, y0, y1);
  return true;
}

void RemoteScreenScaler::average(ArrayView<const uint32_t> source, uint32_t source_pitch, ArrayView<uint32_t> out, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1) {
  const ArrayView<const uint32_t> col_first = columns_.first.view(), col_count = columns_.second.view(), col_inverse = columns_.weight.view();
  const ArrayView<uint64_t> sr = sum_r_.view().subview(x0, x1 - x0), sg = sum_g_.view().subview(x0, x1 - x0), sb = sum_b_.view().subview(x0, x1 - x0);
  for (uint32_t j = y0; j < y1; ++j) {
    const uint32_t row_first = rows_.first[j], row_count = rows_.second[j];
    const uint64_t row_inverse = rows_.weight[j];
    sr.fill(0);
    sg.fill(0);
    sb.fill(0);
    // Each source row of the band once, left to right: every shown column adds up the run of pixels it covers.
    for (uint32_t y = row_first; y < row_first + row_count; ++y) {
      const ArrayView<const uint32_t> row = source.subview(uint64_t{y} * source_pitch, source_width_);
      for (uint32_t i = x0; i < x1; ++i) {
        uint32_t r = 0, g = 0, b = 0;
        for (const uint32_t p : row.subview(col_first[i], col_count[i])) {
          r += (p >> 16) & 0xFF;
          g += (p >> 8) & 0xFF;
          b += p & 0xFF;
        }
        sr[i - x0] += r;
        sg[i - x0] += g;
        sb[i - x0] += b;
      }
    }
    // Divided by the number of pixels through the two reciprocals (2^24 / columns and 2^24 / rows), rounded: a sum is at most 255 times the
    // number of pixels, so the product stays below 2^56, and the result at most 255.
    const ArrayView<uint32_t> line = out.subview(uint64_t{j} * width_, width_);
    for (uint32_t i = x0; i < x1; ++i) {
      const uint64_t scale = col_inverse[i] * row_inverse;
      const uint32_t r = static_cast<uint32_t>((sr[i - x0] * scale + (uint64_t{1} << 47)) >> 48);
      const uint32_t g = static_cast<uint32_t>((sg[i - x0] * scale + (uint64_t{1} << 47)) >> 48);
      const uint32_t b = static_cast<uint32_t>((sb[i - x0] * scale + (uint64_t{1} << 47)) >> 48);
      line[i] = kOpaque | (r << 16) | (g << 8) | b;
    }
  }
}

void RemoteScreenScaler::blend(ArrayView<const uint32_t> source, uint32_t source_pitch, ArrayView<uint32_t> out, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1) {
  const ArrayView<const uint32_t> col_a = columns_.first.view(), col_b = columns_.second.view(), col_f = columns_.weight.view();
  for (uint32_t j = y0; j < y1; ++j) {
    const ArrayView<const uint32_t> top = source.subview(uint64_t{rows_.first[j]} * source_pitch, source_width_);
    const ArrayView<const uint32_t> bottom = source.subview(uint64_t{rows_.second[j]} * source_pitch, source_width_);
    const uint32_t fy = rows_.weight[j];
    const ArrayView<uint32_t> line = out.subview(uint64_t{j} * width_, width_);
    for (uint32_t i = x0; i < x1; ++i) {
      const uint32_t a = col_a[i], b = col_b[i], fx = col_f[i];
      line[i] = kOpaque | lerp(lerp(top[a], top[b], fx), lerp(bottom[a], bottom[b], fx), fy);
    }
  }
}

}  // namespace desktop
