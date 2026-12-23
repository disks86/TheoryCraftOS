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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpLink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpMvid.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpRegisters.hpp"

namespace hardware::qcom_display {
namespace {
namespace r = dp_reg::dp_controller;
constexpr const char kCtrlLink[] = "ctrl_link", kCtrlLinkIface[] = "ctrl_link_iface", kStreamPixel[] = "stream_pixel";
constexpr uint32_t kMainlinkFlushShift = 23;
constexpr uint32_t kRgbYuvShift = 11, kYuv420 = 1, kAssrBit = 1u << 10, kSendVsc = 1u << 7;

constexpr bool valid_lanes(uint8_t lanes) { return lanes == 1 || lanes == 2 || lanes == 4; }

// CONFIGURATION_CTRL BPC and MISC0 test bit depth code: 0 for 6, 1 for 8, 2 for 10 bits per component.
bool bpc_code(uint8_t bpc, uint32_t* code) {
  switch (bpc) {
    case 6: *code = 0; return true;
    case 8: *code = 1; return true;
    case 10: *code = 2; return true;
    default: return false;
  }
}
}  // namespace

bool dp_stream_timing(const DpMode& m, DpStreamTiming* out) {
  if (out == nullptr || m.hdisplay == 0 || m.vdisplay == 0) [[unlikely]] return false;
  if (m.hsync_start < m.hdisplay || m.hsync_end < m.hsync_start || m.htotal < m.hsync_end || m.htotal == m.hdisplay) [[unlikely]] return false;
  if (m.vsync_start < m.vdisplay || m.vsync_end < m.vsync_start || m.vtotal < m.vsync_end || m.vtotal == m.vdisplay) [[unlikely]] return false;
  if (m.htotal > 0xffff || m.vtotal > 0x7fff) [[unlikely]] return false;
  const uint32_t shift = m.wide_bus ? 1 : 0;   // the wide bus carries two pixels per clock: horizontal values are halved
  const uint32_t htotal = m.htotal >> shift, hstart = (m.htotal - m.hsync_start) >> shift, hsw = (m.hsync_end - m.hsync_start) >> shift,
                 hdisplay = m.hdisplay >> shift;
  const uint32_t vsw = m.vsync_end - m.vsync_start;
  if (hsw > 0x7fff || vsw > 0x7fff) [[unlikely]] return false;
  out->total_hor_ver = m.vtotal << 16 | htotal;
  out->start_hor_ver_from_sync = (m.vtotal - m.vsync_start) << 16 | hstart;
  out->hsync_vsync_width_polarity = vsw << 16 | uint32_t{m.vsync_low} << 31 | hsw | uint32_t{m.hsync_low} << 15;
  out->active_hor_ver = m.vdisplay << 16 | hdisplay;
  return true;
}

// --- Register steps

void DpLink::phy_reset() {
  ahb_.write(r::kRegDpPhyCtrl, 4, r::kDpPhyCtrlSwReset | r::kDpPhyCtrlSwResetPll);
  time_.delay_us(kPhyResetUs);
  ahb_.write(r::kRegDpPhyCtrl, 4, 0);
}

void DpLink::mainlink_enable() {
  const uint32_t mode = controller_.hw_version() >= kHwVersion12 ? kFlushModePeriph : kFlushModeUpdateSdp;
  uint32_t v = static_cast<uint32_t>(link_.read(r::kRegDpMainlinkCtrl, 4));
  v &= ~(r::kDpMainlinkCtrlReset | r::kDpMainlinkCtrlEnable);
  link_.write(r::kRegDpMainlinkCtrl, 4, v);
  v |= r::kDpMainlinkCtrlReset;
  link_.write(r::kRegDpMainlinkCtrl, 4, v);
  v &= ~r::kDpMainlinkCtrlReset;
  link_.write(r::kRegDpMainlinkCtrl, 4, v);
  v = (v & ~r::kDpMainlinkCtrlFlushModeMask) | mode << kMainlinkFlushShift | r::kDpMainlinkCtrlEnable | r::kDpMainlinkFbBoundarySel;
  link_.write(r::kRegDpMainlinkCtrl, 4, v);
}

bool DpLink::set_lane_mapping(const uint8_t map[4]) {
  uint32_t seen = 0, value = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    if (map[i] > 3) [[unlikely]] return false;
    seen |= 1u << map[i];
    value |= uint32_t{map[i]} << (2 * i);
  }
  if (seen != 0xf) [[unlikely]] return false;
  link_.write(r::kRegDpLogical2physicalLaneMapping, 4, value);
  return true;
}

