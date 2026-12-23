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

// Texture headers, samplers and texture handles (docs/Hardware/Nvidia/TuringAndLater.md 11.5, TuringAndLater.Descriptors.md and
// TuringAndLater.Formats.md). Turing to Ada use the version 1 layouts (TEXHEAD_BL, TEXHEAD_PITCH, TEXHEAD_1D), Hopper and later the
// version 2 layouts (TEXHEAD_V2_BL, _V2_PITCH, _V2_1DRT), which the 3D channel selects with SET_TEXTURE_HEADER_VERSION = 1 (11.2 step 11).
// Every header and sampler is 8 words. All functions are pure; a view the header cannot express is refused (false) and the output
// zeroed, never truncated.
//
// Not done (document 19, status file): the colour-key headers (BLCK, PITCHCK: the effect of COLOR_KEY_OP/VALUE is not described by any
// source) and the structured-buffer header (no driver writes it); ETC2, EAC and ASTC formats are refused on discrete chips (Formats
// companion, "tk1").
//
// Decisions where the document is silent (status file): a cube map or cube array stores the number of cubes (layers / 6) in
// DEPTH_MINUS_ONE; the multisample modes are 1X1, 2X1, 2X2, 4X2 and 4X4 for 1, 2, 4, 8 and 16 samples (the _D3D variants for the
// Direct3D sample layout of 2 and 8 samples); the LOD fields (MIN_LOD_CLAMP, MIP_LOD_BIAS, the sampler clamps) are taken as the caller's
// field values, because no companion gives their fixed-point format; anisotropy above 1 selects MIN_ANISO.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringImage.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_turing {

inline constexpr uint32_t kNvTuringDescriptorWords = 8;   // texture headers and samplers are 32 bytes

[[nodiscard]] const NvTuringFormatInfo& nv_turing_format_info(NvTuringFormat format);
// The table row with this name (R8G8B8A8_UNORM, ...); empty when there is none.
[[nodiscard]] Optional<NvTuringFormat> nv_turing_find_format(const char* name);

// Which header layouts the 3D class takes: version 2 from HOPPER_A (0xcb97) on.
[[nodiscard]] constexpr bool nv_turing_texture_header_v2(uint16_t threed_class) { return threed_class >= 0xcb97; }

enum class NvTuringTextureType : uint8_t {
  OneD = 0, TwoD = 1, ThreeD = 2, Cubemap = 3, OneDArray = 4, TwoDArray = 5, OneDBuffer = 6, TwoDNoMipmap = 7, CubemapArray = 8,
};

// A view swizzle component: the format's own channel, or a constant.
enum class NvTuringSwizzle : uint8_t { R, G, B, A, Zero, One };

struct NvTuringImageView {
  NvTuringFormat format = NvTuringFormat::kR8g8b8a8Unorm;
  NvTuringTextureType type = NvTuringTextureType::TwoD;
  uint64_t address = 0;               // level 0 of the first layer of the view; block linear 512-byte aligned, pitch 32-byte aligned
  bool pitch_linear = false;          // a TEXHEAD_PITCH image (type TwoDNoMipmap, one level, one sample)
  uint64_t pitch_bytes = 0;           // pitch images: multiple of 32, below 4 MiB
  NvTuringTiling tiling;              // block-linear images: level 0's block (GOBs per block as log2)
  uint32_t width = 1, height = 1;     // pixels
  uint32_t depth_or_layers = 1;       // depth for 3D, layer count for arrays (and cubes: a multiple of 6), 1 otherwise
  uint32_t levels = 1;                // mip levels the image has (MAX_MIP_LEVEL = levels - 1)
  uint32_t base_level = 0, level_count = 1;   // the view's levels: RES_VIEW_MIN_MIP_LEVEL / _MAX_MIP_LEVEL
  uint32_t samples = 1;               // 1, 2, 4, 8 or 16
  NvTuringSampleLayout sample_layout = NvTuringSampleLayout::Plain;
  NvTuringSwizzle swizzle[4] = {NvTuringSwizzle::R, NvTuringSwizzle::G, NvTuringSwizzle::B, NvTuringSwizzle::A};
  uint32_t min_lod_clamp = 0;         // the MIN_LOD_CLAMP field value (12 bits)
  bool normalized_coordinates = true;
  bool allow_tegra_formats = false;   // ETC2/EAC/ASTC: only on Tegra (the Formats companion's "tk1")
};

