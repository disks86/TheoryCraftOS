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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

constexpr uint64_t kLockPollUs = 1, kLockTimeoutUs = 10;          // section 6: every 1 us, up to 10 tries
constexpr uint64_t kClockPollUs = 1, kClockTimeoutUs = 1000;      // 7.3 step 4
constexpr uint64_t kBusyPollUs = 1, kBusyTimeoutUs = 100'000;     // 12.2.2
constexpr uint64_t kBusyTimeoutDcn32Us = 150'000;
constexpr uint32_t kNoSource = 0xF;
constexpr uint32_t kTrigSourceOtherVsync = 20;                    // 12.2.5
constexpr uint32_t kTrigSourceManualDcn2 = 21;                    // 12.2.3
constexpr uint32_t kTrigSourceManualDcn1 = 22;
constexpr uint32_t kForceCountAtTriggerA = 2;
constexpr uint32_t kSetVTotalMinMaskTriggerA = 2;
constexpr uint32_t kStaticScreenForbiddenEvent = 1u << 8;         // range timing double-buffer update (section 16)

// The OPPs of 12.2.4 come from a fixed range: DCN has at most six OPPs, the ODM rules of 4.0.1 know four.
constexpr uint32_t kMaxOpp = 6;
constexpr uint32_t kOdmOpps401 = 4;

bool three_to_one_allowed(G g) { return g == G::Dcn401 || g == G::Dcn42 || g == G::Dcn60; }

uint32_t div_round_up(uint32_t a, uint32_t b) { return (a + b - 1) / b; }

// OPTC_SEGn_SRC_SEL by segment number.
constexpr Fd kSegSrc[4] = {Fd::OptcDataSourceSelect_OptcSeg0SrcSel, Fd::OptcDataSourceSelect_OptcSeg1SrcSel,
                           Fd::OptcDataSourceSelect_OptcSeg2SrcSel, Fd::OptcDataSourceSelect_OptcSeg3SrcSel};

}  // namespace

AmdDisplayStatus amd_display_otg_timing_values(AmdDisplayVersion version, const AmdDisplayTiming& t, const AmdDisplayGlobalSync& sync,
                                               AmdDisplayOtgTimingValues* out) {
  const G group = amd_dcn_group(version);
  if (group == G::None) [[unlikely]] return S::NotSupported;
  if (t.h_total == 0 || t.v_total == 0 || t.h_active == 0 || t.v_active == 0) [[unlikely]] return S::BadArgument;
  if (sync.vstartup_start == 0) [[unlikely]] return S::BadArgument;   // 12.2.1 step 8

  // Step 1: the front-porch minimum.
  const uint32_t v_fp_min = t.interlaced ? 2 : 1;
  const uint32_t v_front_porch = t.v_front_porch < v_fp_min ? v_fp_min : t.v_front_porch;

  // Steps 2 and 3 in 64-bit so that no sum can wrap; every part must fit inside the total and the back porch must hold the sync.
  const uint64_t h_used = uint64_t(t.h_front_porch) + t.h_border_right + t.h_active + t.h_border_left;
  if (h_used > t.h_total) [[unlikely]] return S::BadArgument;
  const uint64_t h_blank_start = uint64_t(t.h_total) - t.h_front_porch;
  const uint64_t h_blank_end = uint64_t(t.h_total) - h_used;
  if (h_blank_end < t.h_sync_width) [[unlikely]] return S::BadArgument;
  const uint64_t v_used = uint64_t(v_front_porch) + t.v_border_bottom + t.v_active + t.v_border_top;
  if (v_used > t.v_total) [[unlikely]] return S::BadArgument;
  const uint64_t v_blank_start = uint64_t(t.v_total) - v_front_porch;
  const uint64_t v_blank_end = uint64_t(t.v_total) - v_used;
  if (v_blank_end < t.v_sync_width) [[unlikely]] return S::BadArgument;

  if (group == G::Dcn60) {
    // DisplayCore.Dcn60.md 12: minimum horizontal blank 32, vertical blank 3 (5 interlaced), HSYNC 4, VSYNC 1.
    const uint64_t h_blank = uint64_t(t.h_total) - t.h_active - t.h_border_left - t.h_border_right;
    const uint64_t v_blank = uint64_t(t.v_total) - t.v_active - t.v_border_top - t.v_border_bottom;
    if (h_blank < 32 || v_blank < (t.interlaced ? 5u : 3u) || t.h_sync_width < 4 || t.v_sync_width < 1) [[unlikely]] return S::BadArgument;
  }

  // Step 10: the horizontal divide.
  uint32_t div = 0;
  if (t.odm_segments == 1) {
    div = t.two_pixels_per_clock ? 1 : 0;
  } else if (t.odm_segments == 2) {
    div = 1;
  } else if (t.odm_segments == 4 || (t.odm_segments == 3 && three_to_one_allowed(group))) {
    div = 3;
  } else [[unlikely]] {
    return S::BadArgument;
  }
  if (div == 3 && (group == G::Dcn1 || group == G::Dcn2)) [[unlikely]] return S::BadArgument;   // no by-4 before DCN 3

  // Step 9: VTG parameters.
  uint32_t fp2 = 0, vcount_init = 0;
  const uint32_t vstartup = sync.vstartup_start;
  if (group == G::Dcn60) {
    const uint64_t v_bp = v_blank_end;
    if (vstartup >= v_bp) {
      fp2 = uint32_t(vstartup - v_bp);
      vcount_init = uint32_t(uint64_t(t.v_total) - fp2 - 1);
    } else {
      fp2 = 0;
      vcount_init = t.v_total - 1;
    }
    if (t.interlaced) {
      vcount_init /= 2;
      if (2 * uint64_t(vstartup / 2) > v_bp) fp2 /= 2;
    }
  } else {
    vcount_init = uint32_t(uint64_t(t.v_total) - v_front_porch);
    const int64_t line_start = int64_t(v_blank_end) - int64_t(vstartup) + 1;
    fp2 = line_start < 0 ? uint32_t(-line_start) : 0;
    if (t.interlaced) {
      vcount_init /= 2;
      if (2 * uint64_t(vstartup / 2) > v_blank_end) fp2 /= 2;
    }
  }

  out->h_total_minus_1 = t.h_total - 1;
  out->h_blank_start = uint32_t(h_blank_start);
  out->h_blank_end = uint32_t(h_blank_end);
  out->h_sync_end = t.h_sync_width;
  out->v_total_minus_1 = t.v_total - 1;
  out->v_blank_start = uint32_t(v_blank_start);
  out->v_blank_end = uint32_t(v_blank_end);
  out->v_sync_end = t.v_sync_width;
  out->v_front_porch = v_front_porch;
  out->vtg_fp2 = fp2;
  out->vtg_vcount_init = vcount_init;
  out->h_div_mode = div;
  // Step 11.
  out->data_format = t.encoding == AmdDisplayPixelEncoding::YCbCr422 ? 1u : t.encoding == AmdDisplayPixelEncoding::YCbCr420 ? 2u : 0u;
  return S::Ok;
}

