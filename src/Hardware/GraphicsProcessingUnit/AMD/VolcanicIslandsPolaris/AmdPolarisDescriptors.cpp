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

#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisGfxRegisters.hpp"

namespace hardware::amd_polaris {

namespace {

using namespace gfx3d;

// The selector values (SQ_SEL_XYZW01).
constexpr uint8_t k0 = SQ_SEL_XYZW01::SQ_SEL_0, k1 = SQ_SEL_XYZW01::SQ_SEL_1, kX = SQ_SEL_XYZW01::SQ_SEL_X, kY = SQ_SEL_XYZW01::SQ_SEL_Y,
                  kZ = SQ_SEL_XYZW01::SQ_SEL_Z, kW = SQ_SEL_XYZW01::SQ_SEL_W;

// Number formats.
constexpr uint8_t kImgUnorm = IMG_NUM_FORMAT::IMG_NUM_FORMAT_UNORM, kImgSnorm = IMG_NUM_FORMAT::IMG_NUM_FORMAT_SNORM,
                  kImgUint = IMG_NUM_FORMAT::IMG_NUM_FORMAT_UINT, kImgSint = IMG_NUM_FORMAT::IMG_NUM_FORMAT_SINT,
                  kImgFloat = IMG_NUM_FORMAT::IMG_NUM_FORMAT_FLOAT, kImgSrgb = IMG_NUM_FORMAT::IMG_NUM_FORMAT_SRGB;
constexpr uint8_t kBufUnorm = BUF_NUM_FORMAT::BUF_NUM_FORMAT_UNORM, kBufSnorm = BUF_NUM_FORMAT::BUF_NUM_FORMAT_SNORM,
                  kBufUint = BUF_NUM_FORMAT::BUF_NUM_FORMAT_UINT, kBufSint = BUF_NUM_FORMAT::BUF_NUM_FORMAT_SINT,
                  kBufFloat = BUF_NUM_FORMAT::BUF_NUM_FORMAT_FLOAT;
constexpr uint8_t kCbUnorm = SurfaceNumber::NUMBER_UNORM, kCbSnorm = SurfaceNumber::NUMBER_SNORM, kCbUint = SurfaceNumber::NUMBER_UINT,
                  kCbSint = SurfaceNumber::NUMBER_SINT, kCbSrgb = SurfaceNumber::NUMBER_SRGB, kCbFloat = SurfaceNumber::NUMBER_FLOAT;
constexpr uint8_t kStd = SurfaceSwap::SWAP_STD, kAlt = SurfaceSwap::SWAP_ALT, kStdRev = SurfaceSwap::SWAP_STD_REV;

using F = PolarisFormat;
using C = FormatClass;

#define POLARIS_ROW(fmt, kind, bytes, dim, idata, inum, bdata, bnum, cbf, cbn, swap, z, s0, s1, s2, s3, ch, integer, srgb, msb) \
  PolarisFormatInfo{F::fmt, C::kind, bytes, dim, idata, inum, bdata, bnum, cbf, cbn, swap, z, {s0, s1, s2, s3}, ch, integer, srgb, msb}

// Section 4: image data format (4.1), buffer format (4.2), colour-buffer format, number type and swap (4.3), depth format (4.4).
constexpr PolarisFormatInfo kFormats[] = {
    POLARIS_ROW(R8Unorm, Color, 1, 1, 1, kImgUnorm, 1, kBufUnorm, 1, kCbUnorm, kStd, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(R8Snorm, Color, 1, 1, 1, kImgSnorm, 1, kBufSnorm, 1, kCbSnorm, kStd, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(R8Uint, Color, 1, 1, 1, kImgUint, 1, kBufUint, 1, kCbUint, kStd, 0, kX, k0, k0, k1, 1, true, false, false),
    POLARIS_ROW(R8Sint, Color, 1, 1, 1, kImgSint, 1, kBufSint, 1, kCbSint, kStd, 0, kX, k0, k0, k1, 1, true, false, false),
    POLARIS_ROW(R8G8Unorm, Color, 2, 1, 3, kImgUnorm, 3, kBufUnorm, 3, kCbUnorm, kStd, 0, kX, kY, k0, k1, 2, false, false, false),
    POLARIS_ROW(R8G8Snorm, Color, 2, 1, 3, kImgSnorm, 3, kBufSnorm, 3, kCbSnorm, kStd, 0, kX, kY, k0, k1, 2, false, false, false),
    POLARIS_ROW(R8G8Uint, Color, 2, 1, 3, kImgUint, 3, kBufUint, 3, kCbUint, kStd, 0, kX, kY, k0, k1, 2, true, false, false),
    POLARIS_ROW(R8G8Sint, Color, 2, 1, 3, kImgSint, 3, kBufSint, 3, kCbSint, kStd, 0, kX, kY, k0, k1, 2, true, false, false),
    POLARIS_ROW(R8G8B8A8Unorm, Color, 4, 1, 10, kImgUnorm, 10, kBufUnorm, 10, kCbUnorm, kStd, 0, kX, kY, kZ, kW, 4, false, false, true),
    POLARIS_ROW(R8G8B8A8Snorm, Color, 4, 1, 10, kImgSnorm, 10, kBufSnorm, 10, kCbSnorm, kStd, 0, kX, kY, kZ, kW, 4, false, false, true),
    POLARIS_ROW(R8G8B8A8Uint, Color, 4, 1, 10, kImgUint, 10, kBufUint, 10, kCbUint, kStd, 0, kX, kY, kZ, kW, 4, true, false, true),
    POLARIS_ROW(R8G8B8A8Sint, Color, 4, 1, 10, kImgSint, 10, kBufSint, 10, kCbSint, kStd, 0, kX, kY, kZ, kW, 4, true, false, true),
    POLARIS_ROW(R8G8B8A8Srgb, Color, 4, 1, 10, kImgSrgb, 0, 0, 10, kCbSrgb, kStd, 0, kX, kY, kZ, kW, 4, false, true, true),
    POLARIS_ROW(B8G8R8A8Unorm, Color, 4, 1, 10, kImgUnorm, 10, kBufUnorm, 10, kCbUnorm, kAlt, 0, kZ, kY, kX, kW, 4, false, false, true),
    POLARIS_ROW(B8G8R8A8Srgb, Color, 4, 1, 10, kImgSrgb, 0, 0, 10, kCbSrgb, kAlt, 0, kZ, kY, kX, kW, 4, false, true, true),
    POLARIS_ROW(R16Unorm, Color, 2, 1, 2, kImgUnorm, 2, kBufUnorm, 2, kCbUnorm, kStd, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(R16Snorm, Color, 2, 1, 2, kImgSnorm, 2, kBufSnorm, 2, kCbSnorm, kStd, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(R16Uint, Color, 2, 1, 2, kImgUint, 2, kBufUint, 2, kCbUint, kStd, 0, kX, k0, k0, k1, 1, true, false, false),
    POLARIS_ROW(R16Sint, Color, 2, 1, 2, kImgSint, 2, kBufSint, 2, kCbSint, kStd, 0, kX, k0, k0, k1, 1, true, false, false),
    POLARIS_ROW(R16Float, Color, 2, 1, 2, kImgFloat, 2, kBufFloat, 2, kCbFloat, kStd, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(R16G16Unorm, Color, 4, 1, 5, kImgUnorm, 5, kBufUnorm, 5, kCbUnorm, kStd, 0, kX, kY, k0, k1, 2, false, false, false),
    POLARIS_ROW(R16G16Snorm, Color, 4, 1, 5, kImgSnorm, 5, kBufSnorm, 5, kCbSnorm, kStd, 0, kX, kY, k0, k1, 2, false, false, false),
    POLARIS_ROW(R16G16Uint, Color, 4, 1, 5, kImgUint, 5, kBufUint, 5, kCbUint, kStd, 0, kX, kY, k0, k1, 2, true, false, false),
    POLARIS_ROW(R16G16Sint, Color, 4, 1, 5, kImgSint, 5, kBufSint, 5, kCbSint, kStd, 0, kX, kY, k0, k1, 2, true, false, false),
    POLARIS_ROW(R16G16Float, Color, 4, 1, 5, kImgFloat, 5, kBufFloat, 5, kCbFloat, kStd, 0, kX, kY, k0, k1, 2, false, false, false),
    POLARIS_ROW(R16G16B16A16Unorm, Color, 8, 1, 12, kImgUnorm, 12, kBufUnorm, 12, kCbUnorm, kStd, 0, kX, kY, kZ, kW, 4, false, false, true),
    POLARIS_ROW(R16G16B16A16Snorm, Color, 8, 1, 12, kImgSnorm, 12, kBufSnorm, 12, kCbSnorm, kStd, 0, kX, kY, kZ, kW, 4, false, false, true),
    POLARIS_ROW(R16G16B16A16Uint, Color, 8, 1, 12, kImgUint, 12, kBufUint, 12, kCbUint, kStd, 0, kX, kY, kZ, kW, 4, true, false, true),
    POLARIS_ROW(R16G16B16A16Sint, Color, 8, 1, 12, kImgSint, 12, kBufSint, 12, kCbSint, kStd, 0, kX, kY, kZ, kW, 4, true, false, true),
    POLARIS_ROW(R16G16B16A16Float, Color, 8, 1, 12, kImgFloat, 12, kBufFloat, 12, kCbFloat, kStd, 0, kX, kY, kZ, kW, 4, false, false, true),
    POLARIS_ROW(R32Uint, Color, 4, 1, 4, kImgUint, 4, kBufUint, 4, kCbUint, kStd, 0, kX, k0, k0, k1, 1, true, false, false),
    POLARIS_ROW(R32Sint, Color, 4, 1, 4, kImgSint, 4, kBufSint, 4, kCbSint, kStd, 0, kX, k0, k0, k1, 1, true, false, false),
    POLARIS_ROW(R32Float, Color, 4, 1, 4, kImgFloat, 4, kBufFloat, 4, kCbFloat, kStd, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(R32G32Uint, Color, 8, 1, 11, kImgUint, 11, kBufUint, 11, kCbUint, kStd, 0, kX, kY, k0, k1, 2, true, false, false),
    POLARIS_ROW(R32G32Sint, Color, 8, 1, 11, kImgSint, 11, kBufSint, 11, kCbSint, kStd, 0, kX, kY, k0, k1, 2, true, false, false),
    POLARIS_ROW(R32G32Float, Color, 8, 1, 11, kImgFloat, 11, kBufFloat, 11, kCbFloat, kStd, 0, kX, kY, k0, k1, 2, false, false, false),
    POLARIS_ROW(R32G32B32Uint, Color, 12, 1, 13, kImgUint, 13, kBufUint, 0, 0, 0, 0, kX, kY, kZ, k1, 3, true, false, false),
    POLARIS_ROW(R32G32B32Sint, Color, 12, 1, 13, kImgSint, 13, kBufSint, 0, 0, 0, 0, kX, kY, kZ, k1, 3, true, false, false),
    POLARIS_ROW(R32G32B32Float, Color, 12, 1, 13, kImgFloat, 13, kBufFloat, 0, 0, 0, 0, kX, kY, kZ, k1, 3, false, false, false),
    POLARIS_ROW(R32G32B32A32Uint, Color, 16, 1, 14, kImgUint, 14, kBufUint, 14, kCbUint, kStd, 0, kX, kY, kZ, kW, 4, true, false, true),
    POLARIS_ROW(R32G32B32A32Sint, Color, 16, 1, 14, kImgSint, 14, kBufSint, 14, kCbSint, kStd, 0, kX, kY, kZ, kW, 4, true, false, true),
    POLARIS_ROW(R32G32B32A32Float, Color, 16, 1, 14, kImgFloat, 14, kBufFloat, 14, kCbFloat, kStd, 0, kX, kY, kZ, kW, 4, false, false, true),
    POLARIS_ROW(R10G10B10A2Unorm, Color, 4, 1, 9, kImgUnorm, 9, kBufUnorm, 9, kCbUnorm, kStd, 0, kX, kY, kZ, kW, 4, false, false, true),
    POLARIS_ROW(R10G10B10A2Uint, Color, 4, 1, 9, kImgUint, 9, kBufUint, 9, kCbUint, kStd, 0, kX, kY, kZ, kW, 4, true, false, true),
    POLARIS_ROW(R11G11B10Float, Color, 4, 1, 6, kImgFloat, 6, kBufFloat, 6, kCbFloat, kStd, 0, kX, kY, kZ, k1, 3, false, false, false),
    POLARIS_ROW(R9G9B9E5Float, Color, 4, 1, 34, kImgFloat, 0, 0, 0, 0, 0, 0, kX, kY, kZ, k1, 3, false, false, false),
    POLARIS_ROW(B5G6R5Unorm, Color, 2, 1, 16, kImgUnorm, 0, 0, 16, kCbUnorm, kStdRev, 0, kZ, kY, kX, k1, 3, false, false, false),
    POLARIS_ROW(B5G5R5A1Unorm, Color, 2, 1, 17, kImgUnorm, 0, 0, 17, kCbUnorm, kAlt, 0, kZ, kY, kX, kW, 4, false, false, true),
    // Alpha in the lowest bit: the colour-buffer swap for this packed order is not given (4.3 names ALT_REV for array formats only), so it
    // is sampled but not a render target (status file).
    POLARIS_ROW(A1R5G5B5Unorm, Color, 2, 1, 18, kImgUnorm, 0, 0, 0, 0, 0, 0, kY, kZ, kW, kX, 4, false, false, false),
    POLARIS_ROW(B4G4R4A4Unorm, Color, 2, 1, 19, kImgUnorm, 0, 0, 19, kCbUnorm, kAlt, 0, kZ, kY, kX, kW, 4, false, false, true),
    POLARIS_ROW(Bc1Unorm, Compressed, 8, 4, 35, kImgUnorm, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, false, false),
    POLARIS_ROW(Bc1Srgb, Compressed, 8, 4, 35, kImgSrgb, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, true, false),
    POLARIS_ROW(Bc2Unorm, Compressed, 16, 4, 36, kImgUnorm, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, false, false),
    POLARIS_ROW(Bc2Srgb, Compressed, 16, 4, 36, kImgSrgb, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, true, false),
    POLARIS_ROW(Bc3Unorm, Compressed, 16, 4, 37, kImgUnorm, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, false, false),
    POLARIS_ROW(Bc3Srgb, Compressed, 16, 4, 37, kImgSrgb, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, true, false),
    POLARIS_ROW(Bc4Unorm, Compressed, 8, 4, 38, kImgUnorm, 0, 0, 0, 0, 0, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(Bc4Snorm, Compressed, 8, 4, 38, kImgSnorm, 0, 0, 0, 0, 0, 0, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(Bc5Unorm, Compressed, 16, 4, 39, kImgUnorm, 0, 0, 0, 0, 0, 0, kX, kY, k0, k1, 2, false, false, false),
    POLARIS_ROW(Bc5Snorm, Compressed, 16, 4, 39, kImgSnorm, 0, 0, 0, 0, 0, 0, kX, kY, k0, k1, 2, false, false, false),
    // BC6H is float in the hardware; SNORM / UNORM tells signed from unsigned (4.1).
    POLARIS_ROW(Bc6hUfloat, Compressed, 16, 4, 40, kImgUnorm, 0, 0, 0, 0, 0, 0, kX, kY, kZ, k1, 3, false, false, false),
    POLARIS_ROW(Bc6hSfloat, Compressed, 16, 4, 40, kImgSnorm, 0, 0, 0, 0, 0, 0, kX, kY, kZ, k1, 3, false, false, false),
    POLARIS_ROW(Bc7Unorm, Compressed, 16, 4, 41, kImgUnorm, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, false, false),
    POLARIS_ROW(Bc7Srgb, Compressed, 16, 4, 41, kImgSrgb, 0, 0, 0, 0, 0, 0, kX, kY, kZ, kW, 4, false, true, false),
    POLARIS_ROW(D16Unorm, Depth, 2, 1, 2, kImgUnorm, 0, 0, 0, 0, 0, ZFormat::Z_16, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(D32Float, Depth, 4, 1, 4, kImgFloat, 0, 0, 0, 0, 0, ZFormat::Z_32_FLOAT, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(S8Uint, Stencil, 1, 1, 1, kImgUint, 0, 0, 0, 0, 0, 0, kX, k0, k0, k1, 1, true, false, false),
    POLARIS_ROW(D24UnormS8Uint, DepthStencil, 4, 1, 20, kImgUnorm, 0, 0, 0, 0, 0, ZFormat::Z_24, kX, k0, k0, k1, 1, false, false, false),
    POLARIS_ROW(D32FloatS8Uint, DepthStencil, 8, 1, 22, kImgFloat, 0, 0, 0, 0, 0, ZFormat::Z_32_FLOAT, kX, k0, k0, k1, 1, false, false, false),
};
#undef POLARIS_ROW
static_assert(sizeof(kFormats) / sizeof(kFormats[0]) == kPolarisFormatCount, "one row per PolarisFormat");

constexpr bool rows_in_order() {
  for (uint32_t i = 0; i < kPolarisFormatCount; ++i) {
    if (static_cast<uint32_t>(kFormats[i].format) != i) return false;
  }
  return true;
}
static_assert(rows_in_order(), "the table is indexed by the format");

constexpr uint64_t kVa48 = uint64_t{1} << 48;
constexpr uint32_t kLodMax48 = 15u << 8;

bool aligned_va(uint64_t address, uint64_t limit) { return (address & 0xFF) == 0 && address < limit; }

constexpr uint32_t log2_exact(uint32_t value) { return value ? 31u - static_cast<uint32_t>(__builtin_clz(value)) : 0u; }
constexpr bool power_of_two(uint32_t value) { return value != 0 && (value & (value - 1)) == 0; }

}  // namespace

const char* descriptor_result_name(DescriptorResult result) {
  switch (result) {
    case DescriptorResult::Ok: return "ok";
    case DescriptorResult::BadAddress: return "bad address";
    case DescriptorResult::BadSize: return "bad size";
    case DescriptorResult::BadFormat: return "bad format";
    case DescriptorResult::BadArgument: return "bad argument";
  }
  return "?";
}

const PolarisFormatInfo& format_info(PolarisFormat format) {
  const uint32_t index = static_cast<uint32_t>(format);
  return kFormats[index < kPolarisFormatCount ? index : 0];
}

bool format_sampled_on(Chip chip, PolarisFormat format) {
  const PolarisFormatInfo& info = format_info(format);
  if (info.img_data == 0) [[unlikely]] return false;
  const bool packed_small = info.img_data == IMG_DATA_FORMAT::IMG_DATA_FORMAT_5_5_5_1 || info.img_data == IMG_DATA_FORMAT::IMG_DATA_FORMAT_1_5_5_5 ||
                            info.img_data == IMG_DATA_FORMAT::IMG_DATA_FORMAT_4_4_4_4;
  return !(chip == Chip::Carrizo && packed_small && info.img_num == kImgUint);
}

bool format_renderable(PolarisFormat format) { return format_info(format).cb_format != 0; }

uint8_t compose_swizzle(const uint8_t (&format_sel)[4], uint8_t view_sel) {
  if (view_sel >= kX && view_sel <= kW) return format_sel[view_sel - kX];
  return view_sel;   // 0, 1 (and the reserved values) pass through
}

DescriptorResult image_descriptor(const ImageDescriptorArgs& a, ArrayView<uint32_t> out) {
  if (out.size() < kImageDescriptorDwords) [[unlikely]] return DescriptorResult::BadSize;
  if (static_cast<uint32_t>(a.format) >= kPolarisFormatCount) [[unlikely]] return DescriptorResult::BadFormat;
  const PolarisFormatInfo& info = format_info(a.format);
  if (info.img_data == 0) [[unlikely]] return DescriptorResult::BadFormat;
  if (!aligned_va(a.address, kVa48)) [[unlikely]] return DescriptorResult::BadAddress;
  if (a.metadata_address != 0 && !aligned_va(a.metadata_address, kVa48)) [[unlikely]] return DescriptorResult::BadAddress;
  if (a.compression && a.metadata_address == 0) [[unlikely]] return DescriptorResult::BadArgument;
  if (a.type < SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_1D || a.type > SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_MSAA_ARRAY) [[unlikely]] {
    return DescriptorResult::BadArgument;
  }
  if (a.width == 0 || a.height == 0 || a.depth == 0 || !SQ_IMG_RSRC_WORD2.WIDTH.fits(a.width - 1) ||
      !SQ_IMG_RSRC_WORD2.HEIGHT.fits(a.height - 1) || !SQ_IMG_RSRC_WORD4.DEPTH.fits(a.depth - 1)) [[unlikely]] {
    return DescriptorResult::BadSize;
  }
  // The pitch is the base level's width in blocks times the block width.
  const uint32_t block = info.block_dim;
  const uint32_t natural = (a.width + block - 1) / block * block;
  const uint32_t pitch = a.pitch ? a.pitch : natural;
  if (pitch < natural || pitch % block != 0 || !SQ_IMG_RSRC_WORD4.PITCH.fits(pitch - 1)) [[unlikely]] return DescriptorResult::BadSize;
  const bool msaa = a.type == SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_MSAA || a.type == SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_MSAA_ARRAY;
  uint32_t base_level = a.base_level, last_level = a.last_level;
  if (msaa) {
    // The level fields carry the sample count.
    if (a.samples < 2 || a.samples > 16 || !power_of_two(a.samples) || a.mip_levels != 1) [[unlikely]] return DescriptorResult::BadArgument;
    base_level = 0;
    last_level = log2_exact(a.samples);
  } else if (a.samples != 1 || a.mip_levels == 0 || a.mip_levels > 16 || base_level > last_level || last_level >= a.mip_levels) [[unlikely]] {
    return DescriptorResult::BadArgument;
  }
  const bool arrayed = a.type == SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_1D_ARRAY || a.type == SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_ARRAY ||
                       a.type == SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_MSAA_ARRAY || a.type == SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_CUBE;
  if (a.base_array > a.last_array || (arrayed && a.last_array >= a.depth) || (!arrayed && a.last_array != 0) ||
      !SQ_IMG_RSRC_WORD5.LAST_ARRAY.fits(a.last_array)) [[unlikely]] {
    return DescriptorResult::BadArgument;
  }
  if (!SQ_IMG_RSRC_WORD3.TILING_INDEX.fits(a.tiling_index) || a.tile_swizzle > 0xFF || a.metadata_swizzle > 0xFF) [[unlikely]] {
    return DescriptorResult::BadArgument;
  }
  for (uint8_t sel : a.dst_sel) {
    if (sel > kW || sel == 2 || sel == 3) [[unlikely]] return DescriptorResult::BadArgument;
  }
  const uint32_t min_lod = a.min_lod_4_8 < kLodMax48 ? a.min_lod_4_8 : kLodMax48;
  const uint32_t va = static_cast<uint32_t>(a.address >> 8);
  out[0] = va | a.tile_swizzle;
  out[1] = SQ_IMG_RSRC_WORD1.BASE_ADDRESS_HI.put(static_cast<uint32_t>(a.address >> 40)) | SQ_IMG_RSRC_WORD1.MIN_LOD.put(min_lod) |
           SQ_IMG_RSRC_WORD1.DATA_FORMAT.put(info.img_data) | SQ_IMG_RSRC_WORD1.NUM_FORMAT.put(info.img_num);
  out[2] = SQ_IMG_RSRC_WORD2.WIDTH.put(a.width - 1) | SQ_IMG_RSRC_WORD2.HEIGHT.put(a.height - 1) | SQ_IMG_RSRC_WORD2.PERF_MOD.put(4);
  out[3] = SQ_IMG_RSRC_WORD3.DST_SEL_X.put(compose_swizzle(info.dst_sel, a.dst_sel[0])) |
           SQ_IMG_RSRC_WORD3.DST_SEL_Y.put(compose_swizzle(info.dst_sel, a.dst_sel[1])) |
           SQ_IMG_RSRC_WORD3.DST_SEL_Z.put(compose_swizzle(info.dst_sel, a.dst_sel[2])) |
           SQ_IMG_RSRC_WORD3.DST_SEL_W.put(compose_swizzle(info.dst_sel, a.dst_sel[3])) | SQ_IMG_RSRC_WORD3.BASE_LEVEL.put(base_level) |
           SQ_IMG_RSRC_WORD3.LAST_LEVEL.put(last_level) | SQ_IMG_RSRC_WORD3.TILING_INDEX.put(a.tiling_index) |
           SQ_IMG_RSRC_WORD3.POW2_PAD.put(a.mip_levels > 1 ? 1 : 0) | SQ_IMG_RSRC_WORD3.TYPE.put(a.type);
  out[4] = SQ_IMG_RSRC_WORD4.DEPTH.put(a.depth - 1) | SQ_IMG_RSRC_WORD4.PITCH.put(pitch - 1);
  out[5] = SQ_IMG_RSRC_WORD5.BASE_ARRAY.put(a.base_array) | SQ_IMG_RSRC_WORD5.LAST_ARRAY.put(a.last_array);
  out[6] = SQ_IMG_RSRC_WORD6.COMPRESSION_EN.put(a.compression ? 1 : 0) |
           SQ_IMG_RSRC_WORD6.ALPHA_IS_ON_MSB.put(a.compression && info.alpha_on_msb ? 1 : 0);
  out[7] = a.metadata_address ? static_cast<uint32_t>(a.metadata_address >> 8) | a.metadata_swizzle : 0;
  return DescriptorResult::Ok;
}

uint32_t fmask_data_format(uint32_t samples, uint32_t fragments) {
  struct Pair {
    uint8_t samples, fragments, format, bits;
  };
  static constexpr Pair kPairs[] = {
      {2, 1, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S2_F1, 8},    {4, 1, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S4_F1, 8},
      {8, 1, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S8_F1, 8},    {2, 2, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S2_F2, 8},
      {4, 2, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S4_F2, 8},    {4, 4, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S4_F4, 8},
      {16, 1, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK16_S16_F1, 16}, {8, 2, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK16_S8_F2, 16},
      {16, 2, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK32_S16_F2, 32}, {8, 4, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK32_S8_F4, 32},
      {8, 8, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK32_S8_F8, 32},   {16, 4, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK64_S16_F4, 64},
      {16, 8, IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK64_S16_F8, 64},
  };
  for (const Pair& pair : kPairs) {
    if (pair.samples == samples && pair.fragments == fragments) return pair.format;
  }
  return 0;
}

uint32_t fmask_bits(uint32_t samples, uint32_t fragments) {
  const uint32_t format = fmask_data_format(samples, fragments);
  if (format == 0) return 0;
  if (format <= IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK8_S4_F4) return 8;
  if (format <= IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK16_S8_F2) return 16;
  if (format <= IMG_DATA_FORMAT::IMG_DATA_FORMAT_FMASK32_S8_F8) return 32;
  return 64;
}

DescriptorResult fmask_descriptor(const FmaskDescriptorArgs& a, ArrayView<uint32_t> out) {
  if (out.size() < kImageDescriptorDwords) [[unlikely]] return DescriptorResult::BadSize;
  const uint32_t format = fmask_data_format(a.samples, a.fragments);
  if (format == 0) [[unlikely]] return DescriptorResult::BadFormat;
  if (!aligned_va(a.address, kVa48) || (a.cmask_compatible && !aligned_va(a.cmask_address, kVa48)) ||
      (a.cmask_compatible && a.cmask_address == 0)) [[unlikely]] {
    return DescriptorResult::BadAddress;
  }
  const uint32_t pitch = a.pitch ? a.pitch : a.width;
  if (a.width == 0 || a.height == 0 || pitch < a.width || !SQ_IMG_RSRC_WORD2.WIDTH.fits(a.width - 1) ||
      !SQ_IMG_RSRC_WORD2.HEIGHT.fits(a.height - 1) || !SQ_IMG_RSRC_WORD4.PITCH.fits(pitch - 1)) [[unlikely]] {
    return DescriptorResult::BadSize;
  }
  if (a.base_array > a.last_array || (!a.array && a.last_array != 0) || !SQ_IMG_RSRC_WORD4.DEPTH.fits(a.last_array) ||
      !SQ_IMG_RSRC_WORD3.TILING_INDEX.fits(a.tiling_index) || a.tile_swizzle > 0xFF || a.cmask_swizzle > 0xFF) [[unlikely]] {
    return DescriptorResult::BadArgument;
  }
  uint32_t data = format;
  if (a.as_integer) {
    // The plain integer view: 8, 16, 32 or 32_32 UINT by FMASK bits per pixel.
    switch (fmask_bits(a.samples, a.fragments)) {
      case 8: data = IMG_DATA_FORMAT::IMG_DATA_FORMAT_8; break;
      case 16: data = IMG_DATA_FORMAT::IMG_DATA_FORMAT_16; break;
      case 32: data = IMG_DATA_FORMAT::IMG_DATA_FORMAT_32; break;
      default: data = IMG_DATA_FORMAT::IMG_DATA_FORMAT_32_32; break;
    }
  }
  out[0] = static_cast<uint32_t>(a.address >> 8) | a.tile_swizzle;
  out[1] = SQ_IMG_RSRC_WORD1.BASE_ADDRESS_HI.put(static_cast<uint32_t>(a.address >> 40)) | SQ_IMG_RSRC_WORD1.DATA_FORMAT.put(data) |
           SQ_IMG_RSRC_WORD1.NUM_FORMAT.put(kImgUint);
  out[2] = SQ_IMG_RSRC_WORD2.WIDTH.put(a.width - 1) | SQ_IMG_RSRC_WORD2.HEIGHT.put(a.height - 1);
  out[3] = SQ_IMG_RSRC_WORD3.DST_SEL_X.put(a.as_integer ? kY : kX) | SQ_IMG_RSRC_WORD3.TILING_INDEX.put(a.tiling_index) |
           SQ_IMG_RSRC_WORD3.TYPE.put(a.array ? SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D_ARRAY : SQ_RSRC_IMG_TYPE::SQ_RSRC_IMG_2D);
  out[4] = SQ_IMG_RSRC_WORD4.DEPTH.put(a.last_array) | SQ_IMG_RSRC_WORD4.PITCH.put(pitch - 1);
  out[5] = SQ_IMG_RSRC_WORD5.BASE_ARRAY.put(a.base_array) | SQ_IMG_RSRC_WORD5.LAST_ARRAY.put(a.last_array);
  out[6] = SQ_IMG_RSRC_WORD6.COMPRESSION_EN.put(a.cmask_compatible ? 1 : 0);
  out[7] = a.cmask_compatible ? static_cast<uint32_t>(a.cmask_address >> 8) | a.cmask_swizzle : 0;
  return DescriptorResult::Ok;
}

DescriptorResult sampler_descriptor(const SamplerArgs& a, ArrayView<uint32_t> out) {
  if (out.size() < kSamplerDwords) [[unlikely]] return DescriptorResult::BadSize;
  if (a.clamp_x > 7 || a.clamp_y > 7 || a.clamp_z > 7 || a.max_aniso_ratio > 4 || a.compare_func > 7 ||
      a.filter_mode > SQ_IMG_FILTER_TYPE::SQ_IMG_FILTER_MODE_MAX || a.mip_filter > SQ_TEX_MIP_FILTER::SQ_TEX_MIP_FILTER_LINEAR ||
      a.border_type > SQ_TEX_BORDER_COLOR::SQ_TEX_BORDER_COLOR_REGISTER || !SQ_IMG_SAMP_WORD3.BORDER_COLOR_PTR.fits(a.border_index)) [[unlikely]] {
    return DescriptorResult::BadArgument;
  }
  // Reduction does not combine with depth comparison (3).
  if (a.compare && a.filter_mode != SQ_IMG_FILTER_TYPE::SQ_IMG_FILTER_MODE_BLEND) [[unlikely]] return DescriptorResult::BadArgument;
  const uint32_t min_lod = a.min_lod_4_8 < kLodMax48 ? a.min_lod_4_8 : kLodMax48;
  const uint32_t max_lod = a.max_lod_4_8 < kLodMax48 ? a.max_lod_4_8 : kLodMax48;
  if (min_lod > max_lod) [[unlikely]] return DescriptorResult::BadArgument;
  const int32_t bias = a.lod_bias_4_8 < -(16 << 8) ? -(16 << 8) : a.lod_bias_4_8 > (16 << 8) ? (16 << 8) : a.lod_bias_4_8;
  const uint32_t ratio = a.max_aniso_ratio;
  const bool aniso = ratio > 0;
  const uint32_t mag = a.mag_linear ? (aniso ? SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_ANISO_BILINEAR : SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_BILINEAR)
                                    : (aniso ? SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_ANISO_POINT : SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_POINT);
  const uint32_t min = a.min_linear ? (aniso ? SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_ANISO_BILINEAR : SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_BILINEAR)
                                    : (aniso ? SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_ANISO_POINT : SQ_TEX_XY_FILTER::SQ_TEX_XY_FILTER_POINT);
  out[0] = SQ_IMG_SAMP_WORD0.CLAMP_X.put(a.clamp_x) | SQ_IMG_SAMP_WORD0.CLAMP_Y.put(a.clamp_y) | SQ_IMG_SAMP_WORD0.CLAMP_Z.put(a.clamp_z) |
           SQ_IMG_SAMP_WORD0.MAX_ANISO_RATIO.put(ratio) | SQ_IMG_SAMP_WORD0.DEPTH_COMPARE_FUNC.put(a.compare ? a.compare_func : 0) |
           SQ_IMG_SAMP_WORD0.FORCE_UNNORMALIZED.put(a.unnormalized ? 1 : 0) | SQ_IMG_SAMP_WORD0.ANISO_THRESHOLD.put(ratio >> 1) |
           SQ_IMG_SAMP_WORD0.ANISO_BIAS.put(ratio) | SQ_IMG_SAMP_WORD0.TRUNC_COORD.put(a.trunc_coord ? 1 : 0) |
           SQ_IMG_SAMP_WORD0.DISABLE_CUBE_WRAP.put(a.seamless_cube ? 0 : 1) | SQ_IMG_SAMP_WORD0.FILTER_MODE.put(a.filter_mode) |
           SQ_IMG_SAMP_WORD0.COMPAT_MODE.put(1);
  out[1] = SQ_IMG_SAMP_WORD1.MIN_LOD.put(min_lod) | SQ_IMG_SAMP_WORD1.MAX_LOD.put(max_lod) | SQ_IMG_SAMP_WORD1.PERF_MIP.put(aniso ? ratio + 6 : 0);
  out[2] = SQ_IMG_SAMP_WORD2.LOD_BIAS.put(static_cast<uint32_t>(bias)) | SQ_IMG_SAMP_WORD2.XY_MAG_FILTER.put(mag) |
           SQ_IMG_SAMP_WORD2.XY_MIN_FILTER.put(min) | SQ_IMG_SAMP_WORD2.MIP_FILTER.put(a.mip_filter) | SQ_IMG_SAMP_WORD2.DISABLE_LSB_CEIL.put(1) |
           SQ_IMG_SAMP_WORD2.FILTER_PREC_FIX.put(1) | SQ_IMG_SAMP_WORD2.ANISO_OVERRIDE.put(a.aniso_single_level ? 0 : 1);
  out[3] = SQ_IMG_SAMP_WORD3.BORDER_COLOR_PTR.put(a.border_type == SQ_TEX_BORDER_COLOR::SQ_TEX_BORDER_COLOR_REGISTER ? a.border_index : 0) |
           SQ_IMG_SAMP_WORD3.BORDER_COLOR_TYPE.put(a.border_type);
  return DescriptorResult::Ok;
}

bool sampler_reduction_allowed(PolarisFormat format, bool compare) {
  const PolarisFormatInfo& info = format_info(format);
  return !compare && info.channels == 1 && !info.integer;
}

DescriptorResult buffer_descriptor(const BufferDescriptorArgs& a, ArrayView<uint32_t> out) {
  if (out.size() < kBufferDescriptorDwords) [[unlikely]] return DescriptorResult::BadSize;
  if (a.address >= kVa48) [[unlikely]] return DescriptorResult::BadAddress;
  // With ADD_TID_ENABLE the data-format field holds stride bits 17:14 and must otherwise be 0 (5).
  const uint32_t stride_limit = a.add_tid ? (1u << 18) : (1u << 14);
  if (a.stride >= stride_limit) [[unlikely]] return DescriptorResult::BadSize;
  if ((a.add_tid && a.data_format != 0) || !SQ_BUF_RSRC_WORD3.DATA_FORMAT.fits(a.data_format) || !SQ_BUF_RSRC_WORD3.NUM_FORMAT.fits(a.num_format) ||
      !SQ_BUF_RSRC_WORD3.ELEMENT_SIZE.fits(a.element_size) || !SQ_BUF_RSRC_WORD3.INDEX_STRIDE.fits(a.index_stride)) [[unlikely]] {
    return DescriptorResult::BadArgument;
  }
  for (uint8_t sel : a.dst_sel) {
    if (sel > kW || sel == 2 || sel == 3) [[unlikely]] return DescriptorResult::BadArgument;
  }
  const uint32_t data_field = a.add_tid ? a.stride >> 14 : a.data_format;
  out[0] = static_cast<uint32_t>(a.address);
  out[1] = SQ_BUF_RSRC_WORD1.BASE_ADDRESS_HI.put(static_cast<uint32_t>(a.address >> 32)) | SQ_BUF_RSRC_WORD1.STRIDE.put(a.stride & 0x3FFF) |
           SQ_BUF_RSRC_WORD1.CACHE_SWIZZLE.put(a.cache_swizzle ? 1 : 0) | SQ_BUF_RSRC_WORD1.SWIZZLE_ENABLE.put(a.swizzle ? 1 : 0);
  out[2] = a.num_records;
  out[3] = SQ_BUF_RSRC_WORD3.DST_SEL_X.put(a.dst_sel[0]) | SQ_BUF_RSRC_WORD3.DST_SEL_Y.put(a.dst_sel[1]) |
           SQ_BUF_RSRC_WORD3.DST_SEL_Z.put(a.dst_sel[2]) | SQ_BUF_RSRC_WORD3.DST_SEL_W.put(a.dst_sel[3]) |
           SQ_BUF_RSRC_WORD3.NUM_FORMAT.put(a.num_format) | SQ_BUF_RSRC_WORD3.DATA_FORMAT.put(data_field) |
           SQ_BUF_RSRC_WORD3.ELEMENT_SIZE.put(a.element_size) | SQ_BUF_RSRC_WORD3.INDEX_STRIDE.put(a.index_stride) |
           SQ_BUF_RSRC_WORD3.ADD_TID_ENABLE.put(a.add_tid ? 1 : 0);
  return DescriptorResult::Ok;
}

bool buffer_format(PolarisFormat format, uint32_t* data_format, uint32_t* num_format) {
  const PolarisFormatInfo& info = format_info(format);
  if (info.buf_data == 0) return false;
  *data_format = info.buf_data;
  *num_format = info.buf_num;
  return true;
}

uint32_t dcc_control(uint32_t bytes_per_pixel, uint32_t samples, bool apu) {
  uint32_t max = CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE::MAX_BLOCK_SIZE_256B;
  if (samples > 1 && bytes_per_pixel == 1) max = CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE::MAX_BLOCK_SIZE_64B;
  if (samples > 1 && bytes_per_pixel == 2) max = CB_COLOR_DCC_CONTROL__MAX_UNCOMPRESSED_BLOCK_SIZE::MAX_BLOCK_SIZE_128B;
  const uint32_t min = apu ? CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE::MIN_BLOCK_SIZE_64B
                           : CB_COLOR_DCC_CONTROL__MIN_COMPRESSED_BLOCK_SIZE::MIN_BLOCK_SIZE_32B;
  return CB_COLOR0_DCC_CONTROL.MAX_UNCOMPRESSED_BLOCK_SIZE.put(max) | CB_COLOR0_DCC_CONTROL.MIN_COMPRESSED_BLOCK_SIZE.put(min) |
         CB_COLOR0_DCC_CONTROL.INDEPENDENT_64B_BLOCKS.put(1);
}

uint8_t dcc_clear_code(uint32_t ones_mask, bool exact, bool alpha_on_msb) {
  const uint32_t rgb = ones_mask & 7u;
  if (!exact || (rgb != 0 && rgb != 7)) return kDccClearRegisters;
  const bool color_one = rgb == 7;
  const bool alpha_one = (ones_mask & 8u) != 0;
  if (color_one == alpha_one) return color_one ? kDccClear1111 : kDccClear0000;
  // 0001 / 1110 name the most significant component last: with alpha on the MSB that is alpha; otherwise the roles of the two codes swap
  // (status file, open gaps).
  const bool code_0001 = alpha_on_msb ? (!color_one && alpha_one) : (color_one && !alpha_one);
  return code_0001 ? kDccClear0001 : kDccClear1110;
}

uint32_t decompress_zplanes(bool tc_compatible, uint32_t samples, bool z16, bool expanded_clears) {
  if (!tc_compatible) return expanded_clears ? 15 : 0;
  // GFX8 cannot compress Z16 planes in TC-compatible mode.
  if (z16) return 1;
  if (samples <= 1) return 5;
  if (samples <= 4) return 3;
  return 2;
}

bool tc_compatible_htile_allowed(const ChipInfo& chip, PolarisFormat format, bool macro_tiled_2d, uint32_t samples, bool stencil) {
  const bool z32 = format == PolarisFormat::D32Float || format == PolarisFormat::D32FloatS8Uint;
  return chip.tc_compatible_htile && z32 && macro_tiled_2d && !(samples > 1 && stencil);
}

}  // namespace hardware::amd_polaris