// The header for an image view; false (out zeroed) when the view or the format does not fit the layout.
[[nodiscard]] bool nv_turing_image_header(uint16_t threed_class, const NvTuringImageView& view, ArrayView<uint32_t> out);

struct NvTuringBufferView {
  NvTuringFormat format = NvTuringFormat::kR32Uint;
  uint64_t address = 0;               // byte address of the first element
  uint32_t elements = 0;              // at least 1
  NvTuringSwizzle swizzle[4] = {NvTuringSwizzle::R, NvTuringSwizzle::G, NvTuringSwizzle::B, NvTuringSwizzle::A};
};
// TEXHEAD_1D (Turing to Ada) or TEXHEAD_V2_1DRT (Hopper and later) for a texel buffer; the format needs the buffer capability.
[[nodiscard]] bool nv_turing_buffer_header(uint16_t threed_class, const NvTuringBufferView& view, ArrayView<uint32_t> out);

// A null descriptor (Volta and later): 32 zero bytes.
void nv_turing_null_descriptor(ArrayView<uint32_t> out);

enum class NvTuringAddressMode : uint8_t {
  Wrap = 0, Mirror = 1, ClampToEdge = 2, Border = 3, ClampOgl = 4, MirrorOnceClampToEdge = 5, MirrorOnceBorder = 6, MirrorOnceClampOgl = 7,
};
enum class NvTuringCompare : uint8_t { Never = 0, Less = 1, Equal = 2, LessEqual = 3, Greater = 4, NotEqual = 5, GreaterEqual = 6, Always = 7 };
enum class NvTuringFilter : uint8_t { Nearest, Linear };
enum class NvTuringMipFilter : uint8_t { None, Nearest, Linear };
enum class NvTuringReduction : uint8_t { None = 0, Minimum = 1, Maximum = 2 };

struct NvTuringSamplerDesc {
  NvTuringAddressMode address_u = NvTuringAddressMode::Wrap, address_v = NvTuringAddressMode::Wrap, address_p = NvTuringAddressMode::Wrap;
  bool compare = false;
  NvTuringCompare compare_func = NvTuringCompare::Never;
  NvTuringFilter mag = NvTuringFilter::Nearest, min = NvTuringFilter::Nearest;
  NvTuringMipFilter mip = NvTuringMipFilter::None;
  uint32_t max_anisotropy = 1;        // 1 to 16; rounded down to the nearest step the field has (1, 2, 4, 6, 8, 10, 12, 16)
  NvTuringReduction reduction = NvTuringReduction::None;
  bool seamless_cube = true;          // CUBEMAP_INTERFACE_FILTERING AUTO_SPAN_SEAM, else USE_WRAP
  bool unnormalized = false;          // FLOAT_COORD_NORMALIZATION FORCE_UNNORMALIZED_COORDS
  bool srgb_conversion = false;       // S_R_G_B_CONVERSION of the border colour
  uint32_t lod_bias = 0;              // MIP_LOD_BIAS field value (13 bits)
  uint32_t min_lod = 0, max_lod = 0;  // MIN_LOD_CLAMP / MAX_LOD_CLAMP field values (12 bits)
  uint32_t border[4] = {0, 0, 0, 0};  // BORDER_COLOR_R/G/B/A as 32-bit patterns
  uint8_t srgb_border[3] = {0, 0, 0}; // S_R_G_B_BORDER_COLOR_R/G/B
};
[[nodiscard]] bool nv_turing_sampler(const NvTuringSamplerDesc& desc, ArrayView<uint32_t> out);

// The 32-bit handle a shader names a texture by: header index in bits 19:0, sampler index in bits 31:20 (SAMPLER_INDEX INDEPENDENTLY).
[[nodiscard]] Optional<uint32_t> nv_turing_texture_handle(uint32_t header_index, uint32_t sampler_index);

}  // namespace hardware::nv_turing
