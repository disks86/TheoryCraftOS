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

// The texture (16 dwords) and sampler (4 dwords) descriptors of the A7xx 3D path (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.11, the layouts of
// AdrenoA6xx.CpAndDescriptors.md, which the A7xx document takes for its 3D state). Inputs are in hardware terms (FMT6 codes, enumerations,
// fixed-point LOD values): the device converts the API's values. Pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxLayout.hpp"

namespace hardware::adreno_a7xx {

inline constexpr uint32_t kTextureDescriptorDwords = 16, kSamplerDescriptorDwords = 4;
inline constexpr uint32_t kTextureDescriptorBytes = kTextureDescriptorDwords * 4, kSamplerDescriptorBytes = kSamplerDescriptorDwords * 4;

struct TextureDescriptorInput {
  uint8_t format = 0;          // FMT6 (texture column of the format table)
  uint8_t swap = 0;            // the linear swap; tiled levels use WZYX (surface_swap)
  bool srgb = false;
  uint8_t swizzle[4] = {0, 1, 2, 3};   // a6xx_tex_swiz per output component
  uint8_t type = 1;            // a6xx_tex_type (2D)
  uint32_t depth = 1;          // layers (DEPTH)
  uint64_t base = 0;           // GPU address of level 0 (BASE_LO holds bits 31:5: 32-byte aligned at least)
  uint32_t min_lod_clamp = 0;  // MIN_LOD_CLAMP, ufixed radix 8
};

// The descriptor of a surface laid out by surface_layout(). False for an address that is not 32-byte aligned or above 49 bits, a size the
// WIDTH/HEIGHT fields cannot hold, a pitch the PITCH field cannot hold, a depth above 13 bits, a swizzle code above 5.
[[nodiscard]] bool texture_descriptor(const SurfaceLayout& layout, const TextureDescriptorInput& input, uint32_t (&out)[kTextureDescriptorDwords]);

struct SamplerDescriptorInput {
  uint8_t mag = 0, min = 0;           // a6xx_tex_filter
  bool mip_linear = false;            // MIPFILTER_LINEAR_NEAR and _FAR (a linear mip filter)
  uint8_t wrap_s = 0, wrap_t = 0, wrap_r = 0;   // a6xx_tex_clamp
  uint8_t aniso = 0;                  // a6xx_tex_aniso (log2 of the samples)
  int32_t lod_bias = 0;               // fixed radix 8, 13 bits signed (-16 .. 15.996)
  uint32_t min_lod = 0, max_lod = 0;  // ufixed radix 8, 12 bits (0 .. 15.996)
  uint8_t compare_func = 0;           // adreno_compare_func: used only by the shadow lookups (the TGSI device path compares in the shader)
  bool unnormalized = false;
  uint8_t reduction = 0;              // a6xx_reduction_mode
  uint8_t fast_border = 0;            // a6xx_fast_border_color
};

// False for a field value that does not fit.
[[nodiscard]] bool sampler_descriptor(const SamplerDescriptorInput& input, uint32_t (&out)[kSamplerDescriptorDwords]);

}  // namespace hardware::adreno_a7xx
