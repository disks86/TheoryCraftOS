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

// Colour management of the legacy display (docs/Hardware/Intel/DisplayLegacy.md section 5.6): the palettes (8-bit legacy, GMCH 10-bit
// in "value and slope" and 10.6 form with PIPEGCMAX, the Ironlake/Sandy Bridge precision palette, the Ivy Bridge-and-later indexed
// precision palette with its split mode), the gamma mode selection, the Ironlake-and-later pipe CSC with its coefficient and offset
// encodings, the Cherryview CGM block, the Valleyview wide gamut CSC, the Cherryview pipe B sprite CSC and the Valleyview/Cherryview
// sprite colour controls.
//
// Numbers: colour values are 16-bit unsigned (0xFFFF = full scale), as a DRM gamma table holds them; matrix coefficients and offsets
// are signed 16.16 fixed point (0x10000 = 1.0), so that no floating point is needed.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_display_legacy {

struct Rgb16 {
  uint16_t r = 0, g = 0, b = 0;
};

inline constexpr int32_t kFixedOne = 0x10000;   // 1.0 in 16.16

// Bits of PIPE_CSC_MODE and CGM_PIPE_MODE and of PREC_PAL_INDEX (DisplayLegacy.Registers.md "(constants)" rows, not generated).
inline constexpr uint32_t kCscModeYuvToRgb = 1u << 0;
inline constexpr uint32_t kCscPositionBeforeGamma = 1u << 1;
inline constexpr uint32_t kCscBlackScreenOffset = 1u << 2;
inline constexpr uint32_t kPalPrecSplitMode = 1u << 31;
inline constexpr uint32_t kPalPrecAutoIncrement = 1u << 15;
inline constexpr uint32_t kCgmModeDegamma = 1u << 0;
inline constexpr uint32_t kCgmModeCsc = 1u << 1;
inline constexpr uint32_t kCgmModeGamma = 1u << 2;

// --- Palettes and gamma modes

enum class GammaMode : uint8_t {
  Legacy8,     // 256 entries of 8 bits (every platform)
  Legacy10,    // GMCH 10-bit: 129 points (value and slope on Gen2/Gen3 mobile, 10.6 with PIPEGCMAX on Gen4, Valleyview, Cherryview)
  Precision10, // Ironlake and later: 1024 entries of 10 bits
  Split,       // Ivy Bridge and later: 512 degamma and 512 gamma entries
};

// Which modes the platform's gamma hardware has (Capabilities::gamma).
[[nodiscard]] bool gamma_mode_supported(const Chip& chip, GammaMode mode);
// The number of colour points a table for `mode` has (Legacy8 256, Legacy10 129, Precision10 1024, Split 1024: 512 + 512).
[[nodiscard]] uint32_t gamma_points(GammaMode mode);

// One 8-bit palette word: r 23:16, g 15:8, b 7:0, from the top 8 bits of each value.
[[nodiscard]] constexpr uint32_t palette8_word(const Rgb16& c) {
  return (static_cast<uint32_t>(c.r >> 8) << 16) | (static_cast<uint32_t>(c.g >> 8) << 8) | static_cast<uint32_t>(c.b >> 8);
}
// The "value and slope" pair of one colour of one segment (Gen2/Gen3): `a`, `b` the 10-bit values of points i and i + 1. Returns the
// even byte in bits 7:0 and the odd byte in bits 15:8.
[[nodiscard]] uint16_t value_slope_bytes(uint16_t a, uint16_t b);
// The value the hardware rebuilds for point i + 1 from a value-and-slope pair (a + mantissa << (3 - exponent)).
[[nodiscard]] uint16_t value_slope_decode(uint16_t bytes);
// One 10-bit precision palette word: r 29:20, g 19:10, b 9:0 from the top 10 bits of each value.
[[nodiscard]] constexpr uint32_t precision10_word(const Rgb16& c) {
  return (static_cast<uint32_t>(c.r >> 6) << 20) | (static_cast<uint32_t>(c.g >> 6) << 10) | static_cast<uint32_t>(c.b >> 6);
}

// Loads a gamma table of gamma_points(mode) entries into the pipe's palette (does not switch the mode: set_gamma_mode()).
// GMCH palettes are only writable while the pipe's PLL runs: WrongState when DPLL(pipe) is not enabled, unless `dsi` (the pipe is
// clocked by the DSI PLL, which the caller has running). InvalidArgument for a wrong size or a mode the platform lacks.
[[nodiscard]] DisplayStatus load_gamma(const DisplayIo& io, uint8_t pipe, GammaMode mode, ArrayView<const Rgb16> table, bool dsi = false);
// Selects the palette mode: TRANSCONF gamma bit (GMCH) or field (Ironlake to Ivy Bridge), GAMMA_MODE (Haswell, Broadwell).
[[nodiscard]] DisplayStatus set_gamma_mode(const DisplayIo& io, uint8_t pipe, GammaMode mode);

