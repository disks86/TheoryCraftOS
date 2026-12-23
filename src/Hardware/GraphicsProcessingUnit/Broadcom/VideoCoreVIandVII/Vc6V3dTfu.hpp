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

// The TFU register values of docs/Hardware/Broadcom/VideoCoreVIandVII.md section 11.8 (field layouts of ICFG, IOA and IOC for 4.2 and 7.1, the
// values Mesa programs), from a description of the conversion. The result is what SUBMIT_TFU passes (Vc6V3dTfuSubmit, section 10.4); the job path
// adds ICFG.IOC itself and writes COEF1-3 by the version's rule.
//
// What is refused, and why:
// - a raster output on 4.2 (4.2 writes LT, UB-linear or UIF only), mipmap generation into a raster output (both versions);
// - the 4.2 sand-128/256 inputs on 7.1 and the 7.1 sand input on 4.2, a 10-bit sand plane with an output type other than R10X6/RG10X6, an 8-bit one
//   with other than R8/RG8, a sand stride that is not a multiple of 8 or above 0x7fff, a sand input address not 1 KiB aligned;
// - an input buffer that does not reach 64 bytes past the input (the TFU's read-ahead, V3D_TFU_READAHEAD_SIZE);
// - sizes above 16384 (after doubling for 4x MSAA), a value that does not fit its field, an output address the 4.2 IOA flags would overlap;
// - the 7.1 constant-colour input (buffer fill): its CCOL0-3 register offsets are not in the document (sections 5.2 and 19), so it cannot be
//   programmed (Unsupported; SUPPORTS_TFU_CCOL is therefore not offered).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dLayout.hpp"

namespace hardware::vc6_v3d {

inline constexpr uint32_t kTfuReadAhead = 64;          // bytes the TFU reads past the end of its input
inline constexpr uint32_t kTfuMaxDimension = 16384;
inline constexpr uint32_t kTfuMaxSandStride = 0x7fff;
inline constexpr uint32_t kTfuSandAlignment = 1024;

enum class TfuInput : uint8_t {
  Image,            // raster, LT, UB-linear or UIF (input_tiling)
  Sand128,          // 4.2: sand with 128-byte columns
  Sand256,          // 4.2: sand with 256-byte columns
  Sand,             // 7.1: sand (128-byte columns, no swizzle) from the HEVC decoder, 8-bit or 10-bit planes
  ConstantColour,   // 7.1 buffer fill: refused (see above)
};

// Texture Data Formats values used by the rules (the Packets companion's enumeration).
inline constexpr uint32_t kTfuTypeR8 = 0, kTfuTypeRg8 = 2, kTfuTypeR16f = 16, kTfuTypeRgba16f = 18, kTfuTypeR32f = 29, kTfuTypeRgba32f = 31;
inline constexpr uint32_t kTfuTypeRg10x6 = 117, kTfuTypeR10x6 = 118;

struct TfuConversion {
  // input
  TfuInput input = TfuInput::Image;
  Tiling input_tiling = Tiling::Raster;
  uint32_t input_address = 0;
  uint32_t input_stride_pixels = 0;      // raster input
  uint32_t input_padded_height_ub = 0;   // UIF input: its padded height in UIF blocks (LevelLayout::padded_height_ub)
  uint32_t sand_stride = 0;              // sand input: the column stride as the decoder's buffer description gives it (unit unverified)
  bool sand_ten_bit = false;             // 7.1 sand: 10-bit planes (P030)
  uint32_t chroma_address = 0;           // ICA
  uint32_t second_chroma_address = 0;    // IUA
  uint64_t input_bytes = 0;              // bytes of the input image (or plane) the conversion reads
  uint64_t input_buffer_end = 0;         // GPU address one past the end of the buffer that holds the input
  // output (its base level)
  uint32_t output_address = 0;
  Tiling output_tiling = Tiling::UifNoXor;
  uint32_t output_stride_pixels = 0;     // raster output (7.1)
  uint32_t output_padded_height_ub = 0;  // UIF output: LevelLayout::padded_height_ub
  uint32_t output_ub_pad = 0;            // UIF output: LevelLayout::ub_pad (the extra UIF blocks below the image)
  uint32_t width = 0, height = 0;        // base level, pixels
  bool msaa = false;                     // 4x: IOS doubled
  uint32_t generate_levels = 0;          // NUMMM: levels below the base (last level - base level)
  uint32_t texture_type = 0;             // TTYPE / OTYPE: the output's Texture Data Formats value
  bool plain_copy = false;               // replace the type by one of the same texel size (`cpp` bytes)
  uint32_t cpp = 0;
  bool use_coefficients = false;         // 4.2: COEF0.USECOEF (YUV to RGB with COEF0-3); 7.1 writes them always
  uint32_t coefficients[4] = {};
};

struct TfuRegisters {
  uint32_t icfg = 0, iia = 0, iis = 0, ica = 0, iua = 0, ioa = 0, ios = 0;
  uint32_t ioc = 0;   // 7.1
  uint32_t coef[4] = {};
};

enum class TfuError : uint8_t {
  None,
  BadVersion,        // below 4.2: no field layouts in the document (section 19); the job path still passes user values through
  BadSize,           // zero, or above 16384 after the MSAA doubling
  BadInput,          // an input format the version does not have, or a tiling/input mismatch
  BadOutput,         // raster output on 4.2, or mipmaps into a raster output
  BadSand,           // stride, alignment or output type of a sand input
  BadField,          // a value too large for its field (stride, type, pad, levels)
  BadAddress,        // the 4.2 output address overlaps the IOA flag bits
  ReadAhead,         // the input buffer does not reach kTfuReadAhead bytes past the input
  Unsupported,       // the 7.1 constant-colour input (CCOL offsets unknown)
};
const char* tfu_error_name(TfuError error);

// The plain-copy type for a texel size of 1, 2, 4, 8 or 16 bytes; false otherwise.
[[nodiscard]] bool tfu_copy_type(uint32_t cpp, uint32_t* type);
[[nodiscard]] TfuError tfu_registers(uint32_t version, const TfuConversion& conversion, TfuRegisters* out);

}  // namespace hardware::vc6_v3d
