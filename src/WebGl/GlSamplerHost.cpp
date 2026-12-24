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

// Texture sampling for shaders: filtering, mipmaps, wrapping, cube maps, 3D and array textures, depth comparison.
#include "WebGl/GlContext.hpp"
#include "WebGl/GlPixels.hpp"

namespace webgl {

inline float u2f(uint32_t u) { return __builtin_bit_cast(float, u); }
inline uint32_t f2u(float f) { return __builtin_bit_cast(uint32_t, f); }

namespace {
// The sized internal formats a buffer texture takes, as they are laid out in the buffer object (not the widened 16-byte images the engine keeps).
enum : uint8_t { kF32, kF16, kUnorm8, kUnorm16, kSnorm8, kSnorm16, kInt8, kInt16, kInt32, kUint8, kUint16, kUint32, kRgb10A2, kRgb10A2ui,
                 kR11G11B10, kRgb565, kRgba4, kRgb5A1, kSrgb8 };
struct BufferFormat { uint32_t internal; uint8_t comps; uint8_t bytes; uint8_t kind; };
const BufferFormat kBufferFormats[] = {
    {0x8229, 1, 1, kUnorm8}, {0x8F94, 1, 1, kSnorm8}, {0x822A, 1, 2, kUnorm16}, {0x8F98, 1, 2, kSnorm16}, {0x822D, 1, 2, kF16}, {0x822E, 1, 4, kF32},
    {0x8231, 1, 1, kInt8}, {0x8232, 1, 1, kUint8}, {0x8233, 1, 2, kInt16}, {0x8234, 1, 2, kUint16}, {0x8235, 1, 4, kInt32}, {0x8236, 1, 4, kUint32},
    {0x822B, 2, 2, kUnorm8}, {0x8F95, 2, 2, kSnorm8}, {0x822C, 2, 4, kUnorm16}, {0x8F99, 2, 4, kSnorm16}, {0x822F, 2, 4, kF16}, {0x8230, 2, 8, kF32},
    {0x8237, 2, 2, kInt8}, {0x8238, 2, 2, kUint8}, {0x8239, 2, 4, kInt16}, {0x823A, 2, 4, kUint16}, {0x823B, 2, 8, kInt32}, {0x823C, 2, 8, kUint32},
    {0x8051, 3, 3, kUnorm8}, {0x8054, 3, 6, kUnorm16}, {0x881B, 3, 6, kF16}, {0x8815, 3, 12, kF32}, {0x8D83, 3, 12, kInt32}, {0x8D71, 3, 12, kUint32},
    {0x8058, 4, 4, kUnorm8}, {0x8F97, 4, 4, kSnorm8}, {0x805B, 4, 8, kUnorm16}, {0x8F9B, 4, 8, kSnorm16}, {0x881A, 4, 8, kF16}, {0x8814, 4, 16, kF32},
    {0x8D8E, 4, 4, kInt8}, {0x8D7C, 4, 4, kUint8}, {0x8D88, 4, 8, kInt16}, {0x8D76, 4, 8, kUint16}, {0x8D82, 4, 16, kInt32}, {0x8D70, 4, 16, kUint32},
    {0x8C43, 4, 4, kSrgb8}, {0x8C41, 3, 3, kSrgb8},
    {0x8059, 4, 4, kRgb10A2}, {0x906F, 4, 4, kRgb10A2ui}, {0x8C3A, 3, 4, kR11G11B10}, {0x8D62, 3, 2, kRgb565}, {0x8056, 4, 2, kRgba4}, {0x8057, 4, 2, kRgb5A1},
};
const BufferFormat* find_buffer_format(uint32_t internal) {
  if (!internal) return nullptr;
  for (const BufferFormat& f : kBufferFormats)
    if (f.internal == internal) return &f;
  return nullptr;
}
uint32_t read_le(const uint8_t* p, uint32_t n) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < n; ++i) v |= static_cast<uint32_t>(p[i]) << (8 * i);
  return v;
}
float snorm8(int8_t v) { const float f = static_cast<float>(v) / 127.0f; return f < -1 ? -1 : f; }
float snorm16(int16_t v) { const float f = static_cast<float>(v) / 32767.0f; return f < -1 ? -1 : f; }
// One texel of a buffer texture as four lanes: float bits for the float and normalised formats, raw bits for the integer ones.
void decode_buffer_texel(const BufferFormat& bf, const uint8_t* p, uint32_t out[4]) {
  uint32_t c[4] = {0, 0, 0, 0};
  switch (bf.kind) {
    case kF32:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = read_le(p + i * 4, 4);
      break;
    case kF16:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = f2u(shader::half_to_float(static_cast<uint16_t>(read_le(p + i * 2, 2))));
      break;
    case kUnorm8:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = f2u(read_le(p + i, 1) / 255.0f);
      break;
    case kUnorm16:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = f2u(read_le(p + i * 2, 2) / 65535.0f);
      break;
    case kSnorm8:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = f2u(snorm8(static_cast<int8_t>(read_le(p + i, 1))));
      break;
    case kSnorm16:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = f2u(snorm16(static_cast<int16_t>(read_le(p + i * 2, 2))));
      break;
    case kInt8:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int8_t>(read_le(p + i, 1))));
      break;
    case kInt16:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(read_le(p + i * 2, 2))));
      break;
    case kInt32:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = read_le(p + i * 4, 4);
      break;
    case kUint8:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = read_le(p + i, 1);
      break;
    case kUint16:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = read_le(p + i * 2, 2);
      break;
    case kUint32:
      for (uint32_t i = 0; i < bf.comps; ++i) c[i] = read_le(p + i * 4, 4);
      break;
    case kSrgb8:
      for (uint32_t i = 0; i < bf.comps; ++i) {
        const float s = read_le(p + i, 1) / 255.0f;
        c[i] = f2u(s <= 0.04045f ? s / 12.92f : shader::fpow((s + 0.055f) / 1.055f, 2.4f));
      }
      break;
    case kRgb10A2: {
      const uint32_t v = read_le(p, 4);
      c[0] = f2u((v & 1023) / 1023.0f); c[1] = f2u(((v >> 10) & 1023) / 1023.0f); c[2] = f2u(((v >> 20) & 1023) / 1023.0f); c[3] = f2u((v >> 30) / 3.0f);
      break;
    }
    case kRgb10A2ui: {
      const uint32_t v = read_le(p, 4);
      c[0] = v & 1023; c[1] = (v >> 10) & 1023; c[2] = (v >> 20) & 1023; c[3] = v >> 30;
      break;
    }
    case kR11G11B10: {
      const uint32_t v = read_le(p, 4);
      auto f11 = [](uint32_t m) { const uint32_t e = (m >> 6) & 31, f = m & 63; return e == 0 ? (f / 64.0f) * 6.103515625e-05f : (1.0f + f / 64.0f) * shader::fpow(2.0f, static_cast<float>(e) - 15.0f); };
      auto f10 = [](uint32_t m) { const uint32_t e = (m >> 5) & 31, f = m & 31; return e == 0 ? (f / 32.0f) * 6.103515625e-05f : (1.0f + f / 32.0f) * shader::fpow(2.0f, static_cast<float>(e) - 15.0f); };
      c[0] = f2u(f11(v & 2047)); c[1] = f2u(f11((v >> 11) & 2047)); c[2] = f2u(f10(v >> 22));
      break;
    }
    case kRgb565: {
      const uint32_t v = read_le(p, 2);
      c[0] = f2u(((v >> 11) & 31) / 31.0f); c[1] = f2u(((v >> 5) & 63) / 63.0f); c[2] = f2u((v & 31) / 31.0f);
      break;
    }
    case kRgba4: {
      const uint32_t v = read_le(p, 2);
      c[0] = f2u(((v >> 12) & 15) / 15.0f); c[1] = f2u(((v >> 8) & 15) / 15.0f); c[2] = f2u(((v >> 4) & 15) / 15.0f); c[3] = f2u((v & 15) / 15.0f);
      break;
    }
    case kRgb5A1: {
      const uint32_t v = read_le(p, 2);
      c[0] = f2u(((v >> 11) & 31) / 31.0f); c[1] = f2u(((v >> 6) & 31) / 31.0f); c[2] = f2u(((v >> 1) & 31) / 31.0f); c[3] = (v & 1) ? f2u(1.0f) : 0;
      break;
    }
    default: break;
  }
  const bool integer = (bf.kind >= kInt8 && bf.kind <= kUint32) || bf.kind == kRgb10A2ui;
  const uint32_t one = integer ? 1u : f2u(1.0f);
  out[0] = c[0];
  out[1] = bf.comps >= 2 ? c[1] : 0;
  out[2] = bf.comps >= 3 ? c[2] : 0;
  out[3] = bf.comps >= 4 ? c[3] : one;
}
}  // namespace

