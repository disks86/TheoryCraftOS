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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyColor.hpp"

namespace hardware::intel_display_legacy {

namespace {

// Registers section 5.6 gives in prose only (the generator lists CGM_PIPE_DEGAMMA/GAMMA as rows it cannot reduce; the WGC registers
// are not in the companion): pipe A addresses, display base included.
constexpr uint32_t kCgmDegammaBase = 0x1E6000;
constexpr uint32_t kCgmGammaBase = 0x1E7000;
constexpr uint32_t kCgmPipeStride = 0x2000;
constexpr uint32_t kWgcBase = 0x1E00B0;   // C01_C00, C02, C11_C10, C12, C21_C20, C22 at +0, 4, 8, 0xC, 0x10, 0x14
constexpr uint32_t kWgcPipeStride = 0x1000;
constexpr uint32_t kCgmDegammaPoints = 65;
constexpr uint32_t kCgmGammaPoints = 257;

constexpr int32_t kHalf = kFixedOne / 2;
constexpr int32_t kSixteenth = kFixedOne / 16;

uint32_t magnitude(int32_t value) {
  return value < 0 ? static_cast<uint32_t>(-static_cast<int64_t>(value)) : static_cast<uint32_t>(value);
}

// Signed 16.16 to a two's complement field of `bits` bits with `fraction` fraction bits: magnitude rounded, sign applied, clamped.
uint32_t to_twos_complement(int32_t value, uint32_t fraction, uint32_t bits) {
  const uint32_t shift = 16 - fraction;
  const uint64_t rounded = (static_cast<uint64_t>(magnitude(value)) + (shift ? (1ull << (shift - 1)) : 0)) >> shift;
  const int64_t max = (1ll << (bits - 1)) - 1;
  const int64_t min = -(1ll << (bits - 1));
  int64_t signed_value = value < 0 ? -static_cast<int64_t>(rounded) : static_cast<int64_t>(rounded);
  signed_value = signed_value > max ? max : (signed_value < min ? min : signed_value);
  return static_cast<uint32_t>(signed_value) & ((1u << bits) - 1u);
}

bool pipe_exists(const DisplayIo& io, uint8_t pipe) { return pipe < capabilities(io.chip()).pipes; }

bool non_decreasing(ArrayView<const Rgb16> table) {
  for (uint64_t i = 1; i < table.size(); ++i) {
    const Rgb16& a = table[i - 1];
    const Rgb16& b = table[i];
    if (b.r < a.r || b.g < a.g || b.b < a.b) return false;
  }
  return true;
}

uint32_t three_bytes(uint32_t r, uint32_t g, uint32_t b) { return ((r & 0xFF) << 16) | ((g & 0xFF) << 8) | (b & 0xFF); }

}  // namespace

bool gamma_mode_supported(const Chip& chip, GammaMode mode) {
  const GammaHardware hw = capabilities(chip).gamma;
  switch (mode) {
    case GammaMode::Legacy8: return true;
    case GammaMode::Legacy10:
      return hw == GammaHardware::Legacy10ValueSlope || hw == GammaHardware::Legacy10Fixed106 || hw == GammaHardware::CherryviewCgm;
    case GammaMode::Precision10: return hw == GammaHardware::Precision1024 || hw == GammaHardware::Precision1024Split;
    case GammaMode::Split: return hw == GammaHardware::Precision1024Split;
  }
  return false;
}

uint32_t gamma_points(GammaMode mode) {
  switch (mode) {
    case GammaMode::Legacy8: return 256;
    case GammaMode::Legacy10: return 129;
    case GammaMode::Precision10:
    case GammaMode::Split: return 1024;
  }
  return 0;
}

uint16_t value_slope_bytes(uint16_t a, uint16_t b) {
  a &= 0x3FF;
  b &= 0x3FF;
  uint32_t slope = b > a ? static_cast<uint32_t>(b - a) : 0u;
  slope = slope > 0x7F ? 0x7Fu : slope;
  uint32_t exponent = 3;
  while (slope > 0xF) {
    slope >>= 1;
    --exponent;
  }
  const uint32_t odd = (exponent << 6) | (slope << 2) | (static_cast<uint32_t>(a) >> 8);
  return static_cast<uint16_t>((odd << 8) | (a & 0xFFu));
}

uint16_t value_slope_decode(uint16_t bytes) {
  const uint32_t even = bytes & 0xFFu;
  const uint32_t odd = bytes >> 8;
  const uint32_t a = ((odd & 3u) << 8) | even;
  const uint32_t exponent = (odd >> 6) & 3u;
  const uint32_t mantissa = (odd >> 2) & 0xFu;
  return static_cast<uint16_t>(a + (mantissa << (3 - exponent)));
}

DisplayStatus load_gamma(const DisplayIo& io, uint8_t pipe, GammaMode mode, ArrayView<const Rgb16> table, bool dsi) {
  const Platform p = io.platform();
  if (!pipe_exists(io, pipe) || !gamma_mode_supported(io.chip(), mode) || table.size() != gamma_points(mode)) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  if (is_gmch(p)) {
    if (!dsi && !(io.read(reg::kDpll, pipe) & reg::kDpllVcoEnable)) [[unlikely]] return DisplayStatus::WrongState;
    if (mode == GammaMode::Legacy8) {
      for (uint32_t i = 0; i < 256; ++i) io.write(reg::kPalette, palette8_word(table[i]), pipe, i);
      return DisplayStatus::Ok;
    }
    const bool value_slope = capabilities(io.chip()).gamma == GammaHardware::Legacy10ValueSlope;
    for (uint32_t i = 0; i < 128; ++i) {
      const Rgb16& a = table[i];
      const Rgb16& b = table[i + 1];
      uint32_t even = 0, odd = 0;
      if (value_slope) {
        const uint16_t r = value_slope_bytes(a.r >> 6, b.r >> 6);
        const uint16_t g = value_slope_bytes(a.g >> 6, b.g >> 6);
        const uint16_t bl = value_slope_bytes(a.b >> 6, b.b >> 6);
        even = three_bytes(r, g, bl);
        odd = three_bytes(r >> 8, g >> 8, bl >> 8);
      } else {   // 10.6: the 16-bit value as is, low byte even, high byte odd
        even = three_bytes(a.r, a.g, a.b);
        odd = three_bytes(a.r >> 8, a.g >> 8, a.b >> 8);
      }
      io.write(reg::kPalette, even, pipe, 2 * i);
      io.write(reg::kPalette, odd, pipe, 2 * i + 1);
    }
    if (!value_slope) {   // the 129th point (the value at 1.0) in PIPEGCMAX, red, green, blue
      const Rgb16& last = table[128];
      io.write(reg::kPipegcmax, last.r, pipe, 0);
      io.write(reg::kPipegcmax, last.g, pipe, 1);
      io.write(reg::kPipegcmax, last.b, pipe, 2);
    }
    return DisplayStatus::Ok;
  }
  // Ironlake and later.
  if (mode == GammaMode::Legacy8) {
    for (uint32_t i = 0; i < 256; ++i) io.write(reg::kLgcPalette, palette8_word(table[i]), pipe, i);
    return DisplayStatus::Ok;
  }
  if (capabilities(io.chip()).gamma == GammaHardware::Precision1024) {   // Ironlake, Sandy Bridge: PREC_PALETTE(pipe, i)
    for (uint32_t i = 0; i < 1024; ++i) io.write(reg::kPrecPalette, precision10_word(table[i]), pipe, i);
    return DisplayStatus::Ok;
  }
  // Ivy Bridge and later: the index (auto increment, split mode for Split: 512 degamma then 512 gamma entries), then the data.
  io.write(reg::kPrecPalIndex, kPalPrecAutoIncrement | (mode == GammaMode::Split ? kPalPrecSplitMode : 0u), pipe);
  for (const Rgb16& entry : table) io.write(reg::kPrecPalData, precision10_word(entry), pipe);
  return DisplayStatus::Ok;
}

DisplayStatus set_gamma_mode(const DisplayIo& io, uint8_t pipe, GammaMode mode) {
  const Platform p = io.platform();
  if (!pipe_exists(io, pipe) || !gamma_mode_supported(io.chip(), mode)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (is_gmch(p)) {
    (void)io.modify(reg::kTransconf, reg::kTransconfGammaModeMaskI9xx, mode == GammaMode::Legacy10 ? reg::kTransconfGammaModeMaskI9xx : 0u, pipe);
    return DisplayStatus::Ok;
  }
  const uint32_t field = mode == GammaMode::Legacy8 ? 0u : (mode == GammaMode::Precision10 ? 1u : 3u);
  if (is_ddi(p)) {
    (void)io.modify(reg::kGammaMode, reg::kGammaModeModeMask.mask(), reg::kGammaModeModeMask.place(field), pipe);
  } else {
    (void)io.modify(reg::kTransconf, reg::kTransconfGammaModeMaskIlk.mask(), reg::kTransconfGammaModeMaskIlk.place(field), pipe);
  }
  return DisplayStatus::Ok;
}

// --- Pipe CSC

uint16_t encode_csc_coefficient(int32_t value) {
  const uint32_t abs = magnitude(value);
  struct Range {
    uint32_t below;     // magnitude limit in 16.16
    uint32_t code;
    uint32_t fraction;  // fraction bits of the 9-bit mantissa
  };
  static constexpr Range kRanges[] = {
      {kFixedOne / 8, 3, 12}, {kFixedOne / 4, 2, 11}, {kFixedOne / 2, 1, 10}, {kFixedOne, 0, 9}, {2u * kFixedOne, 7, 8}, {4u * kFixedOne, 6, 7},
  };
  Range range = kRanges[5];
  uint32_t clamped = abs;
  if (abs >= 4u * kFixedOne) {
    clamped = 4u * kFixedOne - 1u;   // magnitudes are clamped below 4.0
  } else {
    for (const Range& r : kRanges) {
      if (abs < r.below) {
        range = r;
        break;
      }
    }
  }
  // mantissa_field = min(|c| * 2^(fraction + 3) + 4, 0xFFF) & 0xFF8 (the +4 rounds to the 9 bits kept in 11:3).
  const uint64_t scaled = (static_cast<uint64_t>(clamped) << (range.fraction + 3)) >> 16;
  uint64_t field = scaled + 4;
  field = field > 0xFFF ? 0xFFF : field;
  field &= 0xFF8;
  const uint32_t sign = value < 0 ? 0x8000u : 0u;
  return static_cast<uint16_t>(sign | (range.code << 12) | static_cast<uint32_t>(field));
}

int32_t decode_csc_coefficient(uint16_t field) {
  static constexpr uint8_t kFraction[8] = {9, 10, 11, 12, 0, 0, 7, 8};
  const uint32_t code = (field >> 12) & 7u;
  const uint32_t fraction = kFraction[code];
  if (fraction == 0) [[unlikely]] return 0;   // codes 4 and 5 are not used
  const uint64_t mantissa = field & 0xFF8u;
  const int64_t value = static_cast<int64_t>((mantissa << 16) >> (fraction + 3));
  return static_cast<int32_t>(field & 0x8000u ? -value : value);
}

uint32_t encode_csc_offset(int32_t value) { return to_twos_complement(value, 12, 13); }

Optional<uint32_t> ilk_post_offset_mode(const int32_t (&o)[3]) {
  if (o[0] == kHalf && o[1] == 0 && o[2] == kHalf) return 0u;
  if (o[0] == kHalf && o[1] == kSixteenth && o[2] == kHalf) return kCscBlackScreenOffset;
  if (o[0] == 0 && o[1] == 0 && o[2] == 0) return kCscModeYuvToRgb;
  if (o[0] == kSixteenth && o[1] == kSixteenth && o[2] == kSixteenth) return kCscModeYuvToRgb | kCscBlackScreenOffset;
  return {};
}

DisplayStatus program_pipe_csc(const DisplayIo& io, uint8_t pipe, const PipeCsc& csc) {
  const Platform p = io.platform();
  if (!is_pch_split(p)) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!pipe_exists(io, pipe)) [[unlikely]] return DisplayStatus::InvalidArgument;
  const bool post_offset_registers = p != Platform::Ironlake && p != Platform::SandyBridge;
  uint32_t mode = csc.before_gamma ? kCscPositionBeforeGamma : 0u;
  if (!post_offset_registers) {
    const Optional<uint32_t> fixed = ilk_post_offset_mode(csc.post_offsets);
    if (!fixed) [[unlikely]] return DisplayStatus::InvalidArgument;
    mode |= *fixed;
  }
  uint16_t c[9];
  for (uint32_t i = 0; i < 9; ++i) c[i] = encode_csc_coefficient(csc.coefficients[i]);
  io.write(reg::kPipeCscCoeffRyGy, (static_cast<uint32_t>(c[0]) << 16) | c[1], pipe);
  io.write(reg::kPipeCscCoeffBy, static_cast<uint32_t>(c[2]) << 16, pipe);
  io.write(reg::kPipeCscCoeffRuGu, (static_cast<uint32_t>(c[3]) << 16) | c[4], pipe);
  io.write(reg::kPipeCscCoeffBu, static_cast<uint32_t>(c[5]) << 16, pipe);
  io.write(reg::kPipeCscCoeffRvGv, (static_cast<uint32_t>(c[6]) << 16) | c[7], pipe);
  io.write(reg::kPipeCscCoeffBv, static_cast<uint32_t>(c[8]) << 16, pipe);
  io.write(reg::kPipeCscPreoffHi, encode_csc_offset(csc.pre_offsets[0]), pipe);
  io.write(reg::kPipeCscPreoffMe, encode_csc_offset(csc.pre_offsets[1]), pipe);
  io.write(reg::kPipeCscPreoffLo, encode_csc_offset(csc.pre_offsets[2]), pipe);
  if (post_offset_registers) {
    io.write(reg::kPipeCscPostoffHi, encode_csc_offset(csc.post_offsets[0]), pipe);
    io.write(reg::kPipeCscPostoffMe, encode_csc_offset(csc.post_offsets[1]), pipe);
    io.write(reg::kPipeCscPostoffLo, encode_csc_offset(csc.post_offsets[2]), pipe);
  }
  io.write(reg::kPipeCscMode, mode, pipe);
  return DisplayStatus::Ok;
}

// --- Cherryview CGM, Valleyview WGC

uint16_t encode_cgm_coefficient(int32_t value) { return static_cast<uint16_t>(to_twos_complement(value, 12, 16)); }
uint16_t encode_wgc_coefficient(int32_t value) { return static_cast<uint16_t>(to_twos_complement(value, 10, 12)); }

DisplayStatus program_cgm(const DisplayIo& io, uint8_t pipe, const CgmTables& tables) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!pipe_exists(io, pipe)) [[unlikely]] return DisplayStatus::InvalidArgument;
  const bool degamma = !tables.degamma.empty();
  const bool gamma = !tables.gamma.empty();
  if ((degamma && tables.degamma.size() != kCgmDegammaPoints) || (gamma && tables.gamma.size() != kCgmGammaPoints)) [[unlikely]] {
    return DisplayStatus::InvalidArgument;
  }
  if (!tables.matrix.empty() && tables.matrix.size() != 9) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (!non_decreasing(tables.degamma) || !non_decreasing(tables.gamma)) [[unlikely]] return DisplayStatus::InvalidArgument;
  auto& mmio = io.mmio();
  const uint32_t block = pipe * kCgmPipeStride;
  for (uint32_t i = 0; i < tables.degamma.size(); ++i) {
    const Rgb16& e = tables.degamma[i];
    mmio.write32(kCgmDegammaBase + block + 8 * i, (static_cast<uint32_t>(e.g >> 2) << 16) | static_cast<uint32_t>(e.b >> 2));
    mmio.write32(kCgmDegammaBase + block + 8 * i + 4, static_cast<uint32_t>(e.r >> 2));
  }
  for (uint32_t i = 0; i < tables.gamma.size(); ++i) {
    const Rgb16& e = tables.gamma[i];
    mmio.write32(kCgmGammaBase + block + 8 * i, (static_cast<uint32_t>(e.g >> 6) << 16) | static_cast<uint32_t>(e.b >> 6));
    mmio.write32(kCgmGammaBase + block + 8 * i + 4, static_cast<uint32_t>(e.r >> 6));
  }
  static constexpr int32_t kIdentity[9] = {kFixedOne, 0, 0, 0, kFixedOne, 0, 0, 0, kFixedOne};
  const ArrayView<const int32_t> m = tables.matrix.empty() ? ArrayView<const int32_t>(kIdentity) : tables.matrix;
  auto pair = [&](uint32_t even, uint32_t odd) {
    return (static_cast<uint32_t>(encode_cgm_coefficient(m[odd])) << 16) | encode_cgm_coefficient(m[even]);
  };
  io.write(reg::kCgmPipeCscCoeff01, pair(0, 1), pipe);
  io.write(reg::kCgmPipeCscCoeff23, pair(2, 3), pipe);
  io.write(reg::kCgmPipeCscCoeff45, pair(4, 5), pipe);
  io.write(reg::kCgmPipeCscCoeff67, pair(6, 7), pipe);
  io.write(reg::kCgmPipeCscCoeff8, encode_cgm_coefficient(m[8]), pipe);
  io.write(reg::kCgmPipeMode, kCgmModeCsc | (degamma ? kCgmModeDegamma : 0u) | (gamma ? kCgmModeGamma : 0u), pipe);
  return DisplayStatus::Ok;
}

