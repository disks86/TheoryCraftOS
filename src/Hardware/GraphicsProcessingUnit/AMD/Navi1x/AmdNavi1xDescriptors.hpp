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

// Resource descriptors of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.8, the word layouts of Navi1x.Registers.md "Resource descriptor
// words"): the 4-dword buffer descriptor, the 8-dword GFX10 image descriptor (multisampled images, the upgraded-precision depth format,
// DCC and texture-compatible HTILE metadata with the tile swizzle), the FMASK image descriptor with its format by sample and fragment count,
// and the 4-dword sampler (the GFX10 anisotropic filter rule, LOD range and bias as fixed point).
//
// The value codes the document names without numbers (image TYPE, sampler wrap, filter, depth-compare and border-colour codes, the buffer
// TYPE) are those of the register database the companion's descriptor table was taken from; see the status file.
//
// Pure functions without floating point (LOD values are 1/256 fixed point): a request a field cannot carry is refused and the output is
// left untouched.
#pragma once
#include <stdint.h>
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// --- component selects (DST_SEL_X/Y/Z/W of the buffer and image descriptors) ---------------------------------------------------------
namespace sel {
inline constexpr uint8_t kZero = 0, kOne = 1, kX = 4, kY = 5, kZ = 6, kW = 7;
}
struct ComponentSwizzle {
  uint8_t x = sel::kX, y = sel::kY, z = sel::kZ, w = sel::kW;
};
// Whether every select is one of 0, 1, 4-7 (2 and 3 are reserved).
bool swizzle_valid(const ComponentSwizzle& swizzle);

// --- buffer (4 dwords) ----------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kBufferDescriptorWords = 4;
enum class BufferOob : uint8_t { kStructuredWithOffset = 0, kStructured = 1, kDisabled = 2, kRaw = 3 };   // SQ_BUF_RSRC_WORD3__OOB_SELECT
inline constexpr uint32_t kBufferTypeBuffer = 0;   // SQ_RSRC_BUF
struct BufferDescriptorSetup {
  uint64_t address = 0;             // byte address, below 2^48
  uint32_t stride = 0;              // bytes, 14 bits; 0 for a raw buffer
  uint32_t num_records = 0;         // elements with a stride, bytes without (buffer_records())
  ComponentSwizzle swizzle;
  uint32_t format = 0;              // GFX10_FORMAT code of a buffer format (0-77)
  BufferOob oob = BufferOob::kStructuredWithOffset;
  bool swizzle_enable = false;      // the swizzled (scratch-style) addressing of the remaining fields
  uint32_t index_stride = 0;        // INDEX_STRIDE: 0 8, 1 16, 2 32, 3 64 lanes
  bool add_tid = false;             // ADD_TID_ENABLE
  bool cache_swizzle = false;
};
struct BufferDescriptor {
  uint32_t words[kBufferDescriptorWords] = {};
};
[[nodiscard]] bool buffer_descriptor(const BufferDescriptorSetup& setup, BufferDescriptor* out);
// NUM_RECORDS for a buffer of `size_bytes`: whole elements of `stride` bytes when a stride is used, bytes otherwise; absent when the
// count does not fit 32 bits.
[[nodiscard]] Optional<uint32_t> buffer_records(uint64_t size_bytes, uint32_t stride);

// --- image (8 dwords) -----------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kImageDescriptorWords = 8;
enum class ImageType : uint8_t {   // SQ_RSRC_IMG_*
  k1D = 8,
  k2D = 9,
  k3D = 10,
  kCube = 11,
  k1DArray = 12,
  k2DArray = 13,
  k2DMsaa = 14,
  k2DMsaaArray = 15,
};
enum class ImageMetadata : uint8_t { kNone, kDcc, kHtile };
inline constexpr uint32_t kImagePerfMod = 4;
inline constexpr uint32_t kMaxUncompressedBlock256 = 2;   // MAX_UNCOMPRESSED_BLOCK_SIZE code of 256 bytes
struct ImageDescriptorSetup {
  uint64_t address = 0;             // surface address, 256-byte aligned, below 2^48
  uint32_t tile_swizzle = 0;        // ORed into word 0: must not overlap the address bits there
  uint32_t format = 0;              // 9-bit GFX10_FORMAT image code
  bool upgraded_depth = false;      // a depth image kept at upgraded precision: 32_FLOAT becomes 32_FLOAT_CLAMP
  ImageType type = ImageType::k2D;
  uint32_t width = 1, height = 1;   // 1..16384
  uint32_t depth = 1;               // 3D: slices (1..8192)
  uint32_t first_layer = 0, last_layer = 0;   // 13 bits each
  uint32_t levels = 1;              // levels of the resource (1..16)
  uint32_t base_level = 0, last_level = 0;    // the view's levels; ignored for multisampled images
  uint32_t samples_log2 = 0;        // 0..4; above 0 only with the MSAA types
  uint32_t min_lod = 0;             // minimum level, 1/256 fixed point (clamped to the 12-bit field)
  ComponentSwizzle swizzle;
  uint32_t sw_mode = 0;             // swizzle-mode code of 11.7
  uint32_t bc_swizzle = 0;          // SQ_IMG_RSRC_WORD3__BC_SWIZZLE
  bool array_pitch = false;         // a 3D image viewed as a 2D array of slices
  ImageMetadata metadata = ImageMetadata::kNone;
  uint64_t metadata_address = 0;    // surface address + DCC or HTILE offset, 256-byte aligned
  uint64_t metadata_alignment = 256;   // the metadata alignment (a power of two, at least 256): limits the tile swizzle
  uint32_t dcc_max_compressed_block = 0;   // MAX_COMPRESSED_BLOCK_SIZE: 0 64 B, 1 128 B, 2 256 B
  bool alpha_is_on_msb = false;
  bool metadata_pipe_aligned = false;
};
struct ImageDescriptor {
  uint32_t words[kImageDescriptorWords] = {};
};
// Refused: an unaligned or too-wide address, a tile swizzle over the address bits, sizes or layers beyond their fields, a type that
// does not match the sample count, levels out of order, a reserved swizzle mode, select or BC swizzle, metadata with an unaligned
// address or an alignment that is not a power of two of at least 256 bytes.
[[nodiscard]] bool image_descriptor(const ImageDescriptorSetup& setup, ImageDescriptor* out);