uint32_t buffer_texel_bytes(uint32_t internal_format) {
  const BufferFormat* bf = find_buffer_format(internal_format);
  return bf ? bf->bytes : 0;
}

bool GlContext::texture_complete(const Texture& t, const SamplerObj& s, bool* is_cube) const {
  *is_cube = t.target == 0x8513;
  const int32_t base = t.base_level < 0 ? 0 : t.base_level;
  const uint32_t faces = *is_cube ? 6 : 1;
  // (a multisampled texture has one level and no filtering: the sampler's state does not apply to it)
  const bool multisampled = t.target == 0x9100 || t.target == 0x9102;
  const bool mips = !multisampled && s.min_filter >= 0x2700 && s.min_filter <= 0x2703;
  for (uint32_t f = 0; f < faces; ++f) {
    const uint64_t idx = uint64_t{f} * kMaxLevels + static_cast<uint32_t>(base);
    if (base >= static_cast<int32_t>(kMaxLevels) || idx >= t.images.count() || !t.images[idx] || !t.images[idx]->defined()) return false;
    const Image& b = *t.images[idx];
    if (*is_cube) {
      const Image& b0 = *t.images[static_cast<uint64_t>(base)];
      if (!b0.defined() || b.w != b0.w || b.h != b.w || b.info != b0.info) return false;
    }
    if (mips) {
      uint32_t w = b.w, h = b.h;
      const int32_t last = t.max_level < base ? base : (t.max_level > static_cast<int32_t>(kMaxLevels) - 1 ? static_cast<int32_t>(kMaxLevels) - 1 : t.max_level);
      for (int32_t l = base + 1; l <= last && (w > 1 || h > 1); ++l) {
        w = w > 1 ? w / 2 : 1;
        h = h > 1 ? h / 2 : 1;
        const uint64_t li = uint64_t{f} * kMaxLevels + static_cast<uint32_t>(l);
        if (li >= t.images.count() || !t.images[li] || !t.images[li]->defined() || t.images[li]->w != w || t.images[li]->h != h) return false;
      }
    }
  }
  return true;
}

