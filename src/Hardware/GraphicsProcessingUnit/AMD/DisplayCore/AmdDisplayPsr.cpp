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

#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayPsr.hpp"

namespace hardware::amd_display {

namespace {

using S = AmdDisplayStatus;

// Sink quirks of 5.1 step 7 (OUI of DPCD 0x400 and the first bytes of the device-id string at 0x403).
constexpr uint32_t kOuiFfuTps3 = 0x38EC11, kOuiBalsa = 0x0022B9, kOuiRelock = 0x001CF8;
constexpr uint8_t kIdFfu[5] = {7, 1, 8, 7, 3};
constexpr uint8_t kIdTps3Alt[5] = {7, 1, 8, 7, 5};
constexpr uint8_t kIdBalsa[5] = {'B', 'a', 'l', 's', 'a'};
constexpr uint16_t kBalsaPoweroffLine = 16;
constexpr uint8_t kRelockFrames = 2;
constexpr uint32_t kRefreshStaticThresholdHz = 40;

[[nodiscard]] bool id_is(const uint8_t (&id)[6], const uint8_t (&want)[5]) {
  bool same = true;
  for (uint32_t i = 0; i < 5; ++i) same &= id[i] == want[i];
  return same;
}

[[nodiscard]] S from_dmub(DmubStatus status) {
  switch (status) {
    case DmubStatus::Ok: return S::Ok;
    case DmubStatus::NotSupported: return S::NotSupported;
    case DmubStatus::MissingRegister: return S::MissingRegister;
    case DmubStatus::BadArgument: return S::BadArgument;
    case DmubStatus::Timeout: return S::Timeout;
    default: return S::Failed;
  }
}

// The chips of 5.1 step 5 that set bit 4 only on request: Yellow Carp, GC 10.3.6, GC 11.0.1, GC 11.5.4.
[[nodiscard]] bool keeps_crtc(uint16_t family) {
  return family == uint16_t(AmdGpuFamily::YellowCarp) || family == uint16_t(AmdGpuFamily::Gc1036) ||
         family == uint16_t(AmdGpuFamily::Gc1101) || family == uint16_t(AmdGpuFamily::Gc1154);
}

}  // namespace

uint16_t amd_display_psr_level(const AmdDisplayIdentity& identity, bool z10_disabled, bool force_skip_crtc_disable) {
  uint16_t level = kPsrLevelDisableEntryAbort | kPsrLevelAlpmDefaultPowerDown;
  const bool skip_crtc = !keeps_crtc(identity.family) || z10_disabled || force_skip_crtc_disable;
  level |= skip_crtc ? kPsrLevelSkipCrtcDisable : 0;
  return level;
}

uint32_t amd_display_replay_line_time_ns(uint32_t h_total, uint32_t pixel_clock_khz) {
  if (pixel_clock_khz == 0) [[unlikely]] return 0;
  const uint64_t ns = uint64_t(h_total) * 1'000'000 / pixel_clock_khz + 1;
  return ns > 0xFFFFFFFFull ? 0xFFFFFFFFu : uint32_t(ns);
}

uint32_t amd_display_replay_static_frames(uint32_t refresh_hz) {
  const uint32_t scaled = (refresh_hz + 10) / 20;
  return refresh_hz > kRefreshStaticThresholdHz && scaled > 2 ? scaled : 2;
}

AmdDisplayStatus amd_display_psr_settings(const AmdDisplayIdentity& identity, const AmdDisplayPsrConfig& c, DmubPsrCopySettings* out) {
  if (c.pixel_clock_khz == 0 || c.h_total == 0) [[unlikely]] return S::BadArgument;
  if (!c.sink.supported) [[unlikely]] return S::BadArgument;
  DmubPsrCopySettings s;
  const AmdDisplayPsrSink& sink = c.sink;
  s.debug = kDmubPsrDebugUseHwLockMgr | (c.visual_confirm ? kDmubPsrDebugVisualConfirm : 0);
  s.psr_level = amd_display_psr_level(identity, c.z10_disabled, c.force_skip_crtc_disable);
  s.dpp = c.pipe.dpp;
  s.mpcc = c.pipe.mpcc;
  s.opp = c.pipe.opp;
  s.otg = c.pipe.otg;
  s.dig_fe = c.pipe.dig_fe;
  s.dig_be = c.pipe.transmitter;
  s.dp_phy = c.pipe.transmitter;
  s.aux = c.pipe.aux;
  s.smu_optimizations = c.smu_optimizations;
  s.multi_display_optimizations = c.multi_display_optimizations;
  s.frame_delay = 0;
  s.frame_capture_indication = sink.frame_capture_indication;
  s.su_y_granularity = sink.su && sink.su_granularity_required ? sink.su_y_granularity : 0;
  s.line_capture_indication = false;
  s.init_sdp_deadline = c.init_sdp_deadline;
  s.rate_control_caps = sink.rate_control_caps;
  s.line_time_us = uint32_t(uint64_t(c.h_total) * 1000 / c.pixel_clock_khz);
  s.fec_enabled = c.fec_enabled;
  s.fec_enable_delay_100us = c.fec_enable_delay_100us;
  s.panel = c.pipe.panel;
  s.dsc_enabled = c.dsc_enabled;
  s.dsc_slice_height = c.dsc_slice_height;
  s.use_phy_fsm = c.use_phy_fsm;
  // Sink quirks.
  const bool ffu_sink = sink.oui == kOuiFfuTps3 && id_is(sink.device_id, kIdFfu);
  s.force_ffu_mode = c.dsc_enabled && ffu_sink;
  const bool tps3_sink = sink.oui == kOuiFfuTps3 && (id_is(sink.device_id, kIdFfu) || id_is(sink.device_id, kIdTps3Alt));
  s.debug |= tps3_sink && c.fec_enabled && c.dsc_enabled ? kDmubPsrDebugForceWakeupByTps3 : 0;
  s.poweroff_before_vertical_line = !sink.su && sink.oui == kOuiBalsa && id_is(sink.device_id, kIdBalsa) ? kBalsaPoweroffLine : 0;
  s.relock_delay_frames = sink.oui == kOuiRelock ? kRelockFrames : 0;
  *out = s;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPsr::send(ByteView command, bool built) {
  if (!built) [[unlikely]] return S::BadArgument;
  dmub_status_ = dmub_.execute(command, {}, kCommandTimeoutUs);
  return from_dmub(dmub_status_);
}

AmdDisplayStatus AmdDisplayPsr::write_dpcd(uint32_t address, uint8_t value) {
  const uint8_t byte[1] = {value};
  return aux_.dpcd_write(address, ConstByteView(byte, 1)) ? S::Ok : S::Failed;
}

AmdDisplayStatus AmdDisplayPsr::query(uint16_t gpint, uint32_t* state) {
  dmub_status_ = dmub_.gpint(gpint, panel_, kGpintTimeoutUs, state);
  return from_dmub(dmub_status_);
}

AmdDisplayStatus AmdDisplayPsr::wait_state(uint16_t gpint, bool want_zero, bool (*valid)(uint32_t)) {
  for (uint32_t i = 0; i < kStatePolls; ++i) {
    uint32_t state = 0;
    const S status = query(gpint, &state);
    if (status != S::Ok) [[unlikely]] return status;
    const bool done = valid(state) && (state == 0) == want_zero;
    if (done) return S::Ok;
    time_.delay_us(kStatePollUs);
  }
  return S::Timeout;
}

AmdDisplayStatus AmdDisplayPsr::setup_psr(const AmdDisplayPsrConfig& config) {
  psr_ready_ = false;
  psr_enabled_ = false;
  DmubPsrCopySettings settings;
  S status = amd_display_psr_settings(identity_, config, &settings);
  if (status != S::Ok) [[unlikely]] return status;
  if (!amd_display_is_dcn(identity_.version)) [[unlikely]] return S::NotSupported;
  // Steps 1 and 2.
  status = write_dpcd(kDpcdPsrConfiguration, 0);
  if (status != S::Ok) [[unlikely]] return status;
  const AmdDisplayPsrSink& sink = config.sink;
  uint8_t cfg = kPsrConfigEnable;
  cfg |= sink.crc_verification ? kPsrConfigCrcVerification : 0;
  cfg |= sink.frame_capture_indication ? kPsrConfigFrameCapture : 0;
  if (sink.su) {
    cfg |= kPsrConfigIrqHpdOnCrcError | kPsrConfigPsr2Enable;
    cfg |= sink.early_transport ? kPsrConfigEarlyTransport : 0;
  }
  status = write_dpcd(kDpcdPsrConfiguration, cfg);
  if (status != S::Ok) [[unlikely]] return status;
  // Step 3.
  if (sink.su) {
    status = write_dpcd(kDpcdAlpmConfiguration, kAlpmEnable);
    if (status != S::Ok) [[unlikely]] return status;
    if (sink.active_vtotal_control) {
      status = write_dpcd(kDpcdPsrActiveVtotalControl, 1);
      if (status != S::Ok) [[unlikely]] return status;
    }
  }
  // Steps 6 and 7.
  panel_ = config.pipe.panel;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  status = send(slot, dmub_build_psr_set_version(slot, sink.su ? DmubPsrVersion::PsrSu1 : DmubPsrVersion::Psr1, panel_));
  if (status != S::Ok) [[unlikely]] return status;
  status = send(slot, dmub_build_psr_copy_settings(slot, settings));
  if (status != S::Ok) [[unlikely]] return status;
  psr_ready_ = true;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPsr::enable_psr(bool enable, bool wait) {
  if (!psr_ready_) [[unlikely]] return S::BadArgument;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  S status = send(slot, dmub_build_psr_enable(slot, enable, panel_));
  if (status != S::Ok) [[unlikely]] return status;
  psr_enabled_ = enable;
  if (!wait) return S::Ok;
  return wait_state(kDmubGpintGetPsrState, !enable, dmub_psr_state_valid);
}

AmdDisplayStatus AmdDisplayPsr::psr_state(uint32_t* state) {
  for (uint32_t i = 0; i < kStatePolls; ++i) {
    const S status = query(kDmubGpintGetPsrState, state);
    if (status != S::Ok) [[unlikely]] return status;
    if (dmub_psr_state_valid(*state)) return S::Ok;
    time_.delay_us(kStatePollUs);
  }
  return S::Failed;
}

AmdDisplayStatus AmdDisplayPsr::set_psr_level(uint16_t level) {
  if (!psr_enabled_) [[unlikely]] return S::BadArgument;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_psr_set_level(slot, level, panel_));
}

AmdDisplayStatus AmdDisplayPsr::set_psr_vtotal(uint16_t vtotal_idle, uint16_t vtotal_su) {
  if (!psr_ready_) [[unlikely]] return S::BadArgument;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_psr_set_vtotal(slot, vtotal_idle, vtotal_su, panel_));
}

AmdDisplayStatus AmdDisplayPsr::set_psr_power_opt(uint32_t power_opt) {
  if (!psr_ready_) [[unlikely]] return S::BadArgument;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_psr_set_power_opt(slot, power_opt, panel_));
}

