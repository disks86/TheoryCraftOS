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

// Textures and samplers (docs/Hardware/Arm/MaliBifrost.md section 11 "Textures and samplers"): the 32-byte Texture descriptor of an image view and
// its array of 16-byte Surface With Stride entries in the order of each architecture (v7: layer, sample, level; v6: layer, level, face, sample;
// 3D: one per level), the surface pointers of linear, u-interleaved and AFBC images with the AFBC pointer flags, the v7 AFBC component-order split,
// and the 32-byte Sampler descriptor (wrap modes, filters, mipmap mode, LOD clamps and bias as 8.8 fixed point, the flipped comparison, anisotropy,
// border colour). No float is used: LOD values arrive as IEEE binary32 bit patterns (the AArch64 kernel has no floating point).
//
//   TextureRequest view{arch, info, &layout, ImageLayout::UInterleaved, {}, image_va, texture_dimension::k2D, 0, levels, 0, 1, 1};
//   const uint32_t entries = texture_surface_count(view);   // x 16 bytes, 16-byte aligned
//   if (write_texture(descriptor, surfaces, surfaces_va, view) != TextureError::None) ...
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostImageLayout.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kSurfaceEntryBytes = 16;
inline constexpr uint32_t kCubeFaces = 6;

struct TextureRequest {
  uint32_t arch = 7;
  const FormatInfo* format = nullptr;
  const ImageLayoutResult* layout = nullptr;   // the image's layout (compute_image_layout)
  ImageLayout kind = ImageLayout::Linear;
  AfbcMode afbc;
  uint64_t base_va = 0;                        // the image's GPU address (AFBC: 128-byte aligned; others 64)
  uint32_t dimension = desc::common::texture_dimension::k2D;
  uint32_t first_level = 0, level_count = 1;
  uint32_t first_layer = 0, layer_count = 1;   // array layers; for a cube the faces (both multiples of 6)
  uint32_t samples = 1;
  Swizzle swizzle = kSwizzleIdentity;          // the view's swizzle on top of the format's
  uint32_t min_lod = 0;                        // 8.8 fixed point, relative to first_level
};

enum class TextureError : uint8_t {
  None,
  BadRequest,     // no format or layout, a level or layer outside the image, a cube count not a multiple of 6, sample count mismatch
  BadFormat,      // the format has no word on this architecture, or an AFBC order that cannot be split
  NotAligned,     // the base address is not aligned to what the layout needs (the low bits carry the AFBC flags)
  TooLarge,       // a stride beyond the 32-bit fields, or an extent beyond 65536
  ShortOutput,    // the descriptor or surface views are too short
};
const char* texture_error_name(TextureError error);

// The Surface With Stride entries the view needs.
uint32_t texture_surface_count(const TextureRequest& request);
// The AFBC flags of a surface pointer (YTR, SPLIT_BLOCK, WIDE_BLOCK, PREFETCH, and on v7 TILED_HEADER and CHECK_PAYLOAD_RANGE except for 3D).
uint32_t afbc_surface_flags(uint32_t arch, const AfbcMode& mode, uint32_t dimension);
// The ASTC block size carried in the low bits of an ASTC surface pointer: height_code << 3 | width_code (ASTC 2D Dimension codes: 4, 5, 6, 8, 10,
// 12), or for 3D blocks depth << 4 | height << 2 | width (ASTC 3D Dimension codes: 3, 4, 5, 6). Empty for a block size without a code. (The
// graphics interface has no ASTC formats yet; these are for the formats that add them.)
[[nodiscard]] Optional<uint32_t> astc_2d_surface_tag(uint32_t block_width, uint32_t block_height);
[[nodiscard]] Optional<uint32_t> astc_3d_surface_tag(uint32_t block_width, uint32_t block_height, uint32_t block_depth);
// The texture's format word and final swizzle: the format word of its memory order (on v7 with AFBC the allowed pre order), and the view swizzle
// composed with the format's (depth replication on v7, the AFBC post swizzle). False as TextureError::BadFormat.
[[nodiscard]] bool texture_format_and_swizzle(const TextureRequest& request, uint32_t* format_word, Swizzle* swizzle);
// Writes the Texture descriptor (32 bytes) and the surface array (texture_surface_count x 16 bytes, at GPU address surfaces_va, 16-byte aligned).
[[nodiscard]] TextureError write_texture(ByteView descriptor, ByteView surfaces, uint64_t surfaces_va, const TextureRequest& request);

// --- Samplers.
enum class SamplerWrap : uint8_t { Repeat, ClampToEdge, MirrorRepeat, ClampToBorder, MirrorOnce };   // graphics::AddressMode order
enum class SamplerMip : uint8_t { None, Nearest, Linear };                                             // graphics::MipFilter order
struct SamplerState {
  bool min_linear = false, mag_linear = false;
  SamplerMip mip = SamplerMip::None;
  SamplerWrap wrap_s = SamplerWrap::Repeat, wrap_t = SamplerWrap::Repeat, wrap_r = SamplerWrap::Repeat;
  bool compare = false;
  uint8_t compare_op = 0;        // graphics::CompareOp (Never .. Always): the reference <op> texel
  uint32_t lod_bias_bits = 0;    // IEEE binary32 bit patterns
  uint32_t min_lod_bits = 0;
  uint32_t max_lod_bits = 0x447A0000u;   // 1000.0
  uint32_t max_anisotropy = 1;   // 1 to 16; above 1 only where the model has anisotropic filtering
  bool normalized = true;
  bool seamless_cube = true;
  uint32_t border[4] = {};       // raw 32-bit channels (floats' bits, or integers)
};
// The Func a comparison is programmed as: Mesa flips the sense (Less <-> Greater, LessEqual <-> GreaterEqual); Never when the sampler does not compare.
uint32_t sampler_compare_function(bool compare, uint32_t compare_op);
// IEEE binary32 bits to the sampler's 8.8 fixed point: ulod clamped to [0, 8191 / 256], slod to [-128, 127 + 255 / 256]; NaN gives 0.
uint32_t ulod_from_float_bits(uint32_t bits);
uint32_t slod_from_float_bits(uint32_t bits);
// False for an anisotropy above 16 or 0, or above 1 when `anisotropic_filtering` (Identification) is false; for a compare op above 7.
[[nodiscard]] bool write_sampler(ByteView descriptor, const SamplerState& state, bool anisotropic_filtering);
// The border colour stored for a texture whose format took a post swizzle (v7 AFBC): border[post[i]] = colour[i] for the colour channels.
void preswizzle_border(Swizzle post, const uint32_t colour[4], uint32_t out[4]);

}  // namespace hardware::mali_bifrost