void GlContext::sample(const shader::SampleRequest& rq, uint32_t out[4]) {
  const uint32_t unit = rq.texture;
  const bool is_int_sampler = rq.texel != shader::Base::Float;
  out[0] = out[1] = out[2] = 0;
  out[3] = is_int_sampler ? 1 : f2u(1.0f);
  if (unit >= kMaxTextureUnits) return;
  const TextureUnit& u = units_[unit];
  uint32_t id;
  switch (rq.dim) {
    case shader::kDimCube: id = u.cube; break;
    case shader::kDim3D: id = u.tex3d; break;
    case shader::kDim2DArray: id = u.array; break;
    case shader::kDim1D: id = u.tex1d; break;
    case shader::kDim1DArray: id = u.array1d; break;
    case shader::kDimRect: id = u.rect; break;
    case shader::kDimMultisampled: id = u.ms2d; break;
    case shader::kDimMultisampledArray: id = u.ms2d_array; break;
    case shader::kDimBuffer: id = u.buffer; break;
    default: id = (desktop.ff_1d_mask >> unit) & 1 ? u.tex1d : ((desktop.ff_rect_mask >> unit) & 1 ? u.rect : u.tex2d); break;
  }
  const Texture* t = texture_at(id);
  if (!t) return;
  SamplerObj tmp;
  const SamplerObj* so = &tmp;
  if (u.sampler && u.sampler <= objects_->samplers.count() && objects_->samplers[u.sampler - 1]) so = objects_->samplers[u.sampler - 1].get();
  else {
    tmp.min_filter = t->min_filter; tmp.mag_filter = t->mag_filter; tmp.wrap_s = t->wrap_s; tmp.wrap_t = t->wrap_t; tmp.wrap_r = t->wrap_r;
    tmp.compare_mode = t->compare_mode; tmp.compare_func = t->compare_func; tmp.min_lod = t->min_lod; tmp.max_lod = t->max_lod;
  }
  if (rq.dim == shader::kDimBuffer) {
    sample_buffer(*t, rq, out);
    return;
  }
  if (rq.dim == shader::kDimRect || rq.dim == shader::kDim1DArray) {
    // Rectangles take texel coordinates; a 1D array is a 2D image whose rows are its layers (the layer is a row's centre).
    shader::SampleRequest r = rq;
    const Image* level0 = t->images.count() && t->images[0] ? t->images[0].get() : nullptr;
    if (level0 && level0->defined()) {
      if (rq.dim == shader::kDimRect && rq.mode != shader::SampleMode::Fetch && rq.mode != shader::SampleMode::Size) {
        r.coord[0] /= static_cast<float>(level0->w);
        r.coord[1] /= static_cast<float>(level0->h);
      }
      if (rq.dim == shader::kDim1DArray && rq.mode != shader::SampleMode::Fetch && rq.mode != shader::SampleMode::Size) {
        float layer = rq.coord[1] < 0 ? 0 : rq.coord[1];
        const float last = static_cast<float>(level0->h) - 1;
        if (layer > last) layer = last;
        const float rounded = static_cast<float>(static_cast<int32_t>(layer + 0.5f));
        r.coord[1] = (rounded + 0.5f) / static_cast<float>(level0->h);
      }
    }
    r.dim = shader::kDim2D;
    sample_texture(*t, *so, r, out);
    depth_texture_mode(*t, rq, out);
    return;
  }
  sample_texture(*t, *so, rq, out);
  depth_texture_mode(*t, rq, out);
}

