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
