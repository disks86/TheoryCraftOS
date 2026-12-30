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

// The GFX8 resource descriptors and surface metadata settings (docs/Hardware/AMD/VolcanicIslandsPolaris.Descriptors.md sections 1 to 6,
// main document 11.3): the image descriptor (8 dwords), the FMASK descriptor, the sampler (4 dwords), the buffer descriptor (4 dwords),
// the format tables of section 4 (image, buffer, colour-buffer and depth formats), the DCC control and fast-clear codes of 6.1 and the
// HTILE rules of 6.3. Every field goes through the generated register table (AmdPolarisGfxRegisters.hpp), so a value that does not fit its
// field is refused rather than written into the next one.
//
// Nothing here uses floating point (the unit is built for AArch64 too): levels of detail are given in the hardware's fixed-point forms.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_polaris {

enum class DescriptorResult : uint8_t {
  Ok,
  BadAddress,    // not 256-byte aligned (images, metadata), or not below 2^48
  BadSize,       // a width, height, depth, pitch, stride or level range that does not fit its field
  BadFormat,     // a format the descriptor or the chip cannot take
  BadArgument,   // a combination the companion rules out
};
const char* descriptor_result_name(DescriptorResult result);

// ---------------------------------------------------------------------------------------------------------------- 4 formats

// The formats the unit lays out (sections 4.1 to 4.4), named by component order in memory from the lowest byte.
enum class PolarisFormat : uint8_t {
  R8Unorm, R8Snorm, R8Uint, R8Sint,
  R8G8Unorm, R8G8Snorm, R8G8Uint, R8G8Sint,
  R8G8B8A8Unorm, R8G8B8A8Snorm, R8G8B8A8Uint, R8G8B8A8Sint, R8G8B8A8Srgb,
  B8G8R8A8Unorm, B8G8R8A8Srgb,
  R16Unorm, R16Snorm, R16Uint, R16Sint, R16Float,
  R16G16Unorm, R16G16Snorm, R16G16Uint, R16G16Sint, R16G16Float,
  R16G16B16A16Unorm, R16G16B16A16Snorm, R16G16B16A16Uint, R16G16B16A16Sint, R16G16B16A16Float,
  R32Uint, R32Sint, R32Float,
  R32G32Uint, R32G32Sint, R32G32Float,
  R32G32B32Uint, R32G32B32Sint, R32G32B32Float,       // sampling and buffers only (4.1: not render targets)
  R32G32B32A32Uint, R32G32B32A32Sint, R32G32B32A32Float,
  R10G10B10A2Unorm, R10G10B10A2Uint,
  R11G11B10Float,
  R9G9B9E5Float,
  B5G6R5Unorm, B5G5R5A1Unorm, A1R5G5B5Unorm, B4G4R4A4Unorm,
  Bc1Unorm, Bc1Srgb, Bc2Unorm, Bc2Srgb, Bc3Unorm, Bc3Srgb, Bc4Unorm, Bc4Snorm, Bc5Unorm, Bc5Snorm, Bc6hUfloat, Bc6hSfloat, Bc7Unorm, Bc7Srgb,
  D16Unorm, D32Float, S8Uint, D24UnormS8Uint, D32FloatS8Uint,
  Count
};
inline constexpr uint32_t kPolarisFormatCount = static_cast<uint32_t>(PolarisFormat::Count);

enum class FormatClass : uint8_t { Color, Depth, Stencil, DepthStencil, Compressed };

struct PolarisFormatInfo {
  PolarisFormat format;
  FormatClass kind;
  uint8_t block_bytes;          // bytes of one texel (or one 4 x 4 block of a compressed format)
  uint8_t block_dim;            // 1, or 4 for block-compressed formats
  uint8_t img_data, img_num;    // IMG_DATA_FORMAT / IMG_NUM_FORMAT (0: no image form)
  uint8_t buf_data, buf_num;    // BUF_DATA_FORMAT / BUF_NUM_FORMAT (0: no buffer form)
  uint8_t cb_format, cb_number, cb_swap;   // ColorFormat / SurfaceNumber / SurfaceSwap (cb_format 0: not a render target)
  uint8_t z_format;             // ZFormat (depth formats)
  uint8_t dst_sel[4];           // the image's view swizzle (SQ_SEL_*) that gives R, G, B, A
  uint8_t channels;             // components the format has
  bool integer;                 // pure integer channels
  bool srgb;
  bool alpha_on_msb;            // 6.1: alpha is the most significant component after the swizzle (DCC encoding)
};
// The table entry; every PolarisFormat has one.
const PolarisFormatInfo& format_info(PolarisFormat format);
// Whether `chip` samples the format (Carrizo rejects the UINT forms of 5_5_5_1, 1_5_5_5 and 4_4_4_4, 4.1). The ETC2 formats Stoney decodes
// (11.6) are not in the table: the documents name their IMG_DATA_FORMAT values without numbers (status file, open gaps).
[[nodiscard]] bool format_sampled_on(Chip chip, PolarisFormat format);
// Whether the format is a render target (4.3: not the scaled, mixed, three-component or compressed ones).
[[nodiscard]] bool format_renderable(PolarisFormat format);

