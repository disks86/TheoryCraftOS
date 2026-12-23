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
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayHubbub.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;
using V = AmdDisplayVersion;

constexpr uint32_t kMinRefKhz = 20'000, kMaxRefKhz = 50'000;   // 7.2 step 4
constexpr uint32_t kRefDivHalf = 2;
constexpr uint32_t kSatLevelUs = 60;
constexpr uint32_t kMinReqOutstandDcn20 = 180, kMinReqOutstandDcn201 = 68, kMinReqOutstandDcn30 = 0x1FF;
constexpr uint32_t kDetDepthDcn32 = 0x47F;
constexpr uint32_t kReserved64BUnit = 32, kReservedZsUnit = 128;
// The document gives no limit for the DET / compressed buffer size waits; 1 us x 100000 as the other DCHUB waits.
constexpr uint64_t kSizePollUs = 1, kSizeTimeoutUs = 100'000;

}  // namespace

uint32_t amd_display_watermark_value(uint32_t ns, uint32_t refclk_khz, uint32_t bits) {
  const uint64_t value = uint64_t(ns) * refclk_khz / 1'000'000u;
  const uint64_t limit = bits >= 32 ? 0xFFFF'FFFFull : (1ull << bits) - 1;
  return uint32_t(value < limit ? value : limit);
}

