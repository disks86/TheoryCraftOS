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

#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Vertex.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Commands.hpp"

namespace hardware::intel_gen3 {

namespace {

constexpr float kMinW = 1.0e-6f;                 // the w > 0 plane, a little inside so that 1/w stays finite
constexpr float kCoordinateLimit = 2048.0f;      // 11.7: window coordinates stay inside 0 to 2048
constexpr uint32_t kMaxChunkStart = 0x1FFFF;     // 11.11
constexpr uint32_t kMaxChunkCount = 0x1FFFF;

bool finite(float v) { return v == v && v - v == 0.0f; }   // not NaN, not infinite
float clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }
float minf(float a, float b) { return a < b ? a : b; }
float maxf(float a, float b) { return a > b ? a : b; }

bool source_ok(int8_t s) { return s >= 0 && s < static_cast<int8_t>(kMaxVaryings); }

uint32_t unit_of(PrimitiveType type) {
  switch (type) {
    case PrimitiveType::TriangleList:
    case PrimitiveType::RectList: return 3;
    case PrimitiveType::LineList: return 2;
    case PrimitiveType::PointList: return 1;
    default: return 0;   // strips, fans, polygons: not cut
  }
}

}  // namespace

uint16_t float_to_half(float value) {
  const uint32_t f = __builtin_bit_cast(uint32_t, value);
  const uint32_t sign = (f >> 16) & 0x8000u;
  const uint32_t exponent = (f >> 23) & 0xFFu;
  uint32_t mantissa = f & 0x7FFFFFu;
  if (exponent == 0xFF) return static_cast<uint16_t>(sign | 0x7C00u | (mantissa ? 0x200u : 0u));   // infinity or NaN (quiet)
  const int32_t e = static_cast<int32_t>(exponent) - 127 + 15;
  if (e >= 0x1F) return static_cast<uint16_t>(sign | 0x7C00u);                                       // overflow: infinity
  if (e <= 0) {
    if (e < -10) return static_cast<uint16_t>(sign);                                                 // below the smallest subnormal
    mantissa |= 0x800000u;                                                                           // the implicit one
    const uint32_t shift = static_cast<uint32_t>(14 - e);
    uint32_t half = mantissa >> shift;
    const uint32_t rest = mantissa & ((1u << shift) - 1), midpoint = 1u << (shift - 1);
    half += (rest > midpoint) | ((rest == midpoint) & (half & 1u));                                  // round to nearest even
    return static_cast<uint16_t>(sign | half);
  }
  uint32_t half = (static_cast<uint32_t>(e) << 10) | (mantissa >> 13);
  const uint32_t rest = mantissa & 0x1FFFu;
  half += (rest > 0x1000u) | ((rest == 0x1000u) & (half & 1u));   // a carry into the exponent is the correct rounding (to infinity too)
  return static_cast<uint16_t>(sign | half);
}

uint32_t pack_argb(const float (&rgba)[4]) {
  uint32_t c[4];
  for (uint32_t i = 0; i < 4; ++i) {
    const float v = finite(rgba[i]) ? clamp(rgba[i], 0.0f, 1.0f) : 0.0f;
    c[i] = static_cast<uint32_t>(v * 255.0f + 0.5f);
  }
  return (c[3] << 24) | (c[0] << 16) | (c[1] << 8) | c[2];
}

void SoftwareVertexPipeline::transform(const float (&m)[16], ClipVertex* v) {
  const float x = v->position[0], y = v->position[1], z = v->position[2], w = v->position[3];
  for (uint32_t r = 0; r < 4; ++r) v->position[r] = m[r] * x + m[4 + r] * y + m[8 + r] * z + m[12 + r] * w;
}

