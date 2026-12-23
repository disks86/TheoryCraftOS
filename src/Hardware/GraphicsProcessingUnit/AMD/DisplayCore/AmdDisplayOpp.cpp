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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOpp.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

constexpr uint64_t kDpgPollUs = 100, kDpgTimeoutUs = 100 * 1000;   // 12.5: every 100 us, up to 1000 times
constexpr uint16_t kWhite10 = 0x3FF;

// DPG_BIT_DEPTH codes by link depth (0 6 bpc, 1 8, 2 10, 3 12).
bool bit_depth_code(uint32_t bpc, uint32_t* code) {
  switch (bpc) {
    case 6: *code = 0; return true;
    case 8: *code = 1; return true;
    case 10: *code = 2; return true;
    case 12: *code = 3; return true;
    default: return false;
  }
}

uint16_t msb_aligned(uint16_t ten_bit) { return uint16_t(ten_bit << 6); }

}  // namespace

void amd_display_black(AmdDisplayBlackSpace space, uint16_t* r_cr, uint16_t* g_y, uint16_t* b_cb) {
  switch (space) {
    case AmdDisplayBlackSpace::RgbFull: *r_cr = 0; *g_y = 0; *b_cb = 0; return;
    case AmdDisplayBlackSpace::RgbLimited: *r_cr = 0x40; *g_y = 0x40; *b_cb = 0x40; return;
    case AmdDisplayBlackSpace::YCbCr: *r_cr = 0x1F4; *g_y = 0x40; *b_cb = 0x1F4; return;
  }
  *r_cr = 0; *g_y = 0; *b_cb = 0;
}

AmdDisplayDpgValues amd_display_dpg_solid(uint16_t r_cr, uint16_t g_y, uint16_t b_cb) {
  AmdDisplayDpgValues v{};
  v.mode = uint32_t(AmdDisplayDpgMode::HorizontalBars);
  const uint16_t c[3] = {msb_aligned(r_cr), msb_aligned(g_y), msb_aligned(b_cb)};
  for (uint32_t i = 0; i < 3; ++i) {
    v.colour0[i] = c[i];
    v.colour1[i] = c[i];
  }
  return v;
}

