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

// Surfaces, textures and samplers of the A4xx user-side driver (docs/Hardware/Qualcomm/AdrenoA4xx.md 9 "Linear surface and texture layout",
// 11 "Textures and samplers", 11 "Compute" for the SSBO descriptors, section 16 for the gather and A420 ASTC sRGB descriptors):
//
//   - the linear layout: pitch aligned to 32 pixels (cpp << 5 bytes, cpp rounded up to a power of two), arrays and cubes layer first with a
//     4 KiB aligned layer stride, 3D level first with 4 KiB aligned slices that stop shrinking from level 2 once a slice is 0xf000 or less;
//   - TEX_CONST (8 dwords) for a view of a surface and for a texel buffer, TEX_SAMP (2 dwords), the border-colour entry (64 bytes);
//   - SSBO_0/SSBO_1 for storage buffers and images.
//
// Floating-point inputs are IEEE binary32 bit patterns: the kernel image is built without the floating-point registers, and the conversions
// go through emulation::softfloat.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormat.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a4xx {

// --- Format blocks ---
// The block of a format: 1 x 1 and the element size for the uncompressed groups (8- to 128-bit); for the compressed formats the block
// dimensions and bytes of the format family (ETC1/ETC2/EAC, DXT, BPTC, RGTC/LATC: 4 x 4 of 8 or 16 bytes; ASTC: the dimensions in the name, 16
// bytes). These are properties of the formats themselves, not of the GPU.
struct FormatBlock {
  uint8_t width = 1, height = 1;
  uint8_t bytes = 0;
};
FormatBlock format_block(formats::ApiFormat format);
// The power of two at or above `cpp` (1, 2, 4, 8, 16), used for the 32-pixel pitch alignment.
uint32_t cpp_power_of_two(uint32_t cpp);

// --- Linear layout (9) ---
enum class TextureType : uint8_t { Tex1D, Tex1DArray, Tex2D, Tex2DArray, Rectangle, Cube, CubeArray, Tex3D };

inline constexpr uint32_t kMaxLevels = 16;             // TEX_CONST_0.MIPLVLS holds last - first in 4 bits
inline constexpr uint32_t kMaxDimension = 0x7fff;      // TEX_CONST_1.WIDTH/HEIGHT are 15 bits
inline constexpr uint32_t kMaxLayers = 0x1fff;         // TEX_CONST_3.DEPTH is 13 bits
inline constexpr uint32_t kLayerAlignment = 4096;      // layer stride and 3D slices, 4 KiB units in TEX_CONST_3/4.LAYERSZ
inline constexpr uint32_t kSliceKeepThreshold = 0xf000;
inline constexpr uint32_t kBaseAlignment = 32;          // TEX_CONST_4.BASE bits 31:5

struct SurfaceRequest {
  formats::ApiFormat format = formats::ApiFormat::R8G8B8A8_UNORM;
  TextureType type = TextureType::Tex2D;
  uint32_t width = 1, height = 1;
  uint32_t depth = 1;        // 3D only
  uint32_t layers = 1;       // arrays: the layer count; cubes: 6 per cube; otherwise 1
  uint32_t levels = 1;
};

struct LevelLayout {
  uint32_t offset = 0;       // from the start of a layer (arrays, cubes) or of the surface (3D)
  uint32_t pitch = 0;        // bytes per row of blocks
  uint32_t rows = 0;         // rows of blocks
  uint32_t width = 0, height = 0, depth = 0;   // the level's size in pixels
  uint32_t slice_size = 0;   // bytes of one 2D slice (3D: aligned to 4 KiB, with the keep rule)
  uint32_t size = 0;         // bytes of the level in one layer (3D: every slice)
};

struct SurfaceLayout {
  SurfaceRequest request;
  FormatBlock block;
  uint32_t pitch_alignment = 0;   // bytes: cpp_power_of_two(block bytes) << 5
  LevelLayout levels[kMaxLevels];
  uint32_t layer_stride = 0;      // arrays and cubes: the chain size aligned to 4 KiB; 3D and single layers: the whole chain, aligned
  uint32_t total_size = 0;
  bool level_first() const { return request.type == TextureType::Tex3D; }
};