uint32_t amd_display_odm_memory_mask(AmdDisplayVersion version, ArrayView<const uint8_t> opps, uint32_t h_active) {
  const G g = amd_dcn_group(version);
  const uint32_t count = uint32_t(opps.size());
  for (const uint8_t opp : opps) {
    if (opp >= kMaxOpp) [[unlikely]] return 0;
  }
  uint32_t mask = 0;
  switch (g) {
    case G::Dcn2:
      if (count != 2) return 0;
      return 0x3u << (2 * opps[0]) | 0x3u << (2 * opps[1]);
    case G::Dcn30:
    case G::Dcn31:
      if (count == 2) return 0x3u << (2 * opps[0]) | 0x3u << (2 * opps[1]);
      if (count != 4) return 0;
      for (const uint8_t opp : opps) mask |= 0x1u << (2 * opp);
      return mask;
    case G::Dcn32:
    case G::Dcn35: {
      if (h_active == 0) [[unlikely]] return 0;
      const uint32_t memories = div_round_up(h_active, 2048);
      if (count == 4) return memories <= 2 ? 0x3u : memories <= 4 ? 0xFu : 0x3Fu;
      if (count != 2) return 0;
      if (memories > 4) return 0x77u;
      const uint32_t per_opp = memories <= 2 ? 0x1u : 0x3u;
      for (const uint8_t opp : opps) mask |= per_opp << (2 * opp);
      return mask;
    }
    case G::Dcn401:
    case G::Dcn42:
    case G::Dcn60: {
      if (h_active == 0 || count < 2 || count > kOdmOpps401) [[unlikely]] return 0;
      for (const uint8_t opp : opps) {
        if (opp >= kOdmOpps401) [[unlikely]] return 0;
      }
      const uint32_t required = div_round_up(h_active, 4096) * 2;
      uint32_t given = 0;
      bool used[kOdmOpps401] = {};
      for (const uint8_t opp : opps) used[opp] = true;
      // First memories of the used OPPs, then their second memories, then the second memories of the unused ones.
      for (const uint8_t opp : opps) {
        if (given < required) { mask |= 1u << (2 * opp); ++given; }
      }
      for (const uint8_t opp : opps) {
        if (given < required) { mask |= 1u << (2 * opp + 1); ++given; }
      }
      for (uint32_t opp = 0; opp < kOdmOpps401; ++opp) {
        if (!used[opp] && given < required) { mask |= 1u << (2 * opp + 1); ++given; }
      }
      return given >= required ? mask : 0;
    }
    default:
      return 0;
  }
}

AmdDisplayStatus AmdDisplayOtg::lock(uint32_t otg, bool* acknowledged) {
  const Fd select = registers_.has_field(Fd::OtgGlobalControl0_OtgMasterUpdateLockSel) ? Fd::OtgGlobalControl0_OtgMasterUpdateLockSel
                                                                                      : Fd::OtgGlobalControl2_OtgMasterUpdateLockSel;
  S status = amd_update_field(registers_, select, otg, otg);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, otg, 1);
  if (status != S::Ok) [[unlikely]] return status;
  const S seen = amd_poll(registers_, Fd::OtgMasterUpdateLock_UpdateLockStatus, otg, 1, time_, kLockTimeoutUs, kLockPollUs);
  if (seen == S::MissingRegister) [[unlikely]] return seen;
  if (acknowledged != nullptr) *acknowledged = seen == S::Ok;   // the reference driver carries on without the acknowledgement
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOtg::unlock(uint32_t otg) {
  return amd_update_field(registers_, Fd::OtgMasterUpdateLock_OtgMasterUpdateLock, otg, 0);
}