DisplayStatus program_wgc(const DisplayIo& io, uint8_t pipe, ArrayView<const int32_t> matrix) {
  if (io.platform() != Platform::Valleyview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!pipe_exists(io, pipe) || (!matrix.empty() && matrix.size() != 9)) [[unlikely]] return DisplayStatus::InvalidArgument;
  if (matrix.empty()) {
    (void)io.modify(reg::kTransconf, reg::kTransconfWgcEnable, 0, pipe);
    return DisplayStatus::Ok;
  }
  auto& mmio = io.mmio();
  const uint32_t base = kWgcBase + pipe * kWgcPipeStride;
  auto c = [&](uint32_t i) { return static_cast<uint32_t>(encode_wgc_coefficient(matrix[i])); };
  mmio.write32(base + 0x00, (c(1) << 16) | c(0));
  mmio.write32(base + 0x04, c(2));
  mmio.write32(base + 0x08, (c(4) << 16) | c(3));
  mmio.write32(base + 0x0C, c(5));
  mmio.write32(base + 0x10, (c(7) << 16) | c(6));
  mmio.write32(base + 0x14, c(8));
  (void)io.modify(reg::kTransconf, 0, reg::kTransconfWgcEnable, pipe);
  return DisplayStatus::Ok;
}

// --- Sprite colour

