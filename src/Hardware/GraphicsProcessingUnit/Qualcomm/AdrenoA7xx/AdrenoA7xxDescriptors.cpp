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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxFormat.hpp"

namespace hardware::adreno_a7xx {

namespace {

constexpr uint32_t log2_floor(uint32_t v) { return v == 0 ? 0 : 31 - static_cast<uint32_t>(__builtin_clz(v)); }

}  // namespace

bool texture_descriptor(const SurfaceLayout& layout, const TextureDescriptorInput& input, uint32_t (&out)[kTextureDescriptorDwords]) {
  const SurfaceLevel& base = layout.level[0];
  if (layout.levels == 0 || layout.levels > kMaxSurfaceLevels) [[unlikely]] return false;
  if ((input.base & 31) != 0 || input.base >> 49 != 0) [[unlikely]] return false;
  if (base.width == 0 || base.width > 0x7fff || base.height == 0 || base.height > 0x7fff) [[unlikely]] return false;
  if (base.pitch >= (1u << 22) || input.depth == 0 || input.depth >= (1u << 13) || input.type > 5 || layout.pitchalign > 15) [[unlikely]] return false;
  for (uint8_t s : input.swizzle)
    if (s > 5) [[unlikely]] return false;
  if (input.min_lod_clamp > 0xfff || (layout.samples & (layout.samples - 1)) != 0) [[unlikely]] return false;
  // The layer size of an array (ARRAY_PITCH, 4 KiB units): one level-0 slice of the surface. The 2D images of the device have one layer.
  const uint64_t array_pitch = layout.size;
  if ((array_pitch >> 12) >= (1u << 23)) [[unlikely]] return false;
  const uint8_t tile = layout.tile_mode();
  for (uint32_t& d : out) d = 0;
  out[0] = uint32_t{tile} | (input.srgb ? 1u << 2 : 0u) | uint32_t{input.swizzle[0]} << 4 | uint32_t{input.swizzle[1]} << 7 |
           uint32_t{input.swizzle[2]} << 10 | uint32_t{input.swizzle[3]} << 13 | (layout.levels - 1) << 16 | log2_floor(layout.samples) << 20 |
           uint32_t{input.format} << 22 | uint32_t{surface_swap(tile, input.swap)} << 30;
  out[1] = base.width | base.height << 15;
  out[2] = layout.pitchalign | base.pitch << 7 | uint32_t{input.type} << 29;
  out[3] = static_cast<uint32_t>(array_pitch >> 12) | (layout.tile_all ? 1u << 27 : 0u);
  out[4] = static_cast<uint32_t>(input.base) & ~31u;
  out[5] = static_cast<uint32_t>(input.base >> 32) | input.depth << 17;
  out[6] = input.min_lod_clamp;
  return true;
}

bool sampler_descriptor(const SamplerDescriptorInput& input, uint32_t (&out)[kSamplerDescriptorDwords]) {
  if (input.mag > 3 || input.min > 3 || input.wrap_s > 4 || input.wrap_t > 4 || input.wrap_r > 4 || input.aniso > 4) [[unlikely]] return false;
  if (input.lod_bias < -4096 || input.lod_bias > 4095 || input.min_lod > 0xfff || input.max_lod > 0xfff || input.compare_func > 7) [[unlikely]]
    return false;
  if (input.reduction > 2 || input.fast_border > 3) [[unlikely]] return false;
  const uint32_t mip = input.mip_linear ? 1u : 0u;
  out[0] = mip | uint32_t{input.mag} << 1 | uint32_t{input.min} << 3 | uint32_t{input.wrap_s} << 5 | uint32_t{input.wrap_t} << 8 |
           uint32_t{input.wrap_r} << 11 | uint32_t{input.aniso} << 14 | (static_cast<uint32_t>(input.lod_bias) & 0x1fff) << 19;
  out[1] = uint32_t{input.compare_func} << 1 | (input.unnormalized ? 1u << 5 : 0u) | mip << 6 | input.max_lod << 8 | input.min_lod << 20;
  // The fast border colours need no table entry (BCOLOR is the offset into the border-colour table, unused).
  out[2] = uint32_t{input.reduction} | uint32_t{input.fast_border} << 2 | 1u << 4;
  out[3] = 0;
  return true;
}

}  // namespace hardware::adreno_a7xx
