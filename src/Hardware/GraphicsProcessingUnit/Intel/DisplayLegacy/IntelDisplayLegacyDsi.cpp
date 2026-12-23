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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacySidebandRegisters.hpp"

namespace hardware::intel_display_legacy {

namespace {

constexpr uint64_t div_up(uint64_t value, uint64_t divisor) { return (value + divisor - 1) / divisor; }

// VLV_MIPI_PORT_CTRL fields (section 12.22 enable step 7 and disable step 5). The lane configuration field position (bits 3:0) is the
// reference driver's (`LANE_CONFIGURATION_MASK`); the document gives only its values.
constexpr uint32_t kDpiEnable = 1u << 31;
constexpr uint32_t kDualLinkMode = 1u << 26;
constexpr uint32_t kDitheringEnable = 1u << 25;
constexpr uint32_t kAfeLatchout = 1u << 17;
constexpr uint32_t kLpOutputHold = 1u << 16;
constexpr uint32_t kLaneConfigurationMask = 0xFu;
constexpr uint32_t kLaneConfigurationDualLinkA = 1;
constexpr uint32_t kLaneConfigurationDualLinkB = 2;
constexpr uint32_t kPixelOverlapShift = 30;
constexpr uint32_t kPixelOverlapMask = 3u << kPixelOverlapShift;

// FLISDSI registers of the device-ready step (enable step 5).
constexpr uint32_t kFlisRcomp = 0x04, kFlisBandGap = 0x08, kFlisBandGapControl = 0x0F;

constexpr uint32_t mask_bits(uint32_t value, uint32_t bits) { return bits >= 32 ? value : value & ((1u << bits) - 1); }

}  // namespace

const char* dsi_config_status_name(DsiConfigStatus status) {
  switch (status) {
    case DsiConfigStatus::Ok: return "ok";
    case DsiConfigStatus::NoDsiChild: return "no DSI child device";
    case DsiConfigStatus::NoConfig: return "no MIPI configuration";
    case DsiConfigStatus::BadValue: return "undefined MIPI configuration value";
    case DsiConfigStatus::BadVbt: return "bad VBT";
  }
  return "unknown";
}

const char* dsi_plan_check_name(DsiPlanCheck check) {
  switch (check) {
    case DsiPlanCheck::Ok: return "ok";
    case DsiPlanCheck::WrongPlatform: return "wrong platform";
    case DsiPlanCheck::BadPipe: return "port not on this pipe";
    case DsiPlanCheck::ModeInvalid: return "mode invalid";
    case DsiPlanCheck::ClockRefused: return "clock refused";
    case DsiPlanCheck::BadDphy: return "D-PHY parameters refused";
  }
  return "unknown";
}

DsiConfigStatus parse_dsi_config(const Vbt& vbt, const VbtInfo& info, DsiConfig* out) {
  DsiConfig config;
  // Block 2: the DSI child and its port.
  bool found = false;
  for (const VbtChild& child : info.child_view()) {
    if (!child.is_dsi()) continue;
    if (child.dvo_port == vbt::kDvoPortMipia) config.ports = kDsiPortA;
    else if (child.dvo_port == vbt::kDvoPortMipic) config.ports = kDsiPortC;
    else [[unlikely]] return DsiConfigStatus::NoDsiChild;
    found = true;
    break;
  }
  if (!found) [[unlikely]] return DsiConfigStatus::NoDsiChild;

  ConstByteView block;
  if (!vbt.find_block(vbt::kBdbMipiConfig, &block)) [[unlikely]] return DsiConfigStatus::BadVbt;
  const uint8_t panel = info.panel.type;
  if (block.empty() || panel >= vbt::kMaxMipiConfigurations) [[unlikely]] return DsiConfigStatus::NoConfig;
  const ConstByteView c = vbt_field_bytes(block, vbt::bdb_mipi_config::kConfig, panel);
  if (c.size() < vbt::mipi_config::kSize) [[unlikely]] return DsiConfigStatus::NoConfig;
  namespace m = vbt::mipi_config;

  config.lanes = static_cast<uint8_t>(vbt_field(c, m::kLaneCnt) + 1);
  const uint32_t format = vbt_field(c, m::kVideomodeColorFormat);
  if (format < 1 || format > 4) [[unlikely]] return DsiConfigStatus::BadValue;
  config.format = static_cast<DsiPixelFormat>(format);
  config.command_mode = vbt_field(c, m::kIsCmdMode) != 0;
  if (!config.command_mode) {
    const uint32_t mode = vbt_field(c, m::kVideoTransferMode);
    if (mode < 1 || mode > 3) [[unlikely]] return DsiConfigStatus::BadValue;
    config.video_mode = static_cast<DsiVideoMode>(mode);
  }
  const uint32_t dual = vbt_field(c, m::kDualLink);
  if (dual > 2) [[unlikely]] return DsiConfigStatus::BadValue;
  config.dual_link = static_cast<DsiDualLink>(dual);
  config.pixel_overlap = static_cast<uint8_t>(vbt_field(c, m::kPixelOverlap));
  config.escape_clock_sel = static_cast<uint8_t>(vbt_field(c, m::kByteClkSel));
  if (config.escape_clock_sel > 2) [[unlikely]] return DsiConfigStatus::BadValue;
  config.bta_disabled = vbt_field(c, m::kBtaDisable) != 0;
  config.eot_disabled = vbt_field(c, m::kEotPktDisabled) != 0;
  config.clock_stop = vbt_field(c, m::kEnableClkStop) != 0;
  config.rgb_flip = vbt_field(c, m::kRgbFlip) != 0;
  config.cabc_supported = vbt_field(c, m::kCabcSupported) != 0;
  config.board = vbt_field(c, m::kPwmBlc) != 0 ? DsiBoardControl::Soc : DsiBoardControl::Pmic;
  config.target_burst_khz = vbt_field(c, m::kTargetBurstModeFreq);
  config.lp_rx_timeout = vbt_field(c, m::kLpRxTimeout);
  config.turnaround_timeout = vbt_field(c, m::kTurnAroundTimeout);
  config.device_reset_timer = vbt_field(c, m::kDeviceResetTimer);
  config.master_init_timer = vbt_field(c, m::kMasterInitTimer);
  config.dbi_bw_timer = vbt_field(c, m::kDbiBwTimer);
  config.ths_prepare = vbt_field(c, m::kThsPrepare);
  config.tclk_prepare = vbt_field(c, m::kTclkPrepare);
  config.ths_prepare_hszero = vbt_field(c, m::kThsPrepareHszero);
  config.tclk_prepare_clkzero = vbt_field(c, m::kTclkPrepareClkzero);
  config.tclk_trail = vbt_field(c, m::kTclkTrail);
  config.ths_trail = vbt_field(c, m::kThsTrail);
  if (config.dual_link != DsiDualLink::None) {
    config.ports = kDsiPortA | kDsiPortC;
    // BDB 197+: the DCS backlight and CABC ports of a dual link (0 port A, 1 port C, 2 both); older VBTs: both ports.
    auto ports_of = [](uint32_t code) -> uint8_t { return code == 0 ? kDsiPortA : (code == 1 ? kDsiPortC : kDsiPortA | kDsiPortC); };
    const bool new_vbt = vbt.version() >= 197;
    config.dcs_backlight_ports = new_vbt ? ports_of(vbt_field(c, m::kDlDcsBacklightPorts)) : config.ports;
    config.dcs_cabc_ports = new_vbt ? ports_of(vbt_field(c, m::kDlDcsCabcPorts)) : config.ports;
  } else {
    config.dcs_backlight_ports = config.ports;
    config.dcs_cabc_ports = config.ports;
  }
  if (!config.cabc_supported) config.dcs_cabc_ports = 0;

  const ConstByteView pps = vbt_field_bytes(block, vbt::bdb_mipi_config::kPps, panel);
  namespace p = vbt::mipi_pps_data;
  config.panel_on_delay_ms = vbt_field(pps, p::kPanelOnDelay) / 10;
  config.panel_off_delay_ms = vbt_field(pps, p::kPanelOffDelay) / 10;
  config.backlight_on_delay_ms = vbt_field(pps, p::kBlEnableDelay) / 10;
  config.backlight_off_delay_ms = vbt_field(pps, p::kBlDisableDelay) / 10;
  config.power_cycle_delay_ms = vbt_field(pps, p::kPanelPowerCycleDelay) / 10;
  if (vbt.version() >= 190) config.pmic_i2c_bus = static_cast<uint8_t>(vbt_field(block, vbt::bdb_mipi_config::kPmicI2cBusNumber, panel));

  // Block 43: the brightness precision of the DCS backlight (BDB 236+).
  ConstByteView backlight;
  if (vbt.version() >= 236 && vbt.find_block(vbt::kBdbLfpBacklight, &backlight) && !backlight.empty()) {
    const uint32_t bits = vbt_field(backlight, vbt::bdb_lfp_backlight::kBrightnessPrecisionBits, panel);
    if (bits != 0) config.dcs_precision_bits = static_cast<uint8_t>(bits);
  }
  *out = config;
  return DsiConfigStatus::Ok;
}

Optional<DsiDphy> dsi_dphy(const DsiConfig& config, uint32_t bit_rate_khz) {
  if (bit_rate_khz == 0 || config.escape_clock_sel > 2 || config.lanes < 1 || config.lanes > 4) [[unlikely]] return {};
  const int64_t ui_den = bit_rate_khz;
  constexpr int64_t kUiNum = 1000000;
  constexpr int64_t kMul = 2;
  auto ceil_div = [](int64_t value, int64_t divisor) -> int64_t { return value <= 0 ? 0 : (value + divisor - 1) / divisor; };
  auto at_most = [](int64_t value, int64_t limit) -> uint32_t { return static_cast<uint32_t>(value > limit ? limit : value); };

  const int64_t tlpx_ns = config.escape_clock_sel == 0 ? 50 : (config.escape_clock_sel == 1 ? 100 : 200);
  DsiDphy d;
  d.lp_byte_clk = static_cast<uint32_t>(ceil_div(tlpx_ns * ui_den, 8 * kUiNum));
  const int64_t ths_prepare_ns = config.ths_prepare > config.tclk_prepare ? config.ths_prepare : config.tclk_prepare;
  d.prepare = at_most(ceil_div(ths_prepare_ns * ui_den, kUiNum * kMul), 0x3F);
  int64_t exit_zero = ceil_div((int64_t{config.ths_prepare_hszero} - ths_prepare_ns) * ui_den, kUiNum * kMul);
  // The exit zero count must be at least 11 UI-pairs: plus 1 below 55 * ui_den / ui_num when that division has a remainder.
  if (exit_zero < 55 * ui_den / kUiNum && (55 * ui_den) % kUiNum != 0) exit_zero += 1;
  d.exit_zero = at_most(exit_zero, 0x3F);
  d.clk_zero = at_most(ceil_div((int64_t{config.tclk_prepare_clkzero} - ths_prepare_ns) * ui_den, kUiNum * kMul), 0xFF);
  const int64_t trail_ns = config.tclk_trail > config.ths_trail ? config.tclk_trail : config.ths_trail;
  d.trail = at_most(ceil_div(trail_ns * ui_den, kUiNum * kMul), 0x1F);
  d.dphy_param = d.exit_zero << dsi::kExitZeroCountShift | d.trail << dsi::kTrailCountShift | d.clk_zero << dsi::kClkZeroCountShift |
                 d.prepare << dsi::kPrepareCountShift;

  const int64_t extra = config.lanes <= 2 ? 2 : (config.lanes == 3 ? 4 : 3);
  const int64_t tlpx_ui = ceil_div(tlpx_ns * ui_den, kUiNum);
  // The reference mixes the ns value ths_trail into the second (UI) term; kept as the document writes it.
  const int64_t hs_to_lp_data = ceil_div(4 * tlpx_ui + d.prepare * 2 + d.exit_zero * 2 + 10, 8);
  const int64_t trail_term = ceil_div(int64_t{config.ths_trail} + 2 * tlpx_ui, 8);
  d.high_low_switch = static_cast<uint32_t>((hs_to_lp_data > trail_term ? hs_to_lp_data : trail_term) + extra);
  const int64_t lp_to_hs = ceil_div(4 * tlpx_ui + d.prepare * 2 + d.clk_zero * 2, 8) + extra;
  const int64_t hs_to_lp = ceil_div(2 * tlpx_ui + d.trail * 2 + 8, 8) + extra;
  d.clk_lane_switch = static_cast<uint32_t>(lp_to_hs) << 16 | static_cast<uint32_t>(hs_to_lp & 0xFFFF);
  return d;
}

uint32_t dsi_txbyteclkhs(uint64_t pixels, uint32_t bpp, uint32_t lanes, uint32_t burst_ratio) {
  if (lanes == 0) [[unlikely]] return 0;
  const uint64_t bytes = div_up(pixels * bpp * burst_ratio, 800);
  const uint64_t clocks = div_up(bytes, lanes);
  return static_cast<uint32_t>(clocks > 0xFFFFFFFFu ? 0xFFFFFFFFu : clocks);
}

Optional<DsiPlan> plan_dsi(const Chip& chip, const DsiConfig& config, const DisplayMode& panel_mode, uint8_t pipe, DsiPlanCheck* why) {
  auto fail = [why](DsiPlanCheck check) -> Optional<DsiPlan> {
    if (why) *why = check;
    return {};
  };
  if (!is_vlv_or_chv(chip.platform)) [[unlikely]] return fail(DsiPlanCheck::WrongPlatform);
  const uint8_t ports = config.ports & (kDsiPortA | kDsiPortC);
  const bool dual = ports == (kDsiPortA | kDsiPortC);
  if (dual != (config.dual_link != DsiDualLink::None)) [[unlikely]] return fail(DsiPlanCheck::BadPipe);
  const bool pipe_ok = dual ? pipe <= 1 : (ports == kDsiPortA ? pipe == 0 : (ports == kDsiPortC && pipe == 1));
  if (!pipe_ok) [[unlikely]] return fail(DsiPlanCheck::BadPipe);
  if (validate_mode(chip.platform, panel_mode, false) != ModeStatus::Ok || panel_mode.interlace) [[unlikely]] {
    return fail(DsiPlanCheck::ModeInvalid);
  }

  DsiPlan plan;
  plan.config = config;
  plan.pipe = pipe;
  plan.panel_mode = panel_mode;
  DsiLinkClockInput input;
  input.mode = panel_mode;
  input.format = config.format;
  input.lanes = config.lanes;
  input.command_mode = config.command_mode;
  input.video_mode = config.video_mode;
  input.dual_link = config.dual_link;
  input.pixel_overlap = config.pixel_overlap;
  input.target_burst_khz = config.target_burst_khz;
  const Optional<DsiLinkClock> link = dsi_link_clock(input);
  if (!link.has_value()) [[unlikely]] return fail(DsiPlanCheck::ClockRefused);
  plan.link = link.value();
  const Optional<DsiPllPlan> pll = plan_dsi_pll(chip.platform, plan.link.pclk_khz, config.format, config.lanes, ports, dual);
  if (!pll.has_value()) [[unlikely]] return fail(DsiPlanCheck::ClockRefused);
  plan.pll = pll.value();
  const Optional<DsiDphy> dphy = dsi_dphy(config, plan.link.bit_rate_khz);
  if (!dphy.has_value()) [[unlikely]] return fail(DsiPlanCheck::BadDphy);
  plan.dphy = dphy.value();

  // Steps 3 to 9 (per link: dual link halves the horizontal values, front/back adds the overlap to the active width).
  const uint32_t bpp = dsi_bits_per_pixel(config.format);
  const uint32_t ratio = plan.link.burst_ratio;
  uint32_t hactive = panel_mode.hdisplay;
  uint32_t hfp = panel_mode.hsync_start - panel_mode.hdisplay;
  uint32_t hsync = panel_mode.hsync_end - panel_mode.hsync_start;
  uint32_t hbp = panel_mode.htotal - panel_mode.hsync_end;
  if (dual) {
    hactive /= 2;
    hfp /= 2;
    hsync /= 2;
    hbp /= 2;
    if (config.dual_link == DsiDualLink::FrontBack) hactive += config.pixel_overlap;
  }
  DsiPortRegisters& r = plan.port;
  r.dpi_resolution = uint32_t{panel_mode.vdisplay} << dsi::kVerticalAddressShift | (hactive & 0xFFFFu);
  r.hactive = dsi_txbyteclkhs(hactive, bpp, config.lanes, ratio);
  r.hfp = dsi_txbyteclkhs(hfp, bpp, config.lanes, ratio);
  r.hsync = dsi_txbyteclkhs(hsync, bpp, config.lanes, ratio);
  r.hbp = dsi_txbyteclkhs(hbp, bpp, config.lanes, ratio);
  r.vfp = panel_mode.vsync_start - panel_mode.vdisplay;
  r.vsync = panel_mode.vsync_end - panel_mode.vsync_start;
  r.vbp = panel_mode.vtotal - panel_mode.vsync_end;
  constexpr uint32_t kChannel = 0;   // virtual channel 0
  r.func_prg = config.lanes;
  if (config.command_mode) r.func_prg |= kChannel << dsi::kCmdModeChannelNumberShift | dsi::kCmdModeDataWidth8Bit;
  else r.func_prg |= kChannel << dsi::kVidModeChannelNumberShift | uint32_t{static_cast<uint8_t>(config.format)} << 7;
  const uint64_t timeout_pixels = !config.command_mode && config.video_mode == DsiVideoMode::Burst
                                      ? uint64_t{panel_mode.htotal}
                                      : uint64_t{panel_mode.vtotal} * panel_mode.htotal;
  const uint64_t timeout = uint64_t{dsi_txbyteclkhs(timeout_pixels, bpp, config.lanes, ratio)} + 1;
  r.hs_tx_timeout = static_cast<uint32_t>(timeout > 0xFFFFFFu ? 0xFFFFFFu : timeout);
  r.init_count_first = 20 * 100;   // txclkesc(100) at the escape clock divider 1 of step 1 (20 escape clocks per us)
  r.eot_disable = (config.eot_disabled ? dsi::kEotDisable : 0u) | (config.clock_stop ? dsi::kClockstop : 0u);
  if (!config.command_mode) {
    r.video_mode_format = (config.bta_disabled ? dsi::kDisableVideoBta : 0u) | dsi::kIpTgConfig | dsi::kRandomDpiDisplayResolution |
                          static_cast<uint8_t>(config.video_mode);
  }

  plan.pipe_mode = panel_mode;
  plan.pipe_mode.clock_khz = plan.pll.pipe_clock_khz;
  plan.pipe_bpc = config.format == DsiPixelFormat::Rgb888 ? 8 : 6;
  if (why) *why = DsiPlanCheck::Ok;
  return plan;
}

// ---- The output

IntelDisplayLegacyDsi::IntelDisplayLegacyDsi(const DisplayIo& io, const DsiPlan& plan, const DsiOutputSetup& setup)
    : io_(io), plan_(plan), setup_(setup), pll_(io), fifo_(io), power_off_us_(io.time().now_us()) {}

uint32_t IntelDisplayLegacyDsi::outputs() const {
  return ((plan_.config.ports & kDsiPortA) ? kOutputDsiA : 0u) | ((plan_.config.ports & kDsiPortC) ? kOutputDsiC : 0u);
}

DisplayStatus IntelDisplayLegacyDsi::run_sequence(DsiSequenceId id) {
  if (setup_.sequences == nullptr) return DisplayStatus::Ok;
  return setup_.sequences->run(id);
}

void IntelDisplayLegacyDsi::prepare() {
  const DsiConfig& c = plan_.config;
  const DsiPortRegisters& r = plan_.port;
  // Step 1: the escape clock divider (shared, in port A's register) to 1; read requests at high priority.
  io_.modify(dsi::kMipiCtrl, dsi::kEscapeClockDividerMask.mask(), dsi::kEscapeClockDivider1, 0);
  for_each_port([&](uint8_t port) {
    io_.modify(dsi::kMipiCtrl, dsi::kReadRequestPriorityMask.mask(), dsi::kReadRequestPriorityHigh, port);
    // Step 2.
    io_.write(dsi::kMipiIntrStat, 0xFFFFFFFFu, port);
    io_.write(dsi::kMipiIntrEn, 0xFFFFFFFFu, port);
    // Step 3.
    io_.write(dsi::kMipiDphyParam, plan_.dphy.dphy_param, port);
    io_.write(dsi::kMipiDpiResolution, r.dpi_resolution, port);
    // Step 4.
    io_.write(dsi::kMipiHactiveAreaCount, r.hactive, port);
    io_.write(dsi::kMipiHfpCount, r.hfp, port);
    io_.write(dsi::kMipiHsyncPaddingCount, r.hsync, port);
    io_.write(dsi::kMipiHbpCount, r.hbp, port);
    io_.write(dsi::kMipiVfpCount, r.vfp, port);
    io_.write(dsi::kMipiVsyncPaddingCount, r.vsync, port);
    io_.write(dsi::kMipiVbpCount, r.vbp, port);
    // Step 5.
    io_.write(dsi::kMipiDsiFuncPrg, r.func_prg, port);
    // Step 6.
    io_.write(dsi::kMipiHsTxTimeout, r.hs_tx_timeout, port);
    io_.write(dsi::kMipiLpRxTimeout, mask_bits(c.lp_rx_timeout, 24), port);
    io_.write(dsi::kMipiTurnAroundTimeout, mask_bits(c.turnaround_timeout, 6), port);
    io_.write(dsi::kMipiDeviceResetTimer, mask_bits(c.device_reset_timer, 16), port);
    // Step 7: the second MIPI_INIT_COUNT write wins.
    io_.write(dsi::kMipiInitCount, r.init_count_first, port);
    io_.write(dsi::kMipiEotDisable, r.eot_disable, port);
    io_.write(dsi::kMipiInitCount, mask_bits(c.master_init_timer, 16), port);
    // Step 8.
    io_.write(dsi::kMipiHighLowSwitchCount, plan_.dphy.high_low_switch, port);
    io_.write(dsi::kMipiLpByteclk, mask_bits(plan_.dphy.lp_byte_clk, 16), port);
    io_.write(dsi::kMipiDbiBwCtrl, c.dbi_bw_timer, port);
    io_.write(dsi::kMipiClkLaneSwitchTimeCnt, plan_.dphy.clk_lane_switch, port);
    // Step 9.
    if (!c.command_mode) io_.write(dsi::kMipiVideoModeFormat, r.video_mode_format, port);
  });
}

DisplayStatus IntelDisplayLegacyDsi::device_ready() {
  Sideband* sideband = io_.sideband();
  if (sideband == nullptr) [[unlikely]] return DisplayStatus::NoSideband;
  // The PHY compensation (needed after every power gate) and the band gap reset.
  SidebandStatus status = sideband->iosf_write(iosf::kFlisDsi, kFlisRcomp, 0x0004);
  if (status == SidebandStatus::Ok) status = sideband->iosf_write(iosf::kFlisDsi, kFlisBandGap, 1);
  if (status == SidebandStatus::Ok) status = sideband->iosf_write(iosf::kFlisDsi, kFlisBandGapControl, 5);
  if (status == SidebandStatus::Ok) status = sideband->iosf_write(iosf::kFlisDsi, kFlisBandGapControl, 0x25);
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  io_.delay_us(kBandGapWaitUs);
  status = sideband->iosf_write(iosf::kFlisDsi, kFlisBandGapControl, 0);
  if (status == SidebandStatus::Ok) status = sideband->iosf_write(iosf::kFlisDsi, kFlisBandGap, 0);
  if (status != SidebandStatus::Ok) [[unlikely]] return from_sideband(status);
  for_each_port([&](uint8_t port) {
    io_.write(dsi::kMipiDeviceReady, dsi::kUlpsStateEnter, port);
    io_.delay_us(kUlpsWaitUs);
    // The PHY transparent latch: one bit, in port A's register, for both ports.
    io_.modify(dsi::kVlvMipiPortCtrl, 0, kLpOutputHold, 0);
    io_.delay_us(kHoldWaitUs);
    io_.write(dsi::kMipiDeviceReady, dsi::kUlpsStateExit, port);
    io_.delay_us(kUlpsWaitUs);
    io_.write(dsi::kMipiDeviceReady, dsi::kDeviceReady, port);
    io_.delay_us(kUlpsWaitUs);
  });
  return DisplayStatus::Ok;
}

void IntelDisplayLegacyDsi::port_enable(uint8_t pipe) {
  const DsiConfig& c = plan_.config;
  if (c.dual_link == DsiDualLink::FrontBack) {
    io_.modify(reg::kVlvChicken3, kPixelOverlapMask, (uint32_t{c.pixel_overlap} << kPixelOverlapShift) & kPixelOverlapMask);
  }
  const bool dual = (c.ports & (kDsiPortA | kDsiPortC)) == (kDsiPortA | kDsiPortC);
  for_each_port([&](uint8_t port) {
    uint32_t value = io_.read(dsi::kVlvMipiPortCtrl, port) & ~(kLaneConfigurationMask | kDualLinkMode);
    if (dual) {
      value |= c.dual_link == DsiDualLink::PixelAlternate ? kDualLinkMode : 0u;
      value |= pipe != 0 ? kLaneConfigurationDualLinkB : kLaneConfigurationDualLinkA;
    }
    if (c.format != DsiPixelFormat::Rgb888) value |= kDitheringEnable;
    io_.write(dsi::kVlvMipiPortCtrl, value | kDpiEnable, port);
    io_.post(dsi::kVlvMipiPortCtrl, port);
  });
}

void IntelDisplayLegacyDsi::port_disable() {
  for_each_port([&](uint8_t port) {
    io_.modify(dsi::kVlvMipiPortCtrl, kDpiEnable, 0, port);
    io_.post(dsi::kVlvMipiPortCtrl, port);
  });
}

void IntelDisplayLegacyDsi::unprepare() {
  for_each_port([&](uint8_t port) {
    io_.write(dsi::kMipiDeviceReady, 0, port);
    io_.modify(dsi::kMipiCtrl, dsi::kEscapeClockDividerMask.mask(),
               (uint32_t{plan_.config.escape_clock_sel} << dsi::kEscapeClockDividerShift) & dsi::kEscapeClockDividerMask.mask(), port);
    io_.write(dsi::kMipiEotDisable, dsi::kClockstop, port);
    io_.modify(dsi::kMipiDsiFuncPrg, dsi::kVidModeFormatMask.mask(), 0, port);
    io_.write(dsi::kMipiDeviceReady, dsi::kDeviceReady, port);
  });
}

DisplayStatus IntelDisplayLegacyDsi::clear_device_ready() {
  DisplayStatus status = DisplayStatus::Ok;
  for_each_port([&](uint8_t port) {
    io_.write(dsi::kMipiDeviceReady, dsi::kDeviceReady | dsi::kUlpsStateEnter, port);
    io_.delay_us(kClearReadyWaitUs);
    io_.write(dsi::kMipiDeviceReady, dsi::kDeviceReady | dsi::kUlpsStateExit, port);
    io_.delay_us(kClearReadyWaitUs);
    io_.write(dsi::kMipiDeviceReady, dsi::kDeviceReady | dsi::kUlpsStateEnter, port);
    io_.delay_us(kClearReadyWaitUs);
    // Port A: the clock lanes reach LP-00 (port C has no such bit).
    if (port == 0 && !io_.wait(dsi::kVlvMipiPortCtrl, kAfeLatchout, 0, kAfeLatchTimeoutUs, 100, 0)) [[unlikely]] {
      if (status == DisplayStatus::Ok) status = DisplayStatus::Timeout;
    }
    io_.modify(dsi::kVlvMipiPortCtrl, kLpOutputHold, 0, 0);
    io_.delay_us(kHoldWaitUs);
    io_.write(dsi::kMipiDeviceReady, 0, port);
    io_.delay_us(kClearReadyWaitUs);
  });
  return status;
}

void IntelDisplayLegacyDsi::power_off_panel() {
  (void)run_sequence(DsiSequenceId::AssertReset);
  io_.delay_us(uint64_t{plan_.config.panel_off_delay_ms} * 1000);
  (void)run_sequence(DsiSequenceId::PowerOff);
  panel_on_ = false;
  power_off_us_ = io_.time().now_us();
}

DisplayStatus IntelDisplayLegacyDsi::pre_enable(const EncoderContext& context) {
  if (context.pipe != plan_.pipe) [[unlikely]] return DisplayStatus::InvalidArgument;
  // Step 1: the panel power cycle delay since the last power off.
  const uint64_t cycle_us = uint64_t{plan_.config.power_cycle_delay_ms} * 1000;
  const uint64_t now = io_.time().now_us();
  const uint64_t elapsed = now >= power_off_us_ ? now - power_off_us_ : 0;
  if (elapsed < cycle_us) io_.delay_us(cycle_us - elapsed);

  // Step 2: a PLL the firmware left may not lock unless it is switched off first.
  DisplayStatus status = pll_.disable();
  if (status == DisplayStatus::Ok) status = pll_.enable(plan_.pll);
  if (status != DisplayStatus::Ok) [[unlikely]] {
    (void)pll_.disable();
    return status;
  }
  io_.modify(reg::kVlvDspclkGateD, 0, reg::kDpounitClockGateDisable);

  // Step 3.
  prepare();

  // Step 4. A sequence that fails is not fatal (the reference logs and goes on); the first such failure is kept for the log.
  (void)run_sequence(DsiSequenceId::PowerOn);
  io_.delay_us(uint64_t{plan_.config.panel_on_delay_ms} * 1000);
  panel_on_ = true;
  (void)run_sequence(DsiSequenceId::DeassertReset);

  // Step 5.
  status = device_ready();
  if (status != DisplayStatus::Ok) [[unlikely]] {
    power_off_panel();
    (void)pll_.disable();
    io_.modify(reg::kVlvDspclkGateD, reg::kDpounitClockGateDisable, 0);
    return status;
  }

  // Step 6.
  (void)run_sequence(DsiSequenceId::InitOtp);

  // Step 7.
  if (plan_.config.command_mode) {
    for_each_port([&](uint8_t port) { io_.write(dsi::kMipiMaxReturnPktSize, 8 * 4, port); });
    (void)run_sequence(DsiSequenceId::TearOn);
    (void)run_sequence(DsiSequenceId::DisplayOn);
  } else {
    io_.delay_us(kVideoSettleUs);
    for_each_port([&](uint8_t port) { (void)fifo_.special_packet(port, dsi::kTurnOn, DsiTransfer::LowPower); });
    io_.delay_us(kTurnOnWaitUs);
    (void)run_sequence(DsiSequenceId::DisplayOn);
    port_enable(context.pipe);
  }

  // Step 8.
  if (setup_.backlight) (void)setup_.backlight->on();
  (void)run_sequence(DsiSequenceId::BacklightOn);
  return DisplayStatus::Ok;
}

DisplayStatus IntelDisplayLegacyDsi::disable(const EncoderContext&) {
  (void)run_sequence(DsiSequenceId::BacklightOff);
  DisplayStatus status = DisplayStatus::Ok;
  if (setup_.backlight) status = setup_.backlight->off();
  if (!plan_.config.command_mode) {
    // SHUTDOWN in low-power mode on each port (for every VBT version, as the reference).
    for_each_port([&](uint8_t port) { (void)fifo_.special_packet(port, dsi::kShutdown, DsiTransfer::LowPower); });
    io_.delay_us(kShutdownWaitUs);
  }
  return status;
}

DisplayStatus IntelDisplayLegacyDsi::post_disable(const EncoderContext&) {
  DisplayStatus first = DisplayStatus::Ok;
  auto note = [&first](DisplayStatus status) {
    if (status != DisplayStatus::Ok && first == DisplayStatus::Ok) first = status;
  };
  // Step 2.
  if (!plan_.config.command_mode) {
    for_each_port([&](uint8_t port) { note(fifo_.wait_empty(port)); });
    port_disable();
    io_.delay_us(kPortOffWaitUs);
  }
  // Step 3.
  unprepare();
  // Step 4.
  if (plan_.config.command_mode) (void)run_sequence(DsiSequenceId::TearOff);
  (void)run_sequence(DsiSequenceId::DisplayOff);
  // Step 5.
  note(clear_device_ready());
  // Step 6.
  note(pll_.disable());
  io_.modify(reg::kVlvDspclkGateD, reg::kDpounitClockGateDisable, 0);
  // Step 7.
  power_off_panel();
  return first;
}

}  // namespace hardware::intel_display_legacy
