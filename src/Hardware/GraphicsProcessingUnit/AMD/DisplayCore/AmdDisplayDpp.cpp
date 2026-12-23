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
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDpp.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

constexpr uint32_t kRatioShift = 5;            // the registers hold 3.24: ratio (3.19) << 5
constexpr uint32_t kFractionBits = 19;
constexpr uint32_t kDcnPhases = 64;
constexpr uint32_t kMaxTaps = 8;
constexpr uint64_t kMemPwrPollUs = 1, kMemPwrTimeoutUs = 5;
constexpr uint32_t kMemPwrDown = 3;
constexpr uint32_t kFilterLumaV = 0, kFilterLumaH = 1, kFilterChromaV = 2, kFilterChromaH = 3;
constexpr uint32_t kLbMaxPartitions = 63, kLbMaxPartitionsDcn32 = 31;
constexpr uint32_t kLbPartitionCap = 64;
constexpr uint32_t kLbWordBits = 72;
constexpr uint32_t kAlphaPixelsPerWord = 6;

// 11.3 line-buffer memory per config (72-bit words): {luma, chroma, alpha}; config 3 is for 4:2:0 only.
struct LbMemory {
  uint32_t luma, chroma, alpha;
};
constexpr LbMemory kLbMemory[4] = {
    {816 + 1088 + 848, 816 + 1088 + 848, 984 + 1312 + 456},   // config 0
    {816, 816, 984},                                         // config 1
    {1088, 1088, 1312},                                      // config 2
    {816 + 1088 + 848 * 3, 816 + 1088, 984 + 1312 + 456},     // config 3
};

[[nodiscard]] bool lb_depth_code(uint32_t bpc, uint32_t* code) {
  // PIXEL_DEPTH 0 = 30 bpp, 1 = 24, 2 = 18, 3 = 36.
  *code = bpc == 8 ? 1u : bpc == 6 ? 2u : bpc == 12 ? 3u : 0u;
  return bpc == 10 || bpc == 8 || bpc == 6 || bpc == 12;
}

[[nodiscard]] uint32_t ceil_div(uint64_t a, uint64_t b) { return uint32_t((a + b - 1) / b); }

[[nodiscard]] bool lb_fits(uint32_t taps, uint32_t partitions, uint32_t ratio) {
  // vtaps <= partitions (ratio <= 2), else vtaps <= partitions - ceil(ratio) + 2.
  if (ratio <= 2 * kAmdScalerOne) return taps <= partitions;
  const int64_t room = int64_t(partitions) - int64_t(ceil_div(ratio, kAmdScalerOne)) + 2;
  return int64_t(taps) <= room;
}

[[nodiscard]] bool two_plane(AmdDisplayScalerMode mode) {
  return mode == AmdDisplayScalerMode::YCbCr420 || mode == AmdDisplayScalerMode::YCbCr420LumaBypass ||
         mode == AmdDisplayScalerMode::YCbCr420ChromaBypass;
}

}  // namespace

bool amd_display_scale_ratio(uint32_t source, uint32_t destination, uint32_t* ratio) {
  if (source == 0 || destination == 0) [[unlikely]] return false;
  const uint64_t r = (uint64_t(source) << kFractionBits) / destination;
  if (r >= (8ull << kFractionBits)) [[unlikely]] return false;
  *ratio = uint32_t(r);
  return true;
}

AmdScalerRatioClass amd_display_ratio_class(uint32_t ratio) {
  const uint64_t r3 = uint64_t(ratio) * 3;
  if (ratio < kAmdScalerOne) return AmdScalerRatioClass::Upscale;
  if (r3 < 4ull * kAmdScalerOne) return AmdScalerRatioClass::R116;
  if (r3 < 5ull * kAmdScalerOne) return AmdScalerRatioClass::R149;
  return AmdScalerRatioClass::R183;
}

const AmdDisplayScalerTable* amd_display_scaler_table(uint32_t taps, uint32_t ratio) {
  const uint8_t cls = uint8_t(amd_display_ratio_class(ratio));
  for (const AmdDisplayScalerTable& t : kAmdDisplayScalerTables) {
    if (t.phases == kDcnPhases && t.taps == taps && (t.any_ratio || t.ratio_class == cls)) return &t;
  }
  return nullptr;
}

