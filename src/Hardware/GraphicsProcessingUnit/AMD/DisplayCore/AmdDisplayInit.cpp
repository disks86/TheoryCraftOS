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
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayInit.hpp"

namespace hardware::amd_display {

namespace {

using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using S = AmdDisplayStatus;
using G = AmdDcnGroup;

constexpr uint32_t kFirstVga = 1, kLastVga = 4;          // D1..D4VGA_CONTROL (instances numbered as the names)
constexpr uint32_t kDoubleBufferVupdate = 2;            // *_DBUF_UPDATE_MODE = 2: latch at VUPDATE
// The document gives no limit for OTG_CURRENT_BLANK_STATE (8.1, DCN 1.0); 1 us x 100000 as the other display waits.
constexpr uint64_t kBlankPollUs = 1, kBlankTimeoutUs = 100'000;
constexpr uint32_t kOdmSources = 4;

[[nodiscard]] S from_clock(ClockStatus status) {
  switch (status) {
    case ClockStatus::Ok: return S::Ok;
    case ClockStatus::NotSupported: return S::NotSupported;
    case ClockStatus::MissingRegister: return S::MissingRegister;
    case ClockStatus::BadArgument: return S::BadArgument;
    case ClockStatus::Timeout: return S::Timeout;
    default: return S::Failed;
  }
}

}  // namespace

AmdDisplayStatus AmdDisplayInit::release_vga(bool* released) {
  *released = false;
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  bool any = false;
  for (uint32_t n = kFirstVga; n <= kLastVga; ++n) {
    uint32_t enabled = 0;
    if (!registers_.has(R::DVgaControl, n)) continue;
    if (!registers_.read_field(Fd::DVgaControl_DNVgaModeEnable, n, &enabled)) [[unlikely]] return S::MissingRegister;
    any |= enabled != 0;
  }
  if (!any) return S::Ok;
  for (uint32_t n = kFirstVga; n <= kLastVga; ++n) {
    if (!registers_.has(R::DVgaControl, n)) continue;
    if (!registers_.write(R::DVgaControl, n, 0)) [[unlikely]] return S::MissingRegister;
  }
  S status = amd_update_field(registers_, Fd::VgaTestControl_VgaTestEnable, 0, 1);
  if (status != S::Ok) [[unlikely]] return status;
  status = amd_update_field(registers_, Fd::VgaTestControl_VgaTestRenderStart, 0, 1);
  if (status != S::Ok) [[unlikely]] return status;
  *released = true;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayInit::allow_power_gating() {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const Fd forceon = registers_.has_field(Fd::DomainPgConfig_DomainNPowerForceon) ? Fd::DomainPgConfig_DomainNPowerForceon
                                                                                  : Fd::DomainPgConfig_DomainPowerForceon;
  if (!registers_.has_field(forceon)) [[unlikely]] return S::MissingRegister;
  uint32_t request = 0;
  const bool around = group_ == G::Dcn2 && registers_.read_field(Fd::DcIpRequestCntl_IpRequestEn, 0, &request) && request == 0;
  if (around) {
    const S status = amd_update_field(registers_, Fd::DcIpRequestCntl_IpRequestEn, 0, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // The DOMAIN<n>_PG_CONFIG instances are numbered by domain; walk every number the table can hold.
  constexpr uint32_t kMaxDomains = 32;
  for (uint32_t d = 0; d < kMaxDomains; ++d) {
    if (!registers_.has(R::DomainPgConfig, d)) continue;
    const S status = amd_update_field(registers_, forceon, d, 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (around) return amd_update_field(registers_, Fd::DcIpRequestCntl_IpRequestEn, 0, 0);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayInit::blank_running_otg(uint32_t otg, const AmdDisplayInitOptions& options, uint32_t* opps) {
  *opps = 0;
  if (group_ == G::Dcn1) {
    S status = otg_.lock(otg);
    if (status != S::Ok) [[unlikely]] return status;
    status = otg_.set_blank(otg, true);
    if (status != S::Ok) [[unlikely]] return status;
    return amd_poll(registers_, Fd::OtgBlankControl_OtgCurrentBlankState, otg, 1, time_, kBlankTimeoutUs, kBlankPollUs);
  }
  // DCN 2+: the OTG's OPP sources and active size, a solid black DPG on each, then the lock.
  uint32_t segments = 0, start = 0, end = 0, vstart = 0, vend = 0;
  if (!registers_.read_field(Fd::OptcDataSourceSelect_OptcNumOfInputSegment, otg, &segments)) [[unlikely]] return S::MissingRegister;
  if (!registers_.read_field(Fd::OtgHBlankStartEnd_OtgHBlankStart, otg, &start) ||
      !registers_.read_field(Fd::OtgHBlankStartEnd_OtgHBlankEnd, otg, &end) ||
      !registers_.read_field(Fd::OtgVBlankStartEnd_OtgVBlankStart, otg, &vstart) ||
      !registers_.read_field(Fd::OtgVBlankStartEnd_OtgVBlankEnd, otg, &vend)) [[unlikely]] {
    return S::MissingRegister;
  }
  // BLANK_START - BLANK_END = active + borders (12.2.1).
  const uint32_t width = start > end ? start - end : 0, height = vstart > vend ? vstart - vend : 0;
  const uint32_t count = segments + 1;
  if (count > kOdmSources || width == 0 || height == 0) [[unlikely]] return S::Failed;
  const Fd sources[kOdmSources] = {Fd::OptcDataSourceSelect_OptcSeg0SrcSel, Fd::OptcDataSourceSelect_OptcSeg1SrcSel,
                                   Fd::OptcDataSourceSelect_OptcSeg2SrcSel, Fd::OptcDataSourceSelect_OptcSeg3SrcSel};
  const uint32_t slice = width / count;
  for (uint32_t i = 0; i < count; ++i) {
    uint32_t opp = 0;
    if (!registers_.read_field(sources[i], otg, &opp)) [[unlikely]] return S::MissingRegister;
    if (opp == kAmdMpcNone || opp >= 32) continue;
    AmdDisplayDpgSlice dpg;
    dpg.width = slice;
    dpg.height = height;
    dpg.x_offset = slice * i;
    S status = opp_.blank_with_black(opp, dpg, options.black);
    if (status != S::Ok) [[unlikely]] return status;
    status = opp_.wait_pattern_update(opp);
    if (status != S::Ok) [[unlikely]] return status;
    *opps |= 1u << opp;
  }
  return otg_.lock(otg);
}

AmdDisplayStatus AmdDisplayInit::gate(PgBlock block, uint32_t instance, bool* gated) {
  *gated = false;
  const int32_t domain = amd_display_pg_domain(version_, block, instance);
  // No domain on this version, or one its companion does not list (DCN 2.1 has no DSC domains 16..21: "where present", 7.2 step 7).
  if (domain < 0 || !registers_.has(R::DomainPgConfig, uint32_t(domain))) return S::Ok;
  const S status = from_clock(clocks_.power_gate_block(block, instance, true));
  *gated = status == S::Ok;
  return status;
}

AmdDisplayStatus AmdDisplayInit::reset_pipes(const AmdDisplayInitOptions& options, AmdDisplayInitReport* report) {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const uint32_t otgs = registers_.instance_count(R::OtgControl);
  const uint32_t pipes = registers_.instance_count(R::DchubpCntl);
  if (otgs == 0 || pipes == 0) [[unlikely]] return S::MissingRegister;

  // 8.1.
  for (uint32_t otg = 0; otg < otgs; ++otg) {
    bool on = false;
    S status = otg_.running(otg, &on);
    if (status != S::Ok) [[unlikely]] return status;
    if (!on) continue;
    uint32_t opps = 0;
    status = blank_running_otg(otg, options, &opps);
    if (status != S::Ok) [[unlikely]] return status;
    report->running_otgs |= 1u << otg;
    report->running_opps |= opps;
  }
  // 8.2: DET sizes to 0 (DCN 3.1+).
  if (amd_dcn_at_least_31(group_)) {
    const uint32_t dets = registers_.instance_count(R::DchubbubDetCtrl);
    for (uint32_t pipe = 0; pipe < dets; ++pipe) {
      const S status = hubbub_.set_det(pipe, 0);
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  // 8.3 (every MPCC is out of every tree after this, which is the disconnect of 8.4).
  S status = mpc_.init();
  if (status != S::Ok) [[unlikely]] return status;
  // 8.4.
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    status = hubp_.blank(pipe);
    if (status != S::Ok) [[unlikely]] return status;
  }
  for (uint32_t otg = 0; otg < otgs; ++otg) {
    if ((report->running_otgs >> otg & 1u) == 0) continue;
    status = otg_.unlock(otg);
    if (status != S::Ok) [[unlikely]] return status;
  }
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    if (registers_.has(R::MpccStatus, pipe)) {
      status = mpc_.wait_idle(pipe);
      if (status != S::Ok) [[unlikely]] return status;
    }
    status = hubp_.set_clock(pipe, false);
    if (status != S::Ok) [[unlikely]] return status;
    status = dpp_.set_clock(pipe, false);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // No plane uses any OPP now: every OPP pipe clock off.
  const uint32_t opps = registers_.instance_count(R::OppPipeControl);
  for (uint32_t opp = 0; opp < opps; ++opp) {
    status = opp_.set_pipe_clock(opp, false);
    if (status != S::Ok) [[unlikely]] return status;
  }
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    bool hubp_gated = false, dpp_gated = false;
    status = gate(PgBlock::Dpp, pipe, &dpp_gated);
    if (status != S::Ok) [[unlikely]] return status;
    status = gate(PgBlock::Hubp, pipe, &hubp_gated);
    if (status != S::Ok) [[unlikely]] return status;
    if (hubp_gated || dpp_gated) report->gated_pipes |= 1u << pipe;
  }
  // 8.5.
  for (uint32_t otg = 0; otg < otgs; ++otg) {
    if ((report->running_otgs >> otg & 1u) == 0) continue;
    if (amd_dcn_at_least_30(group_)) {
      status = amd_update_field(registers_, Fd::OtgDoubleBufferControl_OtgDrrTimingDbufUpdateMode, otg, kDoubleBufferVupdate);
    } else {
      status = amd_update(registers_, R::OtgDoubleBufferControl, otg,
                          {{Fd::OtgDoubleBufferControl_OtgBlankDataDoubleBufferEn, 1},
                           {Fd::OtgDoubleBufferControl_OtgRangeTimingDbufUpdateMode, kDoubleBufferVupdate}});
    }
    if (status != S::Ok) [[unlikely]] return status;
    status = amd_update_field(registers_, Fd::OptcInputGlobalControl_OptcUnderflowClear, otg, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 8.6: gate every DSC that is not feeding a running OTG.
  const uint32_t dscs = registers_.instance_count(R::DscTopControl);
  for (uint32_t dsc = 0; dsc < dscs; ++dsc) {
    uint32_t clock = 0, forward = 0, source = 0;
    if (!registers_.read_field(Fd::DscTopControl_DscClockEn, dsc, &clock) ||
        !registers_.read_field(Fd::DscrmDscForwardConfig_DscrmDscForwardEn, dsc, &forward) ||
        !registers_.read_field(Fd::DscrmDscForwardConfig_DscrmDscOppPipeSource, dsc, &source)) [[unlikely]] {
      return S::MissingRegister;
    }
    const bool feeding = clock != 0 && forward != 0 && source < 32 && (report->running_opps >> source & 1u) != 0;
    if (feeding) continue;
    bool gated = false;
    status = gate(PgBlock::Dsc, dsc, &gated);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 8.7.
  if (options.stutter_disabled) return hubbub_.force_self_refresh(true, false);
  return hubbub_.force_self_refresh(false, false);
}

AmdDisplayStatus AmdDisplayInit::enable_clock_gating() {
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  const R gates[] = {R::DccgGateDisableCntl,  R::DccgGateDisableCntl2, R::DccgGateDisableCntl3,
                     R::DccgGateDisableCntl4, R::DccgGateDisableCntl5, R::DccgGateDisableCntl6};
  if (!registers_.has(R::DccgGateDisableCntl, 0)) [[unlikely]] return S::MissingRegister;
  for (const R reg : gates) {
    if (!registers_.has(reg, 0)) continue;
    if (!registers_.write(reg, 0, 0)) [[unlikely]] return S::MissingRegister;
  }
  return amd_update_field(registers_, Fd::DcfclkCntl_DcfclkGateDis, 0, 0);
}

AmdDisplayStatus AmdDisplayInit::init(const AmdDisplayInitOptions& options, AmdDisplayInitReport* report) {
  *report = AmdDisplayInitReport{};
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  if (!options.vbios_accelerated) {
    bool released = false;
    const S status = release_vga(&released);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (options.dccg_reference_khz != 0) {
    const S status = hubbub_.reference_clock(options.dccg_reference_khz, &report->dchub_reference_khz);
    if (status != S::Ok) [[unlikely]] return status;
  }
  S status = allow_power_gating();
  if (status != S::Ok) [[unlikely]] return status;
  if (!options.seamless_boot) {
    status = reset_pipes(options, report);
    if (status != S::Ok) [[unlikely]] return status;
  }
  status = enable_clock_gating();
  if (status != S::Ok) [[unlikely]] return status;
  // DCN 3.0+: SAT level and MIN_REQ_OUTSTAND in the same slot (the compressed buffer is sized with the pipes, set_buffers()).
  if (amd_dcn_at_least_30(group_) && report->dchub_reference_khz != 0) return hubbub_.init_arbiter(report->dchub_reference_khz);
  return S::Ok;
}

}  // namespace hardware::amd_display
