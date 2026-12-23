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

// The 2D engine (A2D) of the Adreno A6xx (docs/Hardware/Qualcomm/AdrenoA6xx.md 11.9, section 16): fills, image copies and buffer copies with
// CP_BLIT BLIT_OP_SCALE.
//
// Per blit, in the document's order: RB_A2D_BLT_CNTL and GRAS_A2D_BLT_CNTL (same value), SP_A2D_OUTPUT_INFO, RB_A2D_PIXEL_CNTL, the source
// (TPL1_A2D_SRC_TEXTURE_*) or the fill colour (RB_A2D_CLEAR_COLOR_DW0..3), the destination (RB_A2D_DEST_*), the rectangles, CP_EVENT_WRITE
// DEBUG_LABEL, the quirk bracket (blit_wfi_quirk, QCTDD04536579) around CP_BLIT. emit_blit_prologue() is step 1 (once before the first blit).
//
// Points the document leaves open, taken from Turnip (facts from the reference tree, status file): the internal format class (IFMT) follows
// the widest channel of the destination's hardware format (4/5/8 bits: UNORM8 or INT8; 10/11: FLOAT16 or INT16; 16: FLOAT16 for float,
// INT16 for integer, FLOAT32 for normalized; 32: FLOAT32 or INT32), UNORM8_SRGB for sRGB destinations, UNORM8 for Z24S8 and FLOAT16 for
// 9_9_9_E5; SP_A2D_OUTPUT_INFO's HALF_PRECISION is set when the source is a 16-bit float or 11_11_10 format; the rectangles' maxima are
// inclusive; the fill colour per IFMT is encoded as below; Z24S8 depth-only / stencil-only writes blend with the factors noted in the .cpp.
//
// No floating point: fill values come as each channel's stored code (see ChannelValues), and the conversions the 2D engine needs (a
// normalized code to a 32-bit float, to a 16-bit float) are done with integer arithmetic.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxCommandStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxFormat.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a6xx {

// adreno_2d_ifmt.
enum class Ifmt2d : uint8_t { Unorm8 = 0, Unorm8Srgb = 1, Snorm8 = 2, Float16 = 3, Float32 = 4, Int8 = 5, Int16 = 6, Int32 = 7 };
// adreno_2d_output_ifmt_type.
enum class OutputType2d : uint8_t { Float = 0, Sint = 1, Uint = 2 };

// The channel description of a hardware format (formats::kHwChannels); nullptr for a code the table does not have.
const formats::HwChannels* hw_channels(uint8_t fmt6);
// The IFMT of a destination hardware format (sRGB: UNORM8_SRGB). Empty for formats the 2D engine does not write (compressed, YUV other than
// through its planes, 32_FIXED, 9_9_9_E5 handled only by copies, see blit_ifmt_for_copy).
[[nodiscard]] Optional<Ifmt2d> blit_ifmt(uint8_t fmt6, bool srgb);
[[nodiscard]] Optional<Ifmt2d> blit_ifmt_for_copy(uint8_t fmt6, bool srgb);

struct BlitSurface {
  uint8_t format = formats::kNoFormat;   // the fmt6 code (choose_format(..., FormatUse::TwoD, ...))
  uint8_t swap = formats::swap::kWZYX;
  uint8_t tile_mode = kTile6Linear;
  bool srgb = false;
  uint8_t samples_log2 = 0;              // a3xx_msaa_samples: 0..3
  uint64_t base = 0;                     // 64-byte aligned
  uint32_t pitch = 0;                    // bytes, a multiple of 64
  uint32_t width = 0, height = 0;        // a source's size (TPL1_A2D_SRC_TEXTURE_SIZE); unused for destinations
  uint64_t flag_base = 0;                // UBWC metadata (0: not compressed)
  uint32_t flag_pitch = 0;               // bytes, a multiple of 64
  uint32_t flag_array_pitch = 0;         // bytes, a multiple of 128 (destination only)
};

struct BlitRect {
  uint32_t x = 0, y = 0, w = 0, h = 0;
};

// A fill value as stored codes, in the hardware format's channel (name) order, which is the R, G, B, A order of every API format the format
// table maps to a 2D or colour format (A1R5G5B5 and B5G5R5A1 both become 5_5_5_1 with a swap):
//   - UNORM / SNORM channels: the code at the channel's width (8-bit: 0..255; SNORM two's complement in the channel's width);
//   - integer channels: the integer;
//   - 32-bit float channels: the float's bits; 16-bit, 11-bit and 10-bit float channels: a 16-bit float's bits (RB_A2D_CLEAR_COLOR takes
//     half floats for them);
//   - Z24_UNORM_S8_UINT: value[0] is the 24-bit depth code, value[1] the stencil.
struct ChannelValues {
  uint32_t value[4] = {};
};
// The RB_A2D_CLEAR_COLOR_DW0..3 values of a fill. Empty when the format cannot be filled or a code does not fit its channel.
[[nodiscard]] Optional<ChannelValues> blit_clear_value(uint8_t fmt6, bool srgb, const ChannelValues& codes);

// Exact integer conversions (round to nearest even for float32, toward zero for float16): numerator / denominator as an IEEE value.
uint32_t ratio_to_f32_bits(int64_t numerator, uint64_t denominator);
uint16_t ratio_to_f16_bits_rtz(int64_t numerator, uint64_t denominator);

enum class Aspect : uint8_t { All, DepthOnly, StencilOnly };   // DepthOnly / StencilOnly: Z24S8 destinations only

// 11.9 step 1: CCU colour and depth clean and invalidate, CP_SET_MARKER RM6_BLIT2DSCALE, RB_CCU_CNTL for sysmem (after CP_WAIT_FOR_IDLE).
void emit_blit_prologue(StreamWriter& out, const StreamDevice& device, const EventTarget& target);

// A solid fill of `rect` in `dst`. Refused: a format blit_clear_value() refuses, an aspect other than All on a non-Z24S8 format, a rectangle
// that is empty or beyond the 14-bit coordinates, a misaligned base or pitch, a pitch beyond its field.
void emit_blit_fill(StreamWriter& out, const StreamDevice& device, const BlitSurface& dst, const BlitRect& rect, const ChannelValues& codes,
                    Aspect aspect = Aspect::All);

struct BlitCopy {
  BlitRect src;                // source rectangle; the destination rectangle has the same size unless dst_w/dst_h are set (scaling)
  uint32_t dst_x = 0, dst_y = 0;
  uint32_t dst_w = 0, dst_h = 0;   // 0: the source size
  bool linear_filter = false;      // FILTER (scaled copies)
  bool average_samples = false;    // SAMPLES_AVERAGE (an MSAA source resolved by the 2D engine)
};
// A copy (or scaled copy) from `src` into `dst`. Refused as above, and a source rectangle outside the source size.
void emit_blit_copy(StreamWriter& out, const StreamDevice& device, const BlitSurface& src, const BlitSurface& dst, const BlitCopy& copy,
                    Aspect aspect = Aspect::All);

// A buffer copy of `bytes` bytes (11.9): 8_UNORM linear one-row blits, both addresses aligned down to 64 bytes with the remainder as the x
// offset, at most 0x4000 - 0x40 bytes per blit. Refused: 0 bytes, an address range that wraps.
inline constexpr uint32_t kBufferCopyChunk = 0x4000 - 0x40;
void emit_buffer_copy(StreamWriter& out, const StreamDevice& device, uint64_t src, uint64_t dst, uint64_t bytes);

}  // namespace hardware::adreno_a6xx