AmdDisplayStatus AmdDisplayOtg::program_timing(uint32_t otg, const AmdDisplayTiming& timing, const AmdDisplayGlobalSync& sync) {
  AmdDisplayOtgTimingValues v{};
  S status = amd_display_otg_timing_values(version_, timing, sync, &v);
  if (status != S::Ok) [[unlikely]] return status;
  if (!registers_.has(R::OtgHTotal, otg)) [[unlikely]] return S::MissingRegister;
  // Every value must fit its field in this version: a mode too large for the OTG is refused before anything is written.
  const struct {
    Fd field;
    uint32_t value;
  } checks[] = {{Fd::OtgHTotal_OtgHTotal, v.h_total_minus_1}, {Fd::OtgHBlankStartEnd_OtgHBlankStart, v.h_blank_start},
                {Fd::OtgHBlankStartEnd_OtgHBlankEnd, v.h_blank_end}, {Fd::OtgHSyncA_OtgHSyncAEnd, v.h_sync_end},
                {Fd::OtgVTotal_OtgVTotal, v.v_total_minus_1}, {Fd::OtgVBlankStartEnd_OtgVBlankStart, v.v_blank_start},
                {Fd::OtgVBlankStartEnd_OtgVBlankEnd, v.v_blank_end}, {Fd::OtgVSyncA_OtgVSyncAEnd, v.v_sync_end},
                {Fd::OtgVstartupParam_VstartupStart, sync.vstartup_start}, {Fd::OtgVupdateParam_VupdateOffset, sync.vupdate_offset},
                {Fd::OtgVupdateParam_VupdateWidth, sync.vupdate_width}, {Fd::OtgVreadyParam_VreadyOffset, sync.vready_offset},
                {Fd::VtgControl_VtgNFp2, v.vtg_fp2}, {Fd::VtgControl_VtgNVcountInit, v.vtg_vcount_init}};
  for (const auto& check : checks) {
    if (!registers_.has_field(check.field)) [[unlikely]] return S::MissingRegister;
    if (!amd_fits(registers_, check.field, check.value)) [[unlikely]] return S::BadArgument;
  }
  const bool dp = amd_display_signal_is_dp(timing.signal);

  // Steps 2 to 4.
  if ((status = amd_update_field(registers_, Fd::OtgHTotal_OtgHTotal, otg, v.h_total_minus_1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update(registers_, R::OtgHSyncA, otg, {{Fd::OtgHSyncA_OtgHSyncAStart, 0}, {Fd::OtgHSyncA_OtgHSyncAEnd, v.h_sync_end}})) !=
      S::Ok) [[unlikely]]
    return status;
  if ((status = amd_update(registers_, R::OtgHBlankStartEnd, otg,
                           {{Fd::OtgHBlankStartEnd_OtgHBlankStart, v.h_blank_start}, {Fd::OtgHBlankStartEnd_OtgHBlankEnd, v.h_blank_end}})) != S::Ok)
      [[unlikely]]
    return status;
  if ((status = amd_update_field(registers_, Fd::OtgHSyncACntl_OtgHSyncAPol, otg, timing.h_sync_negative ? 1 : 0)) != S::Ok) [[unlikely]]
    return status;
  // Step 5.
  if ((status = amd_update_field(registers_, Fd::OtgVTotal_OtgVTotal, otg, v.v_total_minus_1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::OtgVTotalMin_OtgVTotalMin, otg, v.v_total_minus_1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::OtgVTotalMax_OtgVTotalMax, otg, v.v_total_minus_1)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update(registers_, R::OtgVSyncA, otg, {{Fd::OtgVSyncA_OtgVSyncAStart, 0}, {Fd::OtgVSyncA_OtgVSyncAEnd, v.v_sync_end}})) !=
      S::Ok) [[unlikely]]
    return status;
  if ((status = amd_update(registers_, R::OtgVBlankStartEnd, otg,
                           {{Fd::OtgVBlankStartEnd_OtgVBlankStart, v.v_blank_start}, {Fd::OtgVBlankStartEnd_OtgVBlankEnd, v.v_blank_end}})) != S::Ok)
      [[unlikely]]
    return status;
  if ((status = amd_update_field(registers_, Fd::OtgVSyncACntl_OtgVSyncAPol, otg, timing.v_sync_negative ? 1 : 0)) != S::Ok) [[unlikely]]
    return status;
  // Step 6.
  if ((status = amd_update_field(registers_, Fd::OtgInterlaceControl_OtgInterlaceEnable, otg, timing.interlaced ? 1 : 0)) != S::Ok) [[unlikely]]
    return status;
  // Step 7.
  if ((status = amd_update_field(registers_, Fd::VtgControl_VtgNEnable, otg, 0)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update(registers_, R::OtgControl, otg,
                           {{Fd::OtgControl_OtgStartPointCntl, dp ? 1u : 0u}, {Fd::OtgControl_OtgFieldNumberCntl, dp && timing.interlaced ? 1u : 0u}})) !=
      S::Ok) [[unlikely]]
    return status;
  // Step 8.
  if ((status = amd_update_field(registers_, Fd::OtgVstartupParam_VstartupStart, otg, sync.vstartup_start)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update(registers_, R::OtgVupdateParam, otg,
                           {{Fd::OtgVupdateParam_VupdateOffset, sync.vupdate_offset}, {Fd::OtgVupdateParam_VupdateWidth, sync.vupdate_width}})) !=
      S::Ok) [[unlikely]]
    return status;
  if ((status = amd_update_field(registers_, Fd::OtgVreadyParam_VreadyOffset, otg, sync.vready_offset)) != S::Ok) [[unlikely]] return status;
  // Step 9.
  if ((status = amd_update(registers_, R::VtgControl, otg, {{Fd::VtgControl_VtgNFp2, v.vtg_fp2}, {Fd::VtgControl_VtgNVcountInit, v.vtg_vcount_init}})) !=
      S::Ok) [[unlikely]]
    return status;
  // Step 10: OTG_H_TIMING_DIV_BY2 on DCN 1/2, OTG_H_TIMING_DIV_MODE from DCN 3.
  if (group_ == G::Dcn1 || group_ == G::Dcn2) {
    status = amd_update_field(registers_, Fd::OtgHTimingCntl_OtgHTimingDivBy2, otg, v.h_div_mode != 0 ? 1 : 0);
  } else {
    status = amd_update_field(registers_, Fd::OtgHTimingCntl_OtgHTimingDivMode, otg, v.h_div_mode);
  }
  if (status != S::Ok) [[unlikely]] return status;
  // Step 11.
  return amd_update_field(registers_, Fd::OptcDataFormatControl_OptcDataFormat, otg, v.data_format);
}

AmdDisplayStatus AmdDisplayOtg::enable_clocks(uint32_t otg) {
  S status = amd_update(registers_, R::OptcInputClockControl, otg,
                        {{Fd::OptcInputClockControl_OptcInputClkEn, 1}, {Fd::OptcInputClockControl_OptcInputClkGateDis, 1}});
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_poll(registers_, Fd::OptcInputClockControl_OptcInputClkOn, otg, 1, time_, kClockTimeoutUs, kClockPollUs);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::OtgClockControl, otg, {{Fd::OtgClockControl_OtgClockEn, 1}, {Fd::OtgClockControl_OtgClockGateDis, 1}});
  if (status != S::Ok) [[unlikely]] return status;
  return amd_poll(registers_, Fd::OtgClockControl_OtgClockOn, otg, 1, time_, kClockTimeoutUs, kClockPollUs);
}

