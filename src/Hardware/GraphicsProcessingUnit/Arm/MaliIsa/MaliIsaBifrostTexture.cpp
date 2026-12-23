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

// The Bifrost texture operation descriptor, dual descriptor, texel offset and pixel index words (MaliShaderIsa.md section 8.8).
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBifrostTexture.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaBits.hpp"

namespace hardware::mali_isa::bifrost {

namespace {

using bits::field;
using bits::insert;

// The lod_or_fetch values the operation defines: fetch takes the fetch modes, sample the LOD modes. The gradient-descriptor operations are not given
// a value set by the document; every value passes for them.
bool lod_or_fetch_valid(uint8_t op, uint8_t value) {
  if (op == texop::kFetch) return value == texop::kFetchTexel || value >= texop::kGather4Rgba;
  if (op == texop::kSample) return value >= texop::kLodGradient;
  return true;
}

bool result_format_valid(uint8_t format) { return format <= 7 || format >= 12; }

}  // namespace

bool TextureOperation::operator==(const TextureOperation& o) const {
  const bool indices = immediate_indices ? sampler_index == o.sampler_index : (index_mode == o.index_mode && operation_mode == o.operation_mode);
  return immediate_indices == o.immediate_indices && indices && texture_index == o.texture_index && op == o.op &&
         offset_or_bias_disable == o.offset_or_bias_disable && shadow_or_clamp_disable == o.shadow_or_clamp_disable && array == o.array &&
         dimension == o.dimension && lod_or_fetch == o.lod_or_fetch && result_format == o.result_format && write_mask == o.write_mask;
}

Optional<uint32_t> pack_texture_operation(const TextureOperation& t) {
  if (t.texture_index > 127 || t.op < texop::kGradientFromDerivatives || t.op > texop::kSample || t.dimension > 3 || t.lod_or_fetch > 7 ||
      !lod_or_fetch_valid(t.op, t.lod_or_fetch) || !result_format_valid(t.result_format) || t.write_mask > 15) [[unlikely]] {
    return {};
  }
  uint64_t w = 0;
  if (t.immediate_indices) {
    if (t.sampler_index > 15) [[unlikely]] return {};
    w = insert(w, 0, 4, t.sampler_index);
  } else {
    if (t.index_mode > 3 || (t.operation_mode != texop::kOperationSingle && t.operation_mode != texop::kOperationDual)) [[unlikely]] return {};
    w = insert(w, 0, 2, t.index_mode);
    w = insert(w, 2, 2, t.operation_mode);
  }
  w = insert(w, 4, 7, t.texture_index);
  w = insert(w, 11, 1, t.immediate_indices);
  w = insert(w, 12, 3, t.op);
  w = insert(w, 15, 1, t.offset_or_bias_disable);
  w = insert(w, 16, 1, t.shadow_or_clamp_disable);
  w = insert(w, 17, 1, t.array);
  w = insert(w, 18, 2, t.dimension);
  w = insert(w, 20, 3, t.lod_or_fetch);
  w = insert(w, 24, 4, t.result_format);
  w = insert(w, 28, 4, t.write_mask);
  return static_cast<uint32_t>(w);
}

Optional<TextureOperation> unpack_texture_operation(uint32_t w) {
  TextureOperation t;
  t.immediate_indices = field(w, 11, 1) != 0;
  if (t.immediate_indices) {
    t.sampler_index = static_cast<uint8_t>(field(w, 0, 4));
  } else {
    t.index_mode = static_cast<uint8_t>(field(w, 0, 2));
    t.operation_mode = static_cast<uint8_t>(field(w, 2, 2));
  }
  t.texture_index = static_cast<uint8_t>(field(w, 4, 7));
  t.op = static_cast<uint8_t>(field(w, 12, 3));
  t.offset_or_bias_disable = field(w, 15, 1) != 0;
  t.shadow_or_clamp_disable = field(w, 16, 1) != 0;
  t.array = field(w, 17, 1) != 0;
  t.dimension = static_cast<uint8_t>(field(w, 18, 2));
  t.lod_or_fetch = static_cast<uint8_t>(field(w, 20, 3));
  t.result_format = static_cast<uint8_t>(field(w, 24, 4));
  t.write_mask = static_cast<uint8_t>(field(w, 28, 4));
  if (field(w, 23, 1) != 0) [[unlikely]] return {};
  const Optional<uint32_t> again = pack_texture_operation(t);
  if (!again.has_value() || again.value() != w) [[unlikely]] return {};
  return t;
}

bool DualTextureDescriptor::operator==(const DualTextureDescriptor& o) const {
  return primary_sampler == o.primary_sampler && primary_texture == o.primary_texture && secondary_sampler == o.secondary_sampler &&
         secondary_texture == o.secondary_texture && index_mode_zero == o.index_mode_zero && secondary_register == o.secondary_register &&
         secondary_format == o.secondary_format && primary_format == o.primary_format && secondary_mask == o.secondary_mask &&
         primary_mask == o.primary_mask;
}

Optional<uint32_t> pack_dual_descriptor(const DualTextureDescriptor& d) {
  if (d.primary_sampler > 3 || d.primary_texture > 3 || d.secondary_sampler > 3 || d.secondary_texture > 3 || d.secondary_register > 63 ||
      d.secondary_format > 7 || d.primary_format > 7 || d.secondary_mask > 15 || d.primary_mask > 15) [[unlikely]] {
    return {};
  }
  uint64_t w = 0;
  w = insert(w, 0, 2, d.primary_sampler);
  w = insert(w, 2, 2, texop::kOperationDual);
  w = insert(w, 4, 2, d.primary_texture);
  w = insert(w, 6, 2, d.secondary_sampler);
  w = insert(w, 8, 2, d.secondary_texture);
  w = insert(w, 11, 1, d.index_mode_zero);
  w = insert(w, 12, 6, d.secondary_register);
  w = insert(w, 18, 3, d.secondary_format);
  w = insert(w, 21, 4, d.secondary_mask);
  w = insert(w, 25, 3, d.primary_format);
  w = insert(w, 28, 4, d.primary_mask);
  return static_cast<uint32_t>(w);
}

Optional<DualTextureDescriptor> unpack_dual_descriptor(uint32_t w) {
  if (field(w, 2, 2) != texop::kOperationDual || field(w, 10, 1) != 0) [[unlikely]] return {};
  DualTextureDescriptor d;
  d.primary_sampler = static_cast<uint8_t>(field(w, 0, 2));
  d.primary_texture = static_cast<uint8_t>(field(w, 4, 2));
  d.secondary_sampler = static_cast<uint8_t>(field(w, 6, 2));
  d.secondary_texture = static_cast<uint8_t>(field(w, 8, 2));
  d.index_mode_zero = field(w, 11, 1) != 0;
  d.secondary_register = static_cast<uint8_t>(field(w, 12, 6));
  d.secondary_format = static_cast<uint8_t>(field(w, 18, 3));
  d.secondary_mask = static_cast<uint8_t>(field(w, 21, 4));
  d.primary_format = static_cast<uint8_t>(field(w, 25, 3));
  d.primary_mask = static_cast<uint8_t>(field(w, 28, 4));
  return d;
}

Optional<uint32_t> pack_texel_offset(const TexelOffset& o) {
  const int8_t axes[3] = {o.x, o.y, o.z};
  for (int8_t v : axes) {
    if (v < -31 || v > 31) [[unlikely]] return {};
  }
  return static_cast<uint32_t>(static_cast<uint8_t>(o.x)) | static_cast<uint32_t>(static_cast<uint8_t>(o.y)) << 8 |
         static_cast<uint32_t>(static_cast<uint8_t>(o.z)) << 16 | static_cast<uint32_t>(o.sample) << 24;
}

Optional<TexelOffset> unpack_texel_offset(uint32_t w) {
  TexelOffset o;
  o.x = static_cast<int8_t>(bits::sign_extend(field(w, 0, 8), 8));
  o.y = static_cast<int8_t>(bits::sign_extend(field(w, 8, 8), 8));
  o.z = static_cast<int8_t>(bits::sign_extend(field(w, 16, 8), 8));
  o.sample = static_cast<uint8_t>(field(w, 24, 8));
  if (!pack_texel_offset(o).has_value()) [[unlikely]] return {};
  return o;
}

Optional<uint32_t> pack_pixel_index(const PixelIndex& p) {
  // y = 255 names the current pixel, with x at 0; sample 128 has no known meaning.
  if (p.sample == kMegaSample || (p.y == kCurrentPixel && p.x != 0)) [[unlikely]] return {};
  return static_cast<uint32_t>(p.sample) | static_cast<uint32_t>(p.render_target) << 8 | static_cast<uint32_t>(p.x) << 16 |
         static_cast<uint32_t>(p.y) << 24;
}

Optional<PixelIndex> unpack_pixel_index(uint32_t w) {
  PixelIndex p;
  p.sample = static_cast<uint8_t>(w);
  p.render_target = static_cast<uint8_t>(w >> 8);
  p.x = static_cast<uint8_t>(w >> 16);
  p.y = static_cast<uint8_t>(w >> 24);
  if (!pack_pixel_index(p).has_value()) [[unlikely]] return {};
  return p;
}

}  // namespace hardware::mali_isa::bifrost