// ---------------------------------------------------------------------------------------------------------------- 1 image

struct ImageDescriptorArgs {
  uint64_t address = 0;            // the base level's VA: 256-byte aligned, below 2^48
  uint32_t tile_swizzle = 0;       // 2D macro-tiled: OR'ed into word 0 (units of 256 bytes, the swizzle bits only)
  PolarisFormat format = PolarisFormat::R8G8B8A8Unorm;
  uint8_t dst_sel[4] = {4, 5, 6, 7};   // the view swizzle applied after the format's own (SQ_SEL_X .. W; 0 zero, 1 one)
  uint32_t type = 9;               // SQ_RSRC_IMG_TYPE (8 1D .. 15 2D MSAA array)
  uint32_t width = 1, height = 1;  // of the base level, in texels
  uint32_t depth = 1;              // 3D depth, or the layer count (cube arrays: 6 * cubes)
  uint32_t pitch = 0;              // the base level's width in blocks times the block width (0: width rounded up to the block)
  uint32_t mip_levels = 1;         // levels of the surface (POW2_PAD when more than one)
  uint32_t base_level = 0, last_level = 0;   // the view's levels
  uint32_t samples = 1;            // MSAA: BASE_LEVEL 0, LAST_LEVEL log2(samples)
  uint32_t tiling_index = 8;       // GB_TILE_MODE index of the base level (8: linear aligned)
  uint32_t base_array = 0, last_array = 0;
  uint32_t min_lod_4_8 = 0;        // unsigned 4.8, clamped to 15.0
  bool compression = false;        // reads through DCC or TC-compatible HTILE: COMPRESSION_EN
  uint64_t metadata_address = 0;   // word 7: the DCC / HTILE address (256-byte aligned); 0 without
  uint32_t metadata_swizzle = 0;   // DCC: OR'ed into word 7 (tile swizzle << 8 masked to the metadata alignment, already shifted >> 8)
};
inline constexpr uint32_t kImageDescriptorDwords = 8;
[[nodiscard]] DescriptorResult image_descriptor(const ImageDescriptorArgs& args, ArrayView<uint32_t> out);

// ---------------------------------------------------------------------------------------------------------------- 2 FMASK

struct FmaskDescriptorArgs {
  uint64_t address = 0;            // FMASK VA (256-byte aligned)
  uint32_t tile_swizzle = 0;
  uint32_t samples = 4, fragments = 4;   // 2/4/8/16 samples, 1/2/4/8 fragments
  bool as_integer = false;         // the integer view (data format by FMASK bits per pixel)
  uint32_t width = 1, height = 1, pitch = 0;
  uint32_t tiling_index = 0;
  bool array = false;
  uint32_t base_array = 0, last_array = 0;
  bool cmask_compatible = false;   // COMPRESSION_EN with the CMASK address in word 7
  uint64_t cmask_address = 0;
  uint32_t cmask_swizzle = 0;
};
// The IMG_DATA_FORMAT_FMASK* of (samples, fragments); 0 for a pair the hardware has no format for.
uint32_t fmask_data_format(uint32_t samples, uint32_t fragments);
// FMASK bits per pixel of the pair (8, 16, 32 or 64; 0 for none).
uint32_t fmask_bits(uint32_t samples, uint32_t fragments);
[[nodiscard]] DescriptorResult fmask_descriptor(const FmaskDescriptorArgs& args, ArrayView<uint32_t> out);

// ---------------------------------------------------------------------------------------------------------------- 3 sampler

