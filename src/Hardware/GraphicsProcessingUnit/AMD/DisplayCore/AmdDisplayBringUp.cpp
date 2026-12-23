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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayBringUp.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;
using G = AmdDcnGroup;
using R = AmdDisplayReg;
using Fd = AmdDisplayField;
using V = AmdDisplayVersion;

constexpr uint32_t kBlankPollUs = 1, kBlankPolls = 100000;
constexpr uint32_t kPteChunk = 4, kPteMaxRequests = 255;
constexpr uint32_t kMaxDigs = 8, kMaxPipes = 6, kMaxHpd = 6;
constexpr uint32_t kDpstreamPipes = 4;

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

[[nodiscard]] bool dce11(V v) { return v == V::Dce110 || v == V::Dce112 || v == V::Dce1122; }

[[nodiscard]] S check_dmcu(const AmdDisplayBringUpDmcu& d) {
  if (d.dmcu == nullptr || d.loaded_by_psp) return S::Ok;
  if (d.dmcu->check_supported() == S::NotSupported) return S::Ok;   // the part has no DMCU in use
  return d.dmcu->init(d.usb_c_uniphy_mask, d.fractional_pwm);
}

}  // namespace

AmdDisplayStatus amd_display_init_panels(const AmdDisplayBringUpPanels& p) {
  for (AmdDisplayPanel* panel : p.panels) {
    if (panel == nullptr) [[unlikely]] return S::BadArgument;
    S status = panel->init_backlight();
    if (status == S::Ok && p.abm) status = panel->abm_init(p.abm_current_backlight, p.abm_user_level);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

// --- 7.1 ----------------------------------------------------------------------------------------------------------------------------

AmdDisplayStatus AmdDisplayDceInit::init_prefetch() {
  // DCE 11.x only, and only where the companion has the pre-fetch unit.
  if (!dce11(identity_.version) || !registers_.has(R::UnpDvmmPteControl, 0)) return S::Ok;
  S status = amd_update(registers_, R::UnpDvmmPteControl, 0,
                        {{Fd::UnpDvmmPteControl_DvmmUseSinglePte, 0}, {Fd::UnpDvmmPteControl_DvmmPteBufferMode0, 1},
                         {Fd::UnpDvmmPteControl_DvmmPteBufferMode1, 1}});
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t chunk_int = 0, chunk_multiplier = 0;
  if (!registers_.read_field(Fd::DvmmPteReq_HflipPtereqPerChunkInt, 0, &chunk_int) ||
      !registers_.read_field(Fd::DvmmPteReq_HflipPtereqPerChunkMultiplier, 0, &chunk_multiplier)) [[unlikely]]
    return S::MissingRegister;
  if (chunk_int == kPteChunk && chunk_multiplier == kPteChunk) return S::Ok;
  return amd_update(registers_, R::DvmmPteReq, 0,
                    {{Fd::DvmmPteReq_MaxPtereqToIssue, kPteMaxRequests}, {Fd::DvmmPteReq_HflipPtereqPerChunkInt, kPteChunk},
                     {Fd::DvmmPteReq_HflipPtereqPerChunkMultiplier, kPteChunk}});
}

AmdDisplayStatus AmdDisplayDceInit::init_pipe(uint32_t pipe) {
  if (amd_display_is_dcn(identity_.version)) [[unlikely]] return S::NotSupported;
  if (!registers_.has(R::CrtcControl, pipe)) [[unlikely]] return S::BadArgument;
  // The scaler state "reset" of the step is the driver's own bookkeeping: no register is involved.
  if (pipe == 0 && !vbios_.enable_disp_power_gating(1, AmdVbiosPipeGating::Init)) [[unlikely]] return S::Failed;
  if (!vbios_.enable_disp_power_gating(pipe + 1, AmdVbiosPipeGating::Disable)) [[unlikely]] return S::Failed;
  // The table leaves MASTER_UPDATE_MODE at 2. Only some DCE companions list the register; where it is missing there is nothing to undo.
  if (registers_.has(R::CrtcMasterUpdateMode, pipe)) {
    const S status = amd_update_field(registers_, Fd::CrtcMasterUpdateMode_MasterUpdateMode, pipe, 0);
    if (status != S::Ok) [[unlikely]] return status;
  }
  return init_prefetch();
}

AmdDisplayStatus AmdDisplayDceInit::power_memories() {
  // SRAM shut-down off: DC_MEM_GLOBAL_PWR_REQ_DIS = 1 where present; the underlay clock on DCE 11.0.
  if (registers_.has_field(Fd::DcMemGlobalPwrReqCntl_DcMemGlobalPwrReqDis) && registers_.has(R::DcMemGlobalPwrReqCntl, 0)) {
    const S status = amd_update_field(registers_, Fd::DcMemGlobalPwrReqCntl_DcMemGlobalPwrReqDis, 0, 1);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (identity_.version == V::Dce110 && registers_.has(R::DcfevClockControl, 0))
    return amd_update_field(registers_, Fd::DcfevClockControl_DcfevClockEnable, 0, 1);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDceInit::disable_vga_and_blank(uint32_t crtc, bool* blanked) {
  *blanked = false;
  if (!registers_.has(R::CrtcBlankControl, crtc)) [[unlikely]] return S::BadArgument;
  // D<n>VGA_CONTROL with n = crtc + 1: mode, timing select, sync polarity select and overscan colour off.
  if (registers_.has(R::DVgaControl, crtc + 1)) {
    const S status = amd_update(registers_, R::DVgaControl, crtc + 1,
                                {{Fd::DVgaControl_DNVgaModeEnable, 0}, {Fd::DVgaControl_DNVgaTimingSelect, 0},
                                 {Fd::DVgaControl_DNVgaSyncPolaritySelect, 0}, {Fd::DVgaControl_DNVgaOverscanColorEn, 0}});
    if (status != S::Ok) [[unlikely]] return status;
  }
  S status = amd_update_field(registers_, Fd::CrtcDoubleBufferControl_CrtcBlankDataDoubleBufferEn, crtc, 1);
  if (status == S::Ok) status = amd_update_field(registers_, Fd::CrtcBlankControl_CrtcBlankDataEn, crtc, 1);
  if (status != S::Ok) [[unlikely]] return status;
  uint32_t running = 0;
  if (!registers_.read_field(Fd::CrtcControl_CrtcCurrentMasterEnState, crtc, &running)) [[unlikely]] return S::MissingRegister;
  if (running == 0) return S::Ok;   // the blank state only moves on a running CRTC
  status = amd_poll(registers_, Fd::CrtcBlankControl_CrtcCurrentBlankState, crtc, 1, time_, kBlankPollUs * kBlankPolls, kBlankPollUs);
  if (status != S::Ok) [[unlikely]] return status;
  *blanked = true;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayDceInit::init(const AmdDisplayDceInitOptions& o, IAmdDisplayBringUpHooks& hooks, AmdDisplayDceInitReport* report) {
  *report = AmdDisplayDceInitReport{};
  if (amd_display_is_dcn(identity_.version) || identity_.version == V::Unknown) [[unlikely]] return S::NotSupported;
  // 1. Nothing can be programmed without the firmware information table.
  if (o.crystal_khz == 0) [[unlikely]] return S::BadArgument;
  const uint32_t pipes = registers_.instance_count(R::CrtcControl);
  if (pipes == 0 || pipes > kMaxPipes) [[unlikely]] return S::MissingRegister;
  report->pipes = pipes;
  // 2.
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    const S status = init_pipe(pipe);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 3.
  S status = power_memories();
  if (status != S::Ok) [[unlikely]] return status;
  // 4.
  for (const AmdVbiosTransmitter& t : o.transmitters) {
    if (!vbios_.transmitter_control(t, AmdVbiosTransmitterAction::Init)) [[unlikely]] return S::Failed;
  }
  // 5.
  for (uint32_t crtc = 0; crtc < pipes; ++crtc) {
    bool blanked = false;
    status = disable_vga_and_blank(crtc, &blanked);
    if (status != S::Ok) [[unlikely]] return status;
    report->blanked_crtcs |= uint32_t(blanked) << crtc;
  }
  // 6 to 8.
  status = hooks.init_audio();
  if (status == S::Ok) status = amd_display_init_panels(o.panels);
  if (status == S::Ok) status = check_dmcu(o.dmcu);
  if (status != S::Ok) [[unlikely]] return status;
  // 9. DISPCLK through SetDCEClock; watermarks follow per mode set.
  if (o.dispclk_khz != 0 && !vbios_.set_dce_clock(AmdVbiosDceClock::Dispclk, o.dispclk_khz, &report->dispclk_khz)) [[unlikely]]
    return S::Failed;
  return S::Ok;
}

// --- 7.2 ----------------------------------------------------------------------------------------------------------------------------

AmdDisplayStatus AmdDisplayBringUp::init_dccg(bool* s0i3_marker) {
  *s0i3_marker = false;
  if (group_ == G::Dcn2) {
    bool skipped = false;
    const S status = from_clock(clocks_.init_timer_dividers(&skipped));
    *s0i3_marker = skipped;
    return status;
  }
  if (!amd_dcn_at_least_31(group_)) return S::Ok;
  S status = pixel_clock_.init_symclk32();
  if (status != S::Ok) [[unlikely]] return status;
  // DPSTREAMCLK off for every pipe the version has (the per-pipe enable of DCN 3.1.2, EN/SRC_SEL later).
  for (uint32_t pipe = 0; pipe < kDpstreamPipes; ++pipe) {
    status = pixel_clock_.set_dpstreamclk(pipe, false, 0);
    if (status == S::MissingRegister) break;   // fewer pipes than the field table: the rest do not exist
    if (status != S::Ok) [[unlikely]] return status;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayBringUp::golden_init(bool stutter_disabled) {
  const uint32_t pipes = registers_.instance_count(R::OtgControl);
  if (pipes == 0 || pipes > kMaxPipes) [[unlikely]] return S::MissingRegister;
  if (!vbios_.enable_disp_power_gating(1, AmdVbiosPipeGating::Init)) [[unlikely]] return S::Failed;
  for (uint32_t pipe = 0; pipe < pipes; ++pipe) {
    if (!vbios_.enable_disp_power_gating(1 + pipe, AmdVbiosPipeGating::Disable)) [[unlikely]] return S::Failed;
  }
  // The command table may have allowed self-refresh again.
  if (stutter_disabled) return hubbub_.force_self_refresh(true, false);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayBringUp::init_link_encoders(ArrayView<const AmdVbiosTransmitter> transmitters, AmdDisplayBringUpReport* report) {
  for (const AmdVbiosTransmitter& t : transmitters) {
    if (t.dig >= kMaxDigs) [[unlikely]] return S::BadArgument;
    // Note a DIG the firmware lit before the INIT touches the PHY, so its display can be kept.
    bool enabled = false;
    AmdDisplayDigMode mode = AmdDisplayDigMode::DpSst;
    S status = link_encoder_.read_back(t.dig, &enabled, &mode);
    if (status != S::Ok) [[unlikely]] return status;
    if (enabled) {
      report->enabled_digs |= 1u << t.dig;
      bool fec = false;
      if (mode == AmdDisplayDigMode::DpSst || mode == AmdDisplayDigMode::DpMst) {
        status = link_encoder_.fec_active(t.dig, &fec);
        if (status != S::Ok && status != S::MissingRegister) [[unlikely]] return status;   // DCN 1.0 has no FEC
      }
      report->fec_digs |= uint32_t(fec) << t.dig;
    }
    if (!vbios_.transmitter_control(t, AmdVbiosTransmitterAction::Init)) [[unlikely]] return S::Failed;
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayBringUp::blank_dp_streams(AmdDisplayBringUpReport* report) {
  const uint32_t stream_encoders = registers_.instance_count(R::DpVidStreamCntl);
  for (uint32_t dig = 0; dig < kMaxDigs; ++dig) {
    if ((report->enabled_digs & (1u << dig)) == 0) continue;
    bool enabled = false;
    AmdDisplayDigMode mode = AmdDisplayDigMode::DpSst;
    S status = link_encoder_.read_back(dig, &enabled, &mode);
    if (status != S::Ok) [[unlikely]] return status;
    if (!enabled || (mode != AmdDisplayDigMode::DpSst && mode != AmdDisplayDigMode::DpMst)) continue;
    uint32_t front_ends = 0;
    if (!registers_.read_field(Fd::DigBeCntl_DigFeSourceSelect, dig, &front_ends)) [[unlikely]] return S::MissingRegister;
    for (uint32_t se = 0; se < stream_encoders; ++se) {
      if ((front_ends & (1u << se)) == 0) continue;
      status = stream_encoder_.dp_blank(se);
      if (status != S::Ok) [[unlikely]] return status;
      report->blanked_streams |= 1u << se;
    }
  }
  return S::Ok;
}

AmdDisplayStatus AmdDisplayBringUp::power_down_dio_memories() {
  if (!amd_dcn_at_least_30(group_) || !registers_.has(R::DioMemPwrCtrl, 0)) return S::Ok;
  return registers_.write(R::DioMemPwrCtrl, 0, 0) ? S::Ok : S::MissingRegister;
}

AmdDisplayStatus AmdDisplayBringUp::enable_interrupts(uint32_t hpd_pins, bool dmub_outbox) {
  if (hpd_pins >= (1u << kMaxHpd)) [[unlikely]] return S::BadArgument;
  for (uint32_t pin = 0; pin < kMaxHpd; ++pin) {
    if ((hpd_pins & (1u << pin)) == 0) continue;
    S status = interrupts_.set_enabled(AmdDisplayIrqKind::Hpd, pin, true);
    if (status == S::Ok) status = interrupts_.set_enabled(AmdDisplayIrqKind::HpdRx, pin, true);
    if (status != S::Ok) [[unlikely]] return status;
  }
  if (dmub_outbox) return interrupts_.set_enabled(AmdDisplayIrqKind::DmcubOutbox1, 0, true);
  return S::Ok;
}

AmdDisplayStatus AmdDisplayBringUp::bring_up(const AmdDisplayBringUpOptions& o, IAmdDisplayBringUpHooks& hooks, AmdDisplayBringUpReport* report) {
  *report = AmdDisplayBringUpReport{};
  if (group_ == G::None) [[unlikely]] return S::NotSupported;
  // 1.
  S status = hooks.read_clocks();
  if (status != S::Ok) [[unlikely]] return status;
  bool s0i3_marker = false;
  status = init_dccg(&s0i3_marker);
  if (status != S::Ok) [[unlikely]] return status;
  // 2.
  if (!vbios_.accelerated_mode()) {
    status = init_.release_vga(&report->vga_released);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 3. DCN 2.1 (section 16): the golden init runs only when the S0i3 marker is there; elsewhere unless DMUB did an optimised init.
  const bool golden = identity_.version == V::Dcn21 ? s0i3_marker : !o.dmub_optimized_init;
  if (golden) {
    status = golden_init(o.init.stutter_disabled);
    if (status != S::Ok) [[unlikely]] return status;
    report->golden_init = true;
  }
  // 4.
  if (o.init.dccg_reference_khz != 0) {
    status = hubbub_.reference_clock(o.init.dccg_reference_khz, &report->init.dchub_reference_khz);
    if (status != S::Ok) [[unlikely]] return status;
  }
  // 5, 6.
  status = init_link_encoders(o.transmitters, report);
  if (status == S::Ok) status = blank_dp_streams(report);
  if (status != S::Ok) [[unlikely]] return status;
  // 7, 8.
  status = init_.allow_power_gating();
  if (status == S::Ok && !o.init.seamless_boot) status = init_.reset_pipes(o.init, &report->init);
  if (status != S::Ok) [[unlikely]] return status;
  // 9 to 12.
  status = hooks.init_audio();
  if (status == S::Ok) status = amd_display_init_panels(o.panels);
  if (status == S::Ok) status = check_dmcu(o.dmcu);
  if (status == S::Ok) status = power_down_dio_memories();
  if (status != S::Ok) [[unlikely]] return status;
  // 13 and, in the same slot, the DCN 3.0+ arbiter and the DCN 3.2+ MALL/SubVP/FAMS state.
  status = init_.enable_clock_gating();
  if (status == S::Ok && amd_dcn_at_least_30(group_) && report->init.dchub_reference_khz != 0)
    status = hubbub_.init_arbiter(report->init.dchub_reference_khz);
  if (status == S::Ok && uint8_t(group_) >= uint8_t(G::Dcn32)) status = hooks.init_mall();
  if (status != S::Ok) [[unlikely]] return status;
  // 14, 15.
  status = hooks.send_watermark_ranges();
  if (status != S::Ok) [[unlikely]] return status;
  return enable_interrupts(o.hpd_pins, o.dmub_outbox);
}

}  // namespace hardware::amd_display