// --- Pipe CSC (Ironlake and later)

// One coefficient in the sign / exponent code / 9-bit mantissa form of section 5.6 (magnitudes clamped below 4.0).
[[nodiscard]] uint16_t encode_csc_coefficient(int32_t value);
// The value a coefficient field stands for, in 16.16 (for read-back and tests).
[[nodiscard]] int32_t decode_csc_coefficient(uint16_t field);
// A pre- or post-offset: 13-bit two's complement with 12 fraction bits of full scale (range -1 to +1 exclusive, clamped).
[[nodiscard]] uint32_t encode_csc_offset(int32_t value);

struct PipeCsc {
  int32_t coefficients[9] = {kFixedOne, 0, 0, 0, kFixedOne, 0, 0, 0, kFixedOne};   // rows R/Cr, G/Y, B/Cb
  int32_t pre_offsets[3] = {0, 0, 0};    // high, medium, low channel
  int32_t post_offsets[3] = {0, 0, 0};   // Ironlake/Sandy Bridge: one of the four fixed sets of PIPE_CSC_MODE
  bool before_gamma = false;
};
// The fixed post-offset sets of Ironlake/Sandy Bridge: the mode bits that give `post_offsets`, or empty if none does.
[[nodiscard]] Optional<uint32_t> ilk_post_offset_mode(const int32_t (&post_offsets)[3]);
// Coefficients, pre-offsets, post-offsets (Ivy Bridge and later), then PIPE_CSC_MODE. WrongPlatform on GMCH platforms;
// InvalidArgument for post-offsets Ironlake/Sandy Bridge cannot produce. The plane, cursor or sprite still has to select the CSC.
[[nodiscard]] DisplayStatus program_pipe_csc(const DisplayIo& io, uint8_t pipe, const PipeCsc& csc);

// --- Cherryview CGM, Valleyview WGC

// A CGM CSC coefficient: s4.12 two's complement, clamped to -8.0 .. just under +8.0.
[[nodiscard]] uint16_t encode_cgm_coefficient(int32_t value);
// A WGC coefficient: s2.10 two's complement in 12 bits, clamped to -2.0 .. just under +2.0.
[[nodiscard]] uint16_t encode_wgc_coefficient(int32_t value);

struct CgmTables {
  ArrayView<const Rgb16> degamma;   // 65 entries or empty (degamma off)
  ArrayView<const Rgb16> gamma;     // 257 entries or empty (gamma off: the legacy palette is used)
  ArrayView<const int32_t> matrix;  // 9 coefficients (rows R, G, B) or empty: the identity (the CSC is kept on, section 5.6)
};
// Loads the tables, the matrix, then CGM_PIPE_MODE (Cherryview only). InvalidArgument for a wrong size or a table that decreases.
[[nodiscard]] DisplayStatus program_cgm(const DisplayIo& io, uint8_t pipe, const CgmTables& tables);
// Valleyview's wide gamut CSC: the 9 coefficients and TRANSCONF_WGC_ENABLE; an empty matrix clears TRANSCONF_WGC_ENABLE (Valleyview
// only). InvalidArgument for any other size.
[[nodiscard]] DisplayStatus program_wgc(const DisplayIo& io, uint8_t pipe, ArrayView<const int32_t> matrix);

// --- Valleyview/Cherryview sprite colour

enum class YuvMatrix : uint8_t { Bt601, Bt709 };
// The Cherryview pipe B sprite CSC (`sprite` 0 or 1) as section 5.6 gives it for YCbCr sources: zero offsets, input clamps Y 0..1023
// and Cb/Cr -512..512, output clamps 0..1023, the full-range BT.601 or BT.709 matrix. WrongPlatform elsewhere.
[[nodiscard]] DisplayStatus program_chv_sprite_csc(const DisplayIo& io, uint8_t sprite, YuvMatrix matrix);
// The sprite colour controls (SPCLRC0/1, every Valleyview/Cherryview sprite, index 2 * pipe + sprite): the expansion of limited-range
// YCbCr, or the neutral values for full range.
struct SpriteColorControl {
  uint32_t clrc0 = 0, clrc1 = 0;
};
[[nodiscard]] SpriteColorControl sprite_color_control(bool limited_range);
[[nodiscard]] DisplayStatus program_sprite_color(const DisplayIo& io, uint8_t pipe, uint8_t sprite, bool limited_range);

}  // namespace hardware::intel_display_legacy