AmdDisplayStatus AmdDisplayOtg::disable_clocks(uint32_t otg) {
  S status = clear_underflow(otg);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update(registers_, R::OtgClockControl, otg, {{Fd::OtgClockControl_OtgClockGateDis, 0}, {Fd::OtgClockControl_OtgClockEn, 0}});
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update(registers_, R::OptcInputClockControl, otg,
                    {{Fd::OptcInputClockControl_OptcInputClkGateDis, 0}, {Fd::OptcInputClockControl_OptcInputClkEn, 0}});
}

AmdDisplayStatus AmdDisplayOtg::enable(uint32_t otg, uint32_t opp) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  S status = S::Ok;
  if (opp != 0xFF) {
    if (opp >= kMaxOpp) [[unlikely]] return S::BadArgument;
    const Fd source = group_ == G::Dcn1 ? Fd::OptcDataSourceSelect_OptcSrcSel : Fd::OptcDataSourceSelect_OptcSeg0SrcSel;
    if ((status = amd_update_field(registers_, source, otg, opp)) != S::Ok) [[unlikely]] return status;
  }
  // The VTG must run before the OTG (a hardware workaround).
  if ((status = amd_update_field(registers_, Fd::VtgControl_VtgNEnable, otg, 1)) != S::Ok) [[unlikely]] return status;
  const uint32_t disable_point = amd_dcn_at_least_31(group_) ? 2 : 3;
  return amd_update(registers_, R::OtgControl, otg, {{Fd::OtgControl_OtgDisablePointCntl, disable_point}, {Fd::OtgControl_OtgMasterEn, 1}});
}

AmdDisplayStatus AmdDisplayOtg::wait_not_busy(uint32_t otg) {
  const uint64_t timeout = group_ == G::Dcn32 ? kBusyTimeoutDcn32Us : kBusyTimeoutUs;
  return amd_poll(registers_, Fd::OtgClockControl_OtgBusy, otg, 0, time_, timeout, kBusyPollUs);
}