void DpLink::write_configuration() {
  uint32_t v = kLsclkDiv << r::kDpConfigurationCtrlLsclkDivShift;
  v |= config_.assr ? kAssrBit : 0;
  v |= (uint32_t{config_.lanes} - 1) << r::kDpConfigurationCtrlNumOfLanesShift;
  v |= config_.enhanced_framing ? r::kDpConfigurationCtrlEnhancedFraming : 0;
  v |= r::kDpConfigurationCtrlPInterlaced | r::kDpConfigurationCtrlStaticDynamicCn | r::kDpConfigurationCtrlSyncAsyncClk;
  link_.write(r::kRegDpConfigurationCtrl, 4, v | stream_config_);
}

void DpLink::sdp_flush() {
  link_.write(r::kMmssDpSdpCfg3, 4, r::kUpdateSdp);
  link_.write(r::kMmssDpSdpCfg3, 4, 0);
}

// --- IDpTrainingSource

bool DpLink::source_pattern(uint8_t pattern) {
  if (pattern == 0) {
    link_.write(r::kRegDpStateCtrl, 4, 0);
    return true;
  }
  if (pattern > 4) [[unlikely]] return false;
  link_.write(r::kRegDpStateCtrl, 4, 1u << (pattern - 1));
  const uint32_t bit = 1u << (r::kDpMainlinkReadyLinkTrainingShift + pattern - 1);
  for (uint32_t waited = 0;; waited += kPatternPollUs) {
    if (static_cast<uint32_t>(link_.read(r::kRegDpMainlinkReady, 4)) & bit) return true;
    if (waited >= kPatternTimeoutUs) [[unlikely]] return false;
    time_.delay_us(kPatternPollUs);
  }
}

bool DpLink::source_levels(uint8_t swing, uint8_t pre_emphasis) { return phy_.set_levels(swing, pre_emphasis); }

bool DpLink::sink_connected() { return controller_.edp() || controller_.hpd_state() != DpHpdState::Disconnected; }

// --- Clocks and power

uint32_t DpLink::microvolts_for(uint32_t rate_khz) const {
  for (uint32_t i = 0; i < 4; ++i)
    if (kDpRates[i] == rate_khz) return settings_.link_microvolts[i];
  return 0;
}

DpLinkError DpLink::clocks_on() {
  const uint64_t hz = uint64_t{config_.rate_khz} * 1000;
  const uint32_t uv = microvolts_for(config_.rate_khz);
  if (uv != 0) {
    const driver::ResourceStatus s = resources_.set_operating_point(device_, hz, uv);
    // A platform without performance-state control leaves the rail where the firmware put it.
    if (s != driver::ResourceStatus::Ok && s != driver::ResourceStatus::Unsupported) [[unlikely]] return DpLinkError::Clock;
  }
  if (resources_.clock_set_rate(device_, kCtrlLink, hz) != driver::ResourceStatus::Ok) [[unlikely]] return DpLinkError::Clock;
  if (resources_.clock_enable(device_, kCtrlLink) != driver::ResourceStatus::Ok) [[unlikely]] return DpLinkError::Clock;
  if (resources_.clock_enable(device_, kCtrlLinkIface) != driver::ResourceStatus::Ok) [[unlikely]] {
    (void)resources_.clock_disable(device_, kCtrlLink);
    return DpLinkError::Clock;
  }
  link_clocks_on_ = true;
  return DpLinkError::None;
}

void DpLink::clocks_off() {
  if (stream_clock_on_) {
    (void)resources_.clock_disable(device_, kStreamPixel);
    stream_clock_on_ = false;
  }
  if (link_clocks_on_) {
    (void)resources_.clock_disable(device_, kCtrlLinkIface);
    (void)resources_.clock_disable(device_, kCtrlLink);
    link_clocks_on_ = false;
  }
}

DpLinkError DpLink::link_on() {
  if (!phy_.configure(DpPhyLink{config_.lanes, config_.rate_khz, config_.downspread})) [[unlikely]] return DpLinkError::Phy;
  if (!phy_.power_on()) [[unlikely]] return DpLinkError::Phy;
  phy_on_ = true;
  const DpLinkError e = clocks_on();
  if (e != DpLinkError::None) [[unlikely]] return e;
  phy_reset();
  mainlink_enable();
  if (!set_lane_mapping(settings_.lane_map)) [[unlikely]] return DpLinkError::BadArgument;
  write_configuration();
  return DpLinkError::None;
}

