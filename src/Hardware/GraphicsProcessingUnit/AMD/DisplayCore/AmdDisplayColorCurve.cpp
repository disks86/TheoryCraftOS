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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayColorCurve.hpp"

namespace hardware::amd_display {

namespace {

constexpr uint32_t kMaxLutSamples = 4096;
constexpr uint64_t kPqPeak = uint64_t{125} << kAmdColorFractionBits;   // 10000 cd/m2 with 1.0 = 80 cd/m2

const AmdDisplayPwlLayoutInfo* layout_info(AmdDisplayPwlLayout layout) {
  const uint32_t index = uint32_t(layout);
  if (index >= uint32_t(AmdDisplayPwlLayout::Count)) [[unlikely]] return nullptr;
  return &kAmdDisplayPwlLayouts[index];
}

// 2^exponent in 24.40 (the layouts stay within 2^-25 .. 2^7).
constexpr uint64_t power_of_two(int32_t exponent) { return uint64_t{1} << uint32_t(int32_t(kAmdColorFractionBits) + exponent); }

// The region table of a layout: first point and log2 point count of each region.
void fill_regions(const AmdDisplayPwlLayoutInfo& info, uint16_t* offsets, uint8_t* segments) {
  uint16_t offset = 0;
  for (uint32_t r = 0; r < kAmdPwlMaxRegions; ++r) {
    const bool used = r < info.regions;
    offsets[r] = used ? offset : 0;
    segments[r] = used ? info.log2_points[r] : 0;
    offset = uint16_t(offset + (used ? (1u << info.log2_points[r]) : 0));
  }
}

// The end slope in 24.40: 0, or for PQ (1 - y) / (125 - x) (0 when x >= 125 or y >= 1).
uint64_t end_slope_value(AmdDisplayPwlEndSlope rule, uint64_t end_x, uint64_t y_end) {
  if (rule != AmdDisplayPwlEndSlope::Pq || end_x >= kPqPeak || y_end >= kAmdColorOne) return 0;
  // Numerator below 2^40 shifted to 2^60, denominator in 24.20; 64-bit division.
  const uint64_t numerator = (kAmdColorOne - y_end) << 20;
  const uint64_t denominator = (kPqPeak - end_x) >> 20;
  return denominator == 0 ? 0 : numerator / denominator;
}

}  // namespace

AmdDisplayPwlLayout amd_display_layout_for(AmdDisplayTransfer transfer, AmdDisplayCurveDirection direction) {
  if (direction == AmdDisplayCurveDirection::ToLinear) return AmdDisplayPwlLayout::Degamma9;
  const bool wide = transfer == AmdDisplayTransfer::Pq || transfer == AmdDisplayTransfer::Gamma22 || transfer == AmdDisplayTransfer::Hlg ||
                    transfer == AmdDisplayTransfer::Linear;
  return wide ? AmdDisplayPwlLayout::Output32x8 : AmdDisplayPwlLayout::Standard12x16;
}

bool amd_display_pwl_x(AmdDisplayPwlLayout layout, uint32_t index, uint64_t* x) {
  const AmdDisplayPwlLayoutInfo* info = layout_info(layout);
  if (info == nullptr || index > info->points) [[unlikely]] return false;
  uint32_t first = 0;
  for (uint32_t r = 0; r < info->regions; ++r) {
    const uint32_t count = 1u << info->log2_points[r];
    if (index < first + count) {
      const uint64_t base = power_of_two(info->first_exponent + int32_t(r));
      // base is a power of two of at least 2^15 in 24.40 and count at most 16: the step is exact.
      *x = base + (base >> info->log2_points[r]) * (index - first);
      return true;
    }
    first += count;
  }
  *x = power_of_two(info->first_exponent + int32_t(info->regions));
  return true;
}

AmdDisplayStatus amd_display_curve_predefined(AmdDisplayTransfer transfer, AmdDisplayCurveDirection direction, AmdDisplayPwlLayout layout,
                                              AmdDisplayColorCurve* out) {
  const AmdDisplayPwlLayoutInfo* info = layout_info(layout);
  if (info == nullptr || uint32_t(transfer) >= uint32_t(AmdDisplayTransfer::Count)) [[unlikely]] return AmdDisplayStatus::BadArgument;
  out->layout = layout;
  out->points = info->points;
  if (transfer == AmdDisplayTransfer::Linear) {
    for (uint32_t i = 0; i <= info->points; ++i) {
      uint64_t x = 0;
      if (!amd_display_pwl_x(layout, i, &x)) [[unlikely]] return AmdDisplayStatus::BadArgument;
      for (auto& channel : out->y) channel[i] = x;
    }
    return AmdDisplayStatus::Ok;
  }
  for (const AmdDisplayCurveTable& table : kAmdDisplayCurveTables) {
    if (table.transfer != transfer || table.direction != direction) continue;
    if (table.layout != layout || table.values.size() != uint64_t(info->points) + 1) [[unlikely]] return AmdDisplayStatus::NotSupported;
    for (uint32_t i = 0; i <= info->points; ++i) {
      for (auto& channel : out->y) channel[i] = table.values[i];
    }
    return AmdDisplayStatus::Ok;
  }
  return AmdDisplayStatus::NotSupported;
}

AmdDisplayStatus amd_display_curve_from_lut(AmdDisplayPwlLayout layout, ArrayView<const uint16_t> red, ArrayView<const uint16_t> green,
                                            ArrayView<const uint16_t> blue, AmdDisplayColorCurve* out) {
  const AmdDisplayPwlLayoutInfo* info = layout_info(layout);
  if (info == nullptr) [[unlikely]] return AmdDisplayStatus::BadArgument;
  const uint64_t samples = red.size();
  if (samples < 2 || samples > kMaxLutSamples || green.size() != samples || blue.size() != samples) [[unlikely]] {
    return AmdDisplayStatus::BadArgument;
  }
  const ArrayView<const uint16_t> channels[3] = {red, green, blue};
  out->layout = layout;
  out->points = info->points;
  const uint64_t last = samples - 1;
  for (uint32_t i = 0; i <= info->points; ++i) {
    uint64_t x = 0;
    if (!amd_display_pwl_x(layout, i, &x)) [[unlikely]] return AmdDisplayStatus::BadArgument;
    // position = x * (samples - 1): x < 2^47 and samples <= 4096, so the product stays below 2^59.
    const uint64_t position = x >= kAmdColorOne ? (last << kAmdColorFractionBits) : x * last;
    const uint64_t index = position >> kAmdColorFractionBits;
    const uint64_t fraction = position & (kAmdColorOne - 1);
    const uint64_t next = index < last ? index + 1 : last;
    for (uint32_t c = 0; c < 3; ++c) {
      const int64_t a = channels[c][index];
      const int64_t b = channels[c][next];
      // (a << 40) + (b - a) * fraction stays within +-2^57; the result is between a and b, so never negative.
      const int64_t scaled = (a << kAmdColorFractionBits) + (b - a) * int64_t(fraction);
      out->y[c][i] = uint64_t(scaled) / 0xFFFFu;
    }
  }
  return AmdDisplayStatus::Ok;
}

bool amd_display_custom_float(uint64_t value, int32_t extra_exponent, uint32_t exponent_bits, uint32_t mantissa_bits, uint32_t* out) {
  if (exponent_bits == 0 || exponent_bits > 8 || mantissa_bits == 0 || mantissa_bits > 23) [[unlikely]] return false;
  if (value == 0) {
    *out = 0;
    return true;
  }
  const uint32_t msb = 63u - uint32_t(__builtin_clzll(value));
  const int32_t exponent = int32_t(msb) - int32_t(kAmdColorFractionBits) + extra_exponent;
  const int32_t bias = (1 << (exponent_bits - 1)) - 1;
  const int32_t biased = exponent + bias;
  if (biased <= 0) {
    *out = 0;   // below the smallest normal value: the hardware form is zero
    return true;
  }
  if (biased >= (1 << exponent_bits)) [[unlikely]] return false;
  const uint64_t fraction = value - (uint64_t{1} << msb);
  const uint64_t mantissa = msb >= mantissa_bits ? fraction >> (msb - mantissa_bits) : fraction << (mantissa_bits - msb);
  *out = (uint32_t(biased) << mantissa_bits) | uint32_t(mantissa & ((uint64_t{1} << mantissa_bits) - 1));
  return true;
}

uint32_t amd_display_u0_14(uint64_t value) {
  constexpr uint32_t kShift = kAmdColorFractionBits - 14;
  const uint64_t rounded = (value >> kShift) + ((value >> (kShift - 1)) & 1);
  return rounded > 0x3FFF ? 0x3FFFu : uint32_t(rounded);
}

AmdDisplayStatus amd_display_build_pwl(const AmdDisplayColorCurve& curve, AmdDisplayPwlEndSlope end_slope, AmdDisplayPwlProgram* out) {
  const AmdDisplayPwlLayoutInfo* info = layout_info(curve.layout);
  if (info == nullptr || curve.points != info->points) [[unlikely]] return AmdDisplayStatus::BadArgument;
  out->layout = curve.layout;
  out->entries = uint16_t(info->points + 1);
  fill_regions(*info, out->region_offset, out->region_segments);
  const int32_t first = info->first_exponent;
  const int32_t last = first + int32_t(info->regions);
  uint32_t start_x = 0, end_x = 0;
  if (!amd_display_custom_float(power_of_two(0), first, kAmdPwlExponentBits, kAmdPwlMantissaBits, &start_x) ||
      !amd_display_custom_float(power_of_two(0), last, kAmdPwlExponentBits, kAmdPwlEndMantissaBits, &end_x)) [[unlikely]] {
    return AmdDisplayStatus::BadArgument;
  }
  const uint64_t end_x_value = power_of_two(last);
  for (uint32_t c = 0; c < 3; ++c) {
    const uint64_t y0 = curve.y[c][0];
    const uint64_t y_end = curve.y[c][info->points];
    out->start_x[c] = start_x;
    out->end_x[c] = end_x;
    // Start slope y0 / x0 with x0 = 2^first: the exponent moves by -first.
    if (!amd_display_custom_float(y0, -first, kAmdPwlExponentBits, kAmdPwlMantissaBits, &out->start_slope[c]) ||
        !amd_display_custom_float(y_end, 0, kAmdPwlExponentBits, kAmdPwlMantissaBits, &out->end_base[c])) [[unlikely]] {
      return AmdDisplayStatus::BadArgument;
    }
    const uint64_t slope = end_slope_value(end_slope, end_x_value, y_end);
    if (!amd_display_custom_float(slope, 0, kAmdPwlExponentBits, kAmdPwlEndMantissaBits, &out->end_slope[c])) [[unlikely]] {
      return AmdDisplayStatus::BadArgument;
    }
    for (uint32_t i = 0; i <= info->points; ++i) {
      if (!amd_display_custom_float(curve.y[c][i], 0, kAmdPwlExponentBits, kAmdPwlMantissaBits, &out->data[c][i])) [[unlikely]] {
        return AmdDisplayStatus::BadArgument;
      }
    }
  }
  bool equal = true;
  for (uint32_t i = 0; i <= info->points; ++i) equal &= (out->data[0][i] == out->data[1][i]) & (out->data[1][i] == out->data[2][i]);
  equal &= (out->start_slope[0] == out->start_slope[1]) & (out->start_slope[1] == out->start_slope[2]);
  equal &= (out->end_base[0] == out->end_base[1]) & (out->end_base[1] == out->end_base[2]);
  out->channels_equal = equal;
  return AmdDisplayStatus::Ok;
}

bool amd_display_custom_float_signed(int64_t value, uint32_t exponent_bits, uint32_t mantissa_bits, uint32_t* out) {
  const bool negative = value < 0;
  // |value| of a 24.40 difference: both operands are below 2^47, so the negation cannot overflow.
  const uint64_t magnitude = negative ? uint64_t(0) - uint64_t(value) : uint64_t(value);
  uint32_t code = 0;
  if (!amd_display_custom_float(magnitude, 0, exponent_bits, mantissa_bits, &code)) [[unlikely]] return false;
  // A magnitude that rounds to zero carries no sign (the hardware's zero is all zero bits).
  const uint32_t sign = uint32_t(negative & (code != 0)) << (exponent_bits + mantissa_bits);
  *out = sign | code;
  return true;
}

AmdDisplayStatus amd_display_build_legacy_pwl(const AmdDisplayColorCurve& curve, AmdDisplayPwlEndSlope end_slope,
                                              AmdDisplayLegacyPwlProgram* out) {
  const AmdDisplayPwlLayoutInfo* info = layout_info(curve.layout);
  if (info == nullptr || curve.points != info->points || info->points > kAmdPwlMaxPoints) [[unlikely]] return AmdDisplayStatus::BadArgument;
  out->layout = curve.layout;
  out->points = info->points;
  out->regions = info->regions;
  fill_regions(*info, out->region_offset, out->region_segments);
  const int32_t first = info->first_exponent;
  const int32_t last = first + int32_t(info->regions);
  uint32_t start_x = 0, end_x = 0;
  if (!amd_display_custom_float(power_of_two(0), first, kAmdPwlExponentBits, kAmdPwlMantissaBits, &start_x) ||
      !amd_display_custom_float(power_of_two(0), last, kAmdPwlExponentBits, kAmdPwlEndMantissaBits, &end_x)) [[unlikely]] {
    return AmdDisplayStatus::BadArgument;
  }
  const uint64_t end_x_value = power_of_two(last);
  for (uint32_t c = 0; c < 3; ++c) {
    const uint64_t y_end = curve.y[c][info->points];
    out->start_x[c] = start_x;
    out->end_x[c] = end_x;
    // Start slope y0 / x0 with x0 = 2^first; end y and end slope in the 10-bit mantissa form of END_CNTL2.
    if (!amd_display_custom_float(curve.y[c][0], -first, kAmdPwlExponentBits, kAmdPwlMantissaBits, &out->start_slope[c]) ||
        !amd_display_custom_float(y_end, 0, kAmdPwlExponentBits, kAmdPwlEndMantissaBits, &out->end_base[c]) ||
        !amd_display_custom_float(end_slope_value(end_slope, end_x_value, y_end), 0, kAmdPwlExponentBits, kAmdPwlEndMantissaBits,
                                  &out->end_slope[c])) [[unlikely]] {
      return AmdDisplayStatus::BadArgument;
    }
    for (uint32_t i = 0; i < info->points; ++i) {
      const uint64_t y = curve.y[c][i];
      // Values stay below 2^47 (the layouts end at 2^7), so the difference fits a signed 64-bit value.
      const int64_t step = int64_t(curve.y[c][i + 1]) - int64_t(y);
      if (!amd_display_custom_float_signed(int64_t(y), kAmdPwlExponentBits, kAmdPwlMantissaBits, &out->base[c][i]) ||
          !amd_display_custom_float_signed(step, kAmdPwlExponentBits, kAmdPwlMantissaBits, &out->delta[c][i])) [[unlikely]] {
        return AmdDisplayStatus::BadArgument;
      }
    }
  }
  return AmdDisplayStatus::Ok;
}

AmdDisplayStatus amd_display_build_shaper(const AmdDisplayColorCurve& curve, AmdDisplayShaperProgram* out) {
  const AmdDisplayPwlLayoutInfo* info = layout_info(curve.layout);
  if (info == nullptr || curve.points != info->points || info->points > kAmdPwlMaxPoints) [[unlikely]] return AmdDisplayStatus::BadArgument;
  out->layout = curve.layout;
  out->entries = info->points;
  fill_regions(*info, out->region_offset, out->region_segments);
  const int32_t first = info->first_exponent;
  const int32_t last = first + int32_t(info->regions);
  uint32_t start_x = 0, end_x = 0;
  if (!amd_display_custom_float(power_of_two(0), first, kAmdPwlExponentBits, kAmdPwlMantissaBits, &start_x) ||
      !amd_display_custom_float(power_of_two(0), last, kAmdPwlExponentBits, kAmdPwlEndMantissaBits, &end_x)) [[unlikely]] {
    return AmdDisplayStatus::BadArgument;
  }
  for (uint32_t c = 0; c < 3; ++c) {
    out->start_x[c] = start_x;
    out->end_x[c] = end_x;
    out->end_base[c] = amd_display_u0_14(curve.y[c][info->points]);
    for (uint32_t i = 0; i < info->points; ++i) {
      const uint32_t base = amd_display_u0_14(curve.y[c][i]);
      const uint32_t next = amd_display_u0_14(curve.y[c][i + 1]);
      // A falling step clamps to 0 and a step above 0x3FF to 0x3FF (the delta field is 10 bits).
      const uint32_t rising = next > base ? next - base : 0;
      const uint32_t delta = rising > 0x3FFu ? 0x3FFu : rising;
      out->data[c][i] = (delta << 14) | base;
    }
  }
  return AmdDisplayStatus::Ok;
}

}  // namespace hardware::amd_display
