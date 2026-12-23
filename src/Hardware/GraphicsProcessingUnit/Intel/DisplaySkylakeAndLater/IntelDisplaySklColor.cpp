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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklColor.hpp"

namespace hardware::intel_display_skl {

namespace color {

namespace {
// The ranges of 12.13.2, smallest first: |c| below `limit` (S31.32) is held by `exponent` with magnitude [11:0] / 2^(F+3).
struct CoefficientRange {
  uint64_t limit;
  uint16_t exponent;
  uint32_t f;
};
constexpr CoefficientRange kRanges[] = {
    {1ull << 29, 3, 12}, {1ull << 30, 2, 11}, {1ull << 31, 1, 10}, {1ull << 32, 0, 9}, {1ull << 33, 7, 8}, {1ull << 34, 6, 7},
};
constexpr uint64_t kSign = 1ull << 63;

uint16_t encode(bool negative, uint64_t magnitude) {
  if (magnitude < 4ull << 17) return 0;   // rounds to a zero mantissa in the finest range: written as 0, as the constant tables do
  uint16_t exponent = 6;
  uint32_t raw = 0xFFF;   // |c| >= 4 saturates in the widest range
  for (const CoefficientRange& range : kRanges) {
    if (magnitude < range.limit) {
      exponent = range.exponent;
      const uint64_t scaled = (magnitude >> (32 - (range.f + 3))) + 4;   // floor(|c| x 2^(F+3)) + 4: rounds to the 9-bit mantissa
      raw = scaled > 0xFFF ? 0xFFFu : uint32_t(scaled);
      break;
    }
  }
  raw &= ~7u;
  return uint16_t((negative ? 0x8000u : 0u) | uint32_t(exponent) << 12 | raw);
}
}  // namespace

uint16_t csc_coefficient(uint64_t s31_32) { return encode((s31_32 & kSign) != 0, s31_32 & ~kSign); }

uint16_t csc_coefficient_scaled(uint64_t s31_32, uint32_t num, uint32_t den) {
  if (den == 0) [[unlikely]] return encode((s31_32 & kSign) != 0, ~kSign);
  const unsigned __int128 product = static_cast<unsigned __int128>(s31_32 & ~kSign) * num / den;
  const uint64_t magnitude = product > static_cast<unsigned __int128>(~kSign) ? ~kSign : uint64_t(product);
  return encode((s31_32 & kSign) != 0, magnitude);
}

bool resample(ArrayView<const LutEntry> in, ArrayView<LutEntry> out) {
  if (in.size() == 0) [[unlikely]] return false;
  const uint64_t n = in.size(), m = out.size();
  for (uint64_t i = 0; i < m; ++i) out[i] = in[m > 1 ? i * (n - 1) / (m - 1) : 0];
  return true;
}

}  // namespace color

namespace csc {
CscMatrix from_ctm(const uint64_t (&ctm)[9], bool limited) {
  CscMatrix m;
  for (uint32_t i = 0; i < 9; ++i) m.coeff[i] = limited ? color::csc_coefficient_scaled(ctm[i], 219, 255) : color::csc_coefficient(ctm[i]);
  for (uint32_t i = 0; i < 3; ++i) m.post[i] = limited ? uint16_t(color::csc_offset(256)) : 0;
  return m;
}
}  // namespace csc

uint32_t degamma_entries(const DisplayInfo& info) { return info.version < 10 ? 0u : info.version <= 12 ? 33u : 129u; }
uint32_t degamma_hw_entries(const DisplayInfo& info) { return info.version < 10 ? 0u : degamma_entries(info) + 2u; }

namespace {
using C = IntelDisplaySklColor;
bool gamma_size_ok(const DisplayInfo& info, uint32_t size) {
  if (size == 0 || size == 256) return true;
  if (info.version == 11 || info.version == 12) return size == kMultiSegmentPoints;
  return size == 1024;
}
}  // namespace

ColorPlan plan_color(const DisplayInfo& info, const ColorRequest& req) {
  ColorPlan p;
  const bool degamma = req.degamma_size > 0, gamma = req.gamma_size > 0;
  if (!gamma_size_ok(info, req.gamma_size) || req.degamma_size == 1) [[unlikely]] return p;
  if (info.version >= 11) {
    p.gamma_mode = (degamma ? C::kGammaPreCscEnable : 0u) | (gamma && !req.c8_plane ? C::kGammaPostCscEnable : 0u);
    if (gamma && req.gamma_size != 256) {
      p.gamma = info.version <= 12 ? GammaLoad::MultiSegment : GammaLoad::Bit10;
      p.gamma_mode |= info.version <= 12 ? C::kGammaModeSplitOrMultiSegment : C::kGammaMode10;
    } else if (gamma) {
      p.gamma = GammaLoad::Legacy8;
    }
    p.degamma = degamma;
    p.csc_mode = (req.ctm ? C::kCscEnable : 0u) | (req.ycbcr_output || req.limited_range ? C::kOutputCscEnable : 0u);
    p.pipe_csc = req.ctm ? CscLoad::Ctm : CscLoad::None;
    p.output_csc = req.ycbcr_output ? CscLoad::Bt709 : req.limited_range ? CscLoad::FullToLimited : CscLoad::None;
    p.valid = true;
    return p;
  }
  // Versions 9-10.
  if (req.ycbcr_output && (req.ctm || (degamma && gamma))) [[unlikely]] return p;
  const bool v10 = info.version == 10;
  const bool gamma_enable = (gamma || degamma) && !req.c8_plane;
  p.gamma_as_degamma = v10 && req.ycbcr_output && gamma && !degamma;
  const bool limited = req.limited_range && !req.ycbcr_output;
  p.compress_gamma = limited && gamma && !p.gamma_as_degamma && (v10 || degamma || req.ctm);
  const bool limited_csc = limited && !p.compress_gamma;
  const bool csc_enable = req.ycbcr_output || req.ctm || limited_csc || (v10 && degamma);
  p.pipe_csc = req.ycbcr_output ? CscLoad::Bt709
               : req.ctm        ? (limited_csc ? CscLoad::CtmLimited : CscLoad::Ctm)
               : limited_csc    ? CscLoad::FullToLimited
               : csc_enable     ? CscLoad::Identity
                                : CscLoad::None;
  if (v10) {
    p.degamma = degamma || p.gamma_as_degamma;
    p.linear_degamma = csc_enable && !p.degamma;
    if (gamma && !p.gamma_as_degamma) p.gamma = req.gamma_size == 256 ? GammaLoad::Legacy8 : GammaLoad::Bit10;
  } else if (degamma && gamma) {
    p.gamma = GammaLoad::Split;
  } else if (gamma || degamma) {
    p.gamma = (gamma ? req.gamma_size : req.degamma_size) == 256 ? GammaLoad::Legacy8 : GammaLoad::Bit10;
  }
  p.gamma_mode = p.gamma == GammaLoad::Split ? C::kGammaModeSplitOrMultiSegment : p.gamma == GammaLoad::Bit10 ? C::kGammaMode10 : C::kGammaMode8;
  if (info.version == 9 && !degamma && !req.ycbcr_output && !limited_csc) p.csc_mode = C::kCscBeforeGamma;
  p.bottom_bits = (gamma_enable ? C::kBottomGammaEnable : 0u) | (csc_enable ? C::kBottomCscEnable : 0u);
  p.plane_gamma = gamma_enable;
  p.plane_csc = csc_enable;
  p.valid = true;
  return p;
}

// ------------------------------------------------------------------ registers

void IntelDisplaySklColor::write_matrix(uint32_t coeff, uint32_t pre, uint32_t post, const CscMatrix& m) {
  // Two coefficients per register ([31:16], [15:0]); the second register of each row only [31:16].
  for (uint32_t row = 0; row < 3; ++row) {
    r_.write32(coeff + 8 * row, uint32_t(m.coeff[3 * row]) << 16 | m.coeff[3 * row + 1]);
    r_.write32(coeff + 8 * row + 4, uint32_t(m.coeff[3 * row + 2]) << 16);
  }
  for (uint32_t i = 0; i < 3; ++i) r_.write32(pre + 4 * i, m.pre[i] & 0x1FFFu);
  for (uint32_t i = 0; i < 3; ++i) r_.write32(post + 4 * i, m.post[i] & 0x1FFFu);
}

ColorStatus IntelDisplaySklColor::write_pipe_csc(uint8_t pipe, const CscMatrix& matrix) {
  if (!pipe_ok(pipe)) [[unlikely]] return ColorStatus::NoSuchUnit;
  write_matrix(csc_reg(kCscCoeff, pipe), csc_reg(kCscPreoff, pipe), csc_reg(kCscPostoff, pipe), matrix);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::write_output_csc(uint8_t pipe, const CscMatrix& matrix) {
  if (!pipe_ok(pipe) || info_.version < 11) [[unlikely]] return ColorStatus::NoSuchUnit;
  write_matrix(csc_reg(kOutputCscCoeff, pipe), csc_reg(kOutputCscPreoff, pipe), csc_reg(kOutputCscPostoff, pipe), matrix);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::write_arming(uint8_t pipe, const ColorPlan& plan, uint32_t background_10bpc) {
  if (!pipe_ok(pipe) || !plan.valid) [[unlikely]] return ColorStatus::NoSuchUnit;
  r_.write32(lut_reg(kGammaMode, pipe), plan.gamma_mode);
  r_.write32(csc_reg(kCscMode, pipe), plan.csc_mode);
  r_.write32(kBottomColor + 0x1000u * pipe, (info_.version < 11 ? plan.bottom_bits : 0u) | (background_10bpc & 0x3FFFFFFFu));
  return ColorStatus::Ok;
}

void IntelDisplaySklColor::disarm_csc(uint8_t pipe) {
  if (info_.version == 11 && pipe_ok(pipe)) (void)r_.read32(csc_reg(kCscPreoff, pipe));
}

void IntelDisplaySklColor::write_ext_max(uint8_t pipe) {
  for (uint32_t i = 0; i < 3; ++i) r_.write32(lut_reg(kExtGcMax, pipe) + 4 * i, kOne16);
  if (info_.version >= 10)
    for (uint32_t i = 0; i < 3; ++i) r_.write32(lut_reg(kExt2GcMax, pipe) + 4 * i, kOne16);
}

namespace {
LutEntry maybe_limited(LutEntry e, bool compress) {
  if (compress) {
    e.red = color::limited(e.red);
    e.green = color::limited(e.green);
    e.blue = color::limited(e.blue);
  }
  return e;
}
// Entry i of `count` picked evenly from `lut` (the resampling of 12.13.3 without a buffer).
const LutEntry& pick(ArrayView<const LutEntry> lut, uint64_t i, uint64_t count) { return lut[count > 1 ? i * (lut.size() - 1) / (count - 1) : 0]; }
}  // namespace

ColorStatus IntelDisplaySklColor::load_legacy(uint8_t pipe, ArrayView<const LutEntry> lut, bool compress, bool through_dsb) {
  if (!pipe_ok(pipe)) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (lut.size() != 256) [[unlikely]] return ColorStatus::BadSize;
  for (uint32_t i = 0; i < 256; ++i) {
    const uint32_t value = color::lut_8bit(maybe_limited(lut[i], compress));
    r_.write32(lut_reg(kLgcPalette, pipe) + 4 * i, value);
    if (through_dsb) r_.write32(lut_reg(kLgcPalette, pipe) + 4 * i, value);   // each entry twice through a DSB, as the reference does
  }
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_10bit(uint8_t pipe, ArrayView<const LutEntry> lut, bool compress) {
  if (!pipe_ok(pipe)) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (lut.size() != 1024 || info_.version == 11 || info_.version == 12) [[unlikely]] return ColorStatus::BadSize;
  r_.write32(lut_reg(kPrecPalIndex, pipe), kPalAutoIncrement);
  for (const LutEntry& e : lut) r_.write32(lut_reg(kPrecPalData, pipe), color::lut_10bit(maybe_limited(e, compress)));
  r_.write32(lut_reg(kPrecPalIndex, pipe), 0);
  write_ext_max(pipe);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_split(uint8_t pipe, ArrayView<const LutEntry> degamma, ArrayView<const LutEntry> gamma, bool compress) {
  if (!pipe_ok(pipe) || info_.version != 9) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (degamma.size() < 2 || gamma.size() < 2) [[unlikely]] return ColorStatus::BadSize;
  constexpr uint32_t kHalf = 512;
  r_.write32(lut_reg(kPrecPalIndex, pipe), kPalSplit | kPalAutoIncrement);
  for (uint32_t i = 0; i < kHalf; ++i) r_.write32(lut_reg(kPrecPalData, pipe), color::lut_10bit(pick(degamma, i, kHalf)));
  write_ext_max(pipe);
  r_.write32(lut_reg(kPrecPalIndex, pipe), kPalSplit | kPalAutoIncrement | kHalf);
  for (uint32_t i = 0; i < kHalf; ++i) r_.write32(lut_reg(kPrecPalData, pipe), color::lut_10bit(maybe_limited(pick(gamma, i, kHalf), compress)));
  r_.write32(lut_reg(kPrecPalIndex, pipe), 0);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_degamma(uint8_t pipe, ArrayView<const LutEntry> lut) {
  if (!pipe_ok(pipe) || info_.version < 10) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (lut.size() < 2) [[unlikely]] return ColorStatus::BadSize;
  const uint32_t count = degamma_entries(info_), total = degamma_hw_entries(info_);
  const bool u24 = info_.version >= 14;
  r_.write32(lut_reg(kPreCscGamcIndex, pipe), kGamcAutoIncrement);
  for (uint32_t i = 0; i < count; ++i) {
    const uint32_t green = pick(lut, i, count).green;   // one curve for all channels
    r_.write32(lut_reg(kPreCscGamcData, pipe), u24 ? green << 8 : green);
  }
  for (uint32_t i = count; i < total; ++i) r_.write32(lut_reg(kPreCscGamcData, pipe), u24 ? kOne24 : kOne16);
  r_.write32(lut_reg(kPreCscGamcIndex, pipe), 0);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_linear_degamma(uint8_t pipe) {
  if (!pipe_ok(pipe) || info_.version < 10) [[unlikely]] return ColorStatus::NoSuchUnit;
  const uint32_t count = degamma_entries(info_), total = degamma_hw_entries(info_);
  const uint32_t one = info_.version >= 14 ? kOne24 : kOne16;
  r_.write32(lut_reg(kPreCscGamcIndex, pipe), kGamcAutoIncrement);
  for (uint32_t i = 0; i < count; ++i) r_.write32(lut_reg(kPreCscGamcData, pipe), uint32_t(uint64_t(i) * one / (count - 1)));
  for (uint32_t i = count; i < total; ++i) r_.write32(lut_reg(kPreCscGamcData, pipe), one);
  r_.write32(lut_reg(kPreCscGamcIndex, pipe), 0);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_multi_segment(uint8_t pipe, ArrayView<const LutEntry> lut, bool compress) {
  if (!pipe_ok(pipe) || (info_.version != 11 && info_.version != 12)) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (lut.size() != kMultiSegmentPoints) [[unlikely]] return ColorStatus::BadSize;
  auto entry = [&](uint32_t data_reg, uint32_t point) {
    const LutEntry e = maybe_limited(lut[point], compress);
    r_.write32(data_reg, color::lut_12p4_low(e));
    r_.write32(data_reg, color::lut_12p4_high(e));
  };
  // 1. Super-fine: points 0-8.
  r_.write32(lut_reg(kMultiSegIndex, pipe), kPalAutoIncrement);
  for (uint32_t i = 0; i < 9; ++i) entry(lut_reg(kMultiSegData, pipe), i);
  // 2. Fine: points 8, 16, ..., 2048. 3. Coarse: points 0, 1024, ..., 255 x 1024, through the same index.
  r_.write32(lut_reg(kPrecPalIndex, pipe), kPalAutoIncrement);
  for (uint32_t i = 1; i <= 256; ++i) entry(lut_reg(kPrecPalData, pipe), 8 * i);
  for (uint32_t i = 0; i < 256; ++i) entry(lut_reg(kPrecPalData, pipe), 1024 * i);
  // 4. The last point, then 1.0 in both extended maxima.
  const LutEntry last = maybe_limited(lut[kMultiSegmentPoints - 1], compress);
  r_.write32(lut_reg(kGcMax, pipe), last.red);
  r_.write32(lut_reg(kGcMax, pipe) + 4, last.green);
  r_.write32(lut_reg(kGcMax, pipe) + 8, last.blue);
  write_ext_max(pipe);
  r_.write32(lut_reg(kPrecPalIndex, pipe), 0);
  r_.write32(lut_reg(kMultiSegIndex, pipe), 0);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_3d(uint8_t pipe, ArrayView<const LutEntry> lut, uint8_t binding) {
  if (!pipe_ok(pipe) || pipe > 1 || info_.version < 12 || binding > 3) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (lut.size() != kLut3dEntries) [[unlikely]] return ColorStatus::BadSize;
  if (r_.read32(csc_reg(kLut3dCtl, pipe)) & kLut3dReady) [[unlikely]] return ColorStatus::Busy;   // still loading the last table
  r_.write32(csc_reg(kLut3dIndex, pipe), kLut3dAutoIncrement);
  for (const LutEntry& e : lut) r_.write32(csc_reg(kLut3dData, pipe), color::lut_10bit(e));
  r_.write32(csc_reg(kLut3dIndex, pipe), 0);
  r_.write32(csc_reg(kLut3dCtl, pipe), kLut3dEnable | kLut3dReady | uint32_t(binding) << kLut3dBindingShift);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::write_plane_input_csc(uint8_t pipe, uint8_t plane, const CscMatrix& matrix) {
  if (!pipe_ok(pipe) || info_.version < 11 || plane < 1 || plane > 3) [[unlikely]] return ColorStatus::NoSuchUnit;
  write_matrix(plane_reg(kPlaneInputCscCoeff, pipe, plane), plane_reg(kPlaneInputCscPreoff, pipe, plane), plane_reg(kPlaneInputCscPostoff, pipe, plane), matrix);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::write_plane_csc(uint8_t pipe, uint8_t plane, const CscMatrix& matrix) {
  if (!pipe_ok(pipe) || info_.version < 12 || plane < 1 || plane > 3) [[unlikely]] return ColorStatus::NoSuchUnit;
  write_matrix(plane_reg(kPlaneCscCoeff, pipe, plane), plane_reg(kPlaneCscPreoff, pipe, plane), plane_reg(kPlaneCscPostoff, pipe, plane), matrix);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_plane_pre_csc(uint8_t pipe, uint8_t plane, ArrayView<const uint32_t> u0_24) {
  if (!pipe_ok(pipe) || info_.version < 12 || plane < 1 || plane > 3) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (u0_24.size() != 128 + 3) [[unlikely]] return ColorStatus::BadSize;
  r_.write32(plane_reg(kPlanePreCscGamcIndex, pipe, plane), kGamcAutoIncrement);
  for (uint32_t value : u0_24) r_.write32(plane_reg(kPlanePreCscGamcData, pipe, plane), value);
  r_.write32(plane_reg(kPlanePreCscGamcIndex, pipe, plane), 0);
  return ColorStatus::Ok;
}

ColorStatus IntelDisplaySklColor::load_plane_post_csc(uint8_t pipe, uint8_t plane, ArrayView<const uint32_t> values) {
  if (!pipe_ok(pipe) || info_.version < 12 || plane < 1) [[unlikely]] return ColorStatus::NoSuchUnit;
  if (values.size() != 32 + 3) [[unlikely]] return ColorStatus::BadSize;
  const bool hdr = plane <= 3;
  const uint32_t index = hdr ? plane_reg(kPlanePostCscGamcIndexEnh, pipe, plane) : plane_reg(kPlanePostCscGamcIndex, pipe, uint8_t(plane - 3));
  const uint32_t data = hdr ? plane_reg(kPlanePostCscGamcDataEnh, pipe, plane) : plane_reg(kPlanePostCscGamcData, pipe, uint8_t(plane - 3));
  r_.write32(index, kGamcAutoIncrement);
  for (uint32_t value : values) r_.write32(data, value);
  r_.write32(index, 0);
  return ColorStatus::Ok;
}

}  // namespace hardware::intel_display_skl