void DpLink::link_off() {
  link_.write(r::kRegDpMainlinkCtrl, 4, 0);
  clocks_off();
  if (phy_on_) {
    phy_.power_off();
    phy_on_ = false;
  }
  trained_ = false;
  streaming_ = false;
}

DpLinkError DpLink::reinitialize() {
  uint32_t v = static_cast<uint32_t>(link_.read(r::kRegDpMainlinkCtrl, 4));
  link_.write(r::kRegDpMainlinkCtrl, 4, v & ~(r::kDpMainlinkCtrlReset | r::kDpMainlinkCtrlEnable));
  if (!phy_.configure(DpPhyLink{config_.lanes, config_.rate_khz, config_.downspread})) [[unlikely]] return DpLinkError::Phy;
  clocks_off();
  phy_.power_off();
  phy_on_ = false;
  time_.delay_us(kReinitUs);
  if (!phy_.power_on()) [[unlikely]] return DpLinkError::Phy;
  phy_on_ = true;
  const DpLinkError e = clocks_on();
  if (e != DpLinkError::None) [[unlikely]] return e;
  mainlink_enable();
  if (!set_lane_mapping(settings_.lane_map)) [[unlikely]] return DpLinkError::BadArgument;
  write_configuration();
  return DpLinkError::None;
}

// --- Training

void DpLink::apply_position() {
  config_.rate_khz = rates_.rate_khz[rate_position_];
  config_.rate_index = rates_.index[rate_position_];
}

bool DpLink::lower_rate(uint8_t cr_lanes) {
  if (rate_position_ > 0) {
    --rate_position_;
    apply_position();
    return true;
  }
  // At the lowest rate: half the lanes, back at the highest rate, when at least half of them recovered the clock.
  if (config_.lanes > 1 && cr_lanes >= config_.lanes / 2) {
    config_.lanes = static_cast<uint8_t>(config_.lanes / 2);
    rate_position_ = static_cast<uint8_t>(rates_.count - 1);
    apply_position();
    return true;
  }
  return false;
}

bool DpLink::set_lttpr_mode(uint8_t mode) { return aux_.dpcd_write(dpcd::kPhyRepeaterMode, ConstByteView(&mode, 1)); }

DpLinkError DpLink::train_with_fallback() {
  trained_ = false;
  for (attempts_ = 1; attempts_ <= kTrainingAttempts; ++attempts_) {
    if (attempts_ > 1) {
      const DpLinkError e = reinitialize();
      if (e != DpLinkError::None) [[unlikely]] return e;
    }
    if (!sink_connected()) [[unlikely]] return DpLinkError::Disconnected;
    DpLinkTrainer trainer(aux_, *this, time_, caps_);
    if (!trainer.write_link_config(config_)) [[unlikely]] {
      last_ = DpTrainOutcome{};
      last_.result = DpTrainResult::Aux;
      return DpLinkError::Training;
    }
    last_ = trainer.train(config_);
    if (last_.trained()) {
      (void)source_pattern(0);
      trained_ = true;
      return DpLinkError::None;
    }
    // EQ failed: the link status is read again before the pattern goes back to 0 (12.7.3 fallback).
    uint8_t cr_lanes = 0;
    bool cr_ok = false;
    const bool eq_failed_on_sink = last_.result == DpTrainResult::ChannelEqFailed && last_.target == 0;
    const bool status_read = eq_failed_on_sink && trainer.read_cr_state(config_.lanes, &cr_lanes, &cr_ok);
    (void)trainer.clear_pattern(last_.target);
    switch (last_.result) {
      case DpTrainResult::Disconnected: return DpLinkError::Disconnected;
      case DpTrainResult::SourcePattern:
      case DpTrainResult::Levels:
      case DpTrainResult::Aux: return DpLinkError::Training;
      default: break;
    }
    if (last_.target != 0) {
      // A repeater did not train in non-transparent mode: transparent mode, the sink alone, same rate and lanes.
      if (!set_lttpr_mode(dpcd::kRepeaterTransparent)) [[unlikely]] return DpLinkError::Training;
      config_.repeaters = 0;
      continue;
    }
    if (last_.result == DpTrainResult::ClockRecoveryFailed) {
      if (!lower_rate(last_.cr_lanes)) return DpLinkError::Training;
      continue;
    }
    // Channel equalisation failed: lower the rate when the clock is lost on some lane, else halve the lanes.
    if (!status_read) [[unlikely]] return DpLinkError::Training;
    if (!cr_ok) {
      if (!lower_rate(cr_lanes)) return DpLinkError::Training;
    } else {
      if (config_.lanes <= 1) return DpLinkError::Training;
      config_.lanes = static_cast<uint8_t>(config_.lanes / 2);
      rate_position_ = static_cast<uint8_t>(rates_.count - 1);
      apply_position();
    }
  }
  attempts_ = kTrainingAttempts;
  return DpLinkError::Training;
}

