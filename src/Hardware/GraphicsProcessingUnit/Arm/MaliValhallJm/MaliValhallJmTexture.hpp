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

// Textures and samplers of the v9 descriptor format (docs/Hardware/Arm/MaliValhallJm.md 11.11, 9.6): the 32-byte Texture descriptor and the
// plane descriptors it points at (generic, ASTC 2D/3D, AFBC, chroma 2-plane), the clump format of a plane, the component swizzle, buffer textures,
// the null descriptor of an unbound texture, and the 32-byte Sampler with Mesa's rules (mirrored shadow compare, round-to-nearest-even only when
// a filter is linear, the anisotropic LOD algorithm and performance trilinear).
//
//   state::TextureView view;  view.format = PixelFormat::kR8G8B8A8_UNORM;  view.modifier = layout::Modifier::UInterleaved;
//   view.width = 256;  view.height = 256;  view.image_levels = 9;  view.level_count = 9;  view.base = image_va;
//   state::TextureResult result;
//   if (state::write_texture(texture_view, planes_view, planes_va, view, features, &result) != state::StateError::None) [[unlikely]] return false;
//   state::SamplerState sampler;  sampler.min_filter = sampler.mag_filter = state::Filter::Linear;  sampler.mip_filter = state::MipFilter::Linear;
//   (void)state::write_sampler(sampler_view, sampler);
//
// Every writer checks its arguments first and writes nothing when one is refused.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmImageLayout.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::state {

inline constexpr uint32_t kTextureBytes = desc::Texture::kBytes;   // 32
inline constexpr uint32_t kPlaneBytes = desc::GenericPlane::kBytes; // 32, every plane type
inline constexpr uint32_t kSamplerBytes = desc::Sampler::kBytes;    // 32
inline constexpr uint32_t kMaxTextureExtent = 65536;                // 16-bit fields stored minus one
inline constexpr uint32_t kMaxTextureLevels = 16;
// The fixed-point LOD fields (ulod, slod) hold the value x 256.
inline constexpr uint32_t kLodOne = 256;
inline constexpr uint32_t kMaxUlod = (1u << 13) - 1;                // 31.996
inline constexpr int32_t kMinSlod = -32768, kMaxSlod = 32767;       // -128 .. 127.996

// --- Planes
// The Clump Format of a plane of `format` (11.11): a special value for ETC, BC, the stencil-only and luminance/alpha formats and the YUV
// subsamplings, otherwise RAW by bytes per pixel. Empty for ASTC (an ASTC plane has none), for a format with no raw clump of its size and for the
// two packed YUV formats (AFBC only).
Optional<uint32_t> clump_format(formats::PixelFormat format);

// How many memory planes a YUV format has (1 packed 4:2:2, 2 luma + interleaved chroma, 3 luma + two chroma planes); 0 for other formats.
uint32_t yuv_plane_count(formats::PixelFormat format);

// The Component Swizzle: the source channel (desc::Channel: R, G, B, A, 0, 1) of R, G, B and A. Empty for a value above 5.
Optional<uint32_t> component_swizzle(const uint8_t (&channels)[4]);

enum class TextureDimension : uint8_t { D1, D2, D3, Cube };

// One memory plane of a YUV image (the caller lays YUV images out: they come from video engines with their own strides).
struct YuvPlane {
  uint64_t base = 0;
  uint64_t row_stride = 0;   // 16-byte aligned (any value for the 10-bit packed formats R10_G10B10_*), linear or U-interleaved per the modifier
  uint64_t size = 0;         // bytes of the plane
};

struct TextureView {
  formats::PixelFormat format = formats::PixelFormat::kR8G8B8A8_UNORM;
  layout::Modifier modifier = layout::Modifier::Linear;
  layout::AfbcOptions afbc{};
  bool afbc_split_block = false, afbc_yuv_transform = false;
  TextureDimension dimension = TextureDimension::D2;
  // The image (level 0): what layout::compute() lays out from `base`.
  uint32_t width = 1, height = 1, depth = 1;
  uint32_t image_levels = 1, image_layers = 1, samples = 1;
  uint64_t base = 0;                   // the image's GPU address (64-byte aligned; 4 KiB with AFBC tiled headers is the layout's)
  // The view: levels [first_level, first_level + level_count), layers [first_layer, first_layer + layer_count); a cube counts six layers per cube.
  uint32_t first_level = 0, level_count = 1, first_layer = 0, layer_count = 1;
  uint8_t swizzle[4] = {desc::Channel::kR, desc::Channel::kG, desc::Channel::kB, desc::Channel::kA};
  uint32_t min_lod = 0;                // the API's minimum LOD x 256 (the descriptor gets max(0, min_lod - first_level))
  bool storage = false;                // a storage image: identity swizzle, one level, the storage binding
  uint32_t cr_siting = 0xFF;           // YUV: a Cr siting overriding the format's (0..7); 0xFF keeps it
  YuvPlane yuv[3]{};                   // YUV: the planes (yuv_plane_count() of them); the image fields above give the extent only
};

