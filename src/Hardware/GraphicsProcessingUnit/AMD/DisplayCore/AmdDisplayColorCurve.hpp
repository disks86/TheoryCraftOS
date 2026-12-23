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

// Transfer curves for the display engine's colour LUTs (docs/Hardware/AMD/DisplayCore.md section 11.2, DisplayCore.Sequences.md
// section 4.1): the piecewise-linear (PWL) layouts with exponentially spaced regions, the curve values at their points, the custom float
// format of the RAM curves and the fixed point of the shaper, and the hardware form of a curve (region table, start and end, points).
// Integer arithmetic only: the kernel has no floating point. Values are unsigned 24.40 fixed point (kAmdColorOne = 1.0).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_display {

inline constexpr uint32_t kAmdColorFractionBits = 40;
inline constexpr uint64_t kAmdColorOne = uint64_t{1} << kAmdColorFractionBits;
inline constexpr uint32_t kAmdPwlMaxRegions = 34;    // the hardware's region count (17 region-pair registers)
inline constexpr uint32_t kAmdPwlMaxPoints = 256;    // the largest layout; the end value comes on top

// The region layouts of 11.2 and Sequences 4.1. Region r covers [2^(first + r), 2^(first + r + 1)) with 2^log2_points[r] evenly spaced
// points; the curve ends at 2^(first + regions).
enum class AmdDisplayPwlLayout : uint8_t {
  Output32x8,      // 32 regions of 8 points, 2^-25 .. 2^7: PQ, gamma 2.2 and HLG output curves
  Standard12x16,   // 12 regions of 16 points, 2^-12 .. 2^0, and one of 2 points to 2^1: the other output curves
  Degamma9,        // 9 regions below 1.0, one point in the darkest and 2^(k-1) in region k: the degamma (GAMCOR) curves
  Count,
};
struct AmdDisplayPwlLayoutInfo {
  int8_t first_exponent;
  uint8_t regions;
  uint16_t points;
  uint8_t log2_points[kAmdPwlMaxRegions];
};
extern const AmdDisplayPwlLayoutInfo kAmdDisplayPwlLayouts[uint32_t(AmdDisplayPwlLayout::Count)];

// The predefined curves (generate_color_curves.py names their standards and the light normalisation: 1.0 = 80 cd/m2, PQ peak 125.0).
enum class AmdDisplayTransfer : uint8_t { Linear, Srgb, Bt709, Gamma22, Gamma24, Pq, Hlg, Count };
enum class AmdDisplayCurveDirection : uint8_t {
  ToLinear,     // encoded to linear light (the EOTF; a degamma curve)
  FromLinear,   // linear light to encoded (the inverse EOTF; a regamma or output curve)
};
struct AmdDisplayCurveTable {
  AmdDisplayTransfer transfer;
  AmdDisplayCurveDirection direction;
  AmdDisplayPwlLayout layout;
  ArrayView<const uint64_t> values;   // at every point of the layout, then at its end
};
inline constexpr uint32_t kAmdDisplayCurveTableCount = 12;
extern const AmdDisplayCurveTable kAmdDisplayCurveTables[kAmdDisplayCurveTableCount];

// The layout the document uses for a curve: Degamma9 for every ToLinear curve; Output32x8 for PQ, gamma 2.2 and HLG output curves
// (and linear); Standard12x16 for the other output curves.
[[nodiscard]] AmdDisplayPwlLayout amd_display_layout_for(AmdDisplayTransfer transfer, AmdDisplayCurveDirection direction);
// x of point `index` of the layout (index == point count: the end x), in 24.40. False past the end or for a bad layout.
[[nodiscard]] bool amd_display_pwl_x(AmdDisplayPwlLayout layout, uint32_t index, uint64_t* x);

// A curve at the points of its layout, per channel (red, green, blue): y[c][i] for i < points, and y[c][points] at the end x.
struct AmdDisplayColorCurve {
  AmdDisplayPwlLayout layout = AmdDisplayPwlLayout::Output32x8;
  uint16_t points = 0;
  uint64_t y[3][kAmdPwlMaxPoints + 1] = {};
};

// A predefined curve on `layout`: Linear on any layout (y = x); the others on the layout of their generated table only (NotSupported
// otherwise, and for a direction with no table).
[[nodiscard]] AmdDisplayStatus amd_display_curve_predefined(AmdDisplayTransfer transfer, AmdDisplayCurveDirection direction,
                                                            AmdDisplayPwlLayout layout, AmdDisplayColorCurve* out);
// A curve from a caller LUT of evenly spaced samples over [0, 1] (0xFFFF = 1.0; the DRM gamma and degamma LUT form), interpolated
// linearly at the layout's points; points above 1.0 take the last sample. 2 to 4096 samples, the same count in each channel.
[[nodiscard]] AmdDisplayStatus amd_display_curve_from_lut(AmdDisplayPwlLayout layout, ArrayView<const uint16_t> red,
                                                          ArrayView<const uint16_t> green, ArrayView<const uint16_t> blue,
                                                          AmdDisplayColorCurve* out);

