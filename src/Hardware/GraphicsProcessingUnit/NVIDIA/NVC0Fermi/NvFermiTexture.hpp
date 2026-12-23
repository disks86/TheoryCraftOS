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

// Fermi texture headers (TIC) and samplers (TSC) (docs/Hardware/Nvidia/NVC0Fermi.md section 11.6, the word layouts of
// NVC0Fermi.TextureHeaders.md through the generated NvFermiClasses.hpp), and the method streams that set the two pools, bind entries to
// a shader stage and invalidate the header and sampler caches (11.5 step 7; NVC0Fermi.Methods3D.md).
//
// The encoders check every value against the field it goes into and the named values the companion lists, and refuse (BadArgument)
// anything else, so that a header the hardware would misread never reaches a pool. Values the document leaves open (how a size is
// stored, the fixed-point formats) are recorded in the status file; the encoder stores them as Mesa's Fermi path does.
//
// Pure functions over caller-owned views; safe from any thread. No floating point (the AArch64 kernel has none): LOD values are signed
// or unsigned 4.8 fixed point (1/256 steps) and border colours are IEEE single bit patterns.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiMme.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvfTicWords = 8;
inline constexpr uint32_t kNvfTscWords = 8;
inline constexpr uint32_t kNvfTexEntryBytes = 32;
inline constexpr uint64_t kNvfGpuAddressLimit = uint64_t{1} << 40;   // OFFSET_UPPER is 8 bits over a 32-bit lower word
inline constexpr uint32_t kNvfTexBindGroups = 5;                     // the five 3D shader-stage bind groups Mesa uses (status file)

// Mesa's pools (11.5 step 7): 2048 headers, the samplers 64 KiB further on, 2048 of them.
inline constexpr uint32_t kNvfTicPoolEntries = 2048;
inline constexpr uint32_t kNvfTscPoolOffset = 64 * 1024;
inline constexpr uint32_t kNvfTscPoolEntries = 2048;

enum class NvFermiTexLayout : uint8_t {
  BlockLinear,   // a tiled surface of section 9.4 (any texture type except a buffer and TWO_D_NO_MIPMAP)
  Pitch,         // a linear 2D surface without mip levels (type TWO_D_NO_MIPMAP)
  Buffer,        // a linear 1D buffer of `width` elements (type ONE_D_BUFFER)
};

struct NvFermiTicDesc {
  // Word 0: the format (cls::tic::k0_ComponentSizes_* and k0_*DataType_*) and the swizzle (k0_XSource_* ...).
  uint8_t component_sizes = cls::tic::k0_ComponentSizes_A8B8G8R8;
  uint8_t data_type[4] = {cls::tic::k0_RDataType_NUM_UNORM, cls::tic::k0_RDataType_NUM_UNORM, cls::tic::k0_RDataType_NUM_UNORM,
                          cls::tic::k0_RDataType_NUM_UNORM};   // r, g, b, a
  uint8_t swizzle[4] = {cls::tic::k0_XSource_IN_R, cls::tic::k0_XSource_IN_G, cls::tic::k0_XSource_IN_B, cls::tic::k0_XSource_IN_A};
  bool pack_components = false;

  NvFermiTexLayout layout = NvFermiTexLayout::BlockLinear;
  uint8_t texture_type = cls::tic::k2_TextureType_TWO_D;   // block-linear only; Pitch and Buffer imply their type
  uint64_t address = 0;          // GPU virtual address of level 0, layer 0 (below 1 << 40)
  uint32_t width = 1;            // texels; for a buffer, elements (below 1 << 30)
  uint32_t height = 1;
  uint32_t depth = 1;            // 3D: slices; arrays: layers; cubes: faces (6 per cube)
  uint8_t last_level = 0;        // the resource's last mip level (0-14)
  uint8_t view_first_level = 0;  // version 2 only: the view's mip range inside 0..last_level
  uint8_t view_last_level = 0;
  uint32_t tile_mode = 0;        // block-linear: the tile-mode word of level 0 (nvf_tile_mode_word, section 9.4)
  uint32_t pitch = 0;            // pitch layout: bytes per row (below 1 << 20)
  bool srgb = false;
  bool normalized_coords = true; // false for a buffer
  bool depth_texture = false;
  bool header_version2 = true;   // block-linear only (Mesa writes version 2 there and version 1 for pitch and buffer textures)
  uint8_t multisample_mode = cls::tic_v2::k7_MultiSampleCount_MODE_1X1;   // version 2 only
  uint16_t min_lod_clamp = 0;    // version 2 only: 4.8 fixed point, 0..0xfff
  uint8_t max_anisotropy = cls::tic::k6_MaxAnisotropy_ANISO_1_TO_1;
  uint32_t color_key = 0;        // version 1 only: word 7
};