AmdDisplayStatus amd_display_dpg_values(AmdDisplayDpgMode mode, uint32_t bpc, bool cea_range, AmdDisplayDpgValues* out) {
  AmdDisplayDpgValues v{};
  if (!bit_depth_code(bpc, &v.bit_depth)) [[unlikely]] return S::BadArgument;
  v.mode = uint32_t(mode);
  v.dynamic_range = cea_range ? 1 : 0;
  switch (mode) {
    case AmdDisplayDpgMode::ColourSquaresRgb:
    case AmdDisplayDpgMode::ColourSquaresYCbCr601:
    case AmdDisplayDpgMode::ColourSquaresYCbCr709:
      v.vres = 6;
      v.hres = 6;
      break;
    case AmdDisplayDpgMode::VerticalBars:
    case AmdDisplayDpgMode::HorizontalBars:
      // COLOUR1 white, COLOUR0 black (full-range RGB components), VRES = HRES = 0.
      for (uint32_t i = 0; i < 3; ++i) {
        v.colour1[i] = msb_aligned(kWhite10);
        v.colour0[i] = 0;
      }
      break;
    case AmdDisplayDpgMode::SingleRamp:
    case AmdDisplayDpgMode::DualRamp: {
      const uint32_t inc = 16 - bpc;
      v.inc0 = inc;
      switch (bpc) {
        case 6: v.vres = 6; v.hres = 6; break;
        case 8: v.vres = 6; v.hres = 8; break;
        case 10: v.vres = 5; v.hres = 8; v.ramp0_offset = 384u << inc; v.inc1 = inc + 2; break;
        default: v.vres = 5; v.hres = 8; v.ramp0_offset = 1920u << inc; v.inc1 = inc + 4; break;   // 12 bpc (VRES/HRES as 10 bpc)
      }
      break;
    }
    case AmdDisplayDpgMode::XrBias:
      break;
    default:
      return S::BadArgument;
  }
  *out = v;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOpp::write_dpg(uint32_t opp, const AmdDisplayDpgSlice& slice, const AmdDisplayDpgValues& v) {
  if (group_ == G::None || group_ == G::Dcn1) [[unlikely]] return S::NotSupported;   // the DPG is DCN 2.0+
  if (slice.width == 0 || slice.height == 0) [[unlikely]] return S::BadArgument;
  if (!registers_.has(R::DpgControl, opp)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::DpgDimensions_DpgActiveWidth, slice.width) || !amd_fits(registers_, Fd::DpgDimensions_DpgActiveHeight, slice.height) ||
      !amd_fits(registers_, Fd::DpgOffsetSegment_DpgXOffset, slice.x_offset)) [[unlikely]]
    return S::BadArgument;
  S status = amd_update(registers_, R::DpgDimensions, opp,
                        {{Fd::DpgDimensions_DpgActiveWidth, slice.width}, {Fd::DpgDimensions_DpgActiveHeight, slice.height}});
  if (status == S::Ok)
    status = amd_update(registers_, R::DpgOffsetSegment, opp,
                        {{Fd::DpgOffsetSegment_DpgXOffset, slice.x_offset}, {Fd::DpgOffsetSegment_DpgSegmentWidth, 0}});
  if (status == S::Ok)
    status = amd_update(registers_, R::DpgColourRCr, opp, {{Fd::DpgColourRCr_DpgColour0RCr, v.colour0[0]}, {Fd::DpgColourRCr_DpgColour1RCr, v.colour1[0]}});
  if (status == S::Ok)
    status = amd_update(registers_, R::DpgColourGY, opp, {{Fd::DpgColourGY_DpgColour0GY, v.colour0[1]}, {Fd::DpgColourGY_DpgColour1GY, v.colour1[1]}});
  if (status == S::Ok)
    status = amd_update(registers_, R::DpgColourBCb, opp, {{Fd::DpgColourBCb_DpgColour0BCb, v.colour0[2]}, {Fd::DpgColourBCb_DpgColour1BCb, v.colour1[2]}});
  if (status == S::Ok)
    status = amd_update(registers_, R::DpgRampControl, opp,
                        {{Fd::DpgRampControl_DpgRamp0Offset, v.ramp0_offset}, {Fd::DpgRampControl_DpgInc0, v.inc0}, {Fd::DpgRampControl_DpgInc1, v.inc1}});
  if (status != S::Ok) [[unlikely]] return status;
  // The control register last: it enables the generator on the values above.
  return amd_update(registers_, R::DpgControl, opp,
                    {{Fd::DpgControl_DpgEn, 1},
                     {Fd::DpgControl_DpgMode, v.mode},
                     {Fd::DpgControl_DpgDynamicRange, v.dynamic_range},
                     {Fd::DpgControl_DpgBitDepth, v.bit_depth},
                     {Fd::DpgControl_DpgVres, v.vres},
                     {Fd::DpgControl_DpgHres, v.hres}});
}

AmdDisplayStatus AmdDisplayOpp::set_pattern(uint32_t opp, const AmdDisplayDpgSlice& slice, AmdDisplayDpgMode mode, uint32_t bpc, bool cea_range,
                                            bool disable_dynamic_expansion) {
  AmdDisplayDpgValues values{};
  S status = amd_display_dpg_values(mode, bpc, cea_range, &values);
  if (status != S::Ok) [[unlikely]] return status;
  if (bpc == 12 && disable_dynamic_expansion) {
    if ((status = amd_update_field(registers_, Fd::FmtDynamicExpCntl_FmtDynamicExpEn, opp, 0)) != S::Ok) [[unlikely]] return status;
  }
  return write_dpg(opp, slice, values);
}

AmdDisplayStatus AmdDisplayOpp::set_solid(uint32_t opp, const AmdDisplayDpgSlice& slice, uint16_t r_cr, uint16_t g_y, uint16_t b_cb) {
  if (r_cr > 0x3FF || g_y > 0x3FF || b_cb > 0x3FF) [[unlikely]] return S::BadArgument;
  return write_dpg(opp, slice, amd_display_dpg_solid(r_cr, g_y, b_cb));
}