bool SoftwareVertexPipeline::configure(const VertexSetup& s) {
  const uint32_t dwords = intel_gen3::vertex_dwords(s.format);
  if (dwords == 0 || dwords > 63) [[unlikely]] return false;
  const auto own_set = [&](int8_t set) { return set >= 0 && set < static_cast<int8_t>(kTexCoordSets); };
  if ((s.window_position_set >= 0 && !own_set(s.window_position_set)) || (s.face_set >= 0 && !own_set(s.face_set)) ||
      (s.window_position_set >= 0 && s.window_position_set == s.face_set)) [[unlikely]]
    return false;
  for (uint32_t n = 0; n < kTexCoordSets; ++n) {
    if (s.format.texcoords[n] == TexCoordFormat::None) continue;
    const bool filled_here = static_cast<int8_t>(n) == s.window_position_set || static_cast<int8_t>(n) == s.face_set;
    if (!filled_here && !source_ok(s.texcoord[n])) [[unlikely]] return false;
  }
  if ((s.window_position_set >= 0 && s.format.texcoords[s.window_position_set] == TexCoordFormat::None) ||
      (s.face_set >= 0 && s.format.texcoords[s.face_set] == TexCoordFormat::None)) [[unlikely]]
    return false;
  if ((s.format.diffuse && !source_ok(s.diffuse)) || (s.format.specular_fog && !source_ok(s.specular))) [[unlikely]] return false;
  if ((s.format.point_width && !source_ok(s.point_size)) || (s.format.fog_parameter && !source_ok(s.fog))) [[unlikely]] return false;
  if (s.fog >= static_cast<int8_t>(kMaxVaryings)) [[unlikely]] return false;
  const Viewport& v = s.viewport;
  if (!finite(v.x) || !finite(v.y) || !finite(v.width) || !finite(v.height) || !finite(v.near_depth) || !finite(v.far_depth)) [[unlikely]]
    return false;
  if (!(v.width > 0.0f) || !(v.height > 0.0f)) [[unlikely]] return false;
  if (s.target_width == 0 || s.target_height == 0 || s.target_width > 2048 || s.target_height > 2048) [[unlikely]] return false;

  setup_ = s;
  vertex_dwords_ = dwords;
  x_scale_ = v.width / 2;
  x_offset_ = v.x + v.width / 2;
  y_scale_ = s.y_up ? -v.height / 2 : v.height / 2;
  y_offset_ = v.y + v.height / 2;
  z_scale_ = s.depth_zero_to_one ? v.far_depth - v.near_depth : (v.far_depth - v.near_depth) / 2;
  z_offset_ = s.depth_zero_to_one ? v.near_depth : v.near_depth + (v.far_depth - v.near_depth) / 2;
  // The viewport intersected with the target (and 0 to 2048), as bounds in normalized coordinates.
  const float left = maxf(v.x, 0.0f), right = minf(v.x + v.width, minf(static_cast<float>(s.target_width), kCoordinateLimit));
  const float top = maxf(v.y, 0.0f), bottom = minf(v.y + v.height, minf(static_cast<float>(s.target_height), kCoordinateLimit));
  empty_ = !(left < right) || !(top < bottom);
  const float x_lo = (left - x_offset_) / x_scale_, x_hi = (right - x_offset_) / x_scale_;
  const float y_a = (top - y_offset_) / y_scale_, y_b = (bottom - y_offset_) / y_scale_;
  const float y_lo = minf(y_a, y_b), y_hi = maxf(y_a, y_b);
  const float planes[kPlanes][5] = {
      {0, 0, 0, 1, -kMinW},
      {1, 0, 0, -x_lo, 0},
      {-1, 0, 0, x_hi, 0},
      {0, 1, 0, -y_lo, 0},
      {0, -1, 0, y_hi, 0},
      {0, 0, 1, s.depth_zero_to_one ? 0.0f : 1.0f, 0},   // near: z >= -w (or z >= 0)
      {0, 0, -1, 1, 0},                                   // far: z <= w
  };
  for (uint32_t p = 0; p < kPlanes; ++p)
    for (uint32_t c = 0; c < 5; ++c) plane_[p][c] = planes[p][c];
  configured_ = true;
  return true;
}

