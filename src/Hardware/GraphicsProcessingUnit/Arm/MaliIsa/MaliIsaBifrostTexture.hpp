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

// The 32-bit words Bifrost texturing and tile access take as operands (docs/Hardware/Arm/MaliShaderIsa.md section 8.8): the texture operation
// descriptor of TEXC and its relatives (usually an embedded constant), the dual texture descriptor of TEXC_DUAL, the texel offset word and the pixel
// index word of LD_TILE, ST_TILE and BLEND. Each has a pack function that refuses a value the document does not define and an unpack function that
// refuses a word holding one.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::mali_isa::bifrost {

namespace texop {
inline constexpr uint8_t kGradientFromDerivatives = 4, kGradient = 5, kFetch = 6, kSample = 7;
inline constexpr uint8_t kCube = 0, k1D = 1, k2D = 2, k3D = 3;
// LOD modes (sample and gradient ops).
inline constexpr uint8_t kLodGradient = 3, kLodExplicit = 4, kLodBiasClamp = 5, kLodZero = 6, kLodComputed = 7;
// Fetch modes.
inline constexpr uint8_t kFetchTexel = 1, kGather4Rgba = 3, kGather4R = 4, kGather4G = 5, kGather4B = 6, kGather4A = 7;
// Index modes (immediate_indices clear) and operation modes.
inline constexpr uint8_t kIndicesImmediate = 0, kTextureFromStaging = 1, kSamplerFromStaging = 2, kBothFromStaging = 3;
inline constexpr uint8_t kOperationDual = 1, kOperationSingle = 3;
}  // namespace texop

struct TextureOperation {
  bool immediate_indices = true;
  uint8_t sampler_index = 0;     // immediate_indices: bits 3:0
  uint8_t index_mode = 0;        // otherwise: bits 1:0
  uint8_t operation_mode = texop::kOperationSingle;   // otherwise: bits 3:2 (3 single, 1 dual)
  uint8_t texture_index = 0;     // bits 10:4 (the shared index in index mode 0)
  uint8_t op = texop::kSample;
  bool offset_or_bias_disable = false;
  bool shadow_or_clamp_disable = false;
  bool array = false;
  uint8_t dimension = texop::k2D;
  uint8_t lod_or_fetch = texop::kLodComputed;
  uint8_t result_format = 4;     // 0 to 3 f16, 4 to 7 f32 (plain, positive, [-1, 1], [0, 1]), 12 u16, 13 s16, 14 u32, 15 s32
  uint8_t write_mask = 15;

  bool operator==(const TextureOperation& o) const;
};

[[nodiscard]] Optional<uint32_t> pack_texture_operation(const TextureOperation& op);
[[nodiscard]] Optional<TextureOperation> unpack_texture_operation(uint32_t word);

struct DualTextureDescriptor {
  uint8_t primary_sampler = 0, primary_texture = 0;       // 2 bits each
  uint8_t secondary_sampler = 0, secondary_texture = 0;   // 2 bits each
  bool index_mode_zero = false;
  uint8_t secondary_register = 0;                         // 6 bits
  uint8_t secondary_format = 0, primary_format = 0;       // 3 bits each
  uint8_t secondary_mask = 0, primary_mask = 0;           // 4 bits each

  bool operator==(const DualTextureDescriptor& o) const;
};

// The mode field (bits 3:2) is 1; bit 10 is reserved zero.
[[nodiscard]] Optional<uint32_t> pack_dual_descriptor(const DualTextureDescriptor& d);
[[nodiscard]] Optional<DualTextureDescriptor> unpack_dual_descriptor(uint32_t word);

struct TexelOffset {
  int8_t x = 0, y = 0, z = 0;     // -31 to +31
  uint8_t sample = 0;             // the multisample index
};
[[nodiscard]] Optional<uint32_t> pack_texel_offset(const TexelOffset& offset);
[[nodiscard]] Optional<TexelOffset> unpack_texel_offset(uint32_t word);

inline constexpr uint8_t kCurrentPixel = 255;   // y: the pixel the thread shades (x is then 0)
inline constexpr uint8_t kAllSamples = 255;
inline constexpr uint8_t kMegaSample = 128;     // named by Mesa, never used, meaning unknown: refused

struct PixelIndex {
  uint8_t sample = kAllSamples;
  uint8_t render_target = 0;
  uint8_t x = 0, y = kCurrentPixel;
};
[[nodiscard]] Optional<uint32_t> pack_pixel_index(const PixelIndex& index);
[[nodiscard]] Optional<PixelIndex> unpack_pixel_index(uint32_t word);

}  // namespace hardware::mali_isa::bifrost