DisplayStatus program_chv_sprite_csc(const DisplayIo& io, uint8_t sprite, YuvMatrix matrix) {
  if (io.platform() != Platform::Cherryview) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (sprite > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Section 5.6: full-range matrices in s3.12 (Cb and Cr arrive signed), input order Cr, Y, Cb, output R, G, B.
  static constexpr int16_t kBt601[9] = {5743, 4096, 0, -2925, 4096, -1410, 0, 4096, 7258};
  static constexpr int16_t kBt709[9] = {6450, 4096, 0, -1917, 4096, -767, 0, 4096, 7601};
  const ArrayView<const int16_t> c = matrix == YuvMatrix::Bt601 ? ArrayView<const int16_t>(kBt601) : ArrayView<const int16_t>(kBt709);
  auto coefficient = [&](uint32_t i) { return static_cast<uint32_t>(static_cast<int32_t>(c[i])) & 0x7FFFu; };
  auto clamp11 = [](int32_t max, int32_t min) {
    return reg::kSpcscImaxMask.place(static_cast<uint32_t>(max)) | reg::kSpcscIminMask.place(static_cast<uint32_t>(min));
  };
  const uint32_t out_clamp = reg::kSpcscOmaxMask.place(1023) | reg::kSpcscOminMask.place(0);
  io.write(reg::kSpcscygoff, 0, sprite);
  io.write(reg::kSpcsccboff, 0, sprite);
  io.write(reg::kSpcsccroff, 0, sprite);
  io.write(reg::kSpcscc01, reg::kSpcscC1Mask.place(coefficient(1)) | reg::kSpcscC0Mask.place(coefficient(0)), sprite);
  io.write(reg::kSpcscc23, reg::kSpcscC1Mask.place(coefficient(3)) | reg::kSpcscC0Mask.place(coefficient(2)), sprite);
  io.write(reg::kSpcscc45, reg::kSpcscC1Mask.place(coefficient(5)) | reg::kSpcscC0Mask.place(coefficient(4)), sprite);
  io.write(reg::kSpcscc67, reg::kSpcscC1Mask.place(coefficient(7)) | reg::kSpcscC0Mask.place(coefficient(6)), sprite);
  io.write(reg::kSpcscc8, reg::kSpcscC0Mask.place(coefficient(8)), sprite);
  io.write(reg::kSpcscygiclamp, clamp11(1023, 0), sprite);
  io.write(reg::kSpcsccbiclamp, clamp11(512, -512), sprite);
  io.write(reg::kSpcsccriclamp, clamp11(512, -512), sprite);
  io.write(reg::kSpcscygoclamp, out_clamp, sprite);
  io.write(reg::kSpcsccboclamp, out_clamp, sprite);
  io.write(reg::kSpcsccroclamp, out_clamp, sprite);
  return DisplayStatus::Ok;
}

SpriteColorControl sprite_color_control(bool limited_range) {
  // Limited range: contrast round(255 * 64 / 219) = 75 (u3.6), brightness -round(16 * 255 / 219) = -19 (s8), cosine
  // round(128 * 128 / 112) = 146 (u3.7), sine 0. Full range: 64, 0, 128, 0.
  const uint32_t contrast = limited_range ? 75u : 64u;
  const int32_t brightness = limited_range ? -19 : 0;
  const uint32_t cosine = limited_range ? 146u : 128u;
  SpriteColorControl c;
  c.clrc0 = reg::kSpContrastMask.place(contrast) | reg::kSpBrightnessMask.place(static_cast<uint32_t>(brightness));
  c.clrc1 = reg::kSpShSinMask.place(0) | reg::kSpShCosMask.place(cosine);
  return c;
}

DisplayStatus program_sprite_color(const DisplayIo& io, uint8_t pipe, uint8_t sprite, bool limited_range) {
  if (!is_vlv_or_chv(io.platform())) [[unlikely]] return DisplayStatus::WrongPlatform;
  if (!pipe_exists(io, pipe) || sprite > 1) [[unlikely]] return DisplayStatus::InvalidArgument;
  const SpriteColorControl c = sprite_color_control(limited_range);
  const uint32_t index = 2u * pipe + sprite;
  io.write(reg::kSpclrc0, c.clrc0, index);
  io.write(reg::kSpclrc1, c.clrc1, index);
  return DisplayStatus::Ok;
}

}  // namespace hardware::intel_display_legacy
