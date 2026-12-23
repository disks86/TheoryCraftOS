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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dTfu.hpp"

namespace hardware::vc6_v3d {

namespace {

// Section 11.8, V3D 4.2.
constexpr uint32_t kIcfg42NummmShift = 5, kIcfg42NummmBits = 4;
constexpr uint32_t kIcfg42TtypeShift = 9, kIcfg42TtypeBits = 9;
constexpr uint32_t kIcfg42FormatShift = 18;
constexpr uint32_t kIcfg42OpadShift = 22, kIcfg42OpadBits = 10;
constexpr uint32_t kIcfg42FormatRaster = 0, kIcfg42FormatSand128 = 1, kIcfg42FormatSand256 = 2, kIcfg42FormatTiledBase = 11;   // LT 11 .. UIF XOR 15
constexpr uint32_t kIoa42Dimtw = 1u << 0;
constexpr uint32_t kIoa42FormatShift = 3, kIoa42FormatTiledBase = 3;                                                          // LT 3 .. UIF XOR 7
constexpr uint32_t kIoa42FlagBits = 0x3F;   // DIMTW (0) and FORMAT (5:3) share the address word
constexpr uint32_t kCoef0UseCoefficients = 1u << 31;

// V3D 7.1.
constexpr uint32_t kIcfg71IcfmtShift = 8, kIcfg71OtypeShift = 16, kIcfg71OtypeBits = 7;
constexpr uint32_t kIcfg71IformatShift = 23, kIcfg71SvtwidShift = 26, kIcfg71SvswizShift = 28;
constexpr uint32_t kIcfg71FormatRaster = 0, kIcfg71FormatSand = 1, kIcfg71FormatTiledBase = 3;                                // LT 3 .. UIF XOR 7
constexpr uint32_t kIcfmt8Bit = 1, kIcfmt10Bit = 3;
constexpr uint32_t kSvswizNone = 15, kSvtwid128 = 0;
constexpr uint32_t kIoc71Dimtw = 1u << 0;
constexpr uint32_t kIoc71NummmShift = 4, kIoc71NummmBits = 8;
constexpr uint32_t kIoc71FormatShift = 12, kIoc71StrideShift = 16, kIoc71StrideBits = 16;

constexpr bool fits(uint64_t value, uint32_t bits) { return value < (uint64_t(1) << bits); }
constexpr uint32_t tiled_index(Tiling tiling) { return static_cast<uint32_t>(tiling) - static_cast<uint32_t>(Tiling::LinearTile); }   // LT 0 .. UIF XOR 4
constexpr bool is_uif(Tiling tiling) { return tiling == Tiling::UifNoXor || tiling == Tiling::UifXor; }
constexpr bool valid_tiling(Tiling tiling) { return static_cast<uint32_t>(tiling) <= static_cast<uint32_t>(Tiling::UifXor); }

TfuError check_read_ahead(const TfuConversion& c) {
  if (c.input_buffer_end < c.input_address) [[unlikely]] return TfuError::ReadAhead;
  const uint64_t room = c.input_buffer_end - c.input_address;
  if (c.input_bytes == 0 || c.input_bytes > room || room - c.input_bytes < kTfuReadAhead) [[unlikely]] return TfuError::ReadAhead;
  return TfuError::None;
}

}  // namespace

const char* tfu_error_name(TfuError error) {
  switch (error) {
    case TfuError::None: return "none";
    case TfuError::BadVersion: return "no TFU field layouts for this version";
    case TfuError::BadSize: return "bad size";
    case TfuError::BadInput: return "input format not on this version";
    case TfuError::BadOutput: return "output format not possible";
    case TfuError::BadSand: return "bad sand input";
    case TfuError::BadField: return "value does not fit its field";
    case TfuError::BadAddress: return "misaligned output address";
    case TfuError::ReadAhead: return "input buffer lacks the 64-byte read-ahead";
    case TfuError::Unsupported: return "constant colour input: CCOL registers unknown";
  }
  return "?";
}

bool tfu_copy_type(uint32_t cpp, uint32_t* type) {
  switch (cpp) {
    case 1: *type = kTfuTypeR8; return true;
    case 2: *type = kTfuTypeR16f; return true;
    case 4: *type = kTfuTypeR32f; return true;
    case 8: *type = kTfuTypeRgba16f; return true;
    case 16: *type = kTfuTypeRgba32f; return true;
    default: return false;
  }
}

TfuError tfu_registers(uint32_t version, const TfuConversion& c, TfuRegisters* out) {
  if (version < 42) [[unlikely]] return TfuError::BadVersion;
  const bool v71 = version >= 71;
  if (c.input == TfuInput::ConstantColour) [[unlikely]] return v71 ? TfuError::Unsupported : TfuError::BadInput;

  // Sizes (IOS): doubled for 4x MSAA, at most 16384 each.
  const uint32_t scale = c.msaa ? 2 : 1;
  if (c.width == 0 || c.height == 0 || c.width > kTfuMaxDimension / scale || c.height > kTfuMaxDimension / scale) [[unlikely]] return TfuError::BadSize;
  if (c.generate_levels >= kMaxLevels) [[unlikely]] return TfuError::BadField;
  if (!valid_tiling(c.output_tiling) || !valid_tiling(c.input_tiling)) [[unlikely]] return TfuError::BadInput;

  uint32_t type = c.texture_type;
  if (c.plain_copy && !tfu_copy_type(c.cpp, &type)) [[unlikely]] return TfuError::BadField;

  // Output: tiled only on 4.2; mipmaps need a tiled output on both.
  const bool raster_out = c.output_tiling == Tiling::Raster;
  if (raster_out && (!v71 || c.generate_levels != 0)) [[unlikely]] return TfuError::BadOutput;

  // Input format code and IIS.
  const bool sand = c.input == TfuInput::Sand128 || c.input == TfuInput::Sand256 || c.input == TfuInput::Sand;
  if ((c.input == TfuInput::Sand && !v71) || ((c.input == TfuInput::Sand128 || c.input == TfuInput::Sand256) && v71)) [[unlikely]] {
    return TfuError::BadInput;
  }
  uint32_t iis = 0;
  uint32_t input_format = 0;
  if (sand) {
    if (c.sand_stride == 0 || c.sand_stride % 8 != 0 || c.sand_stride > kTfuMaxSandStride) [[unlikely]] return TfuError::BadSand;
    if (c.input_address % kTfuSandAlignment != 0) [[unlikely]] return TfuError::BadSand;
    if (v71) {
      const bool ok_type = c.sand_ten_bit ? (type == kTfuTypeR10x6 || type == kTfuTypeRg10x6) : (type == kTfuTypeR8 || type == kTfuTypeRg8);
      if (!ok_type) [[unlikely]] return TfuError::BadSand;
    } else if (c.sand_ten_bit) [[unlikely]] {
      return TfuError::BadSand;   // 10-bit sand is the 7.1 P030 path only
    }
    iis = c.sand_stride;
    input_format = v71 ? kIcfg71FormatSand : (c.input == TfuInput::Sand128 ? kIcfg42FormatSand128 : kIcfg42FormatSand256);
  } else if (c.input_tiling == Tiling::Raster) {
    if (c.input_stride_pixels == 0) [[unlikely]] return TfuError::BadSize;
    iis = c.input_stride_pixels;
    input_format = v71 ? kIcfg71FormatRaster : kIcfg42FormatRaster;
  } else {
    if (is_uif(c.input_tiling)) {
      if (c.input_padded_height_ub == 0) [[unlikely]] return TfuError::BadSize;
      iis = c.input_padded_height_ub;
    }
    input_format = (v71 ? kIcfg71FormatTiledBase : kIcfg42FormatTiledBase) + tiled_index(c.input_tiling);
  }
  if (c.sand_ten_bit && !sand) [[unlikely]] return TfuError::BadInput;
  const TfuError read_ahead = check_read_ahead(c);
  if (read_ahead != TfuError::None) [[unlikely]] return read_ahead;

  TfuRegisters r;
  r.iia = c.input_address;
  r.iis = iis;
  r.ica = c.chroma_address;
  r.iua = c.second_chroma_address;
  r.ios = (c.height * scale) << 16 | (c.width * scale);
  for (uint32_t i = 0; i < 4; ++i) r.coef[i] = c.coefficients[i];

  if (!v71) {
    if (!fits(type, kIcfg42TtypeBits) || !fits(c.generate_levels, kIcfg42NummmBits)) [[unlikely]] return TfuError::BadField;
    const uint32_t opad = is_uif(c.output_tiling) ? c.output_ub_pad : 0;
    if (!fits(opad, kIcfg42OpadBits)) [[unlikely]] return TfuError::BadField;
    if (c.output_address & kIoa42FlagBits) [[unlikely]] return TfuError::BadAddress;
    r.icfg = c.generate_levels << kIcfg42NummmShift | type << kIcfg42TtypeShift | input_format << kIcfg42FormatShift | opad << kIcfg42OpadShift;
    r.ioa = c.output_address | (kIoa42FormatTiledBase + tiled_index(c.output_tiling)) << kIoa42FormatShift;
    if (c.generate_levels != 0) r.ioa |= kIoa42Dimtw;
    if (c.use_coefficients) r.coef[0] |= kCoef0UseCoefficients;
  } else {
    if (!fits(type, kIcfg71OtypeBits) || !fits(c.generate_levels, kIoc71NummmBits)) [[unlikely]] return TfuError::BadField;
    uint32_t stride = 0;
    if (raster_out) {
      if (c.output_stride_pixels == 0) [[unlikely]] return TfuError::BadSize;
      stride = c.output_stride_pixels;
    } else if (is_uif(c.output_tiling)) {
      if (c.output_padded_height_ub == 0) [[unlikely]] return TfuError::BadSize;
      stride = c.output_padded_height_ub;
    }
    if (!fits(stride, kIoc71StrideBits)) [[unlikely]] return TfuError::BadField;
    r.icfg = type << kIcfg71OtypeShift | input_format << kIcfg71IformatShift;
    if (sand) {
      r.icfg |= (c.sand_ten_bit ? kIcfmt10Bit : kIcfmt8Bit) << kIcfg71IcfmtShift | kSvtwid128 << kIcfg71SvtwidShift | kSvswizNone << kIcfg71SvswizShift;
    }
    const uint32_t out_format = raster_out ? 0 : kIcfg71FormatTiledBase + tiled_index(c.output_tiling);
    r.ioa = c.output_address;
    r.ioc = c.generate_levels << kIoc71NummmShift | out_format << kIoc71FormatShift | stride << kIoc71StrideShift;
    if (c.generate_levels != 0) r.ioc |= kIoc71Dimtw;
  }
  *out = r;
  return TfuError::None;
}

}  // namespace hardware::vc6_v3d