float SoftwareVertexPipeline::distance(uint32_t p, const ClipVertex& v) const {
  const float* c = plane_[p];
  return c[0] * v.position[0] + c[1] * v.position[1] + c[2] * v.position[2] + c[3] * v.position[3] + c[4];
}

void SoftwareVertexPipeline::lerp(const ClipVertex& a, const ClipVertex& b, float t, ClipVertex* out) {
  for (uint32_t c = 0; c < 4; ++c) out->position[c] = a.position[c] + (b.position[c] - a.position[c]) * t;
  for (uint32_t i = 0; i < kMaxVaryings; ++i)
    for (uint32_t c = 0; c < 4; ++c) out->attributes[i][c] = a.attributes[i][c] + (b.attributes[i][c] - a.attributes[i][c]) * t;
}

void SoftwareVertexPipeline::window_xy(const ClipVertex& v, float* x, float* y) const {
  const float inv = 1.0f / v.position[3];
  *x = v.position[0] * inv * x_scale_ + x_offset_;
  *y = v.position[1] * inv * y_scale_ + y_offset_;
}

// +1 for a front face, -1 for a back face, from the winding in window coordinates (row 0 at the top: a positive cross product winds
// clockwise as seen). A degenerate triangle counts as front facing. All three vertices must have w > 0 (after clipping).
float SoftwareVertexPipeline::facing(const ClipVertex& a, const ClipVertex& b, const ClipVertex& c) const {
  float ax, ay, bx, by, cx, cy;
  window_xy(a, &ax, &ay);
  window_xy(b, &bx, &by);
  window_xy(c, &cx, &cy);
  const float cross = (bx - ax) * (cy - ay) - (cx - ax) * (by - ay);
  const bool back = setup_.front_ccw ? cross > 0.0f : cross < 0.0f;
  return back ? -1.0f : 1.0f;
}

void SoftwareVertexPipeline::make_flat(ClipVertex* vertices, uint32_t count) const {
  if (setup_.flat == 0 || count == 0) return;
  const ClipVertex& provoking = vertices[setup_.provoking_last ? count - 1 : 0];
  for (uint32_t i = 0; i < kMaxVaryings; ++i) {
    if ((setup_.flat & (1u << i)) == 0) continue;
    for (uint32_t k = 0; k < count; ++k)
      for (uint32_t c = 0; c < 4; ++c) vertices[k].attributes[i][c] = provoking.attributes[i][c];
  }
}