AmdDisplayStatus AmdDisplayOtg::disable(uint32_t otg) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  S status = S::Ok;
  if (!amd_dcn_at_least_31(group_)) {
    if ((status = amd_update(registers_, R::OtgControl, otg, {{Fd::OtgControl_OtgDisablePointCntl, 3}, {Fd::OtgControl_OtgMasterEn, 0}})) != S::Ok)
        [[unlikely]]
      return status;
    if ((status = amd_update_field(registers_, Fd::VtgControl_VtgNEnable, otg, 0)) != S::Ok) [[unlikely]] return status;
    return wait_not_busy(otg);
  }
  // DCN 3.1+: drop the ODM routing first. Segments the version lacks are skipped (fewer than four on the small parts).
  AmdFieldValue sources[5] = {};
  uint32_t count = 0;
  for (const Fd seg : kSegSrc) {
    if (registers_.has_field(seg)) sources[count++] = {seg, kNoSource};
  }
  sources[count++] = {Fd::OptcDataSourceSelect_OptcNumOfInputSegment, 0};
  if (!registers_.update(R::OptcDataSourceSelect, otg, sources, count)) [[unlikely]] return S::MissingRegister;
  if ((status = amd_update_field(registers_, Fd::OptcMemoryConfig_OptcMemSel, otg, 0)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::OtgControl_OtgMasterEn, otg, 0)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::VtgControl_VtgNEnable, otg, 0)) != S::Ok) [[unlikely]] return status;
  if ((status = wait_not_busy(otg)) != S::Ok) [[unlikely]] return status;
  if (group_ == G::Dcn31) {
    if ((status = clear_underflow(otg)) != S::Ok) [[unlikely]] return status;
    return amd_update_field(registers_, Fd::OtgVertSyncControl_OtgAutoForceVsyncMode, otg, 0);
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOtg::disable_immediately(uint32_t otg) {
  if (!amd_dcn_at_least_31(group_)) [[unlikely]] return S::NotSupported;
  S status = amd_update(registers_, R::OtgControl, otg, {{Fd::OtgControl_OtgDisablePointCntl, 0}, {Fd::OtgControl_OtgMasterEn, 0}});
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::VtgControl_VtgNEnable, otg, 0)) != S::Ok) [[unlikely]] return status;
  if ((status = amd_poll(registers_, Fd::OtgClockControl_OtgBusy, otg, 0, time_, kBusyTimeoutUs, kBusyPollUs)) != S::Ok) [[unlikely]] return status;
  return clear_underflow(otg);
}

AmdDisplayStatus AmdDisplayOtg::running(uint32_t otg, bool* on) {
  uint32_t value = 0;
  if (!registers_.read_field(Fd::OtgControl_OtgMasterEn, otg, &value)) [[unlikely]] return S::MissingRegister;
  *on = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOtg::set_blank(uint32_t otg, bool blank) {
  S status = amd_update(registers_, R::OtgBlankControl, otg,
                        {{Fd::OtgBlankControl_OtgBlankDataEn, blank ? 1u : 0u}, {Fd::OtgBlankControl_OtgBlankDeMode, 0}});
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::OtgDoubleBufferControl_OtgBlankDataDoubleBufferEn, otg, 0)) != S::Ok) [[unlikely]] return status;
  return blank ? S::Ok : clear_underflow(otg);
}

AmdDisplayStatus AmdDisplayOtg::set_black_color(uint32_t otg, uint16_t r_cr, uint16_t g_y, uint16_t b_cb) {
  if (r_cr > 0x3FF || g_y > 0x3FF || b_cb > 0x3FF) [[unlikely]] return S::BadArgument;
  if (registers_.has_field(Fd::OtgBlackColor_OtgBlackColorRCr)) {
    return amd_update(registers_, R::OtgBlackColor, otg,
                      {{Fd::OtgBlackColor_OtgBlackColorRCr, r_cr}, {Fd::OtgBlackColor_OtgBlackColorGY, g_y}, {Fd::OtgBlackColor_OtgBlackColorBCb, b_cb}});
  }
  return amd_update(registers_, R::OtgBlackColor, otg,
                    {{Fd::OtgBlackColor_OtgBlankDataColorRedCr, r_cr},
                     {Fd::OtgBlackColor_OtgBlankDataColorGreenY, g_y},
                     {Fd::OtgBlackColor_OtgBlankDataColorBlueCb, b_cb}});
}

AmdDisplayStatus AmdDisplayOtg::set_drr(uint32_t otg, const AmdDisplayDrr& drr) {
  if (drr.v_total_min == 0 || drr.v_total_max < drr.v_total_min) [[unlikely]] return S::BadArgument;
  const bool mid = drr.v_total_mid != 0;
  if (mid && (drr.v_total_mid < drr.v_total_min || drr.v_total_mid > drr.v_total_max)) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::OtgVTotalMin_OtgVTotalMin, drr.v_total_min - 1) ||
      !amd_fits(registers_, Fd::OtgVTotalMax_OtgVTotalMax, drr.v_total_max - 1)) [[unlikely]]
    return registers_.has_field(Fd::OtgVTotalMax_OtgVTotalMax) ? S::BadArgument : S::MissingRegister;
  S status = amd_update_field(registers_, Fd::OtgVTotalMin_OtgVTotalMin, otg, drr.v_total_min - 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::OtgVTotalMax_OtgVTotalMax, otg, drr.v_total_max - 1);
  if (status != S::Ok) [[unlikely]] return status;
  if (mid) {
    if (!amd_fits(registers_, Fd::OtgVTotalControl_OtgVtotalMidFrameNum, drr.mid_frame_count)) [[unlikely]] return S::BadArgument;
    if ((status = amd_update_field(registers_, Fd::OtgVTotalMid_OtgVTotalMid, otg, drr.v_total_mid - 1)) != S::Ok) [[unlikely]] return status;
    if ((status = amd_update(registers_, R::OtgVTotalControl, otg,
                             {{Fd::OtgVTotalControl_OtgVtotalMidReplacingMaxEn, 1},
                              {Fd::OtgVTotalControl_OtgVtotalMidFrameNum, drr.mid_frame_count}})) != S::Ok) [[unlikely]]
      return status;
  } else if (registers_.has_field(Fd::OtgVTotalControl_OtgVtotalMidReplacingMaxEn)) {
    if ((status = amd_update_field(registers_, Fd::OtgVTotalControl_OtgVtotalMidReplacingMaxEn, otg, 0)) != S::Ok) [[unlikely]] return status;
  }
  AmdFieldValue control[5] = {{Fd::OtgVTotalControl_OtgVTotalMinSel, 1},
                              {Fd::OtgVTotalControl_OtgVTotalMaxSel, 1},
                              {Fd::OtgVTotalControl_OtgForceLockOnEvent, 0},
                              {Fd::OtgVTotalControl_OtgSetVTotalMinMask, 0}};
  uint32_t count = 4;
  if (registers_.has_field(Fd::OtgVTotalControl_OtgSetVTotalMinMaskEn)) control[count++] = {Fd::OtgVTotalControl_OtgSetVTotalMinMaskEn, 0};
  return registers_.update(R::OtgVTotalControl, otg, control, count) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayOtg::clear_drr(uint32_t otg, uint32_t v_total) {
  if (v_total == 0) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::OtgVTotalMax_OtgVTotalMax, v_total - 1)) [[unlikely]]
    return registers_.has_field(Fd::OtgVTotalMax_OtgVTotalMax) ? S::BadArgument : S::MissingRegister;
  AmdFieldValue control[3] = {{Fd::OtgVTotalControl_OtgVTotalMinSel, 0}, {Fd::OtgVTotalControl_OtgVTotalMaxSel, 0}};
  uint32_t count = 2;
  if (registers_.has_field(Fd::OtgVTotalControl_OtgVtotalMidReplacingMaxEn)) control[count++] = {Fd::OtgVTotalControl_OtgVtotalMidReplacingMaxEn, 0};
  if (!registers_.update(R::OtgVTotalControl, otg, control, count)) [[unlikely]] return S::MissingRegister;
  S status = amd_update_field(registers_, Fd::OtgVTotalMin_OtgVTotalMin, otg, v_total - 1);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_update_field(registers_, Fd::OtgVTotalMax_OtgVTotalMax, otg, v_total - 1);
}