AmdDisplayScalerInit amd_display_scaler_init(uint32_t ratio, uint32_t taps, uint32_t offset) {
  const uint64_t init = (uint64_t(ratio) + (uint64_t(taps) << kFractionBits) + kAmdScalerOne) / 2 + offset;
  return {uint32_t(init & (kAmdScalerOne - 1)) << kRatioShift, uint32_t(init >> kFractionBits)};
}

AmdDisplayStatus amd_display_lb_memory_config(AmdDisplayVersion version, const AmdDisplayLineBuffer& lb, uint32_t* config) {
  const AmdDcnGroup group = amd_dcn_group(version);
  if (!(group == G::Dcn1 || group == G::Dcn2 || group == G::Dcn30)) [[unlikely]] return S::NotSupported;
  uint32_t code = 0;
  if (!lb_depth_code(lb.lb_bpc, &code)) [[unlikely]] return S::BadArgument;
  if (lb.v_taps == 0 || lb.v_taps > kMaxTaps || lb.v_taps_c == 0 || lb.v_taps_c > kMaxTaps) [[unlikely]] return S::BadArgument;
  uint32_t line = lb.viewport_width < lb.destination_width ? lb.viewport_width : lb.destination_width;
  line = line == 0 ? 1 : line;
  const uint32_t words = ceil_div(uint64_t(line) * lb.lb_bpc, kLbWordBits);
  const uint32_t alpha_words = ceil_div(line, kAlphaPixelsPerWord);
  const uint32_t order[4] = {1, 2, 3, 0};
  for (const uint32_t c : order) {
    if (c == 3 && !lb.yuv420) continue;
    const LbMemory& m = kLbMemory[c];
    uint32_t luma = m.luma / words, chroma = m.chroma / words;
    const uint32_t alpha = m.alpha / alpha_words;
    if (lb.alpha) luma = luma < alpha ? luma : alpha;
    luma = luma < kLbPartitionCap ? luma : kLbPartitionCap;
    chroma = chroma < kLbPartitionCap ? chroma : kLbPartitionCap;
    if (c == 0 || (lb_fits(lb.v_taps, luma, lb.v_ratio) && lb_fits(lb.v_taps_c, chroma, lb.v_ratio_c))) {
      *config = c;
      return S::Ok;
    }
  }
  *config = 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDpp::set_clock(uint32_t dpp, bool on, bool half_rate) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (half_rate && group_ != G::Dcn1) [[unlikely]] return S::NotSupported;
  if (group_ == G::Dcn1) {
    return amd_update(registers_, R::DppControl, dpp,
                      {{Fd::DppControl_DppClockEnable, on ? 1u : 0u}, {Fd::DppControl_DppclkRateControl, half_rate ? 1u : 0u}});
  }
  return amd_update_field(registers_, Fd::DppControl_DppClockEnable, dpp, on ? 1 : 0);
}

AmdDisplayStatus AmdDisplayDpp::set_format(uint32_t dpp, AmdDisplaySurfaceFormat format, bool zero_fill_expansion, bool alpha) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const AmdDisplayFormatInfo info = amd_display_format_info(format);
  if (info.bytes_per_pixel == 0) [[unlikely]] return S::BadArgument;
  const bool has_alpha_plane = registers_.has_field(Fd::CnvcSurfacePixelFormat_CnvcAlphaPlaneEnable);
  if (info.alpha_plane && !has_alpha_plane) [[unlikely]] return S::NotSupported;
  S status = amd_update_field(registers_, Fd::CnvcSurfacePixelFormat_CnvcSurfacePixelFormat, dpp, info.code);
  if (status != S::Ok) [[unlikely]] return status;
  if (has_alpha_plane) {
    status = amd_update_field(registers_, Fd::CnvcSurfacePixelFormat_CnvcAlphaPlaneEnable, dpp, info.alpha_plane ? 1 : 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = amd_update(registers_, R::CnvcFormatControl, dpp,
                      {{Fd::CnvcFormatControl_CnvcBypass, 0},
                       {Fd::CnvcFormatControl_FormatExpansionMode, zero_fill_expansion ? 1u : 0u},
                       {Fd::CnvcFormatControl_AlphaEn, alpha ? 1u : 0u}});
  if (status != S::Ok) [[unlikely]] return status;
  // OUTPUT_FP exists on DCN 1.x only (the companions of DCN 2 and later have no such field).
  if (!registers_.has_field(Fd::CnvcFormatControl_OutputFp)) return S::Ok;
  return amd_update_field(registers_, Fd::CnvcFormatControl_OutputFp, dpp, info.floating ? 1 : 0);
}

AmdDisplayStatus AmdDisplayDpp::power_memories(uint32_t dpp, bool on) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  S status = amd_update_field(registers_, Fd::DsclMemPwrCtrl_LutMemPwrForce, dpp, on ? 0 : kMemPwrDown);
  if (status != S::Ok || !on) return status;
  return amd_poll(registers_, Fd::DsclMemPwrStatus_LutMemPwrState, dpp, 0, time_, kMemPwrTimeoutUs, kMemPwrPollUs);
}