bool SoftwareVertexPipeline::pack(const ClipVertex& v, ArrayView<uint32_t> out, uint64_t* at, float face) const {
  if (out.size() < *at || out.size() - *at < vertex_dwords_) [[unlikely]] return false;
  const VertexSetup& s = setup_;
  const float inv = 1.0f / v.position[3];
  const float left = maxf(s.viewport.x, 0.0f), right = minf(s.viewport.x + s.viewport.width, minf(static_cast<float>(s.target_width), kCoordinateLimit));
  const float top = maxf(s.viewport.y, 0.0f), bottom = minf(s.viewport.y + s.viewport.height, minf(static_cast<float>(s.target_height), kCoordinateLimit));
  // Clipping leaves rounding errors of a few ulps across the edges: clamp them back inside.
  const float x = clamp(v.position[0] * inv * x_scale_ + x_offset_, left, right);
  const float y = clamp(v.position[1] * inv * y_scale_ + y_offset_, top, bottom);
  const float z = clamp(v.position[2] * inv * z_scale_ + z_offset_, minf(s.viewport.near_depth, s.viewport.far_depth),
                        maxf(s.viewport.near_depth, s.viewport.far_depth));
  uint64_t i = *at;
  out[i++] = float_bits(x);
  out[i++] = float_bits(y);
  if (s.format.position == PositionFormat::Xyz || s.format.position == PositionFormat::Xyzw) out[i++] = float_bits(z);
  if (s.format.position == PositionFormat::Xyzw || s.format.position == PositionFormat::Xyw) out[i++] = float_bits(inv);
  if (s.format.point_width) out[i++] = float_bits(v.attributes[s.point_size][0]);
  if (s.format.diffuse) out[i++] = pack_argb(v.attributes[s.diffuse]);
  if (s.format.specular_fog) {
    // B, G, R from the specular colour; the A byte holds the fog factor (the fog source's X, or the specular W without one).
    float c[4] = {v.attributes[s.specular][0], v.attributes[s.specular][1], v.attributes[s.specular][2],
                  s.fog >= 0 ? v.attributes[s.fog][0] : v.attributes[s.specular][3]};
    out[i++] = pack_argb(c);
  }
  if (s.format.fog_parameter) out[i++] = float_bits(v.attributes[s.fog][0]);
  const float window[4] = {x, y, z, inv};
  const float face_value[4] = {face, 0.0f, 0.0f, 1.0f};
  for (uint32_t n = 0; n < kTexCoordSets; ++n) {
    const TexCoordFormat f = s.format.texcoords[n];
    if (f == TexCoordFormat::None) continue;
    const float* t = static_cast<int8_t>(n) == s.window_position_set ? window
                     : static_cast<int8_t>(n) == s.face_set           ? face_value
                                                                       : v.attributes[s.texcoord[n]];
    switch (f) {
      case TexCoordFormat::Float1: out[i++] = float_bits(t[0]); break;
      case TexCoordFormat::Float2: out[i++] = float_bits(t[0]), out[i++] = float_bits(t[1]); break;
      case TexCoordFormat::Float3: out[i++] = float_bits(t[0]), out[i++] = float_bits(t[1]), out[i++] = float_bits(t[2]); break;
      case TexCoordFormat::Float4:
        for (uint32_t c = 0; c < 4; ++c) out[i++] = float_bits(t[c]);
        break;
      // Half floats: the first component in the low half of each dword (the document gives no order; little-endian memory order).
      case TexCoordFormat::Half2: out[i++] = float_to_half(t[0]) | (uint32_t{float_to_half(t[1])} << 16); break;
      case TexCoordFormat::Half4:
        out[i++] = float_to_half(t[0]) | (uint32_t{float_to_half(t[1])} << 16);
        out[i++] = float_to_half(t[2]) | (uint32_t{float_to_half(t[3])} << 16);
        break;
      default: break;
    }
  }
  *at = i;
  return true;
}

