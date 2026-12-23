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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIntf.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"

namespace hardware::qcom_display {

namespace intf_gen = dpu_reg::intf;
static_assert(intf_reg::kTimingEngineEn == intf_gen::kIntfTimingEngineEn && intf_reg::kConfig == intf_gen::kIntfConfig && intf_reg::kHsyncCtl == intf_gen::kIntfHsyncCtl &&
              intf_reg::kVsyncPeriodF0 == intf_gen::kIntfVsyncPeriodF0 && intf_reg::kVsyncPulseWidthF0 == intf_gen::kIntfVsyncPulseWidthF0 &&
              intf_reg::kDisplayVStartF0 == intf_gen::kIntfDisplayVStartF0 && intf_reg::kDisplayVEndF0 == intf_gen::kIntfDisplayVEndF0 &&
              intf_reg::kActiveVStartF0 == intf_gen::kIntfActiveVStartF0 && intf_reg::kActiveVEndF0 == intf_gen::kIntfActiveVEndF0);
static_assert(intf_reg::kDisplayHctl == intf_gen::kIntfDisplayHctl && intf_reg::kActiveHctl == intf_gen::kIntfActiveHctl && intf_reg::kBorderColor == intf_gen::kIntfBorderColor &&
              intf_reg::kUnderflowColor == intf_gen::kIntfUnderflowColor && intf_reg::kHsyncSkew == intf_gen::kIntfHsyncSkew &&
              intf_reg::kPolarityCtl == intf_gen::kIntfPolarityCtl && intf_reg::kConfig2 == intf_gen::kIntfConfig2 &&
              intf_reg::kDisplayDataHctl == intf_gen::kIntfDisplayDataHctl && intf_reg::kActiveDataHctl == intf_gen::kIntfActiveDataHctl &&
              intf_reg::kPanelFormat == intf_gen::kIntfPanelFormat);
static_assert(intf_reg::kFrameLineCountEn == intf_gen::kIntfFrameLineCountEn && intf_reg::kFrameCount == intf_gen::kIntfFrameCount &&
              intf_reg::kLineCount == intf_gen::kIntfLineCount && intf_reg::kProgFetchStart == intf_gen::kIntfProgFetchStart &&
              intf_reg::kMisrCtrl == intf_gen::kIntfMisrCtrl && intf_reg::kMisrSignature == intf_gen::kIntfMisrSignature &&
              intf_reg::kWatchdogCtl == intf_gen::kIntfWdTimer0Ctl && intf_reg::kWatchdogCtl2 == intf_gen::kIntfWdTimer0Ctl2 &&
              intf_reg::kWatchdogLoad == intf_gen::kIntfWdTimer0LoadValue && intf_reg::kMux == intf_gen::kIntfMux && intf_reg::kStatus == intf_gen::kIntfStatus &&
              intf_reg::kTearMdpVsyncSel == intf_gen::kIntfTearMdpVsyncSel && intf_reg::kTearBase == intf_gen::kIntfTearTearCheckEn);
static_assert(intf_reg::kConfigActiveH == intf_gen::kIntfCfgActiveHEn && intf_reg::kConfigActiveV == intf_gen::kIntfCfgActiveVEn &&
              intf_reg::kConfig2DatabusWiden == intf_gen::kIntfCfg2DatabusWiden && intf_reg::kConfig2DataHctlEn == intf_gen::kIntfCfg2DataHctlEn &&
              intf_reg::kConfig2DceDataCompress == intf_gen::kIntfCfg2DceDataCompress);

namespace {
constexpr uint32_t div_round_up(uint64_t value, uint64_t divisor) { return static_cast<uint32_t>((value + divisor - 1) / divisor); }
constexpr bool fits16(uint64_t value) { return value <= 0xffff; }
}  // namespace

BlockError compute_intf_timing(const DisplayMode& mode, IntfType type, const IntfTimingOptions& options, IntfTiming* out) {
  *out = IntfTiming{};
  const bool ordered = mode.hdisplay != 0 && mode.vdisplay != 0 && mode.hsync_start >= mode.hdisplay && mode.hsync_end >= mode.hsync_start &&
                       mode.htotal >= mode.hsync_end && mode.vsync_start >= mode.vdisplay && mode.vsync_end >= mode.vsync_start &&
                       mode.vtotal >= mode.vsync_end;
  if (!ordered) [[unlikely]] return BlockError::BadArgument;
  if (options.dsc && type != IntfType::Dp && (options.dsc_bpp == 0 || options.dsc_bpc == 0)) [[unlikely]] return BlockError::BadArgument;
  if (options.bonded_dsi && type != IntfType::Dsi) [[unlikely]] return BlockError::BadArgument;

  uint32_t hdisplay = mode.hdisplay, hsync_start = mode.hsync_start, hsync_end = mode.hsync_end, htotal = mode.htotal;
  if (options.bonded_dsi) {   // each INTF of the pair carries half of the horizontal values
    if ((hdisplay & 1u) != 0) [[unlikely]] return BlockError::BadArgument;
    hdisplay >>= 1, hsync_start >>= 1, hsync_end >>= 1, htotal >>= 1;
  }
  IntfTiming t{};
  t.width = t.xres = hdisplay;
  t.height = t.yres = mode.vdisplay;
  t.h_back_porch = htotal - hsync_end;
  t.h_front_porch = hsync_start - hdisplay;
  t.hsync_pulse_width = hsync_end - hsync_start;
  t.v_back_porch = mode.vtotal - mode.vsync_end;
  t.v_front_porch = mode.vsync_start - mode.vdisplay;
  t.vsync_pulse_width = mode.vsync_end - mode.vsync_start;
  t.hsync_skew = 0;
  // DSI cannot drive active-low syncs.
  t.hsync_negative = type != IntfType::Dsi && mode.hsync_negative;
  t.vsync_negative = type != IntfType::Dsi && mode.vsync_negative;
  t.wide_bus = options.wide_bus;
  t.compression = options.dsc;

  if (type == IntfType::Dp && options.wide_bus) {
    t.h_back_porch += t.h_front_porch, t.h_front_porch = 0;
    t.v_back_porch += t.v_front_porch, t.v_front_porch = 0;
    t.width >>= 1, t.xres >>= 1, t.h_back_porch >>= 1, t.h_front_porch >>= 1, t.hsync_pulse_width >>= 1;
  }
  if (type != IntfType::Dp && options.dsc) {
    t.width = t.xres = div_round_up(uint64_t{t.width} * options.dsc_bpp, uint64_t{options.dsc_bpc} * 3);
    t.dce_bytes_per_line = options.dce_bytes_per_line;
  }
  *out = t;
  return BlockError::None;
}

BlockError compute_intf_registers(const IntfTiming& p, IntfType type, uint8_t dpu_major, IntfTimingRegisters* out) {
  *out = IntfTimingRegisters{};
  const uint64_t hsync_period = uint64_t{p.hsync_pulse_width} + p.h_back_porch + p.width + p.h_front_porch;
  const uint64_t vsync_period = uint64_t{p.vsync_pulse_width} + p.v_back_porch + p.height + p.v_front_porch;
  if (p.width == 0 || p.height == 0 || p.xres == 0 || p.yres == 0 || !fits16(hsync_period) || !fits16(vsync_period) || !fits16(p.hsync_pulse_width))
      [[unlikely]] {
    return BlockError::BadArgument;
  }
  if (p.xres > p.width || p.yres > p.height) [[unlikely]] return BlockError::BadArgument;
  const bool dp = type == IntfType::Dp;

  uint64_t display_v_start = (uint64_t{p.vsync_pulse_width} + p.v_back_porch) * hsync_period + p.hsync_skew;
  uint64_t display_v_end = (vsync_period - p.v_front_porch) * hsync_period + p.hsync_skew - 1;
  const uint64_t hsync_start_x = uint64_t{p.h_back_porch} + p.hsync_pulse_width;
  const uint64_t hsync_end_x = hsync_period - p.h_front_porch - 1;

  uint64_t active_h_start = 0, active_h_end = 0, active_v_start = 0, active_v_end = 0;
  uint32_t config = 0;
  if (p.width != p.xres) active_h_start = hsync_start_x, active_h_end = hsync_start_x + p.xres - 1;   // border fill
  if (p.height != p.yres) active_v_start = display_v_start, active_v_end = display_v_start + uint64_t{p.yres} * hsync_period - 1;
  uint64_t active_hctl = 0;
  if (active_h_end != 0) active_hctl = (active_h_end << 16) | active_h_start, config |= intf_reg::kConfigActiveH;
  if (active_v_end != 0) config |= intf_reg::kConfigActiveV;
  uint64_t display_hctl = (hsync_end_x << 16) | hsync_start_x;

  uint32_t config2 = p.wide_bus ? intf_reg::kConfig2DatabusWiden : 0;
  uint64_t data_width = p.width;
  if (p.compression && !dp) {
    data_width = div_round_up(p.dce_bytes_per_line, p.wide_bus ? 6 : 3);
  } else if (p.wide_bus && !dp) {
    data_width = p.width >> 1;
  }
  if (p.compression && !dp && dpu_major >= 7) config2 |= intf_reg::kConfig2DceDataCompress;
  if (data_width == 0) [[unlikely]] return BlockError::BadArgument;
  const uint64_t display_data_hctl = ((hsync_start_x + data_width - 1) << 16) | hsync_start_x;

  if (dp) {
    display_v_start += uint64_t{p.hsync_pulse_width} + p.h_back_porch;
    display_v_end -= p.h_front_porch;
    active_h_start = hsync_start_x;
    active_h_end = active_h_start + p.xres - 1;
    active_v_start = display_v_start;
    active_v_end = active_v_start + uint64_t{p.yres} * hsync_period - 1;
    active_hctl = (active_h_end << 16) | active_h_start;
    display_hctl = active_hctl;
    config |= intf_reg::kConfigActiveH | intf_reg::kConfigActiveV;
  }
  if (!fits16(hsync_end_x) || !fits16(active_h_end) || !fits16(hsync_start_x + data_width - 1) || display_v_end > 0xffffffffu ||
      active_v_end > 0xffffffffu || vsync_period * hsync_period > 0xffffffffu) [[unlikely]] {
    return BlockError::BadArgument;
  }
  if (dpu_major >= 5 && !(p.compression && !p.wide_bus)) config2 |= intf_reg::kConfig2DataHctlEn;

  out->hsync_ctl = static_cast<uint32_t>((hsync_period << 16) | p.hsync_pulse_width);
  out->vsync_period_f0 = static_cast<uint32_t>(vsync_period * hsync_period);
  out->vsync_pulse_width_f0 = static_cast<uint32_t>(uint64_t{p.vsync_pulse_width} * hsync_period);
  out->display_v_start = static_cast<uint32_t>(display_v_start);
  out->display_v_end = static_cast<uint32_t>(display_v_end);
  out->active_v_start = static_cast<uint32_t>(active_v_start);
  out->active_v_end = static_cast<uint32_t>(active_v_end);
  out->display_hctl = static_cast<uint32_t>(display_hctl);
  out->active_hctl = static_cast<uint32_t>(active_hctl);
  out->display_data_hctl = static_cast<uint32_t>(display_data_hctl);
  out->active_data_hctl = 0;
  out->polarity_ctl = (p.hsync_negative ? intf_reg::kPolarityHsyncLow : 0) | (p.vsync_negative ? intf_reg::kPolarityVsyncLow : 0);
  out->config_set = config;
  out->config2 = config2;
  return BlockError::None;
}

ProgFetch compute_prog_fetch(const IntfTiming& t, uint32_t worst_case_lines) {
  const uint32_t sof = t.v_back_porch + t.vsync_pulse_width;
  if (sof >= worst_case_lines) return ProgFetch{false, 0};
  const uint32_t needed = worst_case_lines - sof;
  const uint32_t lines = t.v_front_porch < needed ? t.v_front_porch : needed;
  const uint64_t vtotal = uint64_t{t.vsync_pulse_width} + t.v_back_porch + t.height + t.v_front_porch;
  const uint64_t htotal = uint64_t{t.hsync_pulse_width} + t.h_back_porch + t.width + t.h_front_porch;
  return ProgFetch{true, static_cast<uint32_t>((vtotal - lines) * htotal + 1)};
}

BlockError Intf::program_timing(const IntfTiming& timing, const PanelFormat& format) {
  IntfTimingRegisters v;
  const BlockError error = compute_intf_registers(timing, intf_.type, catalog_.major, &v);
  if (error != BlockError::None) [[unlikely]] return error;
  mdp_.write32(reg(intf_reg::kHsyncCtl), v.hsync_ctl);
  mdp_.write32(reg(intf_reg::kVsyncPeriodF0), v.vsync_period_f0);
  mdp_.write32(reg(intf_reg::kVsyncPulseWidthF0), v.vsync_pulse_width_f0);
  mdp_.write32(reg(intf_reg::kDisplayHctl), v.display_hctl);
  mdp_.write32(reg(intf_reg::kDisplayVStartF0), v.display_v_start);
  mdp_.write32(reg(intf_reg::kDisplayVEndF0), v.display_v_end);
  mdp_.write32(reg(intf_reg::kActiveHctl), v.active_hctl);
  mdp_.write32(reg(intf_reg::kActiveVStartF0), v.active_v_start);
  mdp_.write32(reg(intf_reg::kActiveVEndF0), v.active_v_end);
  mdp_.write32(reg(intf_reg::kBorderColor), 0);
  mdp_.write32(reg(intf_reg::kUnderflowColor), intf_reg::kUnderflowColorValue);
  mdp_.write32(reg(intf_reg::kHsyncSkew), timing.hsync_skew);
  mdp_.write32(reg(intf_reg::kPolarityCtl), v.polarity_ctl);
  mdp_.write32(reg(intf_reg::kFrameLineCountEn), intf_reg::kFrameLineCountEnValue);
  mdp_.set_bits32(reg(intf_reg::kConfig), v.config_set);   // keeps PROG_FETCH_EN (section 6)
  mdp_.write32(reg(intf_reg::kPanelFormat), encode_panel_format(format));
  if (catalog_.major >= 5) {
    mdp_.write32(reg(intf_reg::kConfig2), v.config2);
    mdp_.write32(reg(intf_reg::kDisplayDataHctl), v.display_data_hctl);
    mdp_.write32(reg(intf_reg::kActiveDataHctl), v.active_data_hctl);
  }
  return BlockError::None;
}

void Intf::set_prog_fetch(const ProgFetch& fetch) {
  if (fetch.enable) {
    mdp_.write32(reg(intf_reg::kProgFetchStart), fetch.start);
    mdp_.set_bits32(reg(intf_reg::kConfig), intf_reg::kConfigProgFetch);
  } else {
    mdp_.clear_bits32(reg(intf_reg::kConfig), intf_reg::kConfigProgFetch);
  }
}

BlockError Intf::bind_pingpong(uint8_t pingpong) {
  uint32_t value = intf_reg::kMuxNone;
  if (pingpong != kNoBlock) {
    if (pingpong >= kPingpongCwbFirst || catalog_.find_pingpong(pingpong) == nullptr) [[unlikely]] return BlockError::NoSuchBlock;
    value = pingpong;
  }
  mdp_.update32(reg(intf_reg::kMux), 0xfu, value);
  return BlockError::None;
}

BlockError Intf::tear_check(TearCheck** out) {
  *out = nullptr;
  if (!catalog_.tear_in_intf()) [[unlikely]] return BlockError::Unsupported;   // DPU < 5: in the PINGPONG
  if (intf_.type != IntfType::Dsi) [[unlikely]] return BlockError::NoSuchBlock;   // command mode exists on DSI only
  *out = &tear_;
  return BlockError::None;
}

BlockError Intf::set_vsync_source(uint8_t source) {
  if (!catalog_.tear_in_intf()) [[unlikely]] return BlockError::Unsupported;
  if (source > 0xf) [[unlikely]] return BlockError::BadArgument;
  mdp_.write32(reg(intf_reg::kTearMdpVsyncSel), source);
  return BlockError::None;
}

BlockError Intf::start_watchdog(uint32_t fps) {
  if (!catalog_.watchdog_in_intf()) [[unlikely]] return BlockError::Unsupported;   // DPU < 8: TOP timers
  const uint32_t load = watchdog_load_for_fps(fps);
  if (load == 0) [[unlikely]] return BlockError::BadArgument;
  mdp_.write32(reg(intf_reg::kWatchdogLoad), load);
  mdp_.write32(reg(intf_reg::kWatchdogCtl), top_reg::kWatchdogCtlClear);
  mdp_.write32(reg(intf_reg::kWatchdogCtl2), top_reg::kWatchdogHeartbeat | top_reg::kWatchdogEnable | top_reg::kWatchdogSelect16);
  mdp_.write32(reg(intf_reg::kTearMdpVsyncSel), vsync_source::watchdog(0));
  return BlockError::None;
}

BlockError Intf::stop_watchdog() {
  if (!catalog_.watchdog_in_intf()) [[unlikely]] return BlockError::Unsupported;
  mdp_.clear_bits32(reg(intf_reg::kWatchdogCtl2), top_reg::kWatchdogEnable);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