AmdDisplayStatus AmdDisplayPsr::force_psr_static() {
  if (!psr_ready_) [[unlikely]] return S::BadArgument;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_psr_force_static(slot, panel_));
}

AmdDisplayStatus AmdDisplayPsr::psr_residency(DmubPsrResidencyMode mode, uint32_t* residency) {
  if (!psr_ready_) [[unlikely]] return S::BadArgument;
  const uint16_t param = uint16_t(uint32_t(panel_) << 8 | uint32_t(mode));
  dmub_status_ = dmub_.gpint(kDmubGpintPsrResidency, param, kGpintTimeoutUs, residency);
  return from_dmub(dmub_status_);
}

AmdDisplayStatus AmdDisplayPsr::setup_replay(const AmdDisplayReplayConfig& config) {
  replay_ready_ = false;
  if (!amd_display_is_dcn(identity_.version)) [[unlikely]] return S::NotSupported;
  const uint32_t line_ns = amd_display_replay_line_time_ns(config.h_total, config.pixel_clock_khz);
  if (line_ns == 0 || config.h_total == 0) [[unlikely]] return S::BadArgument;
  // Step 1.
  S status = write_dpcd(kDpcdFreesyncReplayConfiguration, 0);
  if (status != S::Ok) [[unlikely]] return status;
  // The panel's deviation limits.
  uint8_t deviation[2] = {};
  if (!aux_.dpcd_read(kDpcdReplayDeviation, ByteView(deviation, 2))) [[unlikely]] return S::Failed;
  // Steps 2 and 3.
  DmubReplayCopySettings s;
  s.debug = config.debug;
  const uint32_t alpm_mode = uint32_t(config.auxless_alpm ? DmubAlpmMode::AuxLess : DmubAlpmMode::AuxWake);
  s.flags = (config.fec_enabled ? kDmubReplayHwFec : 0) | (config.dsc_enabled ? kDmubReplayHwDsc : 0) |
            (config.wakeup_by_tps3 ? kDmubReplayHwForceWakeupByTps3 : 0) | (config.smu_optimizations ? kDmubReplayHwSmuOptimizations : 0) |
            (config.alpm_supported ? alpm_mode << kDmubReplayHwAlpmModeShift
                                   : uint32_t(DmubAlpmMode::Unsupported) << kDmubReplayHwAlpmModeShift);
  s.dpp = config.pipe.dpp;
  s.otg = config.pipe.otg;
  s.dig_fe = config.pipe.dig_fe;
  s.dig_be = config.pipe.transmitter;
  s.aux = config.pipe.aux;
  s.panel = config.pipe.panel;
  s.dp_phy = config.dp_phy;
  s.pixel_deviation_per_line = deviation[0];
  s.max_deviation_line = deviation[1];
  s.line_time_ns = line_ns;
  s.smu_optimizations = config.smu_optimizations;
  s.timing_sync_supported = config.timing_sync_supported;
  s.fast_resync_in_ultra_sleep = config.fast_resync_in_ultra_sleep;
  if (config.auxless_alpm) s.auxless = config.auxless;
  s.hpo_stream_encoder = config.hpo_stream_encoder;
  s.hpo_link_encoder = config.hpo_link_encoder;
  panel_ = config.pipe.panel;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  status = send(slot, dmub_build_replay_copy_settings(slot, s));
  if (status != S::Ok) [[unlikely]] return status;
  // Step 4.
  const uint8_t replay = kReplayConfigEnable | kReplayConfigStateTransitionErrorDetection | kReplayConfigFrameSkippingErrorDetection |
                         kReplayConfigFrameSkipping;
  status = write_dpcd(kDpcdFreesyncReplayConfiguration, replay);
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t alpm = config.alpm_supported ? kAlpmEnable : 0;
  alpm |= config.alpm_supported && config.auxless_alpm ? kAlpmAuxlessModeSelect : 0;
  status = write_dpcd(kDpcdAlpmConfiguration, alpm);
  if (status != S::Ok) [[unlikely]] return status;
  replay_ready_ = true;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPsr::enable_replay(bool enable, bool wait) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  status = send(slot, dmub_build_replay_enable(slot, enable, panel_));
  if (status != S::Ok || !wait) return status;
  return wait_state(kDmubGpintGetReplayState, !enable, dmub_replay_state_valid);
}