Status SoftwareVertexPipeline::triangles(ArrayView<const ClipVertex> vertices, ArrayView<const uint16_t> indices, ArrayView<uint32_t> out,
                                         uint32_t* vertex_count) {
  if (!configured_) [[unlikely]] return Status::NotReady;
  const uint64_t n = indices.size() ? indices.size() : vertices.size();
  if (n % 3 != 0) [[unlikely]] return Status::BadArgument;
  for (uint16_t index : indices)
    if (index >= vertices.size()) [[unlikely]] return Status::BadArgument;
  for (const ClipVertex& v : vertices)
    for (float c : v.position)
      if (!finite(c)) [[unlikely]] return Status::BadArgument;
  uint64_t at = 0;
  uint32_t emitted = 0;
  for (uint64_t t = 0; t < n && !empty_; t += 3) {
    const ClipVertex* tri[3];
    for (uint32_t k = 0; k < 3; ++k) tri[k] = &vertices[indices.size() ? indices[t + k] : t + k];
    if (setup_.flat != 0) {   // the flat attributes from the provoking vertex, on copies (the polygon scratch)
      for (uint32_t k = 0; k < 3; ++k) poly_[1][k] = *tri[k];
      make_flat(poly_[1], 3);
      for (uint32_t k = 0; k < 3; ++k) tri[k] = &poly_[1][k];
    }
    uint32_t outside_all = 0x7F, outside_any = 0;
    for (const ClipVertex* v : tri) {
      uint32_t code = 0;
      for (uint32_t p = 0; p < kPlanes; ++p) code |= uint32_t{distance(p, *v) < 0.0f} << p;
      outside_all &= code;
      outside_any |= code;
    }
    if (outside_all) continue;   // wholly outside one plane
    if (!outside_any) {
      const float face = setup_.face_set >= 0 ? facing(*tri[0], *tri[1], *tri[2]) : 1.0f;
      for (const ClipVertex* v : tri)
        if (!pack(*v, out, &at, face)) [[unlikely]] return Status::NoSpace;
      emitted += 3;
      continue;
    }
    // Sutherland-Hodgman against each plane the triangle crosses.
    uint32_t count = 3, from = 0;
    for (uint32_t k = 0; k < 3; ++k) poly_[0][k] = *tri[k];   // (copied before poly_[1] is written: tri may point into it)
    for (uint32_t p = 0; p < kPlanes && count >= 3; ++p) {
      if ((outside_any & (1u << p)) == 0) continue;
      const uint32_t to = from ^ 1u;
      uint32_t kept = 0;
      for (uint32_t k = 0; k < count; ++k) {
        const ClipVertex& a = poly_[from][k];
        const ClipVertex& b = poly_[from][(k + 1) % count];
        const float da = distance(p, a), db = distance(p, b);
        if (da >= 0.0f) poly_[to][kept++] = a;
        if ((da >= 0.0f) != (db >= 0.0f)) lerp(a, b, da / (da - db), &poly_[to][kept++]);
      }
      count = kept;
      from = to;
    }
    // The clipped polygon keeps the triangle's winding: its facing is that of its first fan triangle.
    const float face = setup_.face_set >= 0 && count >= 3 ? facing(poly_[from][0], poly_[from][1], poly_[from][2]) : 1.0f;
    for (uint32_t k = 1; k + 1 < count; ++k) {   // a fan, as a list
      if (!pack(poly_[from][0], out, &at, face) || !pack(poly_[from][k], out, &at, face) || !pack(poly_[from][k + 1], out, &at, face)) [[unlikely]]
        return Status::NoSpace;
      emitted += 3;
    }
  }
  *vertex_count = emitted;
  return Status::Ok;
}

Status SoftwareVertexPipeline::lines(ArrayView<const ClipVertex> vertices, ArrayView<const uint16_t> indices, ArrayView<uint32_t> out,
                                     uint32_t* vertex_count) {
  if (!configured_) [[unlikely]] return Status::NotReady;
  const uint64_t n = indices.size() ? indices.size() : vertices.size();
  if (n % 2 != 0) [[unlikely]] return Status::BadArgument;
  for (uint16_t index : indices)
    if (index >= vertices.size()) [[unlikely]] return Status::BadArgument;
  for (const ClipVertex& v : vertices)
    for (float c : v.position)
      if (!finite(c)) [[unlikely]] return Status::BadArgument;
  uint64_t at = 0;
  uint32_t emitted = 0;
  for (uint64_t l = 0; l < n && !empty_; l += 2) {
    ClipVertex ends[2] = {vertices[indices.size() ? indices[l] : l], vertices[indices.size() ? indices[l + 1] : l + 1]};
    make_flat(ends, 2);
    const ClipVertex& a = ends[0];
    const ClipVertex& b = ends[1];
    float t0 = 0.0f, t1 = 1.0f;
    bool rejected = false;
    for (uint32_t p = 0; p < kPlanes && !rejected; ++p) {   // Liang-Barsky
      const float da = distance(p, a), db = distance(p, b);
      if (da < 0.0f && db < 0.0f) rejected = true;
      else if (da < 0.0f) t0 = maxf(t0, da / (da - db));
      else if (db < 0.0f) t1 = minf(t1, da / (da - db));
    }
    if (rejected || t0 > t1) continue;
    lerp(a, b, t0, &poly_[0][0]);
    lerp(a, b, t1, &poly_[0][1]);
    if (!pack(poly_[0][0], out, &at) || !pack(poly_[0][1], out, &at)) [[unlikely]] return Status::NoSpace;
    emitted += 2;
  }
  *vertex_count = emitted;
  return Status::Ok;
}