// Encodes the eight words of a texture header into `out` (at least kNvfTicWords). BadArgument for a value that does not fit its field,
// one the companion does not name, a size outside the 9.4 limits, a mip range outside the resource, a cube that is not 6 faces (or a
// multiple of 6 for a cube array), a multisampled header that is not a single-level 2D texture, a buffer with normalized coordinates,
// version 2 on a pitch or buffer texture, or a short `out`. `out` is not written on failure.
[[nodiscard]] NvFermiStatus nvf_tic_encode(const NvFermiTicDesc& desc, ArrayView<uint32_t> out);

struct NvFermiTscDesc {
  uint8_t address_u = cls::tsc::k0_AddressU_WRAP;   // cls::tsc::k0_AddressU_*
  uint8_t address_v = cls::tsc::k0_AddressV_WRAP;
  uint8_t address_p = cls::tsc::k0_AddressP_WRAP;
  bool depth_compare = false;
  uint8_t depth_compare_func = cls::tsc::k0_DepthCompareFunc_ZC_NEVER;
  bool srgb_conversion = true;        // Mesa sets it on every sampler
  uint8_t font_filter_width = cls::tsc::k0_FontFilterWidth_SIZE_2;    // Mesa's value
  uint8_t font_filter_height = cls::tsc::k0_FontFilterHeight_SIZE_2;
  uint8_t max_anisotropy = cls::tsc::k0_MaxAnisotropy_ANISO_1_TO_1;
  uint8_t mag_filter = cls::tsc::k1_MagFilter_MAG_POINT;
  uint8_t min_filter = cls::tsc::k1_MinFilter_MIN_POINT;
  uint8_t mip_filter = cls::tsc::k1_MipFilter_MIP_NONE;
  uint8_t trilin_opt = 0;             // 0..31
  int16_t lod_bias = 0;               // signed 4.8 fixed point: -0x1000..0xfff (-16 .. 15.996)
  uint16_t min_lod = 0;               // unsigned 4.8 fixed point: 0..0xfff
  uint16_t max_lod = 0xf00;           // 15.0
  uint8_t srgb_border[3] = {0, 0, 0}; // the border colour converted to sRGB bytes (r, g, b), used with sRGB textures
  uint32_t border[4] = {0, 0, 0, 0};  // r, g, b, a as IEEE single bit patterns
};

// Encodes the eight words of a sampler. BadArgument as for nvf_tic_encode.
[[nodiscard]] NvFermiStatus nvf_tsc_encode(const NvFermiTscDesc& desc, ArrayView<uint32_t> out);

// The MAX_ANISOTROPY value for a requested ratio (1 to 16), the nearest supported ratio not above it (Mesa's mapping).
uint8_t nvf_tex_anisotropy(uint32_t ratio);

// Fixed-point conversions for callers that hold LOD values in 1/256 steps already clamped: true when the value fits the field.
constexpr bool nvf_lod_bias_fits(int32_t bias) { return bias >= -0x1000 && bias <= 0xfff; }
constexpr bool nvf_lod_clamp_fits(uint32_t lod) { return lod <= 0xfff; }

// The six methods that place the two pools (SET_TEX_HEADER_POOL_A/B/C, SET_TEX_SAMPLER_POOL_A/B/C) on the 3D class, followed by the
// two cache invalidations. `tic_entries` and `tsc_entries` are the pool sizes (MAXIMUM_INDEX = entries - 1). BadArgument for an
// address at or above 1 << 40 or not 32-byte aligned, an empty pool, a size beyond the MAXIMUM_INDEX field, or two pools that overlap;
// NoSpace when `out` cannot take the 8 methods.
[[nodiscard]] NvFermiStatus nvf_tex_pool_methods(uint64_t tic_address, uint32_t tic_entries, uint64_t tsc_address, uint32_t tsc_entries,
                                                 ArrayView<NvFermiMethodWrite> out, uint32_t* count);

// BIND_GROUP_TEXTURE_HEADER and BIND_GROUP_TEXTURE_SAMPLER of bind group `group`: texture slot `slot` gets header `tic_index` and
// sampler `tsc_index`. BadArgument for a group of kNvfTexBindGroups or more, a slot above 255, or an index beyond its field; NoSpace as
// above (2 methods).
[[nodiscard]] NvFermiStatus nvf_tex_bind_methods(uint32_t group, uint32_t slot, uint32_t tic_index, uint32_t tsc_index,
                                                 ArrayView<NvFermiMethodWrite> out, uint32_t* count);

// INVALIDATE_TEXTURE_HEADER_CACHE and INVALIDATE_SAMPLER_CACHE for all lines: after headers or samplers in the pools were written.
[[nodiscard]] NvFermiStatus nvf_tex_invalidate_methods(ArrayView<NvFermiMethodWrite> out, uint32_t* count);

}  // namespace hardware::nv_fermi