AmdDisplayStatus AmdDisplayOpp::blank_with_black(uint32_t opp, const AmdDisplayDpgSlice& slice, AmdDisplayBlackSpace space) {
  uint16_t r = 0, g = 0, b = 0;
  amd_display_black(space, &r, &g, &b);
  return set_solid(opp, slice, r, g, b);
}

AmdDisplayStatus AmdDisplayOpp::set_video(uint32_t opp) {
  if (group_ == G::None || group_ == G::Dcn1) [[unlikely]] return S::NotSupported;
  // Every DPG register 0, the control register (the enable) first.
  constexpr R kRegisters[] = {R::DpgControl, R::DpgDimensions, R::DpgOffsetSegment, R::DpgColourRCr, R::DpgColourGY, R::DpgColourBCb, R::DpgRampControl};
  for (const R reg : kRegisters) {
    if (!registers_.write(reg, opp, 0)) [[unlikely]] return S::MissingRegister;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOpp::wait_pattern_update(uint32_t opp) {
  uint32_t enabled = 0;
  if (!registers_.read_field(Fd::DpgControl_DpgEn, opp, &enabled)) [[unlikely]] return S::MissingRegister;
  if (enabled == 0) return S::Ok;   // video: nothing to wait for
  return amd_poll(registers_, Fd::DpgStatus_DpgDoubleBufferPending, opp, 0, time_, kDpgTimeoutUs, kDpgPollUs);
}

AmdDisplayStatus AmdDisplayOpp::blanked(uint32_t opp, bool* is_blanked) {
  uint32_t enabled = 0, pending = 0;
  if (!registers_.read_field(Fd::DpgControl_DpgEn, opp, &enabled) || !registers_.read_field(Fd::DpgStatus_DpgDoubleBufferPending, opp, &pending))
      [[unlikely]]
    return S::MissingRegister;
  *is_blanked = (enabled != 0) & (pending == 0);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOpp::set_format(uint32_t opp, const AmdDisplayFmtFormat& f) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (f.bpc != 6 && f.bpc != 8 && f.bpc != 10 && f.bpc != 12 && f.bpc != 16) [[unlikely]] return S::BadArgument;
  if (f.clamp > 3 && f.clamp != 7) [[unlikely]] return S::BadArgument;
  if (f.dynamic_expansion > 2) [[unlikely]] return S::BadArgument;

  // Bit depth (11.5): 6 bpc truncates to 10 bits with rounding, then dithers to 6; 8 and 10 bpc dither to their depth; deeper
  // outputs pass through. Without dithering the depth is reached by truncation with rounding.
  uint32_t truncate_en = 0, truncate_depth = 0, truncate_mode = 0, dither_en = 0, dither_depth = 0;
  const bool reduce = f.bpc <= 10 && !(f.dce6 && f.bpc >= 10);
  if (reduce) {
    const uint32_t depth = f.bpc == 6 ? 0 : f.bpc == 8 ? 1 : 2;
    if (f.dither) {
      dither_en = 1;
      dither_depth = depth;
      if (f.bpc == 6) { truncate_en = 1; truncate_depth = 2; truncate_mode = 1; }
    } else {
      truncate_en = 1;
      truncate_depth = depth;
      truncate_mode = 1;
    }
  }
  const bool rgb = f.encoding == AmdDisplayPixelEncoding::Rgb;
  S status = amd_update(registers_, R::FmtBitDepthControl, opp,
                        {{Fd::FmtBitDepthControl_FmtTruncateEn, truncate_en},
                         {Fd::FmtBitDepthControl_FmtTruncateDepth, truncate_depth},
                         {Fd::FmtBitDepthControl_FmtTruncateMode, truncate_mode},
                         {Fd::FmtBitDepthControl_FmtSpatialDitherEn, dither_en},
                         {Fd::FmtBitDepthControl_FmtSpatialDitherDepth, dither_depth},
                         {Fd::FmtBitDepthControl_FmtSpatialDitherMode, 0},
                         {Fd::FmtBitDepthControl_FmtHighpassRandomEnable, dither_en},
                         {Fd::FmtBitDepthControl_FmtRgbRandomEnable, dither_en != 0 && rgb ? 1u : 0u},
                         {Fd::FmtBitDepthControl_FmtFrameRandomEnable, 0},
                         {Fd::FmtBitDepthControl_FmtTemporalDitherEn, 0}});
  if (status != S::Ok) [[unlikely]] return status;

  // Pixel encoding, subsampling and the dither frame counter.
  const uint32_t encoding = f.encoding == AmdDisplayPixelEncoding::YCbCr422 ? 1u : f.encoding == AmdDisplayPixelEncoding::YCbCr420 ? 2u : 0u;
  const bool subsampled = encoding != 0;
  const bool deep_counter = dither_en != 0 && dither_depth == 2;
  status = amd_update(registers_, R::FmtControl, opp,
                      {{Fd::FmtControl_FmtPixelEncoding, encoding},
                       {Fd::FmtControl_FmtSubsamplingMode, subsampled && f.three_tap_subsampling ? 2u : 0u},
                       {Fd::FmtControl_FmtCbcrBitReductionBypass, encoding == 2 ? 1u : 0u},
                       {Fd::FmtControl_FmtSpatialDitherFrameCounterMax, deep_counter ? 3u : 15u},
                       {Fd::FmtControl_FmtSpatialDitherFrameCounterBitSwap, deep_counter ? 1u : 2u}});
  if (status != S::Ok) [[unlikely]] return status;
  if (encoding == 2 && registers_.has_field(Fd::FmtMap420MemoryControl_FmtMap420memPwrForce)) {
    if ((status = amd_update_field(registers_, Fd::FmtMap420MemoryControl_FmtMap420memPwrForce, opp, 0)) != S::Ok) [[unlikely]] return status;
  }

  // Clamping.
  if (f.clamp == 7) {
    const Fd lower[3] = {Fd::FmtClampComponentR_FmtClampLowerR, Fd::FmtClampComponentG_FmtClampLowerG, Fd::FmtClampComponentB_FmtClampLowerB};
    const Fd upper[3] = {Fd::FmtClampComponentR_FmtClampUpperR, Fd::FmtClampComponentG_FmtClampUpperG, Fd::FmtClampComponentB_FmtClampUpperB};
    for (uint32_t i = 0; i < 3; ++i) {
      if (f.clamp_lower[i] > f.clamp_upper[i]) [[unlikely]] return S::BadArgument;
      if (!amd_fits(registers_, lower[i], f.clamp_lower[i]) || !amd_fits(registers_, upper[i], f.clamp_upper[i])) [[unlikely]]
        return registers_.has_field(lower[i]) ? S::BadArgument : S::MissingRegister;
      const AmdFieldValue pair[2] = {{lower[i], f.clamp_lower[i]}, {upper[i], f.clamp_upper[i]}};
      if (!registers_.update(kAmdDisplayFieldRegister[uint32_t(lower[i])], opp, pair, 2)) [[unlikely]] return S::MissingRegister;
    }
  }
  status = amd_update(registers_, R::FmtClampCntl, opp,
                      {{Fd::FmtClampCntl_FmtClampDataEn, f.clamp != 0 ? 1u : 0u}, {Fd::FmtClampCntl_FmtClampColorFormat, f.clamp}});
  if (status != S::Ok) [[unlikely]] return status;

  // Dynamic expansion (mode 0: 10 to 12 bit, 1: 8 to 12 bit).
  if (f.dynamic_expansion == 0) return amd_update_field(registers_, Fd::FmtDynamicExpCntl_FmtDynamicExpEn, opp, 0);
  return amd_update(registers_, R::FmtDynamicExpCntl, opp,
                    {{Fd::FmtDynamicExpCntl_FmtDynamicExpEn, 1}, {Fd::FmtDynamicExpCntl_FmtDynamicExpMode, f.dynamic_expansion == 1 ? 0u : 1u}});
}

AmdDisplayStatus AmdDisplayOpp::set_pipe_clock(uint32_t opp, bool on) {
  return amd_update_field(registers_, Fd::OppPipeControl_OppPipeClockEn, opp, on ? 1 : 0);
}

AmdDisplayStatus AmdDisplayOpp::set_left_edge_extra_pixel(uint32_t opp, bool extra) {
  return amd_update_field(registers_, Fd::Fmt422Control_FmtLeftEdgeExtraPixelCount, opp, extra ? 1 : 0);
}

}  // namespace hardware::amd_display