Status SoftwareVertexPipeline::points(ArrayView<const ClipVertex> vertices, ArrayView<uint32_t> out, uint32_t* vertex_count) {
  if (!configured_) [[unlikely]] return Status::NotReady;
  uint64_t at = 0;
  uint32_t emitted = 0;
  for (const ClipVertex& v : vertices) {
    bool finite_position = true;
    for (float c : v.position) finite_position = finite_position && finite(c);
    if (!finite_position) [[unlikely]] return Status::BadArgument;
    bool inside = !empty_;
    for (uint32_t p = 0; p < kPlanes && inside; ++p) inside = distance(p, v) >= 0.0f;
    if (!inside) continue;
    if (!pack(v, out, &at)) [[unlikely]] return Status::NoSpace;
    ++emitted;
  }
  *vertex_count = emitted;
  return Status::Ok;
}

Status draw_indirect_chunks(PrimitiveType type, uint64_t base, uint32_t vdw, uint64_t first, uint64_t count, ArrayView<IndirectChunk> out,
                            uint32_t* chunks) {
  if (vdw == 0 || vdw > 63 || (base & 3u) != 0 || count == 0) [[unlikely]] return Status::BadArgument;
  if (count > 0xFFFFFFFFu || !vertex_count_valid(type, static_cast<uint32_t>(count))) [[unlikely]] return Status::BadArgument;
  const uint64_t stride = uint64_t{vdw} * 4;
  const uint32_t unit = unit_of(type);
  uint32_t n = 0;
  if (first < kMaxChunkStart && count <= kMaxChunkCount) {   // one chunk, S0 at the buffer
    uint32_t s0 = 0;
    if (!s0_word(base, false, &s0)) [[unlikely]] return Status::BadArgument;
    if (out.size() < 1) [[unlikely]] return Status::NoSpace;
    out[0] = {s0, static_cast<uint32_t>(first), static_cast<uint32_t>(count)};
    *chunks = 1;
    return Status::Ok;
  }
  if (unit == 0 && count > kMaxChunkCount) [[unlikely]] return Status::BadArgument;   // a strip or fan cannot be cut
  const uint64_t per_chunk = unit == 0 ? count : kMaxChunkCount - kMaxChunkCount % unit;
  for (uint64_t done = 0; done < count; done += per_chunk) {
    const uint64_t vertex = first + done;
    if (vertex > (uint64_t{1} << 32) / stride) [[unlikely]] return Status::BadArgument;
    uint32_t s0 = 0;
    if (!s0_word(base + vertex * stride, false, &s0)) [[unlikely]] return Status::BadArgument;   // S0: below 256 MiB
    if (n >= out.size()) [[unlikely]] return Status::NoSpace;
    const uint64_t left = count - done;
    out[n++] = {s0, 0, static_cast<uint32_t>(left < per_chunk ? left : per_chunk)};
  }
  *chunks = n;
  return Status::Ok;
}

Status emit_indirect_chunks(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, ArrayView<const IndirectChunk> chunks) {
  if (chunks.size() == 0) [[unlikely]] return Status::BadArgument;
  for (const IndirectChunk& c : chunks)
    if (c.count == 0 || c.count > kMaxChunkCount || c.first >= kMaxChunkStart || !vertex_count_valid(type, c.count)) [[unlikely]]
      return Status::BadArgument;
  if (!w.room(4 * chunks.size())) [[unlikely]] return Status::NoSpace;
  for (const IndirectChunk& c : chunks) {
    const uint32_t s0[1] = {c.s0};
    Status st = emit_load_state_immediate1(w, 0x01, ArrayView<const uint32_t>(s0));
    if (st == Status::Ok) st = emit_indirect_sequential(w, type, c.first, c.count);
    if (st != Status::Ok) [[unlikely]] return st;
  }
  return Status::Ok;
}

}  // namespace hardware::intel_gen3