AmdDisplayStatus AmdDisplayOtg::setup_manual_trigger(uint32_t otg) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  S status = S::Ok;
  uint32_t source = kTrigSourceManualDcn2;
  if (group_ == G::Dcn1) {
    source = kTrigSourceManualDcn1;
    if ((status = amd_update_field(registers_, Fd::OtgGlobalControl2_ManualFlowControlSel, otg, otg)) != S::Ok) [[unlikely]] return status;
  } else {
    uint32_t max = 0;
    if (!registers_.read_field(Fd::OtgVTotalMax_OtgVTotalMax, otg, &max)) [[unlikely]] return S::MissingRegister;
    if (max == 0) {
      uint32_t current = 0;
      if (!registers_.read_field(Fd::OtgVTotal_OtgVTotal, otg, &current)) [[unlikely]] return S::MissingRegister;
      if ((status = amd_update_field(registers_, Fd::OtgVTotalMin_OtgVTotalMin, otg, current)) != S::Ok) [[unlikely]] return status;
      if ((status = amd_update_field(registers_, Fd::OtgVTotalMax_OtgVTotalMax, otg, current)) != S::Ok) [[unlikely]] return status;
    }
    if ((status = amd_update(registers_, R::OtgVTotalControl, otg,
                             {{Fd::OtgVTotalControl_OtgVTotalMinSel, 1},
                              {Fd::OtgVTotalControl_OtgVTotalMaxSel, 1},
                              {Fd::OtgVTotalControl_OtgForceLockOnEvent, 0},
                              {Fd::OtgVTotalControl_OtgSetVTotalMinMask, kSetVTotalMinMaskTriggerA}})) != S::Ok) [[unlikely]]
      return status;
  }
  return amd_update(registers_, R::OtgTrigaCntl, otg,
                    {{Fd::OtgTrigaCntl_OtgTrigaSourceSelect, source},
                     {Fd::OtgTrigaCntl_OtgTrigaSourcePipeSelect, otg},
                     {Fd::OtgTrigaCntl_OtgTrigaRisingEdgeDetectCntl, 1},
                     {Fd::OtgTrigaCntl_OtgTrigaFallingEdgeDetectCntl, 0},
                     {Fd::OtgTrigaCntl_OtgTrigaPolaritySelect, 0},
                     {Fd::OtgTrigaCntl_OtgTrigaFrequencySelect, 0},
                     {Fd::OtgTrigaCntl_OtgTrigaDelay, 0},
                     {Fd::OtgTrigaCntl_OtgTrigaClear, 1}});
}

AmdDisplayStatus AmdDisplayOtg::manual_trigger(uint32_t otg) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (group_ == G::Dcn1) {
    const S status = amd_update_field(registers_, Fd::OtgManualFlowControl_ManualFlowControl, otg, 1);
    if (status != S::Ok) [[unlikely]] return status;
    return amd_update_field(registers_, Fd::OtgManualFlowControl_ManualFlowControl, otg, 0);
  }
  return amd_update_field(registers_, Fd::OtgTrigaManualTrig_OtgTrigaManualTrig, otg, 1);   // a self-clearing pulse
}

AmdDisplayStatus AmdDisplayOtg::set_static_screen(uint32_t otg, uint32_t event_mask, uint32_t frames) {
  if ((event_mask & kStaticScreenForbiddenEvent) != 0 || frames > 0xFF) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::OtgStaticScreenControl_OtgStaticScreenEventMask, event_mask)) [[unlikely]]
    return registers_.has_field(Fd::OtgStaticScreenControl_OtgStaticScreenEventMask) ? S::BadArgument : S::MissingRegister;
  return amd_update(registers_, R::OtgStaticScreenControl, otg,
                    {{Fd::OtgStaticScreenControl_OtgStaticScreenEventMask, event_mask}, {Fd::OtgStaticScreenControl_OtgStaticScreenFrameCount, frames}});
}