DpLinkError DpLink::bring_up(const DpSinkCaps& caps, const DpLinkSettings& settings, uint32_t pixel_khz, uint32_t bpp) {
  if (!valid_lanes(settings.source_lanes) || settings.source_max_rate_khz == 0) [[unlikely]] return DpLinkError::BadArgument;
  if (trained_ || phy_on_ || link_clocks_on_) link_off();
  caps_ = caps;
  settings_ = settings;
  rates_ = dp_rate_list(caps_, settings_.source_max_rate_khz);
  max_lanes_ = dp_max_lanes(caps_, settings_.source_lanes);
  DpLinkChoice choice;
  if (!choose_dp_link(rates_, max_lanes_, pixel_khz, bpp, settings_.minimum_link, &choice)) [[unlikely]] return DpLinkError::BadArgument;
  config_ = DpTrainConfig{};
  config_.lanes = choice.lanes;
  rate_position_ = choice.rate_position;
  apply_position();
  config_.enhanced_framing = caps_.enhanced_framing;
  config_.downspread = caps_.downspread && settings_.ssc;
  config_.assr = settings_.edp && caps_.assr;
  config_.eq_pattern = caps_.tps4 ? 4 : caps_.tps3 ? 3 : 2;
  stream_config_ = 0;
  attempts_ = 0;
  if (caps_.lttpr_count != 0) {
    // Transparent first in either policy (the repeaters start from a known mode), then non-transparent for mainline's order.
    if (!set_lttpr_mode(dpcd::kRepeaterTransparent)) [[unlikely]] return DpLinkError::Training;
    if (settings_.lttpr == DpLttprPolicy::NonTransparent) {
      if (set_lttpr_mode(dpcd::kRepeaterNonTransparent)) {
        config_.repeaters = caps_.lttpr_count;
      } else if (!set_lttpr_mode(dpcd::kRepeaterTransparent)) [[unlikely]] {
        return DpLinkError::Training;
      }
    }
  }
  DpLinkError e = link_on();
  if (e == DpLinkError::None) e = train_with_fallback();
  if (e != DpLinkError::None) [[unlikely]] link_off();
  return e;
}

// --- Stream

bool DpLink::wait_count(uint32_t (DpController::*count)() const, uint32_t before, uint32_t timeout_us) {
  for (uint32_t waited = 0;; waited += kInterruptPollUs) {
    if (!delivered_) (void)controller_.handle_interrupt();
    if ((controller_.*count)() != before) return true;
    if (waited >= timeout_us) [[unlikely]] return false;
    time_.delay_us(kInterruptPollUs);
  }
}

DpLinkError DpLink::send_video() {
  const uint32_t before = controller_.ready_for_video_count();
  link_.write(r::kRegDpStateCtrl, 4, r::kDpStateCtrlSendVideo);
  if (!wait_count(&DpController::ready_for_video_count, before, kReadyForVideoUs)) [[unlikely]] return DpLinkError::Timeout;
  if ((static_cast<uint32_t>(link_.read(r::kRegDpMainlinkReady, 4)) & r::kDpMainlinkReadyForVideo) == 0) [[unlikely]] return DpLinkError::Timeout;
  return DpLinkError::None;
}

bool DpLink::push_idle() {
  const uint32_t before = controller_.idle_pattern_count();
  link_.write(r::kRegDpStateCtrl, 4, r::kDpStateCtrlPushIdle);
  return wait_count(&DpController::idle_pattern_count, before, kIdlePatternUs);
}

