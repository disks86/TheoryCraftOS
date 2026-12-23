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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDwb.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpp.hpp"

namespace hardware::amd_display {

namespace {

using F = AmdDisplayField;
using R = AmdDisplayReg;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

static_assert(uint32_t(AmdDisplayMatrixBlock::DwbGamutRemap) < kAmdDisplayMatrixBlockCount);

constexpr uint32_t kDwb = 0;                  // the one DWB and MCIF_WB of every chip
constexpr uint32_t kBuffers = 4;
constexpr uint32_t kMpcDisconnect = 0xF;
constexpr uint32_t kFirstPixelDelay = 96;     // FC_FLOW_CTRL.FC_FIRST_PIXEL_DELAY_COUNT (Sequences 3.3 step 8)
constexpr uint32_t kRoundOffsetYRgb = 0x40, kRoundOffsetCbcr = 0x200;
constexpr uint32_t kClampUpper = 0x3FE, kClampLower = 0x1;
constexpr uint32_t kSliceLines = 32 - 1;      // MCIF_WB_BUFMGR_SLICE_SIZE: slices of 32 lines
constexpr uint32_t kArbitrationSlice = 2;     // MCIF_WB_CLIENT_ARBITRATION_SLICE
constexpr uint32_t kRamMode = 2;
constexpr uint32_t kAllChannels = 7;
constexpr uint64_t kAddressLimit = 1ull << 48;   // ADDR_Y_HIGH holds address bits 47:40
constexpr uint64_t kLowAddressMask = (1ull << 40) - 1;
// The warm-up interrupt wait of Sequences 3.6 step 4: 20 us x 100.
constexpr uint64_t kWarmupPollUs = 20, kWarmupTimeoutUs = 20 * 100;
// The WBSCL ratios and initial phases: 19 fraction bits, held in the registers as 3.24 (ratio << 5) and INIT_FRAC = fraction << 5.
constexpr uint32_t kFractionBits = 19, kRatioShift = 5;
constexpr uint32_t kOne = 1u << kFractionBits;
constexpr uint32_t kWbsclPhases = 16;
// WBSCL_COEF_RAM_FILTER_TYPE (Sequences 3.2 step 3).
constexpr uint32_t kLumaVertical = 0, kChromaVertical = 1, kLumaHorizontal = 2, kChromaHorizontal = 3;

bool version_has(const AmdDisplayRegisterMap& map, R reg) { return map.instance_count(reg) > 0; }

// low = (address bits 39:0 + 0xFE) >> 8, high = address >> 40 (Sequences 3.4).
bool split_address(uint64_t address, uint32_t* low, uint32_t* high) {
  if (address >= kAddressLimit) [[unlikely]] return false;
  const uint64_t rounded = ((address & kLowAddressMask) + 0xFE) >> 8;
  if (rounded > 0xFFFFFFFFull) [[unlikely]] return false;   // the last 256 bytes below a 2^40 boundary
  *low = uint32_t(rounded);
  *high = uint32_t(address >> 40);
  return true;
}

uint32_t clamp_to(const AmdDisplayRegisterMap& map, F field, uint32_t value) {
  const driver::RegisterField place = map.field(field);
  if (place.bits == 0 || place.bits >= 32) return value;
  const uint32_t max = (1u << place.bits) - 1;
  return value < max ? value : max;
}

// The initial phase of Sequences 3.2 (resolved from the reference driver, status file): (ratio + taps + 1) / 2 - taps, plus a quarter
// pixel for chroma horizontally and for co-sited chroma vertically, as a signed 4.19 value: INIT_INT = bits 23:19, INIT_FRAC = bits
// 18:0 << 5.
struct Phase {
  uint32_t integer, frac;
};
Phase initial_phase(uint32_t ratio, uint32_t taps, bool quarter) {
  const int64_t value = (int64_t(ratio) + int64_t(taps + 1) * kOne) / 2 - int64_t(taps) * kOne + (quarter ? int64_t(kOne / 4) : 0);
  const uint32_t bits = uint32_t(value);   // two's complement, as the 4.19 field pair takes it
  return {(bits >> kFractionBits) & 0x1F, (bits & (kOne - 1)) << kRatioShift};
}

// The 16-phase table of Tables section 2 for `taps` at `ratio` (3.19); null when the document has none.
const AmdDisplayScalerTable* table_16p(uint32_t taps, uint32_t ratio) {
  const uint8_t cls = uint8_t(amd_display_ratio_class(ratio));
  for (const AmdDisplayScalerTable& t : kAmdDisplayScalerTables) {
    if (t.phases == kWbsclPhases && t.taps == taps && (t.any_ratio || t.ratio_class == cls)) return &t;
  }
  return nullptr;
}

bool fits_field(const AmdDisplayRegisterMap& map, F field, uint32_t value) { return amd_fits(map, field, value); }

}  // namespace

AmdDwbShape amd_dwb_shape(AmdDisplayVersion version) {
  const AmdDcnGroup group = amd_dcn_group(version);
  if (group == G::None || group == G::Dcn1 || group == G::Dcn60 || version == AmdDisplayVersion::Dcn201) return AmdDwbShape::None;
  return group == G::Dcn2 ? AmdDwbShape::Converter : AmdDwbShape::FrameCapture;
}

// ---------------------------------------------------------------------------------------------------------------- bandwidth model

AmdDisplayStatus amd_dwb_time_per_pixel(AmdDwbShape shape, uint32_t pixel_clock_khz, uint32_t* time_per_pixel) {
  if (shape == AmdDwbShape::None || pixel_clock_khz == 0) [[unlikely]] return S::BadArgument;
  // DCN 2.x: 16 x 1000 / MHz = 16 x 10^6 / kHz; DCN 3.0+: (10^6 << 6) / kHz.
  const uint64_t numerator = shape == AmdDwbShape::Converter ? 16'000'000ull : (1'000'000ull << 6);
  *time_per_pixel = uint32_t(numerator / pixel_clock_khz);
  return S::Ok;
}

AmdDisplayStatus amd_dwb_max_scaled_time_to_urgent(AmdDwbShape shape, uint32_t time_per_pixel, AmdMcifWbPacking packing,
                                                   uint32_t urgent_ns, uint32_t* out) {
  uint64_t time_per_byte = 0, capacity = 0;
  if (shape == AmdDwbShape::Converter) {
    uint64_t entries = 0;
    switch (packing) {
      case AmdMcifWbPacking::Packed444: time_per_byte = time_per_pixel / 4; entries = 0x200 + 0x140; break;
      case AmdMcifWbPacking::Planar420: time_per_byte = time_per_pixel; entries = 0x140; break;
      case AmdMcifWbPacking::Planar420P010: time_per_byte = uint64_t(time_per_pixel) * 819 / 1024; entries = 0x140; break;
      default: return S::BadArgument;
    }
    time_per_byte = time_per_byte == 0 ? 1 : time_per_byte;
    capacity = entries * time_per_byte * 32 / 16;
  } else if (shape == AmdDwbShape::FrameCapture) {
    if (packing != AmdMcifWbPacking::Bits32 && packing != AmdMcifWbPacking::Bits64) [[unlikely]] return S::BadArgument;
    time_per_byte = time_per_pixel / (packing == AmdMcifWbPacking::Bits32 ? 4u : 8u);
    time_per_byte = time_per_byte == 0 ? 1 : time_per_byte;
    capacity = (0xB40ull * time_per_byte * 32) >> 6;
  } else [[unlikely]] {
    return S::BadArgument;
  }
  const uint64_t left = capacity > urgent_ns ? capacity - urgent_ns : 0;
  *out = left > 0xFFFFFFFFull ? 0xFFFFFFFFu : uint32_t(left);
  return S::Ok;
}

AmdDisplayStatus amd_dwb_watermarks(const AmdDwbWatermarkInputs& in, AmdDwbWatermarks* out) {
  if (in.active_writebacks == 0) [[unlikely]] return S::BadArgument;
  uint64_t chunk_ns = 0;
  if (in.active_writebacks > 1) {
    if (in.socclk_khz == 0) [[unlikely]] return S::BadArgument;
    // WritebackChunkSize (KB) x 1024 / 32 / SOCCLK (MHz) us = KB x 32 x 10^6 / kHz ns.
    chunk_ns = uint64_t(in.chunk_kb) * 32'000'000ull / in.socclk_khz;
  }
  const bool usr_all = in.usr_retraining && in.model == AmdDwbWatermarkModel::Dml2;
  const bool usr_change = in.usr_retraining && in.model != AmdDwbWatermarkModel::Dml1;
  const uint64_t usr = in.usr_latency_ns;
  const uint64_t urgent = uint64_t(in.writeback_latency_ns) + chunk_ns + (usr_all ? usr : 0);
  const uint64_t dram = uint64_t(in.dram_change_latency_ns) + in.writeback_latency_ns + chunk_ns + (usr_change ? usr : 0);
  const uint64_t fclk = uint64_t(in.fclk_change_latency_ns) + in.writeback_latency_ns + chunk_ns + (usr_change ? usr : 0);
  if ((urgent | dram | fclk) > 0xFFFFFFFFull) [[unlikely]] return S::BadArgument;
  *out = {uint32_t(urgent), uint32_t(dram), uint32_t(fclk)};
  return S::Ok;
}

AmdDisplayStatus amd_dwb_hiding_time(const AmdDwbHidingInputs& in, uint64_t* hiding_ns) {
  if (in.dest_width == 0 || in.dest_height == 0 || in.source_height == 0 || in.h_total == 0 || in.pixel_clock_khz == 0) [[unlikely]] {
    return S::BadArgument;
  }
  // hiding (us) = buffer bytes / (dest_w x dest_h / (src_h x line time) x 4), line time = h_total / MHz; so
  // hiding (ns) = bytes x src_h x h_total x 10^6 / (dest_w x dest_h x 4 x kHz), halved for 64-bit output.
  uint64_t numerator = 0, denominator = 0;
  if (__builtin_mul_overflow(uint64_t(in.interface_buffer_kb) * 1024, uint64_t(in.source_height), &numerator) ||
      __builtin_mul_overflow(numerator, uint64_t(in.h_total), &numerator) ||
      __builtin_mul_overflow(uint64_t(in.dest_width) * in.dest_height, uint64_t(4) * in.pixel_clock_khz, &denominator) ||
      denominator >= (1ull << 53)) [[unlikely]] {
    return S::BadArgument;
  }
  // numerator x 10^6 / denominator without a 128-bit division: whole part, then the remainder in two steps of 1000 (remainder x 1000
  // stays below 2^63 because the denominator is below 2^53).
  const uint64_t whole = numerator / denominator;
  uint64_t remainder = numerator % denominator;
  uint64_t result = 0;
  if (__builtin_mul_overflow(whole, uint64_t(1'000'000), &result)) [[unlikely]] return S::BadArgument;
  remainder *= 1000;
  const uint64_t thousands = remainder / denominator;
  remainder = (remainder % denominator) * 1000;
  result += thousands * 1000 + remainder / denominator;
  *hiding_ns = in.bits64 ? result / 2 : result;
  return S::Ok;
}

uint32_t amd_dwb_max_scaled_time(uint64_t hiding_ns, uint32_t urgent_ns) {
  const uint64_t left = hiding_ns > urgent_ns ? hiding_ns - urgent_ns : 0;
  return left > 0xFFFFFFFFull ? 0xFFFFFFFFu : uint32_t(left);
}

// ---------------------------------------------------------------------------------------------------------------- checks

AmdDisplayStatus AmdDisplayDwb::check_source(const AmdDwbSource& s, bool dcn3) const {
  const F width = dcn3 ? F::FcSourceSize_FcSourceWidth : F::CnvSourceSize_CnvSourceWidth;
  const F height = dcn3 ? F::FcSourceSize_FcSourceHeight : F::CnvSourceSize_CnvSourceHeight;
  if (s.width == 0 || s.height == 0 || !fits_field(map_, width, s.width) || !fits_field(map_, height, s.height)) [[unlikely]] {
    return S::BadArgument;
  }
  if (s.capture_rate > 3) [[unlikely]] return S::BadArgument;
  if (!s.crop) return S::Ok;
  const F x = dcn3 ? F::FcWindowStart_FcWindowStartX : F::CnvWindowStart_CnvWindowStartX;
  const F y = dcn3 ? F::FcWindowStart_FcWindowStartY : F::CnvWindowStart_CnvWindowStartY;
  const F w = dcn3 ? F::FcWindowSize_FcWindowWidth : F::CnvWindowSize_CnvWindowWidth;
  const F h = dcn3 ? F::FcWindowSize_FcWindowHeight : F::CnvWindowSize_CnvWindowHeight;
  if (s.crop_width == 0 || s.crop_height == 0 || !fits_field(map_, x, s.crop_x) || !fits_field(map_, y, s.crop_y) ||
      !fits_field(map_, w, s.crop_width) || !fits_field(map_, h, s.crop_height)) [[unlikely]] {
    return S::BadArgument;
  }
  // The window inside the source (subtractions, so the sums cannot wrap).
  if (s.crop_x >= s.width || s.crop_width > s.width - s.crop_x || s.crop_y >= s.height || s.crop_height > s.height - s.crop_y) [[unlikely]] {
    return S::BadArgument;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDwb::check(const AmdDwb2Config& c) const {
  if (shape_ != AmdDwbShape::Converter) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::WbEnable, kDwb) || !map_.has(R::CnvMode, kDwb) || !map_.has(R::WbsclMode, kDwb)) [[unlikely]] return S::MissingRegister;
  const S status = check_source(c.source, false);
  if (status != S::Ok) [[unlikely]] return status;
  if (c.stereo.enabled && ((c.stereo.type != 0 && c.stereo.type != 3) || c.stereo.eye < 1 || c.stereo.eye > 2)) [[unlikely]] {
    return S::BadArgument;
  }
  if (uint32_t(c.mode) > uint32_t(AmdDwbScalerMode::Yuv420)) [[unlikely]] return S::BadArgument;
  if (c.mode == AmdDwbScalerMode::Bypass444) return S::Ok;
  // The DCN 2.0 DWB does not scale: the destination is the (cropped) source.
  const uint32_t width = c.source.crop ? c.source.crop_width : c.source.width;
  const uint32_t height = c.source.crop ? c.source.crop_height : c.source.height;
  if (c.dest_width != width || c.dest_height != height) [[unlikely]] return S::BadArgument;
  if (!fits_field(map_, F::WbsclDestSize_WbsclDestWidth, c.dest_width) || !fits_field(map_, F::WbsclDestSize_WbsclDestHeight, c.dest_height)) [[unlikely]] {
    return S::BadArgument;
  }
  const uint8_t taps[] = {c.h_taps, c.v_taps, c.h_taps_c, c.v_taps_c};
  for (const uint8_t t : taps) {
    if (t < 2 || t > 4) [[unlikely]] return S::BadArgument;   // the document's 16-phase tables have 2 to 4 taps
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDwb::check(const AmdDwb3Config& c) const {
  if (shape_ != AmdDwbShape::FrameCapture) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::DwbEnableClkCtrl, kDwb) || !map_.has(R::FcModeCtrl, kDwb) || !map_.has(R::DwbOutCtrl, kDwb)) [[unlikely]] {
    return S::MissingRegister;
  }
  const S status = check_source(c.source, true);
  if (status != S::Ok) [[unlikely]] return status;
  if (c.stereo.enabled && (c.stereo.eye < 1 || c.stereo.eye > 2)) [[unlikely]] return S::BadArgument;
  if (uint32_t(c.format) > uint32_t(AmdDwbOutFormat::Rgba64) || uint32_t(c.denorm) > uint32_t(AmdDwbDenorm::Bypass)) [[unlikely]] {
    return S::BadArgument;
  }
  if (!fits_field(map_, F::DwbHdrMultCoef_DwbHdrMultCoef, c.hdr_multiplier) || !fits_field(map_, F::DwbOutCtrl_OutMax, c.out_max) ||
      !fits_field(map_, F::DwbOutCtrl_OutMin, c.out_min) || c.out_min > c.out_max) [[unlikely]] {
    return S::BadArgument;
  }
  if (c.output_gamma != nullptr &&
      (c.output_gamma->entries < 2 || c.output_gamma->entries > kAmdPwlMaxPoints + 1 ||
       !fits_field(map_, F::DwbOgamLutIndex_DwbOgamLutIndex, c.output_gamma->entries - 1u))) [[unlikely]] {
    return S::BadArgument;
  }
  return S::Ok;
}

// ---------------------------------------------------------------------------------------------------------------- DCN 2.x DWB

AmdDisplayStatus AmdDisplayDwb::program_converter(const AmdDwb2Config& c) {
  S status = amd_update(map_, R::CnvSourceSize, kDwb, {{F::CnvSourceSize_CnvSourceWidth, c.source.width},
                                                       {F::CnvSourceSize_CnvSourceHeight, c.source.height}});
  if (status == S::Ok && c.source.crop) {
    status = amd_update(map_, R::CnvWindowStart, kDwb, {{F::CnvWindowStart_CnvWindowStartX, c.source.crop_x},
                                                        {F::CnvWindowStart_CnvWindowStartY, c.source.crop_y}});
    if (status == S::Ok) {
      status = amd_update(map_, R::CnvWindowSize, kDwb, {{F::CnvWindowSize_CnvWindowWidth, c.source.crop_width},
                                                         {F::CnvWindowSize_CnvWindowHeight, c.source.crop_height}});
    }
  }
  if (status == S::Ok) {
    status = amd_update(map_, R::CnvMode, kDwb, {{F::CnvMode_CnvWindowCropEn, c.source.crop ? 1u : 0u},
                                                 {F::CnvMode_CnvFrameCaptureRate, c.source.capture_rate},
                                                 {F::CnvMode_CnvOutBpc, c.out_10bpc ? 1u : 0u}});
  }
  if (status != S::Ok) [[unlikely]] return status;
  // Stereo (Sequences 3.2 "Update"): the eye selection is 0 when stereo is off.
  if (c.stereo.enabled) {
    return amd_update(map_, R::CnvMode, kDwb, {{F::CnvMode_CnvStereoType, c.stereo.type}, {F::CnvMode_CnvEyeSelection, c.stereo.eye},
                                               {F::CnvMode_CnvStereoPolarity, c.stereo.polarity ? 1u : 0u}});
  }
  return amd_update_field(map_, F::CnvMode_CnvEyeSelection, kDwb, 0);
}

AmdDisplayStatus AmdDisplayDwb::load_filter(uint32_t filter_type, uint32_t taps, uint32_t ratio) {
  const AmdDisplayScalerTable* table = table_16p(taps, ratio);
  if (table == nullptr) [[unlikely]] return S::BadArgument;
  const uint32_t rows = kWbsclPhases / 2 + 1;
  const uint32_t pairs = (taps + 1) / 2;
  if (table->coefficients.size() < rows * taps) [[unlikely]] return S::BadArgument;
  for (uint32_t phase = 0; phase < rows; ++phase) {
    for (uint32_t pair = 0; pair < pairs; ++pair) {
      const uint32_t even = table->coefficients[phase * taps + 2 * pair];
      const uint32_t odd = 2 * pair + 1 < taps ? uint32_t(table->coefficients[phase * taps + 2 * pair + 1]) : 0u;
      // The select is written for every pair (the writeback scaler's index is not documented to advance by itself).
      S status = amd_update(map_, R::WbsclCoefRamSelect, kDwb, {{F::WbsclCoefRamSelect_WbsclCoefRamTapPairIdx, pair},
                                                                {F::WbsclCoefRamSelect_WbsclCoefRamPhase, phase},
                                                                {F::WbsclCoefRamSelect_WbsclCoefRamFilterType, filter_type}});
      if (status != S::Ok) [[unlikely]] return status;
      const AmdFieldValue data[] = {{F::WbsclCoefRamTapData_WbsclCoefRamEvenTapCoef, even},
                                    {F::WbsclCoefRamTapData_WbsclCoefRamEvenTapCoefEn, 1},
                                    {F::WbsclCoefRamTapData_WbsclCoefRamOddTapCoef, odd},
                                    {F::WbsclCoefRamTapData_WbsclCoefRamOddTapCoefEn, 1}};
      uint32_t word = 0;
      if (!map_.compose(R::WbsclCoefRamTapData, data, 4, &word) || !map_.write(R::WbsclCoefRamTapData, kDwb, word)) [[unlikely]] {
        return S::MissingRegister;
      }
    }
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDwb::program_scaler(const AmdDwb2Config& c) {
  S status = amd_update(map_, R::WbsclMode, kDwb, {{F::WbsclMode_WbsclMode, uint32_t(c.mode)},
                                                   {F::WbsclMode_WbsclOutBitDepth, c.out_10bpc ? 1u : 0u}});
  if (status != S::Ok || c.mode == AmdDwbScalerMode::Bypass444) return status;
  status = amd_update(map_, R::WbsclDestSize, kDwb, {{F::WbsclDestSize_WbsclDestWidth, c.dest_width},
                                                     {F::WbsclDestSize_WbsclDestHeight, c.dest_height}});
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclRoundOffset, kDwb, {{F::WbsclRoundOffset_WbsclRoundOffsetYRgb, kRoundOffsetYRgb},
                                                          {F::WbsclRoundOffset_WbsclRoundOffsetCbcr, kRoundOffsetCbcr}});
  }
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclClampYRgb, kDwb, {{F::WbsclClampYRgb_WbsclClampUpperYRgb, kClampUpper},
                                                        {F::WbsclClampYRgb_WbsclClampLowerYRgb, kClampLower}});
  }
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclClampCbcr, kDwb, {{F::WbsclClampCbcr_WbsclClampUpperCbcr, kClampUpper},
                                                        {F::WbsclClampCbcr_WbsclClampLowerCbcr, kClampLower}});
  }
  if (status == S::Ok) status = amd_update_field(map_, F::WbsclOutsidePixStrategy_WbsclOutsidePixStrategy, kDwb, c.outside_black ? 0u : 1u);
  if (status != S::Ok) [[unlikely]] return status;

  // Filters from the cropped or source size to the destination: ratio 1.0 (the DWB does not scale), chroma at twice the ratio.
  const uint32_t width = c.source.crop ? c.source.crop_width : c.source.width;
  const uint32_t height = c.source.crop ? c.source.crop_height : c.source.height;
  uint32_t h_ratio = 0, v_ratio = 0;
  if (!amd_display_scale_ratio(width, c.dest_width, &h_ratio) || !amd_display_scale_ratio(height, c.dest_height, &v_ratio)) [[unlikely]] {
    return S::BadArgument;
  }
  const Phase h_luma = initial_phase(h_ratio, c.h_taps, false), h_chroma = initial_phase(2 * h_ratio, c.h_taps_c, true);
  const Phase v_luma = initial_phase(v_ratio, c.v_taps, false), v_chroma = initial_phase(2 * v_ratio, c.v_taps_c, c.chroma_cosited);
  status = amd_update_field(map_, F::WbsclHorzFilterScaleRatio_WbsclHScaleRatio, kDwb, h_ratio << kRatioShift);
  if (status == S::Ok) status = amd_update_field(map_, F::WbsclVertFilterScaleRatio_WbsclVScaleRatio, kDwb, v_ratio << kRatioShift);
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclTapControl, kDwb, {{F::WbsclTapControl_WbsclHNumOfTapsYRgb, c.h_taps - 1u},
                                                         {F::WbsclTapControl_WbsclHNumOfTapsCbcr, c.h_taps_c - 1u},
                                                         {F::WbsclTapControl_WbsclVNumOfTapsYRgb, c.v_taps - 1u},
                                                         {F::WbsclTapControl_WbsclVNumOfTapsCbcr, c.v_taps_c - 1u}});
  }
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclHorzFilterInitYRgb, kDwb, {{F::WbsclHorzFilterInitYRgb_WbsclHInitIntYRgb, h_luma.integer},
                                                                 {F::WbsclHorzFilterInitYRgb_WbsclHInitFracYRgb, h_luma.frac}});
  }
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclHorzFilterInitCbcr, kDwb, {{F::WbsclHorzFilterInitCbcr_WbsclHInitIntCbcr, h_chroma.integer},
                                                                 {F::WbsclHorzFilterInitCbcr_WbsclHInitFracCbcr, h_chroma.frac}});
  }
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclVertFilterInitYRgb, kDwb, {{F::WbsclVertFilterInitYRgb_WbsclVInitIntYRgb, v_luma.integer},
                                                                 {F::WbsclVertFilterInitYRgb_WbsclVInitFracYRgb, v_luma.frac}});
  }
  if (status == S::Ok) {
    status = amd_update(map_, R::WbsclVertFilterInitCbcr, kDwb, {{F::WbsclVertFilterInitCbcr_WbsclVInitIntCbcr, v_chroma.integer},
                                                                 {F::WbsclVertFilterInitCbcr_WbsclVInitFracCbcr, v_chroma.frac}});
  }
  if (status == S::Ok) status = load_filter(kLumaHorizontal, c.h_taps, h_ratio);
  if (status == S::Ok) status = load_filter(kChromaHorizontal, c.h_taps_c, 2 * h_ratio);
  if (status == S::Ok) status = load_filter(kLumaVertical, c.v_taps, v_ratio);
  if (status == S::Ok) status = load_filter(kChromaVertical, c.v_taps_c, 2 * v_ratio);
  return status;
}