AmdDisplayStatus AmdDisplayOtg::set_odm(uint32_t otg, ArrayView<const uint8_t> opps, uint32_t h_active, uint32_t segment_width,
                                        uint32_t last_segment_width) {
  const uint32_t count = uint32_t(opps.size());
  if (group_ == G::None || group_ == G::Dcn1) [[unlikely]] return S::NotSupported;
  if (count < 2 || count > 4 || (count == 3 && !three_to_one_allowed(group_)) || (count == 4 && group_ == G::Dcn2)) [[unlikely]]
    return S::BadArgument;
  if (segment_width == 0 || (count == 3 && last_segment_width == 0)) [[unlikely]] return S::BadArgument;
  for (uint32_t i = 0; i < count; ++i) {
    for (uint32_t j = i + 1; j < count; ++j) {
      if (opps[i] == opps[j]) [[unlikely]] return S::BadArgument;
    }
  }
  const uint32_t memories = amd_display_odm_memory_mask(version_, opps, h_active);
  if (memories == 0) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::OptcMemoryConfig_OptcMemSel, memories) || !amd_fits(registers_, Fd::OptcWidthControl_OptcSegmentWidth, segment_width))
      [[unlikely]]
    return registers_.has_field(Fd::OptcMemoryConfig_OptcMemSel) ? S::BadArgument : S::MissingRegister;

  S status = amd_update_field(registers_, Fd::OptcMemoryConfig_OptcMemSel, otg, memories);
  if (status != S::Ok) [[unlikely]] return status;
  AmdFieldValue sources[5] = {{Fd::OptcDataSourceSelect_OptcNumOfInputSegment, count - 1}};
  uint32_t fields = 1;
  for (uint32_t seg = 0; seg < 4; ++seg) {
    if (seg < count) {
      sources[fields++] = {kSegSrc[seg], opps[seg]};
    } else if (registers_.has_field(kSegSrc[seg])) {
      sources[fields++] = {kSegSrc[seg], kNoSource};
    }
  }
  if (!registers_.update(R::OptcDataSourceSelect, otg, sources, fields)) [[unlikely]] return S::MissingRegister;
  if ((status = amd_update_field(registers_, Fd::OptcWidthControl_OptcSegmentWidth, otg, segment_width)) != S::Ok) [[unlikely]] return status;
  if (count == 3) {
    if (!amd_fits(registers_, Fd::OptcWidthControl2_OptcSegmentWidthLast, last_segment_width)) [[unlikely]]
      return registers_.has_field(Fd::OptcWidthControl2_OptcSegmentWidthLast) ? S::BadArgument : S::MissingRegister;
    if ((status = amd_update_field(registers_, Fd::OptcWidthControl2_OptcSegmentWidthLast, otg, last_segment_width)) != S::Ok) [[unlikely]]
      return status;
  }
  if (group_ == G::Dcn2) return amd_update_field(registers_, Fd::OtgHTimingCntl_OtgHTimingDivBy2, otg, 1);
  return amd_update_field(registers_, Fd::OtgHTimingCntl_OtgHTimingDivMode, otg, count == 2 ? 1 : 3);
}

AmdDisplayStatus AmdDisplayOtg::set_dsc(uint32_t otg, uint32_t dsc_mode, uint32_t bytes_per_pixel_u3_28, uint32_t slice_width) {
  if (dsc_mode > 2) [[unlikely]] return S::BadArgument;
  if (!registers_.has_field(Fd::OptcDataFormatControl_OptcDscMode)) [[unlikely]] return S::MissingRegister;
  if (!amd_fits(registers_, Fd::OptcBytesPerPixel_OptcDscBytesPerPixel, bytes_per_pixel_u3_28) ||
      !amd_fits(registers_, Fd::OptcWidthControl_OptcDscSliceWidth, slice_width)) [[unlikely]]
    return S::BadArgument;
  S status = amd_update_field(registers_, Fd::OptcDataFormatControl_OptcDscMode, otg, dsc_mode);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::OptcBytesPerPixel_OptcDscBytesPerPixel, otg, bytes_per_pixel_u3_28);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::OptcWidthControl_OptcDscSliceWidth, otg, slice_width);
  return status;
}

AmdDisplayStatus AmdDisplayOtg::synchronize(uint32_t slave, uint32_t master, bool master_vsync_negative, uint64_t timeout_us) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (slave == master || !registers_.has(R::OtgControl, master)) [[unlikely]] return S::BadArgument;
  S status = amd_update(registers_, R::OtgTrigaCntl, slave,
                        {{Fd::OtgTrigaCntl_OtgTrigaSourceSelect, kTrigSourceOtherVsync},
                         {Fd::OtgTrigaCntl_OtgTrigaSourcePipeSelect, master},
                         {Fd::OtgTrigaCntl_OtgTrigaRisingEdgeDetectCntl, master_vsync_negative ? 0u : 1u},
                         {Fd::OtgTrigaCntl_OtgTrigaFallingEdgeDetectCntl, master_vsync_negative ? 1u : 0u}});
  if (status != S::Ok) [[unlikely]] return status;
  if ((status = amd_update_field(registers_, Fd::OtgForceCountNowCntl_OtgForceCountNowMode, slave, kForceCountAtTriggerA)) != S::Ok) [[unlikely]]
    return status;
  const S occurred = amd_poll(registers_, Fd::OtgForceCountNowCntl_OtgForceCountNowOccurred, slave, 1, time_, timeout_us, 1);
  // Clear whatever happened, so that a failed synchronisation does not leave the slave resetting at every master vsync.
  status = amd_update_field(registers_, Fd::OtgTrigaCntl_OtgTrigaClear, slave, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::OtgForceCountNowCntl_OtgForceCountNowClear, slave, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::OtgForceCountNowCntl_OtgForceCountNowMode, slave, 0);
  if (status != S::Ok) [[unlikely]] return status;
  return occurred;
}