struct SamplerArgs {
  uint32_t clamp_x = 0, clamp_y = 0, clamp_z = 0;   // SQ_TEX_CLAMP
  uint32_t max_aniso_ratio = 0;    // 0..4: 1x, 2x, 4x, 8x, 16x
  bool compare = false;
  uint32_t compare_func = 0;       // SQ_TEX_DEPTH_COMPARE (with compare)
  bool unnormalized = false;
  bool seamless_cube = true;       // false: DISABLE_CUBE_WRAP
  bool trunc_coord = false;        // nearest filtering where the API truncates
  uint32_t filter_mode = 0;        // SQ_IMG_FILTER_TYPE: blend, min, max
  uint32_t min_lod_4_8 = 0, max_lod_4_8 = 15 << 8;  // unsigned 4.8, clamped to 0..15
  int32_t lod_bias_4_8 = 0;        // signed 4.8, clamped to -16..16
  bool mag_linear = false, min_linear = false;
  uint32_t mip_filter = 0;         // SQ_TEX_MIP_FILTER: none, point, linear
  uint32_t border_type = 0;        // SQ_TEX_BORDER_COLOR (3: from the table)
  uint32_t border_index = 0;       // BORDER_COLOR_PTR with border_type 3
  bool aniso_single_level = false; // false: ANISO_OVERRIDE (radeonsi always sets it, 3)
};
inline constexpr uint32_t kSamplerDwords = 4;
[[nodiscard]] DescriptorResult sampler_descriptor(const SamplerArgs& args, ArrayView<uint32_t> out);
// 3: min/max reduction works only for single-channel, non-integer formats and not with depth comparison.
[[nodiscard]] bool sampler_reduction_allowed(PolarisFormat format, bool compare);

// ---------------------------------------------------------------------------------------------------------------- 5 buffer

struct BufferDescriptorArgs {
  uint64_t address = 0;            // below 2^48
  uint32_t stride = 0;             // bytes, 14 bits (with add_tid: 18 bits, the data format's bits extending it)
  uint32_t num_records = 0;        // records (stride != 0) or bytes (stride 0)
  uint8_t dst_sel[4] = {4, 5, 6, 7};
  uint32_t data_format = 4;        // BUF_DATA_FORMAT (must be 0 with add_tid)
  uint32_t num_format = 4;         // BUF_NUM_FORMAT
  uint32_t element_size = 0, index_stride = 0;
  bool add_tid = false, swizzle = false, cache_swizzle = false;
};
inline constexpr uint32_t kBufferDescriptorDwords = 4;
[[nodiscard]] DescriptorResult buffer_descriptor(const BufferDescriptorArgs& args, ArrayView<uint32_t> out);
// The buffer form of a format (4.2): data and number format; false for one without (compressed, depth, mixed-size).
[[nodiscard]] bool buffer_format(PolarisFormat format, uint32_t* data_format, uint32_t* num_format);

// ---------------------------------------------------------------------------------------------------------------- 6 metadata

// 6.1 CB_COLORn_DCC_CONTROL: MAX_UNCOMPRESSED_BLOCK_SIZE 256 bytes (64 for 1-byte MSAA, 128 for 2-byte MSAA), MIN_COMPRESSED_BLOCK_SIZE
// 32 bytes (64 on APUs), INDEPENDENT_64B_BLOCKS.
uint32_t dcc_control(uint32_t bytes_per_pixel, uint32_t samples, bool apu);
// 6.1 fast-clear codes.
inline constexpr uint8_t kDccClear0000 = 0x00, kDccClear0001 = 0x40, kDccClear1110 = 0x80, kDccClear1111 = 0xC0, kDccClearRegisters = 0x20,
                         kDccUncompressed = 0xFF;
// The code for a clear colour given as per-component "all zeros" / "all ones" flags (bit c set: component c, in R, G, B, A order, is one;
// `exact`: every component is either 0 or 1): 0000 / 0001 / 1110 / 1111 by colour and alpha when they apply, else 0x20 (registers).
uint8_t dcc_clear_code(uint32_t ones_mask, bool exact, bool alpha_on_msb);
// Whether the code leaves a fast-clear eliminate to do before sampling (only 0x20).
constexpr bool dcc_clear_needs_eliminate(uint8_t code) { return code == kDccClearRegisters; }

// 6.3 DB_Z_INFO.DECOMPRESS_ON_N_ZPLANES.
uint32_t decompress_zplanes(bool tc_compatible, uint32_t samples, bool z16, bool expanded_clears);
// 6.3: which depth surfaces may have TC-compatible HTILE (not Tonga and Topaz; Z32_FLOAT, 2D macro-tiled, not MSAA with stencil).
[[nodiscard]] bool tc_compatible_htile_allowed(const ChipInfo& chip, PolarisFormat format, bool macro_tiled_2d, uint32_t samples, bool stencil);

// The SQ_SEL composition of a view swizzle over the format's own: component c of the result reads what `format_sel` gives for the view's
// choice (0 and 1 pass through).
uint8_t compose_swizzle(const uint8_t (&format_sel)[4], uint8_t view_sel);

}  // namespace hardware::amd_polaris