// Lays out a surface. False (nothing usable in `out`) for a zero size, a size past the descriptor fields, more levels than the full chain or
// than 16, layers on a non-array type, a cube layer count that is not a multiple of 6, depth on a non-3D type, a format the texture unit cannot
// sample or render, or a total past 4 GiB (GPU addresses are 32 bits).
[[nodiscard]] bool layout_surface(const SurfaceRequest& request, SurfaceLayout& out);
// The byte offset of (level, layer) inside the surface: layer first for arrays and cubes, level first and `layer` the slice for 3D. Nothing when
// either is out of range.
[[nodiscard]] Optional<uint32_t> surface_offset(const SurfaceLayout& layout, uint32_t level, uint32_t layer);

// --- Texture descriptors (11) ---
// A view of a laid-out surface at `address` (32-byte aligned).
struct TextureView {
  const SurfaceLayout* layout = nullptr;
  uint32_t address = 0;
  // The view's format; defaults to the surface's. Must have the same block size (a reinterpretation).
  Optional<formats::ApiFormat> format;
  TextureType type = TextureType::Tex2D;   // the view type: a 2D view of an array layer, a 2D array view of a cube, ...
  uint32_t first_level = 0, last_level = 0;
  uint32_t first_layer = 0, layer_count = 1;   // arrays: layers; cubes: 6 x cubes; 3D: ignored (the whole depth)
  uint8_t swizzle[4] = {0, 1, 2, 3};          // a4xx_tex_swiz per channel: 0-3 X-W, 4 zero, 5 one
  bool srgb_decode = true;                     // the SRGB bit for an sRGB format; false samples the raw UNORM values
};
// TEX_CONST_0-7 for the view. Depth formats sample through their texture code (Z24 as X8Z24_UNORM, Z32F as 32_FLOAT); X24S8_UINT samples the
// stencil byte as 8_8_8_8_UINT with SWAP XYZW; X32_S8X24_UINT the separate stencil plane (the surface must be that plane: an S8_UINT layout) as
// 8_UINT. False for an empty or out-of-range view, an unaligned address, a view format of another block size, a swizzle above 5, or a type
// that does not fit the surface.
[[nodiscard]] bool texture_descriptor(const TextureView& view, uint32_t (&out)[8]);

// A texel buffer: `range` bytes from `address` + `offset`, read as `format`.
struct BufferView {
  uint32_t address = 0, offset = 0, range = 0;
  formats::ApiFormat format = formats::ApiFormat::R32_UINT;
  uint8_t swizzle[4] = {0, 1, 2, 3};
};
inline constexpr uint32_t kMaxTexelBufferElements = 1u << 27;
// TEX_CONST for a texel buffer: element count split low 15 bits WIDTH, the rest HEIGHT, TEX_CONST_2.BUFFER, MIPLVLS 0, type BUFFER, the offset
// added to the base. False for a compressed or unsampleable format, a start that is not 32-byte aligned, a range that is not a whole number of
// elements or holds more than 2^27, an empty range, or an overflow of address + offset + range.
[[nodiscard]] bool buffer_texture_descriptor(const BufferView& view, uint32_t (&out)[8]);

// The section 16 gather descriptor: textureGather ignores the swizzle and cannot gather integer formats, so the extra descriptor takes the
// identity swizzle and replaces an integer format by the UNORM (8/16-bit channels) or FLOAT (32-bit channels) format of the same layout. A
// descriptor whose format is not integer only loses its swizzle.
[[nodiscard]] bool gather_descriptor(const TextureView& view, uint32_t (&out)[8]);
// The A420 ASTC sRGB descriptor (section 16): the same view without the SRGB bit, loaded after the normal descriptors. False when the view's
// format is not ASTC sRGB, or the view is invalid.
[[nodiscard]] bool astc_srgb_alpha_descriptor(const TextureView& view, uint32_t (&out)[8]);
bool is_astc_srgb(formats::ApiFormat format);