AmdDisplayStatus AmdDisplayPsr::replay_state(uint32_t* state) {
  for (uint32_t i = 0; i < kStatePolls; ++i) {
    const S status = query(kDmubGpintGetReplayState, state);
    if (status != S::Ok) [[unlikely]] return status;
    if (dmub_replay_state_valid(*state)) return S::Ok;
    time_.delay_us(kStatePollUs);
  }
  return S::Failed;
}

AmdDisplayStatus AmdDisplayPsr::set_replay_power_opt(uint32_t power_opt) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_set_power_opt(slot, power_opt, panel_));
}

AmdDisplayStatus AmdDisplayPsr::set_replay_coasting_vtotal(uint32_t vtotal, uint16_t frame_skip) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_set_coasting_vtotal(slot, vtotal, frame_skip, panel_));
}

AmdDisplayStatus AmdDisplayPsr::set_replay_power_opt_and_coasting_vtotal(uint32_t power_opt, uint32_t vtotal, uint16_t frame_skip) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_set_power_opt_and_coasting_vtotal(slot, power_opt, vtotal, frame_skip, panel_));
}

AmdDisplayStatus AmdDisplayPsr::set_replay_timing_sync(bool supported) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_set_timing_sync(slot, supported, panel_));
}

AmdDisplayStatus AmdDisplayPsr::set_replay_frameupdate_timer(bool enable, uint16_t frame_count) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_set_frameupdate_timer(slot, enable, frame_count, panel_));
}