AmdDisplayStatus AmdDisplayDwb::enable(const AmdDwb2Config& config) {
  S status = check(config);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(map_, F::WbEnable_WbEnable, kDwb, 1);   // not double buffered; capture still off
  if (status == S::Ok) status = program_converter(config);
  if (status == S::Ok) status = program_scaler(config);
  if (status == S::Ok) status = amd_update_field(map_, F::CnvMode_CnvFrameCaptureEn, kDwb, 1);   // double buffered
  if (status == S::Ok) status = amd_update_field(map_, F::WbWarmUpModeCtl1_GmcWarmUpEnable, kDwb, 0);
  return status;
}

AmdDisplayStatus AmdDisplayDwb::update_dwb(const AmdDwb2Config& config) {
  S status = check(config);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t held = 0;
  if (!map_.read_field(F::CnvUpdate_CnvUpdateLock, kDwb, &held)) [[unlikely]] return S::MissingRegister;
  if (held == 0) {
    status = amd_update_field(map_, F::CnvUpdate_CnvUpdateLock, kDwb, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = program_converter(config);
  if (status == S::Ok) status = program_scaler(config);
  if (held == 0) {
    const S release = amd_update_field(map_, F::CnvUpdate_CnvUpdateLock, kDwb, 0);
    if (status == S::Ok) status = release;
  }
  return status;
}

// ---------------------------------------------------------------------------------------------------------------- DCN 3.0+ DWB

AmdDisplayStatus AmdDisplayDwb::program_frame_capture(const AmdDwb3Config& c) {
  S status = amd_update(map_, R::FcSourceSize, kDwb, {{F::FcSourceSize_FcSourceWidth, c.source.width},
                                                      {F::FcSourceSize_FcSourceHeight, c.source.height}});
  if (status == S::Ok && c.source.crop) {
    status = amd_update(map_, R::FcWindowStart, kDwb, {{F::FcWindowStart_FcWindowStartX, c.source.crop_x},
                                                       {F::FcWindowStart_FcWindowStartY, c.source.crop_y}});
    if (status == S::Ok) {
      status = amd_update(map_, R::FcWindowSize, kDwb, {{F::FcWindowSize_FcWindowWidth, c.source.crop_width},
                                                        {F::FcWindowSize_FcWindowHeight, c.source.crop_height}});
    }
  }
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update(map_, R::FcModeCtrl, kDwb, {{F::FcModeCtrl_FcWindowCropEn, c.source.crop ? 1u : 0u},
                                                {F::FcModeCtrl_FcFrameCaptureRate, c.source.capture_rate},
                                                {F::FcModeCtrl_FcEyeSelection, c.stereo.enabled ? uint32_t(c.stereo.eye) : 0u},
                                                {F::FcModeCtrl_FcStereoEyePolarity, c.stereo.enabled && c.stereo.polarity ? 1u : 0u}});
}

AmdDisplayStatus AmdDisplayDwb::program_colour(const AmdDwb3Config& c) {
  S status = amd_update_field(map_, F::DwbHdrMultCoef_DwbHdrMultCoef, kDwb, c.hdr_multiplier);
  if (status == S::Ok) {
    status = c.gamut_remap != nullptr ? color_.program_matrix(AmdDisplayMatrixBlock::DwbGamutRemap, kDwb, *c.gamut_remap)
                                      : color_.bypass_matrix(AmdDisplayMatrixBlock::DwbGamutRemap, kDwb);
  }
  if (status == S::Ok) status = c.output_gamma != nullptr ? program_output_gamma(*c.output_gamma) : bypass_output_gamma();
  if (status != S::Ok) [[unlikely]] return status;
  // Denormalisation: the depth and the clamp apply to the 32-bit formats only.
  if (c.format == AmdDwbOutFormat::Argb32 || c.format == AmdDwbOutFormat::Rgba32) {
    return amd_update(map_, R::DwbOutCtrl, kDwb, {{F::DwbOutCtrl_OutFormat, uint32_t(c.format)}, {F::DwbOutCtrl_OutDenorm, uint32_t(c.denorm)},
                                                  {F::DwbOutCtrl_OutMax, c.out_max}, {F::DwbOutCtrl_OutMin, c.out_min}});
  }
  return amd_update_field(map_, F::DwbOutCtrl_OutFormat, kDwb, uint32_t(c.format));
}

AmdDisplayStatus AmdDisplayDwb::enable(const AmdDwb3Config& config) {
  S status = check(config);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(map_, F::DwbEnableClkCtrl_DwbEnable, kDwb, 1);   // not double buffered
  if (status == S::Ok) status = program_frame_capture(config);
  if (status == S::Ok) status = program_colour(config);
  if (status == S::Ok) status = amd_update_field(map_, F::FcModeCtrl_FcFrameCaptureEn, kDwb, 1);   // double buffered
  if (status == S::Ok) status = amd_update_field(map_, F::FcFlowCtrl_FcFirstPixelDelayCount, kDwb, kFirstPixelDelay);
  return status;
}

AmdDisplayStatus AmdDisplayDwb::update_dwb(const AmdDwb3Config& config) {
  S status = check(config);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t held = 0;
  if (!map_.read_field(F::DwbUpdateCtrl_DwbUpdateLock, kDwb, &held)) [[unlikely]] return S::MissingRegister;
  if (held == 0) {
    status = amd_update_field(map_, F::DwbUpdateCtrl_DwbUpdateLock, kDwb, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = program_frame_capture(config);
  if (status == S::Ok) status = program_colour(config);
  if (held == 0) {
    const S release = amd_update_field(map_, F::DwbUpdateCtrl_DwbUpdateLock, kDwb, 0);
    if (status == S::Ok) status = release;
  }
  return status;
}

AmdDisplayStatus AmdDisplayDwb::write_ogam_fields(uint32_t dwords, R shape, const AmdFieldValue* fields, uint32_t count) {
  for (uint32_t i = 0; i < count; ++i) {
    if (!amd_fits(map_, fields[i].field, fields[i].value)) [[unlikely]] return map_.has_field(fields[i].field) ? S::BadArgument : S::MissingRegister;
  }
  uint32_t value = 0;
  if (!map_.compose(shape, fields, count, &value)) [[unlikely]] return S::MissingRegister;
  return map_.write_laid_out(R::DwbOgamStartCntl, kDwb, dwords, value) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayDwb::program_output_gamma(const AmdDisplayPwlProgram& program) {
  if (shape_ != AmdDwbShape::FrameCapture || !version_has(map_, R::DwbOgamControl)) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::DwbOgamStartCntl, kDwb) || !map_.has(R::DwbOgamLutControl, kDwb)) [[unlikely]] return S::MissingRegister;
  if (program.entries < 2 || program.entries > kAmdPwlMaxPoints + 1 ||
      !amd_fits(map_, F::DwbOgamLutIndex_DwbOgamLutIndex, program.entries - 1u)) [[unlikely]] {
    return S::BadArgument;
  }
  const driver::RegisterField data = map_.field(F::DwbOgamLutData_DwbOgamLutData);
  if (data.bits == 0) [[unlikely]] return S::MissingRegister;
  // Every value is checked before the first write, so a bad program leaves the LUT and its bank selection alone.
  const uint32_t passes = program.channels_equal ? 1u : 3u;
  for (uint32_t p = 0; p < passes; ++p) {
    for (uint32_t i = 0; i < program.entries; ++i) {
      if (data.bits < 32 && program.data[p][i] >= (1u << data.bits)) [[unlikely]] return S::BadArgument;
    }
  }
  // Next bank = B if the current mode is bypass or RAM A (mode 2 with select 0), else A (Sequences 4.7).
  uint32_t mode = 0, select = 0;
  if (!map_.read_field(F::DwbOgamControl_DwbOgamModeCurrent, kDwb, &mode) ||
      !map_.read_field(F::DwbOgamControl_DwbOgamSelectCurrent, kDwb, &select)) [[unlikely]] {
    return S::MissingRegister;
  }
  const uint32_t next = (mode == 0 || (mode == kRamMode && select == 0)) ? 1u : 0u;
  S status = amd_update(map_, R::DwbOgamLutControl, kDwb, {{F::DwbOgamLutControl_DwbOgamLutWriteColorMask, kAllChannels},
                                                           {F::DwbOgamLutControl_DwbOgamLutHostSel, next}});
  if (status == S::Ok) status = amd_update_field(map_, F::DwbOgamLutIndex_DwbOgamLutIndex, kDwb, 0);
  if (status != S::Ok) [[unlikely]] return status;

  const uint32_t bank = next * kAmdDwbOgamBank;
  for (uint32_t c = 0; c < 3 && status == S::Ok; ++c) {
    const uint32_t channel = 2 - c;   // the program holds red, green, blue; the registers run B, G, R
    const AmdFieldValue start[] = {{F::DwbOgamStartCntl_DwbOgamRamaExpRegionStartB, program.start_x[c]},
                                   {F::DwbOgamStartCntl_DwbOgamRamaExpRegionStartSegmentB, 0}};
    status = write_ogam_fields(bank + channel, R::DwbOgamStartCntl, start, 2);
    if (status == S::Ok) {
      const AmdFieldValue slope[] = {{F::DwbOgamStartSlopeCntl_DwbOgamRamaExpRegionStartSlopeB, program.start_slope[c]}};
      status = write_ogam_fields(bank + kAmdDwbOgamStartSlope + channel * kAmdDwbOgamStartStride, R::DwbOgamStartSlopeCntl, slope, 1);
    }
    if (status == S::Ok) {
      const AmdFieldValue end1[] = {{F::DwbOgamEndCntl1_DwbOgamRamaExpRegionEndBaseB, program.end_base[c]}};
      status = write_ogam_fields(bank + kAmdDwbOgamEnd1 + channel * kAmdDwbOgamEndStride, R::DwbOgamEndCntl1, end1, 1);
    }
    if (status == S::Ok) {
      const AmdFieldValue end2[] = {{F::DwbOgamEndCntl2_DwbOgamRamaExpRegionEndB, program.end_x[c]},
                                    {F::DwbOgamEndCntl2_DwbOgamRamaExpRegionEndSlopeB, program.end_slope[c]}};
      status = write_ogam_fields(bank + kAmdDwbOgamEnd2 + channel * kAmdDwbOgamEndStride, R::DwbOgamEndCntl2, end2, 2);
    }
  }
  for (uint32_t k = 0; k < kAmdColorRegionPairs && status == S::Ok; ++k) {
    const AmdFieldValue region[] = {{F::DwbOgamRegion_DwbOgamRamaExpRegion0LutOffset, program.region_offset[2 * k]},
                                    {F::DwbOgamRegion_DwbOgamRamaExpRegion0NumSegments, program.region_segments[2 * k]},
                                    {F::DwbOgamRegion_DwbOgamRamaExpRegion1LutOffset, program.region_offset[2 * k + 1]},
                                    {F::DwbOgamRegion_DwbOgamRamaExpRegion1NumSegments, program.region_segments[2 * k + 1]}};
    status = write_ogam_fields(bank + kAmdDwbOgamRegion + k, R::DwbOgamRegion, region, 4);
  }
  if (status != S::Ok) [[unlikely]] return status;

  // Data as the blend gamma (Sequences 4.2 step 4): one pass with mask 7 when the channels are equal, else red (4), green (2), blue (1)
  // each from index 0.
  for (uint32_t p = 0; p < passes; ++p) {
    if (!program.channels_equal) {
      status = amd_update_field(map_, F::DwbOgamLutIndex_DwbOgamLutIndex, kDwb, 0);
      if (status == S::Ok) status = amd_update_field(map_, F::DwbOgamLutControl_DwbOgamLutWriteColorMask, kDwb, 4u >> p);
      if (status != S::Ok) [[unlikely]] return status;
    }
    for (uint32_t i = 0; i < program.entries; ++i) {
      if (!map_.write(R::DwbOgamLutData, kDwb, data.place(program.data[p][i]))) [[unlikely]] return S::MissingRegister;
    }
  }
  return amd_update(map_, R::DwbOgamControl, kDwb, {{F::DwbOgamControl_DwbOgamMode, kRamMode}, {F::DwbOgamControl_DwbOgamSelect, next}});
}

AmdDisplayStatus AmdDisplayDwb::bypass_output_gamma() {
  if (shape_ != AmdDwbShape::FrameCapture || !version_has(map_, R::DwbOgamControl)) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, F::DwbOgamControl_DwbOgamMode, kDwb, 0);
}

// ---------------------------------------------------------------------------------------------------------------- both shapes

AmdDisplayStatus AmdDisplayDwb::disable() {
  if (shape_ == AmdDwbShape::Converter) {
    S status = amd_update_field(map_, F::CnvMode_CnvFrameCaptureEn, kDwb, 0);
    if (status == S::Ok) status = amd_update_field(map_, F::WbEnable_WbEnable, kDwb, 0);
    if (status == S::Ok) status = amd_update_field(map_, F::WbSoftReset_WbSoftReset, kDwb, 1);
    if (status == S::Ok) status = amd_update_field(map_, F::WbSoftReset_WbSoftReset, kDwb, 0);
    return status;
  }
  if (shape_ == AmdDwbShape::FrameCapture) {
    const S status = amd_update_field(map_, F::FcModeCtrl_FcFrameCaptureEn, kDwb, 0);
    if (status != S::Ok) [[unlikely]] return status;
    return amd_update_field(map_, F::DwbEnableClkCtrl_DwbEnable, kDwb, 0);
  }
  return S::NotSupported;
}

AmdDisplayStatus AmdDisplayDwb::set_new_content(bool new_content) {
  if (shape_ == AmdDwbShape::None) [[unlikely]] return S::NotSupported;
  const F field = shape_ == AmdDwbShape::Converter ? F::CnvMode_CnvNewContent : F::FcModeCtrl_FcNewContent;
  return amd_update_field(map_, field, kDwb, new_content ? 1u : 0u);
}

AmdDisplayStatus AmdDisplayDwb::enabled(bool* enabled) {
  if (shape_ == AmdDwbShape::None) [[unlikely]] return S::NotSupported;
  const bool dcn2 = shape_ == AmdDwbShape::Converter;
  uint32_t on = 0, capture = 0;
  if (!map_.read_field(dcn2 ? F::WbEnable_WbEnable : F::DwbEnableClkCtrl_DwbEnable, kDwb, &on) ||
      !map_.read_field(dcn2 ? F::CnvMode_CnvFrameCaptureEn : F::FcModeCtrl_FcFrameCaptureEn, kDwb, &capture)) [[unlikely]] {
    return S::MissingRegister;
  }
  *enabled = (on != 0) & (capture != 0);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDwb::set_source_otg(uint32_t otg) {
  if (shape_ != AmdDwbShape::Converter) [[unlikely]] return S::NotSupported;
  if (!amd_fits(map_, F::OptcDwbSourceSelect_OptcDwb0SourceSelect, otg)) [[unlikely]] {
    return map_.has_field(F::OptcDwbSourceSelect_OptcDwb0SourceSelect) ? S::BadArgument : S::MissingRegister;
  }
  return amd_update_field(map_, F::OptcDwbSourceSelect_OptcDwb0SourceSelect, 0, otg);
}

AmdDisplayStatus AmdDisplayDwb::set_mpc_mux(uint32_t mpcc) {
  if (shape_ != AmdDwbShape::FrameCapture) [[unlikely]] return S::NotSupported;
  if (!map_.has_field(F::MpcDwbMux_MpcDwbNMux)) [[unlikely]] return S::MissingRegister;
  if (mpcc > kMpcDisconnect) [[unlikely]] return S::BadArgument;
  return amd_update_field(map_, F::MpcDwbMux_MpcDwbNMux, kDwb, mpcc);
}

// ---------------------------------------------------------------------------------------------------------------- MCIF_WB

AmdDisplayStatus AmdDisplayDwb::program_buffers(const AmdMcifWbBuffers& b) {
  if (shape_ == AmdDwbShape::None) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::McifWbBufmgrSwControl, kDwb) || !map_.has(R::McifWbBufAddrY, 1)) [[unlikely]] return S::MissingRegister;
  // Validate everything first: pitches in 256-byte units within their fields, sizes, addresses.
  const uint32_t luma_units = b.luma_pitch >> 8, chroma_units = b.chroma_pitch >> 8;
  if ((b.luma_pitch & 0xFF) != 0 || (b.chroma_pitch & 0xFF) != 0 || b.dest_height == 0) [[unlikely]] return S::BadArgument;
  if (!amd_fits(map_, F::McifWbBufPitch_McifWbBufLumaPitch, luma_units) ||
      !amd_fits(map_, F::McifWbBufPitch_McifWbBufChromaPitch, chroma_units) ||
      !amd_fits(map_, F::McifWbBufmgrSwControl_McifWbBufmgrSwLock, b.sw_lock_mask)) [[unlikely]] {
    return S::BadArgument;
  }
  const uint64_t luma_size = uint64_t(luma_units) * b.dest_height, chroma_size = uint64_t(chroma_units) * b.dest_height;
  if (luma_size > 0xFFFFFFFFull || chroma_size > 0xFFFFFFFFull || !amd_fits(map_, F::McifWbBufLumaSize_McifWbBufLumaSize, uint32_t(luma_size)) ||
      !amd_fits(map_, F::McifWbBufChromaSize_McifWbBufChromaSize, uint32_t(chroma_size))) [[unlikely]] {
    return S::BadArgument;
  }
  uint32_t low[2][kBuffers] = {}, high[2][kBuffers] = {};
  for (uint32_t i = 0; i < kBuffers; ++i) {
    if (!split_address(b.luma[i], &low[0][i], &high[0][i]) || !split_address(b.chroma[i], &low[1][i], &high[1][i])) [[unlikely]] {
      return S::BadArgument;
    }
  }
  const bool dcn2 = shape_ == AmdDwbShape::Converter;
  if (dcn2 && !amd_fits(map_, F::McifWbWarmUpCntl_McifWbPitchSizeWarmup, b.warmup_pitch)) [[unlikely]] return S::BadArgument;

  // 1. The software lock mask.
  S status = amd_update_field(map_, F::McifWbBufmgrSwControl_McifWbBufmgrSwLock, kDwb, b.sw_lock_mask);
  if (status != S::Ok) [[unlikely]] return status;
  // 2. The four buffers (instances 1..4); DCN 2.x also the right-eye offsets.
  for (uint32_t i = 0; i < kBuffers; ++i) {
    const uint32_t n = i + 1;
    if (!map_.write(R::McifWbBufAddrY, n, low[0][i]) || !map_.write(R::McifWbBufAddrYHigh, n, high[0][i]) ||
        !map_.write(R::McifWbBufAddrC, n, low[1][i]) || !map_.write(R::McifWbBufAddrCHigh, n, high[1][i])) [[unlikely]] {
      return S::MissingRegister;
    }
    if (dcn2 && (!map_.write(R::McifWbBufAddrYOffset, n, 0) || !map_.write(R::McifWbBufAddrCOffset, n, 0))) [[unlikely]] {
      return S::MissingRegister;
    }
  }
  // 3. Sizes in 256-byte units.
  status = amd_update_field(map_, F::McifWbBufLumaSize_McifWbBufLumaSize, kDwb, uint32_t(luma_size));
  if (status == S::Ok) status = amd_update_field(map_, F::McifWbBufChromaSize_McifWbBufChromaSize, kDwb, uint32_t(chroma_size));
  // 4. The address fence; 5. the pitches; 6. (DCN 2.x) the warm-up pitch.
  if (status == S::Ok) status = amd_update_field(map_, F::McifWbBufmgrSwControl_McifWbBufAddrFenceEn, kDwb, 1);
  if (status == S::Ok) {
    status = amd_update(map_, R::McifWbBufPitch, kDwb, {{F::McifWbBufPitch_McifWbBufLumaPitch, luma_units},
                                                        {F::McifWbBufPitch_McifWbBufChromaPitch, chroma_units}});
  }
  if (status == S::Ok && dcn2) status = amd_update_field(map_, F::McifWbWarmUpCntl_McifWbPitchSizeWarmup, kDwb, b.warmup_pitch);
  return status;
}

AmdDisplayStatus AmdDisplayDwb::program_arbitration(const AmdMcifWbArbitration& a) {
  if (shape_ == AmdDwbShape::None) [[unlikely]] return S::NotSupported;
  if (!map_.has(R::McifWbArbitrationControl, kDwb) || !map_.has(R::McifWbWatermark, kDwb) ||
      !map_.has(R::McifWbNbPstateLatencyWatermark, kDwb)) [[unlikely]] {
    return S::MissingRegister;
  }
  uint32_t time_per_pixel = 0;
  S status = amd_dwb_time_per_pixel(shape_, a.pixel_clock_khz, &time_per_pixel);
  if (status != S::Ok || !amd_fits(map_, F::McifWbArbitrationControl_McifWbTimePerPixel, time_per_pixel)) [[unlikely]] return S::BadArgument;
  const bool dcn401 = group_ == G::Dcn401;
  uint32_t max_scaled = a.max_scaled_time_ns;
  if (!dcn401) {
    status = amd_dwb_max_scaled_time_to_urgent(shape_, time_per_pixel, a.packing, a.urgent_ns[0], &max_scaled);
    if (status != S::Ok) [[unlikely]] return status;
  }
  max_scaled = clamp_to(map_, F::McifWbMultiLevelQosCtrl_MaxScaledTimeToUrgent, max_scaled);
  // DCN 3.0+ (not 4.0.1): the DRAM speed-change duration = end position (us) x reference clock (MHz) = ns x kHz / 10^6.
  const bool vbi = shape_ == AmdDwbShape::FrameCapture && !dcn401 && map_.has(R::McifWbDramSpeedChangeDurationVbi, kDwb);
  uint64_t duration = 0;
  if (vbi) {
    duration = uint64_t(a.dram_change_end_ns) * a.reference_clock_khz / 1'000'000ull;
    if (!amd_fits(map_, F::McifWbDramSpeedChangeDurationVbi_McifWbDramSpeedChangeDurationVbi, uint32_t(duration)) ||
        duration > 0xFFFFFFFFull) [[unlikely]] {
      return S::BadArgument;
    }
  }
  const bool mask_in_watermark = map_.has_field(F::McifWbWatermark_McifWbCliWatermarkMask);
  const bool mask_in_pstate = map_.has_field(F::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkMask);
  if (dcn401 && !(mask_in_watermark & mask_in_pstate & map_.has_field(F::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkType))) [[unlikely]] {
    return S::MissingRegister;
  }

  // 1. Time per pixel.
  status = amd_update_field(map_, F::McifWbArbitrationControl_McifWbTimePerPixel, kDwb, time_per_pixel);
  // 2. Urgent watermarks A..D (DCN 4.0.1: set A's value in all four).
  for (uint32_t k = 0; k < 4 && status == S::Ok; ++k) {
    const uint32_t value = clamp_to(map_, F::McifWbWatermark_McifWbCliWatermark, dcn401 ? a.urgent_ns[0] : a.urgent_ns[k]);
    if (mask_in_watermark) {
      status = amd_update(map_, R::McifWbWatermark, kDwb, {{F::McifWbWatermark_McifWbCliWatermarkMask, k},
                                                           {F::McifWbWatermark_McifWbCliWatermark, value}});
    } else {
      status = amd_update_field(map_, F::McifWbSclkChange_McifWbCliWatermarkMask, kDwb, k);
      if (status == S::Ok) status = amd_update_field(map_, F::McifWbWatermark_McifWbCliWatermark, kDwb, value);
    }
  }
  // 3. P-state watermarks A..D (DCN 4.0.1: type 0 = UCLK, then the type 1 = FCLK sets: temperature read for 0 and 1, FCLK change for 2
  // and 3).
  for (uint32_t k = 0; k < 4 && status == S::Ok; ++k) {
    const uint32_t value = clamp_to(map_, F::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark,
                                    dcn401 ? a.dram_change_ns[0] : a.dram_change_ns[k]);
    if (dcn401) {
      status = amd_update(map_, R::McifWbNbPstateLatencyWatermark, kDwb,
                          {{F::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkMask, k},
                           {F::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkType, 0},
                           {F::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark, value}});
    } else if (mask_in_pstate) {
      status = amd_update(map_, R::McifWbNbPstateLatencyWatermark, kDwb,
                          {{F::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkMask, k},
                           {F::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark, value}});
    } else {
      status = amd_update_field(map_, F::McifWbNbPstateControl_NbPstateChangeWatermarkMask, kDwb, k);
      if (status == S::Ok) status = amd_update_field(map_, F::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark, kDwb, value);
    }
  }
  for (uint32_t k = 0; dcn401 && k < 4 && status == S::Ok; ++k) {
    const uint32_t value = clamp_to(map_, F::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark,
                                    k < 2 ? a.temp_read_ns : a.fclk_change_ns);
    status = amd_update(map_, R::McifWbNbPstateLatencyWatermark, kDwb,
                        {{F::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkMask, k},
                         {F::McifWbNbPstateLatencyWatermark_NbPstateChangeWatermarkType, 1},
                         {F::McifWbNbPstateLatencyWatermark_NbPstateChangeRefreshWatermark, value}});
  }
  // 4. (DCN 3.0+) the DRAM speed-change duration.
  if (status == S::Ok && vbi) {
    status = amd_update_field(map_, F::McifWbDramSpeedChangeDurationVbi_McifWbDramSpeedChangeDurationVbi, kDwb, uint32_t(duration));
  }
  // 5. Time to urgent; 6. slices of 32 lines; 7. the arbitration slice.
  if (status == S::Ok) status = amd_update_field(map_, F::McifWbMultiLevelQosCtrl_MaxScaledTimeToUrgent, kDwb, max_scaled);
  if (status == S::Ok) status = amd_update_field(map_, F::McifWbBufmgrVceControl_McifWbBufmgrSliceSize, kDwb, kSliceLines);
  if (status == S::Ok) status = amd_update_field(map_, F::McifWbArbitrationControl_McifWbClientArbitrationSlice, kDwb, kArbitrationSlice);
  return status;
}

AmdDisplayStatus AmdDisplayDwb::enable_mcif(bool enable) {
  if (shape_ == AmdDwbShape::None) [[unlikely]] return S::NotSupported;
  return amd_update_field(map_, F::McifWbBufmgrSwControl_McifWbBufmgrEnable, kDwb, enable ? 1u : 0u);
}

AmdDisplayStatus AmdDisplayDwb::set_interrupts(bool done, bool slice, bool overrun) {
  if (shape_ == AmdDwbShape::None) [[unlikely]] return S::NotSupported;
  return amd_update(map_, R::McifWbBufmgrSwControl, kDwb, {{F::McifWbBufmgrSwControl_McifWbBufmgrSwIntEn, done ? 1u : 0u},
                                                           {F::McifWbBufmgrSwControl_McifWbBufmgrSwSliceIntEn, slice ? 1u : 0u},
                                                           {F::McifWbBufmgrSwControl_McifWbBufmgrSwOverrunIntEn, overrun ? 1u : 0u}});
}

AmdDisplayStatus AmdDisplayDwb::warm_region(uint64_t start, uint64_t size, uint64_t increment) {
  const uint64_t base = start >> 5, region = size >> 5, step = increment >> 5;
  if (!amd_fits(map_, F::MmhubbubWarmupBaseAddrHigh_MmhubbubWarmupBaseAddrHigh, uint32_t(base >> 32)) || (base >> 32) > 0xFFFFFFFFull ||
      region > 0xFFFFFFFFull || !amd_fits(map_, F::MmhubbubWarmupAddrRegion_MmhubbubWarmupAddrRegion, uint32_t(region)) ||
      step > 0xFFFFFFFFull || !amd_fits(map_, F::MmhubbubWarmupControlStatus_MmhubbubWarmupIncAddr, uint32_t(step))) [[unlikely]] {
    return S::BadArgument;
  }
  // 1. Base address >> 5; 2. region size >> 5; 3. enable with the interrupt and the increment.
  if (!map_.write(R::MmhubbubWarmupBaseAddrHigh, kDwb, uint32_t(base >> 32)) || !map_.write(R::MmhubbubWarmupBaseAddrLow, kDwb, uint32_t(base)) ||
      !map_.write(R::MmhubbubWarmupAddrRegion, kDwb, uint32_t(region))) [[unlikely]] {
    return S::MissingRegister;
  }
  S status = amd_update(map_, R::MmhubbubWarmupControlStatus, kDwb, {{F::MmhubbubWarmupControlStatus_MmhubbubWarmupEn, 1},
                                                                     {F::MmhubbubWarmupControlStatus_MmhubbubWarmupSwIntEn, 1},
                                                                     {F::MmhubbubWarmupControlStatus_MmhubbubWarmupIncAddr, uint32_t(step)}});
  if (status != S::Ok) [[unlikely]] return status;
  // 4. Wait for the interrupt status, acknowledge it, turn the warm-up off (also after a timeout, so the engine does not keep running).
  const S wait = amd_poll(map_, F::MmhubbubWarmupControlStatus_MmhubbubWarmupSwIntStatus, kDwb, 1, time_, kWarmupTimeoutUs, kWarmupPollUs);
  if (wait == S::Ok) status = amd_update_field(map_, F::MmhubbubWarmupControlStatus_MmhubbubWarmupSwIntAck, kDwb, 1);
  const S off = amd_update_field(map_, F::MmhubbubWarmupControlStatus_MmhubbubWarmupEn, kDwb, 0);
  if (wait != S::Ok) [[unlikely]] return wait;
  return status != S::Ok ? status : off;
}

AmdDisplayStatus AmdDisplayDwb::warm_up(const AmdDwbWarmUp& w, const AmdMcifWbBuffers& buffers) {
  if (shape_ != AmdDwbShape::FrameCapture) [[unlikely]] return S::NotSupported;
  // Skipped during an EFC transition or DRC, and for buffers in VMID 0 (warm-up is for buffers in a GPU virtual address space).
  if (w.efc_or_drc || w.vmid == 0) return S::Ok;
  if (!map_.has(R::MmhubbubWarmupControlStatus, kDwb)) [[unlikely]] return S::MissingRegister;
  if (!w.per_buffer) {
    const uint64_t increment = w.region_increment != 0 ? w.region_increment : w.vm_page_size;
    if (w.region_size == 0 || increment == 0) [[unlikely]] return S::BadArgument;
    return warm_region(w.region_start, w.region_size, increment);
  }
  if (w.vm_page_size == 0 || buffers.luma_pitch == 0 || buffers.dest_height == 0) [[unlikely]] return S::BadArgument;
  const uint64_t size = uint64_t(buffers.luma_pitch) * buffers.dest_height;
  for (const uint64_t start : buffers.luma) {
    const S status = warm_region(start, size, w.vm_page_size);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

// ---------------------------------------------------------------------------------------------------------------- sequences

AmdDisplayStatus AmdDisplayDwb::start(const AmdWritebackSetup& s) {
  if (shape_ == AmdDwbShape::Converter) {
    if (s.dcn2 == nullptr) [[unlikely]] return S::BadArgument;
    S status = check(*s.dcn2);
    if (status == S::Ok) status = set_source_otg(s.otg);
    if (status == S::Ok) status = program_buffers(s.buffers);
    if (status == S::Ok) status = program_arbitration(s.arbitration);
    if (status == S::Ok) status = enable_mcif(true);
    if (status == S::Ok) status = enable(*s.dcn2);
    return status;
  }
  if (shape_ == AmdDwbShape::FrameCapture) {
    if (s.dcn3 == nullptr) [[unlikely]] return S::BadArgument;
    S status = check(*s.dcn3);
    if (status == S::Ok) status = warm_up(s.warm_up, s.buffers);
    if (status == S::Ok) status = set_mpc_mux(s.mpcc);
    if (status == S::Ok) status = program_buffers(s.buffers);
    if (status == S::Ok) status = program_arbitration(s.arbitration);
    if (status == S::Ok) status = enable_mcif(true);
    if (status == S::Ok) status = enable(*s.dcn3);
    return status;
  }
  return S::NotSupported;
}

AmdDisplayStatus AmdDisplayDwb::update(const AmdWritebackSetup& s) {
  if (shape_ == AmdDwbShape::Converter) {
    if (s.dcn2 == nullptr) [[unlikely]] return S::BadArgument;
    S status = check(*s.dcn2);
    if (status == S::Ok) status = program_buffers(s.buffers);
    if (status == S::Ok) status = program_arbitration(s.arbitration);
    if (status == S::Ok) status = update_dwb(*s.dcn2);
    return status;
  }
  if (shape_ == AmdDwbShape::FrameCapture) {
    if (s.dcn3 == nullptr) [[unlikely]] return S::BadArgument;
    S status = check(*s.dcn3);
    if (status == S::Ok) status = set_mpc_mux(s.mpcc);
    if (status == S::Ok) status = program_buffers(s.buffers);
    if (status == S::Ok) status = program_arbitration(s.arbitration);
    if (status == S::Ok) status = update_dwb(*s.dcn3);
    return status;
  }
  return S::NotSupported;
}

AmdDisplayStatus AmdDisplayDwb::stop() {
  S status = disable();
  if (status == S::Ok) status = enable_mcif(false);
  if (status == S::Ok && shape_ == AmdDwbShape::FrameCapture) status = set_mpc_mux(kMpcDisconnect);
  return status;
}

}  // namespace hardware::amd_display