AmdDisplayStatus AmdDisplayHubbub::reference_clock(uint32_t dccg_reference_khz, uint32_t* dchub_reference_khz) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  uint32_t refclk_en = 0, enabled = 0, refdiv = 0;
  // REFCLK_CNTL is gone from the DCN 3.1+ companions: there the DCCG reference has no other source to check.
  if (registers_.has(R::RefclkCntl, 0) && !registers_.read_field(Fd::RefclkCntl_RefclkClockEn, 0, &refclk_en)) [[unlikely]]
    return S::MissingRegister;
  if (!registers_.read_field(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerEnable, 0, &enabled)) [[unlikely]] return S::MissingRegister;
  if (!registers_.read_field(Fd::DchubbubGlobalTimerCntl_DchubbubGlobalTimerRefdiv, 0, &refdiv)) [[unlikely]] return S::MissingRegister;
  if (refclk_en != 0 || enabled == 0) [[unlikely]] return S::Failed;
  const uint32_t khz = refdiv == kRefDivHalf ? dccg_reference_khz / 2 : dccg_reference_khz;
  if (khz < kMinRefKhz || khz > kMaxRefKhz) [[unlikely]] return S::Failed;
  *dchub_reference_khz = khz;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubbub::set_watermarks(ArrayView<const AmdDisplayWatermarks> sets, uint32_t refclk_khz) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (refclk_khz == 0 || sets.size() > registers_.instance_count(R::DchubbubWmDataUrgency)) [[unlikely]] return S::BadArgument;
  const bool uclk = registers_.has_field(Fd::DchubbubWmUclkPstateChange_DchubbubArbUclkPstateChangeWatermarkL);
  for (uint32_t set = 0; set < sets.size(); ++set) {
    const AmdDisplayWatermarks& w = sets[set];
    struct Entry {
      AmdDisplayField field;
      uint32_t ns;
    };
    const Entry entries[] = {
        {Fd::DchubbubWmDataUrgency_DchubbubArbDataUrgencyWatermarkL, w.urgent_ns},
        {Fd::DchubbubWmPteMetaUrgency_DchubbubArbPteMetaUrgencyWatermarkL, w.pte_meta_urgent_ns},
        {Fd::DchubbubWmSrEnter_DchubbubArbAllowSrEnterWatermarkL, w.sr_enter_ns},
        {Fd::DchubbubWmSrExit_DchubbubArbAllowSrExitWatermarkL, w.sr_exit_ns},
        {uclk ? Fd::DchubbubWmUclkPstateChange_DchubbubArbUclkPstateChangeWatermarkL
              : Fd::DchubbubWmDramClkChange_DchubbubArbAllowDramClkChangeWatermarkL,
         w.dram_clock_change_ns},
        {Fd::DchubbubWmFclkPstateChange_DchubbubArbFclkPstateChangeWatermarkL, w.fclk_pstate_change_ns},
        {Fd::DchubbubWmUsrRetraining_DchubbubArbUsrRetrainingWatermarkL, w.usr_retraining_ns},
        {Fd::DchubbubWmRefcycPerTripToMemory_DchubbubArbRefcycPerTripToMemoryL, w.refcyc_per_trip_to_memory_ns},
    };
    for (const Entry& e : entries) {
      const driver::RegisterField place = registers_.field(e.field);
      if (place.bits == 0) {
        if (e.ns != 0) [[unlikely]] return S::NotSupported;
        continue;
      }
      const AmdDisplayReg reg = kAmdDisplayFieldRegister[uint32_t(e.field)];
      if (!registers_.has(reg, set)) {
        if (e.ns != 0) [[unlikely]] return S::NotSupported;   // a set this watermark lacks
        continue;
      }
      const S status = amd_update_field(registers_, e.field, set, amd_display_watermark_value(e.ns, refclk_khz, place.bits));
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  if (group_ == G::Dcn1) {
    // Edge-triggered request.
    S status = amd_update_field(registers_, Fd::DchubbubArbWatermarkChangeCntl_DchubbubArbWatermarkChangeRequest, 0, 0);
    if (status != S::Ok) [[unlikely]] return status;
    return amd_update_field(registers_, Fd::DchubbubArbWatermarkChangeCntl_DchubbubArbWatermarkChangeRequest, 0, 1);
  }
  return amd_update_field(registers_, Fd::DchubbubArbWatermarkChangeCntl_DchubbubArbWatermarkChangeDoneInterruptDisable, 0, 1);
}

AmdDisplayStatus AmdDisplayHubbub::init_arbiter(uint32_t refclk_khz) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (refclk_khz == 0) [[unlikely]] return S::BadArgument;
  // 60 us at the reference clock: 60 x MHz.
  S status = amd_update_field(registers_, Fd::DchubbubArbSatLevel_DchubbubArbSatLevel, 0, kSatLevelUs * refclk_khz / 1000u);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t min_req = 0;
  if (version_ == V::Dcn20) min_req = kMinReqOutstandDcn20;
  else if (version_ == V::Dcn201) min_req = kMinReqOutstandDcn201;
  else if (amd_dcn_at_least_30(group_)) min_req = kMinReqOutstandDcn30;
  else return S::Ok;   // DCN 1.x and 2.1: the document gives no value
  return amd_update_field(registers_, Fd::DchubbubArbDfReqOutstand_DchubbubArbMinReqOutstand, 0, min_req);
}

AmdDisplayStatus AmdDisplayHubbub::set_det(uint32_t pipe, uint32_t segments) {
  if (!amd_dcn_at_least_31(group_)) [[unlikely]] return S::NotSupported;
  if (!amd_fits(registers_, Fd::DchubbubDetCtrl_Det0Size, segments)) [[unlikely]] return S::BadArgument;
  const S status = amd_update_field(registers_, Fd::DchubbubDetCtrl_Det0Size, pipe, segments);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_poll(registers_, Fd::DchubbubDetCtrl_Det0SizeCurrent, pipe, segments, time_, kSizeTimeoutUs, kSizePollUs);
}

AmdDisplayStatus AmdDisplayHubbub::set_compbuf(uint32_t segments) {
  if (!amd_dcn_at_least_31(group_)) [[unlikely]] return S::NotSupported;
  if (!amd_fits(registers_, Fd::DchubbubCompbufCtrl_CompbufSize, segments)) [[unlikely]] return S::BadArgument;
  const S status = amd_update_field(registers_, Fd::DchubbubCompbufCtrl_CompbufSize, 0, segments);
  if (status != S::Ok) [[unlikely]] return status;
  return amd_poll(registers_, Fd::DchubbubCompbufCtrl_CompbufSizeCurrent, 0, segments, time_, kSizeTimeoutUs, kSizePollUs);
}