struct TextureResult {
  uint32_t planes = 0;                 // plane descriptors written at planes_address
  uint32_t plane_bytes = 0;            // planes x 32
};

// Bytes of plane descriptors a view needs: layer_count x level_count, twice for a two- or three-plane YUV format.
Optional<uint32_t> texture_plane_bytes(const TextureView& view);

// Writes the Texture descriptor into `texture_out` and its planes into `planes_out`, which the GPU sees at `planes_address` (32-byte aligned).
// `texture_features` are TEXTURE_FEATURES_0..3 (a compressed format needs its bit). Refused: a format without the texture (or storage) binding or
// not supported, a view outside the image, an extent or level count the fields cannot hold, a dimension that does not fit the format (ASTC 3D
// needs 3D, a 3D image has one layer and one sample, a cube six layers per cube), AFBC of a multisampled, compressed or YUV image, a misaligned
// address, and output views that are too short.
[[nodiscard]] StateError write_texture(ByteView texture_out, ByteView planes_out, uint64_t planes_address, const TextureView& view,
                                       const uint32_t (&texture_features)[4], TextureResult* result = nullptr);

// A buffer texture (texel buffer): a 1D Texture whose plane is a Buffer of type Structure with stride = bytes per element and the format's word as
// the conversion. `elements` 1..65536 (the Width field); `address` + elements x stride must lie within `size`.
struct BufferTextureView {
  formats::PixelFormat format = formats::PixelFormat::kR32_UINT;
  uint64_t address = 0;
  uint64_t size = 0;
  uint32_t elements = 0;
  uint8_t swizzle[4] = {desc::Channel::kR, desc::Channel::kG, desc::Channel::kB, desc::Channel::kA};
  bool storage = false;
};
[[nodiscard]] StateError write_buffer_texture(ByteView texture_out, ByteView plane_out, uint64_t plane_address, const BufferTextureView& view);

// The Null Descriptor of an unbound texture, sampler or image slot (32 bytes, Type Null).
[[nodiscard]] StateError write_null_descriptor(ByteView out);

// --- Samplers
enum class Filter : uint8_t { Nearest, Linear };
enum class MipFilter : uint8_t { None, Nearest, Linear };

struct SamplerState {
  Filter min_filter = Filter::Nearest, mag_filter = Filter::Nearest;
  MipFilter mip_filter = MipFilter::None;
  uint32_t wrap_s = desc::WrapMode::kClampToEdge, wrap_t = desc::WrapMode::kClampToEdge, wrap_r = desc::WrapMode::kClampToEdge;   // desc::WrapMode
  // LODs x 256. Larger values are saturated to the fields (31.996 and -128 .. 127.996): a LOD beyond any level count changes nothing.
  uint32_t min_lod = 0, max_lod = kMaxUlod;
  int32_t lod_bias = 0;
  bool compare = false;
  uint32_t compare_function = desc::Func::kNever;   // the API's function (desc::Func numbering is GL's)
  uint32_t max_anisotropy = 1;                      // 1..16
  bool seamless_cube_map = true, normalized_coordinates = true;
  bool srgb_override = false;                       // sample an sRGB format without the conversion
  uint32_t border[4] = {};                          // the border colour as the format reads it: fp32 bits or integers
};
// The hardware evaluates the comparison with its operands swapped (11.11): LESS and GREATER, LEQUAL and GEQUAL exchange. Empty above 7.
Optional<uint32_t> mirror_compare_function(uint32_t api_function);
// Refused: a wrap mode the enumeration does not have, min_lod above max_lod, an anisotropy of 0 or above 16, a compare function above 7.
[[nodiscard]] StateError write_sampler(ByteView out, const SamplerState& sampler);

}  // namespace hardware::mali_valhall_jm::state