AmdDisplayStatus AmdDisplayPsr::set_replay_pseudo_vtotal(uint16_t vtotal) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_set_pseudo_vtotal(slot, vtotal, panel_));
}

AmdDisplayStatus AmdDisplayPsr::disable_replay_adaptive_sync_sdp(bool force_disabled) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_disable_adaptive_sync_sdp(slot, force_disabled, panel_));
}

AmdDisplayStatus AmdDisplayPsr::replay_general(DmubReplayGeneral subtype, uint32_t param1, uint32_t param2) {
  S status = require_replay();
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_replay_general(slot, subtype, param1, param2, panel_));
}

AmdDisplayStatus AmdDisplayPsr::setup_panel_replay(const AmdDisplayReplayConfig& config) {
  panel_replay_ready_ = false;
  if (!amd_display_is_dcn(identity_.version)) [[unlikely]] return S::NotSupported;
  const uint32_t line_ns = amd_display_replay_line_time_ns(config.h_total, config.pixel_clock_khz);
  if (line_ns == 0 || config.h_total == 0) [[unlikely]] return S::BadArgument;
  S status = write_dpcd(kDpcdPanelReplayConfiguration, 0);
  if (status != S::Ok) [[unlikely]] return status;
  status = write_dpcd(kDpcdPanelReplayConfiguration2, 0);
  if (status != S::Ok) [[unlikely]] return status;
  DmubPanelReplayCopySettings s;
  s.debug = config.debug;
  const uint32_t alpm_mode = uint32_t(!config.alpm_supported ? DmubAlpmMode::Unsupported
                                                             : config.auxless_alpm ? DmubAlpmMode::AuxLess : DmubAlpmMode::AuxWake);
  s.flags = (config.fec_enabled ? kDmubReplayHwFec : 0) | (config.dsc_enabled ? kDmubReplayHwDsc : 0) |
            (config.smu_optimizations ? kDmubReplayHwSmuOptimizations : 0) | (config.wakeup_by_tps3 ? kDmubPrHwForceWakeupByTps3 : 0) |
            alpm_mode << kDmubPrHwAlpmModeShift;
  s.dpp = config.pipe.dpp;
  s.otg = config.pipe.otg;
  s.dig_fe = config.pipe.dig_fe;
  s.dig_be = config.pipe.transmitter;
  s.aux = config.pipe.aux;
  s.panel = config.pipe.panel;
  s.dp_phy = config.dp_phy;
  s.smu_optimizations = config.smu_optimizations;
  s.line_time_ns = line_ns;
  s.pixel_clock_100hz = config.pixel_clock_khz * 10;
  s.sink_pixel_clock_100hz = (config.sink_pixel_clock_khz != 0 ? config.sink_pixel_clock_khz : config.pixel_clock_khz) * 10;
  if (config.auxless_alpm) s.auxless = config.auxless;
  s.dsc_slice_height = config.dsc_slice_height;
  s.hpo_stream_encoder = config.hpo_stream_encoder;
  s.hpo_link_encoder = config.hpo_link_encoder;
  s.su_granularity_needed = config.su_granularity_needed;
  s.su_x_granularity = config.su_x_granularity;
  s.su_y_granularity_extended = config.su_y_granularity_extended_caps;
  s.su_y_granularity = config.su_y_granularity;
  s.main_link_activity_option = config.main_link_activity_option;
  panel_ = config.pipe.panel;
  hpo_stream_ = config.hpo_stream_encoder;
  hpo_link_ = config.hpo_link_encoder;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  status = send(slot, dmub_build_panel_replay_copy_settings(slot, s));
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t pr = kPanelReplayEnable;
  if (config.embedded) {
    pr |= kPanelReplayCrc | kPanelReplayIrqAsSdpMissing | kPanelReplayIrqVscUncorrectable | kPanelReplayIrqRfbError | kPanelReplayIrqActiveFrameCrc;
    pr |= config.selective_update ? kPanelReplaySelectiveUpdate : 0;
    pr |= config.early_transport ? kPanelReplayEarlyTransport : 0;
  }
  status = write_dpcd(kDpcdPanelReplayConfiguration, pr);
  if (status != S::Ok) [[unlikely]] return status;
  status = write_dpcd(kDpcdPanelReplayConfiguration2, config.su_y_granularity_extended ? kPanelReplay2SuYGranularityExtended : 0);
  if (status != S::Ok) [[unlikely]] return status;
  uint8_t alpm = config.alpm_supported ? kAlpmEnable : 0;
  alpm |= config.alpm_supported && config.auxless_alpm ? kAlpmAuxlessModeSelect | kAlpmAcdsPeriod : 0;
  status = write_dpcd(kDpcdAlpmConfiguration, alpm);
  if (status != S::Ok) [[unlikely]] return status;
  if (config.frame_skipping) {
    status = write_dpcd(kDpcdFreesyncReplayConfiguration, kReplayConfigFrameSkipping);
    if (status != S::Ok) [[unlikely]] return status;
  }
  panel_replay_ready_ = true;
  return S::Ok;
}

AmdDisplayStatus AmdDisplayPsr::enable_panel_replay(bool enable) {
  if (!panel_replay_ready_) [[unlikely]] return S::BadArgument;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_panel_replay_enable(slot, enable, panel_, hpo_stream_, hpo_link_));
}

AmdDisplayStatus AmdDisplayPsr::update_panel_replay(const DmubPanelReplayState& state) {
  if (!panel_replay_ready_) [[unlikely]] return S::BadArgument;
  uint8_t command[kDmubCommandBytes];
  const ByteView slot(command, sizeof(command));
  return send(slot, dmub_build_panel_replay_update_state(slot, state, panel_));
}

}  // namespace hardware::amd_display