DpLinkError DpLink::program_stream(const DpMode& mode) {
  uint32_t bpc = 0;
  if (!bpc_code(mode.bpc, &bpc) || mode.encoding == DpPixelEncoding::Yuv422) [[unlikely]] return DpLinkError::BadArgument;
  DpStreamTiming timing;
  if (!dp_stream_timing(mode, &timing)) [[unlikely]] return DpLinkError::BadArgument;
  const bool yuv420 = mode.encoding == DpPixelEncoding::Yuv420;
  DpTuInput tu_in;
  tu_in.link_rate_khz = config_.rate_khz;
  tu_in.pixel_khz = mode.pixel_khz;
  tu_in.hactive = mode.hdisplay;
  tu_in.htotal = mode.htotal;
  tu_in.lanes = config_.lanes;
  tu_in.bpp = uint32_t{mode.bpc} * 3;
  tu_in.encoding = mode.encoding;
  DpTuParams tu;
  if (!compute_dp_tu(tu_in, &tu)) [[unlikely]] return DpLinkError::BadArgument;
  DpMvid mvid;
  if (!compute_dp_mvid(config_.rate_khz, mode.pixel_khz, yuv420, &mvid)) [[unlikely]] return DpLinkError::BadArgument;

  // Step 1: the stream clock (two pixels per clock on the wide bus and for 4:2:0).
  if (!stream_clock_on_) {
    const uint64_t hz = uint64_t{mode.pixel_khz} * 1000 / (mode.wide_bus || yuv420 ? 2 : 1);
    if (resources_.clock_set_rate(device_, kStreamPixel, hz) != driver::ResourceStatus::Ok) [[unlikely]] return DpLinkError::Clock;
    if (resources_.clock_enable(device_, kStreamPixel) != driver::ResourceStatus::Ok) [[unlikely]] return DpLinkError::Clock;
    stream_clock_on_ = true;
  }
  // Step 2: lane mapping, the peripheral flush of controllers below 1.2, CONFIGURATION_CTRL with the stream part.
  if (!set_lane_mapping(settings_.lane_map)) [[unlikely]] return DpLinkError::BadArgument;
  if (!needs_periph_flush()) sdp_flush();
  stream_config_ = (yuv420 ? kYuv420 << kRgbYuvShift : 0) | bpc << r::kDpConfigurationCtrlBpcShift | (mode.psr ? kSendVsc : 0);
  write_configuration();
  // Step 3: MISC1_MISC0.
  link_.write(r::kRegDpMisc1Misc0, 4,
              r::kDpMisc0SynchronousClk | uint32_t{static_cast<uint8_t>(mode.colorimetry)} << r::kDpMisc0ColorimetryCfgShift | bpc << r::kDpMisc0TestBitsDepthShift);
  // Step 4: timing, and the wide bus in the pixel block.
  link_.write(r::kRegDpTotalHorVer, 4, timing.total_hor_ver);
  link_.write(r::kRegDpStartHorVerFromSync, 4, timing.start_hor_ver_from_sync);
  link_.write(r::kRegDpHsyncVsyncWidthPolarity, 4, timing.hsync_vsync_width_polarity);
  link_.write(r::kRegDpActiveHorVer, 4, timing.active_hor_ver);
  uint32_t intf = static_cast<uint32_t>(p0_.read(r::kMmssDpIntfConfig, 4));
  intf = mode.wide_bus ? intf | dp_reg::catalog::kDpIntfConfigDatabusWiden : intf & ~dp_reg::catalog::kDpIntfConfigDatabusWiden;
  p0_.write(r::kMmssDpIntfConfig, 4, intf);
  // Step 5: MVID / NVID and the transfer unit.
  link_.write(r::kRegDpSoftwareMvid, 4, mvid.mvid);
  link_.write(r::kRegDpSoftwareNvid, 4, mvid.nvid);
  link_.write(r::kRegDpTu, 4, tu.dp_tu());
  link_.write(r::kRegDpValidBoundary, 4, tu.valid_boundary());
  link_.write(r::kRegDpValidBoundary2, 4, tu.valid_boundary_2());
  tu_ = tu;
  // Step 6.
  return send_video();
}

DpLinkError DpLink::stream_on(const DpMode& mode) {
  if (!trained_) [[unlikely]] return DpLinkError::NotTrained;
  const DpLinkError e = program_stream(mode);
  if (e != DpLinkError::None) [[unlikely]] return e;
  mode_ = mode;
  streaming_ = true;
  return DpLinkError::None;
}

DpLinkError DpLink::retrain() {
  if (!trained_) [[unlikely]] return DpLinkError::NotTrained;
  (void)push_idle();
  if (!phy_.set_levels(0, 0)) [[unlikely]] return DpLinkError::Phy;
  const uint8_t lanes = config_.lanes;
  const uint32_t rate = config_.rate_khz;
  DpLinkError e = train_with_fallback();
  if (e != DpLinkError::None) [[unlikely]] return e;
  if (!streaming_) return DpLinkError::None;
  // A fallback to another rate or lane count needs the stream registers again; else only SEND_VIDEO.
  e = lanes != config_.lanes || rate != config_.rate_khz ? program_stream(mode_) : send_video();
  if (e != DpLinkError::None) [[unlikely]] streaming_ = false;
  return e;
}

}  // namespace hardware::qcom_display
