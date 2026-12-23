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

// Texture descriptors and samplers (docs/Hardware/Arm/MaliMidgard.md 11.5; Descriptors companion "Texture", "Surface With Stride", "Sampler"):
// the 32-byte header followed by its surface list (one 16-byte entry per layer, level, face and sample, ordered in that nesting), the v5
// pointer tags for ASTC block sizes and AFBC's colour transform, the format gating of TEXTURE_FEATURES_0, and the 32-byte sampler with the
// reversed compare operands, the legacy clamp modes and fixed-point LODs. The surface addresses come from a surface::Plan
// (MaliMidgardSurface.hpp). Pure encoders that write nothing on a refusal.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardSurface.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_midgard::texture {

inline constexpr uint32_t kHeaderWords = desc::Texture::kBytes / 4;               // 8
inline constexpr uint32_t kSurfaceWords = desc::SurfaceWithStride::kBytes / 4;    // 4
inline constexpr uint32_t kSamplerWords = desc::Sampler::kBytes / 4;              // 8
inline constexpr uint32_t kIdentitySwizzle = 0x688;                               // R, G, B, A

enum class Dimension : uint8_t { k1d, k2d, k3d, kCube };

struct TextureDesc {
  Dimension dimension = Dimension::k2d;
  const formats::FormatInfo* format = nullptr;
  uint32_t width = 1, height = 1, depth = 1;   // depth: 3D only
  uint32_t samples = 1;                         // 2D only
  uint32_t array_size = 1;                      // layers; cube maps: the number of cubes (6 faces each)
  uint32_t levels = 1;
  uint32_t swizzle = kIdentitySwizzle;          // the view's swizzle (descriptor word 4)
  surface::Layout layout = surface::Layout::kLinear;
  uint64_t base = 0;                            // the image's GPU address (64-byte aligned)
  bool afbc_ytr = false;                        // v5 AFBC written with the colour transform
  uint32_t astc_block[3] = {4, 4, 1};           // v5 ASTC block width, height, depth (depth > 1: ASTC 3D)
};

// The surface-list length of a texture: layers x levels x faces x samples (3D: one per level).
uint32_t surface_count(const TextureDesc& texture);
// Header + surface list, in words.
inline uint32_t descriptor_words(const TextureDesc& texture) { return kHeaderWords + kSurfaceWords * surface_count(texture); }

// The v5 tag of a surface pointer (bits [5:0]): ASTC 2D (block width code [2:0], height [5:3]) or 3D ([1:0], [3:2], [5:4]) block sizes, AFBC's
// YTR flag. Empty for a block size the enums do not name.
[[nodiscard]] Optional<uint32_t> pointer_tag(const TextureDesc& texture);

// Writes the descriptor of `texture` laid out by `plan` (surface::plan of the matching ImageDesc: layers = array_size x 6 for cube maps).
// Checks the format for texture use on the part (formats::usable: TEXTURE_FEATURES_0 for compressed formats, ASTC and AFBC on v5 only), the
// sizes against the 16-bit fields, and the plan against the texture.
[[nodiscard]] bool encode_texture(Words words, uint8_t architecture, const Features* features, const TextureDesc& texture,
                                  const surface::Plan& plan);

// --- Sampler.
enum class Wrap : uint8_t {
  kRepeat, kClampToEdge, kClamp, kClampToBorder, kMirroredRepeat, kMirroredClampToEdge, kMirroredClamp, kMirroredClampToBorder,
};
enum class Mip : uint8_t { kNone, kNearest, kLinear, kLinearPerformance };
enum class Compare : uint8_t { kNever, kLess, kEqual, kLessEqual, kGreater, kNotEqual, kGreaterEqual, kAlways };   // API (OpenGL) order

struct SamplerDesc {
  bool magnify_linear = false, minify_linear = false;
  Mip mip = Mip::kNone;
  bool normalized = true;
  int32_t lod_bias_256 = 0;        // signed 8.8 (value x 256)
  uint32_t min_lod_256 = 0;        // unsigned 8.8
  uint32_t max_lod_256 = 0;
  Wrap wrap[3] = {Wrap::kClampToEdge, Wrap::kClampToEdge, Wrap::kClampToEdge};
  bool compare = false;
  Compare compare_function = Compare::kNever;
  bool seamless_cube = true;
  uint32_t border[4] = {};         // raw 32-bit words (float or integer by format)
};
// The Func value for an API compare function (operands reversed: LESS <-> GREATER, LEQUAL <-> GEQUAL).
uint32_t compare_func(Compare compare);
// The Wrap Mode value; the legacy clamp modes become their clamp-to-edge forms with nearest filtering (11.5).
uint32_t wrap_mode(Wrap wrap, bool linear_filtering);
// Writes a sampler. Mip kNone samples level `min_lod` only (mipmap mode nearest, max LOD = min LOD). Refuses LODs beyond the fields and a
// minimum above the maximum.
[[nodiscard]] bool encode_sampler(Words words, const SamplerDesc& sampler);

}  // namespace hardware::mali_midgard::texture