AmdDisplayStatus AmdDisplayOtg::set_interrupt(uint32_t otg, AmdDisplayOtgInterrupt which, bool enable) {
  switch (which) {
    case AmdDisplayOtgInterrupt::VStartup:
      return amd_update_field(registers_, Fd::OtgGlobalSyncStatus_VstartupIntEn, otg, enable ? 1 : 0);
    case AmdDisplayOtgInterrupt::VUpdateNoLock:
      return amd_update_field(registers_, Fd::OtgGlobalSyncStatus_VupdateNoLockIntEn, otg, enable ? 1 : 0);
    case AmdDisplayOtgInterrupt::VerticalLine0:
      return amd_update_field(registers_, Fd::OtgVerticalInterrupt0Control_OtgVerticalInterrupt0IntEnable, otg, enable ? 1 : 0);
  }
  return S::BadArgument;
}

AmdDisplayStatus AmdDisplayOtg::acknowledge_interrupt(uint32_t otg, AmdDisplayOtgInterrupt which) {
  switch (which) {
    case AmdDisplayOtgInterrupt::VStartup:
      return amd_update_field(registers_, Fd::OtgGlobalSyncStatus_VstartupEventClear, otg, 1);
    case AmdDisplayOtgInterrupt::VUpdateNoLock:
      return amd_update_field(registers_, Fd::OtgGlobalSyncStatus_VupdateNoLockEventClear, otg, 1);
    case AmdDisplayOtgInterrupt::VerticalLine0:
      return amd_update_field(registers_, Fd::OtgVerticalInterrupt0Control_OtgVerticalInterrupt0Clear, otg, 1);
  }
  return S::BadArgument;
}

AmdDisplayStatus AmdDisplayOtg::set_vertical_line0(uint32_t otg, uint32_t line_start, uint32_t line_end) {
  if (line_end < line_start) [[unlikely]] return S::BadArgument;
  if (!amd_fits(registers_, Fd::OtgVerticalInterrupt0Position_OtgVerticalInterrupt0LineStart, line_start) ||
      !amd_fits(registers_, Fd::OtgVerticalInterrupt0Position_OtgVerticalInterrupt0LineEnd, line_end)) [[unlikely]]
    return registers_.has_field(Fd::OtgVerticalInterrupt0Position_OtgVerticalInterrupt0LineStart) ? S::BadArgument : S::MissingRegister;
  return amd_update(registers_, R::OtgVerticalInterrupt0Position, otg,
                    {{Fd::OtgVerticalInterrupt0Position_OtgVerticalInterrupt0LineStart, line_start},
                     {Fd::OtgVerticalInterrupt0Position_OtgVerticalInterrupt0LineEnd, line_end}});
}

AmdDisplayStatus AmdDisplayOtg::position(uint32_t otg, uint32_t* horizontal, uint32_t* vertical) {
  uint32_t raw = 0;
  if (!registers_.read(R::OtgStatusPosition, otg, &raw)) [[unlikely]] return S::MissingRegister;
  *horizontal = registers_.field(Fd::OtgStatusPosition_OtgHorzCount).take(raw);
  *vertical = registers_.field(Fd::OtgStatusPosition_OtgVertCount).take(raw);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOtg::frame_count(uint32_t otg, uint32_t* count) {
  return registers_.read_field(Fd::OtgStatusFrameCount_OtgFrameCount, otg, count) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayOtg::moving(uint32_t otg, uint64_t frame_us, bool* moves) {
  uint32_t h0 = 0, v0 = 0, f0 = 0, h1 = 0, v1 = 0, f1 = 0;
  S status = position(otg, &h0, &v0);
  if (status == S::Ok) status = frame_count(otg, &f0);
  if (status != S::Ok) [[unlikely]] return status;
  time_.delay_us(frame_us);
  status = position(otg, &h1, &v1);
  if (status == S::Ok) status = frame_count(otg, &f1);
  if (status != S::Ok) [[unlikely]] return status;
  *moves = (h0 != h1) | (v0 != v1) | (f0 != f1);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOtg::underflow(uint32_t otg, bool* occurred) {
  uint32_t value = 0;
  if (!registers_.read_field(Fd::OptcInputGlobalControl_OptcUnderflowOccurredStatus, otg, &value)) [[unlikely]] return S::MissingRegister;
  *occurred = value != 0;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayOtg::clear_underflow(uint32_t otg) {
  return amd_update_field(registers_, Fd::OptcInputGlobalControl_OptcUnderflowClear, otg, 1);
}

}  // namespace hardware::amd_display