// --- FMASK (a second image descriptor) ------------------------------------------------------------------------------------------------
// The FMASK format code for 2^samples_log2 samples and 2^fragments_log2 fragments (samples 2-16, fragments up to the samples and 8).
[[nodiscard]] Optional<uint32_t> fmask_format(uint32_t samples_log2, uint32_t fragments_log2);
struct FmaskDescriptorSetup {
  uint64_t address = 0;             // FMASK address, 256-byte aligned
  uint32_t tile_swizzle = 0;        // the FMASK tile swizzle
  uint32_t sw_mode = 0;             // the FMASK swizzle mode
  uint32_t width = 1, height = 1;
  uint32_t first_layer = 0, last_layer = 0;
  bool array = false;               // 2D_ARRAY rather than 2D
  uint32_t samples_log2 = 1, fragments_log2 = 0;
};
[[nodiscard]] bool fmask_descriptor(const FmaskDescriptorSetup& setup, ImageDescriptor* out);

// --- sampler (4 dwords) ---------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kSamplerDescriptorWords = 4;
namespace wrap {   // SQ_TEX_CLAMP
inline constexpr uint8_t kRepeat = 0, kMirror = 1, kClampLastTexel = 2, kMirrorOnceLastTexel = 3, kClampHalfBorder = 4,
                         kMirrorOnceHalfBorder = 5, kClampBorder = 6, kMirrorOnceBorder = 7;
}
enum class TexFilter : uint8_t { kPoint = 0, kLinear = 1 };                    // the requested XY filter
enum class MipFilter : uint8_t { kNone = 0, kPoint = 1, kLinear = 2 };         // SQ_TEX_MIP_FILTER (also SQ_TEX_Z_FILTER)
inline constexpr uint32_t kXyFilterAnisoPoint = 2, kXyFilterAnisoBilinear = 3;   // SQ_TEX_XY_FILTER
enum class BorderColor : uint8_t { kTransparentBlack = 0, kOpaqueBlack = 1, kOpaqueWhite = 2, kTable = 3 };   // SQ_TEX_BORDER_COLOR
enum class ReductionMode : uint8_t { kBlend = 0, kMin = 1, kMax = 2 };          // FILTER_MODE (SQ_IMG_FILTER_TYPE)
struct SamplerSetup {
  uint8_t wrap_x = wrap::kRepeat, wrap_y = wrap::kRepeat, wrap_z = wrap::kRepeat;
  uint32_t max_aniso_log2 = 0;      // 0 off, 1..4 for 2x..16x
  uint32_t depth_compare = 0;       // SQ_TEX_DEPTH_COMPARE (the CompareFrag order)
  bool unnormalized = false;
  uint32_t aniso_threshold = 0, aniso_bias = 0;   // 3 and 6 bits
  bool trunc_coord = false, disable_cube_wrap = false, force_degamma = false, skip_degamma = false, mc_coord_trunc = false;
  ReductionMode reduction = ReductionMode::kBlend;
  int32_t min_lod = 0, max_lod = 15 * 256;       // 1/256 fixed point, clamped to 0..0xFFF
  int32_t lod_bias = 0;             // 1/256 fixed point, clamped to the signed 14-bit field
  uint32_t lod_bias_sec = 0;        // 6 bits
  uint32_t perf_mip = 0, perf_z = 0;   // 4 bits each
  TexFilter mag_filter = TexFilter::kPoint, min_filter = TexFilter::kPoint;
  MipFilter z_filter = MipFilter::kNone, mip_filter = MipFilter::kNone;
  bool mip_point_preclamp = false, aniso_override = false, blend_zero_prt = false;
  BorderColor border_color = BorderColor::kTransparentBlack;
  uint32_t border_color_index = 0;  // entry of the TA_BC_BASE_ADDR table (kTable only), 12 bits
};
struct SamplerDescriptor {
  uint32_t words[kSamplerDescriptorWords] = {};
};
// Refused: a wrap or compare code beyond 3 bits, anisotropy above 16x, a border-colour index without the table type or beyond 12 bits,
// fields beyond their widths.
[[nodiscard]] bool sampler_descriptor(const SamplerSetup& setup, SamplerDescriptor* out);
// The LOD fields: the clamped unsigned 4.8 value, and the bias as the two's complement of the 14-bit field.
uint32_t sampler_lod(int32_t lod_fixed);
uint32_t sampler_lod_bias(int32_t bias_fixed);

}  // namespace hardware::amd_navi1x