// --- Samplers (11) ---
enum class Filter : uint8_t { Nearest, Linear };
enum class MipFilter : uint8_t { None, Nearest, Linear };
enum class Wrap : uint8_t { Repeat = 0, ClampToEdge = 1, MirrorRepeat = 2, ClampToBorder = 3, MirrorClamp = 4 };

struct SamplerDesc {
  Filter mag = Filter::Nearest, min = Filter::Nearest;
  MipFilter mip = MipFilter::None;
  Wrap wrap_s = Wrap::Repeat, wrap_t = Wrap::Repeat, wrap_r = Wrap::Repeat;
  uint32_t max_anisotropy = 1;   // 1-16
  uint32_t lod_bias = 0;         // binary32
  uint32_t min_lod = 0;          // binary32
  uint32_t max_lod = 0x41800000; // binary32 16.0
  bool compare = false;
  uint8_t compare_func = 0;      // adreno_compare_func, written only with `compare`
  bool seamless_cube = true;
  bool unnormalized = false;
};
// The anisotropy code: the number of significant bits of min(max_anisotropy / 2, 8): 1x 0, 2x 1, 4x 2, 8x 3, 16x 4.
uint32_t anisotropy_code(uint32_t max_anisotropy);
// TEX_SAMP_0/1. Linear filters become ANISO with anisotropy above 1. LOD bias is signed 13-bit with 8 fraction bits, the LODs unsigned 4.8,
// both saturated; without mipmapping both LODs are clamped to at most 0.125 (11). False for an anisotropy of 0 or above 16, a compare function
// above 7, or a NaN LOD.
[[nodiscard]] bool sampler_descriptor(const SamplerDesc& desc, uint32_t (&out)[2]);
constexpr bool uses_border(const SamplerDesc& desc) {
  return desc.wrap_s == Wrap::ClampToBorder || desc.wrap_t == Wrap::ClampToBorder || desc.wrap_r == Wrap::ClampToBorder;
}

// --- Border colours (11) ---
inline constexpr uint32_t kBorderColorBytes = 64;
// One 64-byte entry: bytes 0-7 four fp16, 16-23 four 16-bit integers, 32-47 four fp32, 48-63 four 32-bit integers; 8-15 and 24-31 stay 0.
// `color` holds the four API components (binary32 for float formats, integers for pure-integer formats). A float format fills the fp16/fp32
// slots, an integer format the integer slots; each API component lands at the slot of the format's channel it maps to (the alpha of A8 in
// slot 0, luminance from red, green and blue with blue written last as the format description does; the depth of a depth format in slot 0; the
// stencil value of X24S8, X32_S8X24 and S8 (API component 0) in slot 0). The 16-bit integer slots take the low 16 bits.
void border_color_entry(formats::ApiFormat format, const uint32_t (&color)[4], uint8_t (&out)[kBorderColorBytes]);

// --- SSBO and image descriptors (11 Compute) ---
// A storage buffer: part 0 = base, 0, 0, 0; part 1 = size in dwords, low 16 bits WIDTH, the rest HEIGHT. False for an unaligned base (32 bytes)
// or a size that is not whole dwords or past 2^32 dwords.
[[nodiscard]] bool storage_buffer_descriptor(uint32_t address, uint32_t bytes, uint32_t (&part0)[4], uint32_t (&part1)[2]);
// A storage image: base at (level, first layer), pitch, array pitch (layer stride for 1D/2D/cube, the level's slice size for 3D), cpp; part 1 cpp,
// format, width, height, depth. A 1D array is described as 2D with the layer count as height and the layer pitch as pitch. A 3D view of one
// layer is a 2D image. False for an invalid view.
[[nodiscard]] bool storage_image_descriptor(const TextureView& view, uint32_t (&part0)[4], uint32_t (&part1)[2]);
// A buffer image: the element count split at bit 16 into WIDTH/HEIGHT.
[[nodiscard]] bool storage_buffer_image_descriptor(const BufferView& view, uint32_t (&part0)[4], uint32_t (&part1)[2]);

}  // namespace hardware::adreno_a4xx