// shadow1D/shadow2D (desktop GLSL 1.10-1.20): the comparison as GL_DEPTH_TEXTURE_MODE says, luminance (r, r, r, 1), intensity (r, r, r, r), alpha (0, 0, 0, r) or red (r, 0, 0, 1).
void GlContext::depth_texture_mode(const Texture& t, const shader::SampleRequest& rq, uint32_t out[4]) const {
  if (!rq.legacy_vec4) return;
  const uint32_t r = out[0], one = __builtin_bit_cast(uint32_t, 1.0f), zero = 0;
  switch (t.depth_mode) {
    case 0x8049: out[0] = out[1] = out[2] = out[3] = r; break;      // GL_INTENSITY
    case 0x1906: out[0] = out[1] = out[2] = zero; out[3] = r; break;      // GL_ALPHA
    case 0x1903: out[0] = r; out[1] = out[2] = zero; out[3] = one; break;      // GL_RED
    default: out[0] = out[1] = out[2] = r; out[3] = one; break;      // GL_LUMINANCE
  }
}

static const Image* texture_image_at(const void* ctx, uint32_t face, int32_t level) {
  const Texture& t = *static_cast<const Texture*>(ctx);
  if (level < 0 || level >= static_cast<int32_t>(kMaxLevels)) return nullptr;
  const uint64_t idx = uint64_t{face} * kMaxLevels + static_cast<uint32_t>(level);
  return idx < t.images.count() && t.images[idx] && t.images[idx]->defined() ? t.images[idx].get() : nullptr;
}

// A buffer texture: GL_TEXTURE_BUFFER's texels are the bytes of its buffer object (buffer_offset..), read by texelFetch or textureSize (GlSamplerHost.cpp).
void GlContext::sample_buffer(const Texture& t, const shader::SampleRequest& rq, uint32_t out[4]) const {
  if (rq.mode == shader::SampleMode::Levels) { out[0] = 1; return; }
  const BufferFormat* bf = find_buffer_format(t.buffer_format);
  const Buffer* b = buffer_at(t.buffer);
  if (!bf || !b) return;
  const uint64_t total = b->data.size();
  const uint64_t offset = t.buffer_offset;
  const uint64_t count = offset <= total ? (total - offset) / bf->bytes : 0;
  if (rq.mode == shader::SampleMode::Size) {
    out[0] = count > 0x7FFFFFFFu ? 0x7FFFFFFFu : static_cast<uint32_t>(count);
    return;
  }
  if (rq.mode != shader::SampleMode::Fetch) return;
  const int32_t x = rq.icoord[0];
  if (x < 0 || static_cast<uint64_t>(x) >= count) return;
  const uint64_t at = offset + static_cast<uint64_t>(x) * bf->bytes;
  decode_buffer_texel(*bf, b->data.view().subview(at, bf->bytes).data(), out);
}

void GlContext::sample_texture(const Texture& t, const SamplerObj& s, const shader::SampleRequest& rq, uint32_t out[4]) const {
  bool is_cube;
  if (!texture_complete(t, s, &is_cube)) {
    if (rq.mode == shader::SampleMode::Size || rq.mode == shader::SampleMode::Levels) {} else return;
  }
  SampleSource src;
  src.get = &texture_image_at;
  src.ctx = &t;
  src.target = t.target;
  src.base_level = t.base_level;
  src.max_level = t.max_level;
  sample_images(src, s, rq, out);
}

}  // namespace webgl