// The custom float of 11.2: value (24.40) x 2^extra_exponent with a biased exponent (bias 2^(exponent_bits-1) - 1) above the
// mantissa (fraction x 2^mantissa_bits, truncated); unsigned. A value too small for the exponent becomes 0; false when it is too large.
[[nodiscard]] bool amd_display_custom_float(uint64_t value, int32_t extra_exponent, uint32_t exponent_bits, uint32_t mantissa_bits,
                                            uint32_t* out);
// The formats of the DCN 3 RAM curves: start x, start slope, end y and the points 6-bit exponent and 12-bit mantissa (18 bits); end x
// and end slope 6 and 10 (16 bits).
inline constexpr uint32_t kAmdPwlExponentBits = 6, kAmdPwlMantissaBits = 12, kAmdPwlEndMantissaBits = 10;
// Unsigned 0.14 (the shaper's base values), rounded and clamped to 0x3FFF.
[[nodiscard]] uint32_t amd_display_u0_14(uint64_t value);

// How the end slope is chosen: 0 (every curve of the document), or the PQ rule (1 - y) / (125 - x), 0 when x >= 125 or y >= 1.
enum class AmdDisplayPwlEndSlope : uint8_t { Zero, Pq };

// The hardware form of a RAM curve (GAMCOR, blend gamma, MPCC output gamma, MCM 1D LUT; Sequences 4.2): entries = points + 1 values per
// channel, base values only.
struct AmdDisplayPwlProgram {
  AmdDisplayPwlLayout layout = AmdDisplayPwlLayout::Output32x8;
  uint16_t entries = 0;
  uint16_t region_offset[kAmdPwlMaxRegions] = {};    // first point of each region; unused regions 0
  uint8_t region_segments[kAmdPwlMaxRegions] = {};   // log2 of its point count
  uint32_t start_x[3] = {}, start_slope[3] = {}, end_x[3] = {}, end_base[3] = {}, end_slope[3] = {};
  uint32_t data[3][kAmdPwlMaxPoints + 1] = {};
  bool channels_equal = false;
};
[[nodiscard]] AmdDisplayStatus amd_display_build_pwl(const AmdDisplayColorCurve& curve, AmdDisplayPwlEndSlope end_slope,
                                                     AmdDisplayPwlProgram* out);

// The custom float of 11.2 for a signed value (24.40): the magnitude as amd_display_custom_float, the sign in the bit above the exponent.
[[nodiscard]] bool amd_display_custom_float_signed(int64_t value, uint32_t exponent_bits, uint32_t mantissa_bits, uint32_t* out);
// The points of the DCN 1.0/2.x RAM curves: 6-bit exponent, 12-bit mantissa and a sign above them (19 bits, the LUT_DATA width).
inline constexpr uint32_t kAmdLegacyPwlPointBits = kAmdPwlExponentBits + kAmdPwlMantissaBits + 1;

// The hardware form of a RAM curve with the DCN 1.0/2.x register shape (DGAM, RGAM, the DCN 2 blend gamma and MPCC output gamma; 11.2):
// `points` entries per channel, each a base value and the delta to the next point (the last to the end value), both signed custom floats.
// Start x, start slope 6+12 bits; end x, end y and end slope 6+10 bits (the END_CNTL fields are 16 bits wide on these versions).
struct AmdDisplayLegacyPwlProgram {
  AmdDisplayPwlLayout layout = AmdDisplayPwlLayout::Output32x8;
  uint16_t points = 0;
  uint8_t regions = 0;                                // the layout's region count (DGAM holds 16, the others 34)
  uint16_t region_offset[kAmdPwlMaxRegions] = {};
  uint8_t region_segments[kAmdPwlMaxRegions] = {};
  uint32_t start_x[3] = {}, start_slope[3] = {}, end_x[3] = {}, end_base[3] = {}, end_slope[3] = {};
  uint32_t base[3][kAmdPwlMaxPoints] = {};
  uint32_t delta[3][kAmdPwlMaxPoints] = {};
};
[[nodiscard]] AmdDisplayStatus amd_display_build_legacy_pwl(const AmdDisplayColorCurve& curve, AmdDisplayPwlEndSlope end_slope,
                                                            AmdDisplayLegacyPwlProgram* out);

// The hardware form of a shaper (Sequences 4.3): one word per point and channel, (delta & 0x3FF) << 14 | base, base U0.14 and delta the
// step to the next point in the same units (clamped to 0..0x3FF); the end y in U0.14.
struct AmdDisplayShaperProgram {
  AmdDisplayPwlLayout layout = AmdDisplayPwlLayout::Output32x8;
  uint16_t entries = 0;
  uint16_t region_offset[kAmdPwlMaxRegions] = {};
  uint8_t region_segments[kAmdPwlMaxRegions] = {};
  uint32_t start_x[3] = {}, end_x[3] = {}, end_base[3] = {};
  uint32_t data[3][kAmdPwlMaxPoints] = {};
};
[[nodiscard]] AmdDisplayStatus amd_display_build_shaper(const AmdDisplayColorCurve& curve, AmdDisplayShaperProgram* out);

}  // namespace hardware::amd_display