AmdDisplayStatus AmdDisplayDpp::load_coefficients(uint32_t dpp, uint32_t filter_type, const AmdDisplayScalerTable& table) {
  if (!amd_fits(registers_, Fd::SclCoefRamTapSelect_SclCoefRamFilterType, filter_type)) [[unlikely]] return S::BadArgument;
  const uint32_t rows = table.phases / 2u + 1u;
  if (table.taps == 0 || table.coefficients.size() != uint64_t(rows) * table.taps) [[unlikely]] return S::BadArgument;
  const AmdFieldValue select[3] = {{Fd::SclCoefRamTapSelect_SclCoefRamTapPairIdx, 0},
                                   {Fd::SclCoefRamTapSelect_SclCoefRamPhase, 0},
                                   {Fd::SclCoefRamTapSelect_SclCoefRamFilterType, filter_type}};
  uint32_t value = 0;
  if (!registers_.compose(R::SclCoefRamTapSelect, select, 3, &value) || !registers_.write(R::SclCoefRamTapSelect, dpp, value)) [[unlikely]] {
    return S::MissingRegister;
  }
  const uint32_t pairs = (table.taps + 1u) / 2u;
  for (uint32_t row = 0; row < rows; ++row) {
    const ArrayView<const uint16_t> phase = table.coefficients.subview(uint64_t(row) * table.taps, table.taps);
    for (uint32_t pair = 0; pair < pairs; ++pair) {
      const uint32_t even = phase[pair * 2u];
      const uint32_t odd_index = pair * 2u + 1u;
      const uint32_t odd = odd_index < table.taps ? phase[odd_index] : 0u;   // odd tap 0 when the tap count is odd
      const AmdFieldValue data[4] = {{Fd::SclCoefRamTapData_SclCoefRamEvenTapCoef, even},
                                     {Fd::SclCoefRamTapData_SclCoefRamEvenTapCoefEn, 1},
                                     {Fd::SclCoefRamTapData_SclCoefRamOddTapCoef, odd},
                                     {Fd::SclCoefRamTapData_SclCoefRamOddTapCoefEn, 1}};
      if (!registers_.compose(R::SclCoefRamTapData, data, 4, &value) || !registers_.write(R::SclCoefRamTapData, dpp, value)) [[unlikely]] {
        return S::MissingRegister;
      }
    }
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDpp::program_direction(uint32_t dpp, AmdDisplayField ratio, AmdDisplayField frac, AmdDisplayField integer,
                                                  AmdDisplayField frac_bot, AmdDisplayField integer_bot, const AmdDisplayScalerDirection& d,
                                                  bool interlaced) {
  const uint32_t ratio_value = d.ratio << kRatioShift;
  if ((d.ratio >> (32 - kRatioShift)) != 0 || !amd_fits(registers_, ratio, ratio_value)) [[unlikely]] return S::BadArgument;
  const AmdDisplayScalerInit init = amd_display_scaler_init(d.ratio, d.taps, d.init_offset);
  if (!amd_fits(registers_, integer, init.integer)) [[unlikely]] return S::BadArgument;
  S status = amd_update_field(registers_, ratio, dpp, ratio_value);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, kAmdDisplayFieldRegister[uint32_t(frac)], dpp, {{frac, init.frac}, {integer, init.integer}});
  if (status != S::Ok || !interlaced) return status;
  // Bottom field: init + ratio.
  const AmdDisplayScalerInit bot = amd_display_scaler_init(d.ratio, d.taps, d.init_offset + d.ratio);
  if (!amd_fits(registers_, integer_bot, bot.integer)) [[unlikely]] return S::BadArgument;
  return amd_update(registers_, kAmdDisplayFieldRegister[uint32_t(frac_bot)], dpp, {{frac_bot, bot.frac}, {integer_bot, bot.integer}});
}

AmdDisplayStatus AmdDisplayDpp::set_scaler(uint32_t dpp, const AmdDisplayScaler& s) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const AmdDisplayScalerDirection* dirs[4] = {&s.h, &s.v, &s.h_c, &s.v_c};
  for (const AmdDisplayScalerDirection* d : dirs) {
    if (d->taps == 0 || d->taps > kMaxTaps) [[unlikely]] return S::BadArgument;
  }
  if ((s.h_2tap_hardcode && s.h.taps != 2) || (s.v_2tap_hardcode && s.v.taps != 2)) [[unlikely]] return S::BadArgument;
  if (uint32_t(s.mode) > uint32_t(AmdDisplayScalerMode::DsclBypass)) [[unlikely]] return S::BadArgument;
  uint32_t depth = 0;
  if (!lb_depth_code(s.lb_bpc, &depth) || s.lb_memory_config > 3) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::SclMode, dpp)) [[unlikely]] return S::MissingRegister;

  S status = power_memories(dpp, true);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::SclMode_DsclMode, dpp, uint32_t(s.mode));
  if (status != S::Ok) [[unlikely]] return status;

  const bool scaling = s.mode != AmdDisplayScalerMode::Bypass && s.mode != AmdDisplayScalerMode::DsclBypass;
  if (scaling) {
    status = program_direction(dpp, Fd::SclHorzFilterScaleRatio_SclHScaleRatio, Fd::SclHorzFilterInit_SclHInitFrac, Fd::SclHorzFilterInit_SclHInitInt,
                               Fd::SclHorzFilterInit_SclHInitFrac, Fd::SclHorzFilterInit_SclHInitInt, s.h, false);
    if (status != S::Ok) [[unlikely]] return status;
    status = program_direction(dpp, Fd::SclVertFilterScaleRatio_SclVScaleRatio, Fd::SclVertFilterInit_SclVInitFrac, Fd::SclVertFilterInit_SclVInitInt,
                               Fd::SclVertFilterInitBot_SclVInitFracBot, Fd::SclVertFilterInitBot_SclVInitIntBot, s.v, s.interlaced);
    if (status != S::Ok) [[unlikely]] return status;
    status = program_direction(dpp, Fd::SclHorzFilterScaleRatioC_SclHScaleRatioC, Fd::SclHorzFilterInitC_SclHInitFracC,
                               Fd::SclHorzFilterInitC_SclHInitIntC, Fd::SclHorzFilterInitC_SclHInitFracC, Fd::SclHorzFilterInitC_SclHInitIntC, s.h_c,
                               false);
    if (status != S::Ok) [[unlikely]] return status;
    status = program_direction(dpp, Fd::SclVertFilterScaleRatioC_SclVScaleRatioC, Fd::SclVertFilterInitC_SclVInitFracC,
                               Fd::SclVertFilterInitC_SclVInitIntC, Fd::SclVertFilterInitBotC_SclVInitFracBotC, Fd::SclVertFilterInitBotC_SclVInitIntBotC,
                               s.v_c, s.interlaced);
    if (status != S::Ok) [[unlikely]] return status;

    status = amd_update(registers_, R::SclTapControl, dpp,
                        {{Fd::SclTapControl_SclHNumTaps, s.h.taps - 1}, {Fd::SclTapControl_SclVNumTaps, s.v.taps - 1},
                         {Fd::SclTapControl_SclHNumTapsC, s.h_c.taps - 1}, {Fd::SclTapControl_SclVNumTapsC, s.v_c.taps - 1}});
    if (status != S::Ok) [[unlikely]] return status;
    status = amd_update(registers_, R::Dscl2TapControl, dpp,
                        {{Fd::Dscl2TapControl_SclH2tapHardcodeCoefEn, s.h_2tap_hardcode ? 1u : 0u},
                         {Fd::Dscl2TapControl_SclV2tapHardcodeCoefEn, s.v_2tap_hardcode ? 1u : 0u}});
    if (status != S::Ok) [[unlikely]] return status;

    if (s.load_coefficients) {
      const bool chroma = two_plane(s.mode);
      struct Load {
        const AmdDisplayScalerDirection* direction;
        uint32_t type;
        bool hardcoded;
        bool wanted;
      };
      const Load loads[4] = {{&s.h, kFilterLumaH, s.h_2tap_hardcode, true},
                             {&s.v, kFilterLumaV, s.v_2tap_hardcode, true},
                             {&s.h_c, kFilterChromaH, false, chroma},
                             {&s.v_c, kFilterChromaV, false, chroma}};
      for (const Load& l : loads) {
        if (!l.wanted || l.hardcoded || l.direction->taps < 2) continue;
        const AmdDisplayScalerTable* table = amd_display_scaler_table(l.direction->taps, l.direction->ratio);
        if (table == nullptr) [[unlikely]] return S::BadArgument;
        status = load_coefficients(dpp, l.type, *table);
        if (status != S::Ok) [[unlikely]] return status;
      }
      // Switch to the freshly loaded bank: SCL_COEF_RAM_SELECT = NOT SCL_COEF_RAM_SELECT_CURRENT.
      uint32_t current = 0;
      if (!registers_.read_field(Fd::SclMode_SclCoefRamSelectCurrent, dpp, &current)) [[unlikely]] return S::MissingRegister;
      status = amd_update(registers_, R::SclMode, dpp,
                          {{Fd::SclMode_SclCoefRamSelect, current ^ 1u}, {Fd::SclMode_SclChromaCoefMode, chroma ? 1u : 0u}});
      if (status != S::Ok) [[unlikely]] return status;
    }
  }

  // Line buffer.
  const uint32_t max_partitions = uint8_t(group_) >= uint8_t(G::Dcn32) ? kLbMaxPartitionsDcn32 : kLbMaxPartitions;
  status = amd_update(registers_, R::LbMemoryCtrl, dpp, {{Fd::LbMemoryCtrl_MemoryConfig, s.lb_memory_config}, {Fd::LbMemoryCtrl_LbMaxPartitions, max_partitions}});
  if (status != S::Ok) [[unlikely]] return status;
  if (registers_.has_field(Fd::LbDataFormat_PixelDepth)) {
    // Fixed-point line buffer (DCN 1.x): depth, rounding, no dither.
    status = amd_update(registers_, R::LbDataFormat, dpp,
                        {{Fd::LbDataFormat_PixelDepth, depth}, {Fd::LbDataFormat_PixelReduceMode, 1}, {Fd::LbDataFormat_DitherEn, 0},
                         {Fd::LbDataFormat_AlphaEn, s.alpha ? 1u : 0u}});
  } else {
    status = amd_update_field(registers_, Fd::LbDataFormat_AlphaEn, dpp, s.alpha ? 1 : 0);
  }
  if (status != S::Ok) [[unlikely]] return status;
  if (registers_.has_field(Fd::LbDataFormat_InterleaveEn)) {
    status = amd_update_field(registers_, Fd::LbDataFormat_InterleaveEn, dpp, 0);
    if (status != S::Ok) [[unlikely]] return status;
  }

  // Output rectangle and the pipe's MPC area.
  const AmdFieldValue rect[6] = {{Fd::RecoutStart_RecoutStartX, s.recout.x}, {Fd::RecoutStart_RecoutStartY, s.recout.y},
                                 {Fd::RecoutSize_RecoutWidth, s.recout.width}, {Fd::RecoutSize_RecoutHeight, s.recout.height},
                                 {Fd::MpcSize_MpcWidth, s.mpc_width},          {Fd::MpcSize_MpcHeight, s.mpc_height}};
  for (const AmdFieldValue& f : rect) {
    if (!amd_fits(registers_, f.field, f.value)) [[unlikely]] return S::BadArgument;
  }
  status = amd_update(registers_, R::RecoutStart, dpp, {rect[0], rect[1]});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::RecoutSize, dpp, {rect[2], rect[3]});
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update(registers_, R::MpcSize, dpp, {rect[4], rect[5]});
}

}  // namespace hardware::amd_display
