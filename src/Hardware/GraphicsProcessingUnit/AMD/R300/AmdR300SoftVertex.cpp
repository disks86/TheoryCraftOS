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

#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300SoftVertex.hpp"

#if defined(AMD_R300_SOFT_VERTEX)

namespace hardware::amd_r300 {

namespace {

// The point on the edge a -> b where the distance to `plane` is 0 (t = da / (da - db), da >= 0 > db or the reverse).
SoftVertex intersect(const SoftVertex& a, const SoftVertex& b, float da, float db, uint32_t varyings) {
  const float t = da / (da - db);
  SoftVertex r;
  for (uint32_t c = 0; c < 4; ++c) r.clip[c] = a.clip[c] + (b.clip[c] - a.clip[c]) * t;
  for (uint32_t v = 0; v < varyings; ++v) {
    for (uint32_t c = 0; c < 4; ++c) r.varying[v][c] = a.varying[v][c] + (b.varying[v][c] - a.varying[v][c]) * t;
  }
  return r;
}

uint32_t bits_of(float value) { return __builtin_bit_cast(uint32_t, value); }

}  // namespace

float soft_plane_distance(const SoftVertex& v, uint32_t plane) {
  const float x = v.clip[0], y = v.clip[1], z = v.clip[2], w = v.clip[3];
  switch (plane) {
    case 0: return w + x;
    case 1: return w - x;
    case 2: return w + y;
    case 3: return w - y;
    case 4: return z;
    default: return w - z;
  }
}

bool soft_inside(const SoftVertex& v) {
  // NaN compares false: a vertex with a NaN coordinate is outside.
  bool inside = true;
  for (uint32_t plane = 0; plane < kSoftClipPlanes; ++plane) inside &= soft_plane_distance(v, plane) >= 0.0f;
  return inside && v.clip[3] > 0.0f;
}

uint32_t soft_clip_triangle(ArrayView<const SoftVertex> in, uint32_t varyings, ArrayView<SoftVertex> out) {
  if (in.size() != 3 || out.size() < kSoftMaxClipped || varyings > kSoftMaxVaryings) [[unlikely]] return 0;
  SoftVertex buffer[2][kSoftMaxClipped];
  uint32_t count = 3;
  for (uint32_t i = 0; i < 3; ++i) buffer[0][i] = in[i];
  uint32_t current = 0;
  for (uint32_t plane = 0; plane < kSoftClipPlanes && count != 0; ++plane) {
    const SoftVertex* src = buffer[current];
    SoftVertex* dst = buffer[current ^ 1];
    uint32_t made = 0;
    for (uint32_t i = 0; i < count; ++i) {
      const SoftVertex& a = src[i];
      const SoftVertex& b = src[(i + 1) % count];
      const float da = soft_plane_distance(a, plane), db = soft_plane_distance(b, plane);
      const bool a_in = da >= 0.0f, b_in = db >= 0.0f;
      // Sutherland-Hodgman: keep a when inside, add the crossing when the edge leaves or enters. Each plane adds at most one corner to
      // a convex polygon, so `made` stays within kSoftMaxClipped (checked all the same).
      if (a_in) {
        if (made >= kSoftMaxClipped) [[unlikely]] return 0;
        dst[made++] = a;
      }
      if (a_in != b_in) {
        if (made >= kSoftMaxClipped) [[unlikely]] return 0;
        dst[made++] = intersect(a, b, da, db, varyings);
      }
    }
    count = made;
    current ^= 1;
  }
  if (count < 3) return 0;
  // w = 0 can survive only at the origin of all planes: such a polygon has no area to draw.
  for (uint32_t i = 0; i < count; ++i) {
    if (!(buffer[current][i].clip[3] > 0.0f)) return 0;
    out[i] = buffer[current][i];
  }
  return count;
}

bool soft_clip_line(ArrayView<const SoftVertex> in, uint32_t varyings, ArrayView<SoftVertex> out) {
  if (in.size() != 2 || out.size() < 2 || varyings > kSoftMaxVaryings) [[unlikely]] return false;
  SoftVertex a = in[0], b = in[1];
  for (uint32_t plane = 0; plane < kSoftClipPlanes; ++plane) {
    const float da = soft_plane_distance(a, plane), db = soft_plane_distance(b, plane);
    const bool a_in = da >= 0.0f, b_in = db >= 0.0f;
    if (!a_in && !b_in) return false;
    if (a_in && b_in) continue;
    const SoftVertex cut = intersect(a, b, da, db, varyings);
    if (a_in) {
      b = cut;
    } else {
      a = cut;
    }
  }
  if (!(a.clip[3] > 0.0f) || !(b.clip[3] > 0.0f)) return false;
  out[0] = a;
  out[1] = b;
  return true;
}

bool soft_window_vertex(const SoftVertex& v, const SoftViewport& viewport, uint32_t varyings, ArrayView<uint32_t> out) {
  if (varyings > kSoftMaxVaryings || out.size() < soft_window_dwords(varyings) || !(v.clip[3] > 0.0f)) [[unlikely]] return false;
  const float rhw = 1.0f / v.clip[3];
  for (uint32_t c = 0; c < 3; ++c) out[c] = bits_of(v.clip[c] * rhw * viewport.scale[c] + viewport.offset[c]);
  out[3] = bits_of(rhw);
  for (uint32_t n = 0; n < varyings; ++n) {
    for (uint32_t c = 0; c < 4; ++c) out[4 + 4 * n + c] = bits_of(v.varying[n][c]);
  }
  return true;
}

}  // namespace hardware::amd_r300

#endif  // AMD_R300_SOFT_VERTEX