AmdDisplayStatus AmdDisplayHubbub::set_buffers(ArrayView<const uint32_t> det_segments, uint32_t compbuf_segments) {
  if (!amd_dcn_at_least_31(group_)) [[unlikely]] return S::NotSupported;
  if (det_segments.size() > registers_.instance_count(R::DchubbubDetCtrl)) [[unlikely]] return S::BadArgument;
  for (const uint32_t d : det_segments) {
    if (!amd_fits(registers_, Fd::DchubbubDetCtrl_Det0Size, d)) [[unlikely]] return S::BadArgument;
  }
  if (!amd_fits(registers_, Fd::DchubbubCompbufCtrl_CompbufSize, compbuf_segments)) [[unlikely]] return S::BadArgument;
  uint32_t compbuf_now = 0;
  if (!registers_.read_field(Fd::DchubbubCompbufCtrl_CompbufSizeCurrent, 0, &compbuf_now)) [[unlikely]] return S::MissingRegister;
  // Shrink first (the compressed buffer, then the DETs), then grow (the DETs, then the compressed buffer last).
  S status = S::Ok;
  if (compbuf_segments < compbuf_now) {
    status = set_compbuf(compbuf_segments);
    if (status != S::Ok) [[unlikely]] return status;
  }
  for (uint32_t pass = 0; pass < 2; ++pass) {
    for (uint32_t pipe = 0; pipe < det_segments.size(); ++pipe) {
      uint32_t now = 0;
      if (!registers_.read_field(Fd::DchubbubDetCtrl_Det0SizeCurrent, pipe, &now)) [[unlikely]] return S::MissingRegister;
      const uint32_t want = det_segments[pipe];
      const bool shrink = want < now;
      if (want == now || shrink != (pass == 0)) continue;
      status = set_det(pipe, want);
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  if (compbuf_segments > compbuf_now) return set_compbuf(compbuf_segments);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayHubbub::set_compbuf_reserved(uint32_t bytes) {
  if (!(uint8_t(group_) >= uint8_t(G::Dcn32))) [[unlikely]] return S::NotSupported;
  const uint32_t b64 = bytes / kReserved64BUnit, zs = bytes / kReservedZsUnit;
  if (!amd_fits(registers_, Fd::DchubbubCompbufReservedSpace_CompbufReservedSpace64b, b64) ||
      !amd_fits(registers_, Fd::DchubbubCompbufReservedSpace_CompbufReservedSpaceZs, zs)) [[unlikely]] {
    return S::BadArgument;
  }
  const S status = amd_update(registers_, R::DchubbubCompbufReservedSpace, 0,
                              {{Fd::DchubbubCompbufReservedSpace_CompbufReservedSpace64b, b64},
                               {Fd::DchubbubCompbufReservedSpace_CompbufReservedSpaceZs, zs}});
  if (status != S::Ok || group_ != G::Dcn32) return status;
  return amd_update_field(registers_, Fd::DchubbubDebugCtrl0_DetDepth, 0, kDetDepthDcn32);
}

AmdDisplayStatus AmdDisplayHubbub::force_self_refresh(bool force, bool allow) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  return amd_update(registers_, R::DchubbubArbDramStateCntl, 0,
                    {{Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceValue, allow ? 1u : 0u},
                     {Fd::DchubbubArbDramStateCntl_DchubbubArbAllowSelfRefreshForceEnable, force ? 1u : 0u}});
}

AmdDisplayStatus AmdDisplayHubbub::force_pstate(bool force, bool allow) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  return amd_update(registers_, R::DchubbubArbDramStateCntl, 0,
                    {{Fd::DchubbubArbDramStateCntl_DchubbubArbAllowPstateChangeForceValue, allow ? 1u : 0u},
                     {Fd::DchubbubArbDramStateCntl_DchubbubArbAllowPstateChangeForceEnable, force ? 1u : 0u}});
}

}  // namespace hardware::amd_display
