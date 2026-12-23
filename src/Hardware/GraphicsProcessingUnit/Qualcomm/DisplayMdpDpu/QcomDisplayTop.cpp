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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayTop.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayDpuRegisters.hpp"

namespace hardware::qcom_display {

static_assert(top_reg::kSsppSpare == dpu_reg::top_map::kSsppSpare && top_reg::kSplitDisplayEn == dpu_reg::top_map::kSplitDisplayEn);
static_assert(top_reg::kSplitUpperPipeCtrl == dpu_reg::top_map::kSplitDisplayUpperPipeCtrl &&
              top_reg::kSplitLowerPipeCtrl == dpu_reg::top_map::kSplitDisplayLowerPipeCtrl);
static_assert(top_reg::kDangerStatus == dpu_reg::top_map::kDangerStatus && top_reg::kSafeStatus == dpu_reg::top_map::kSafeStatus);
static_assert(top_reg::kHdmiDpCoreSelect == dpu_reg::top_map::kHdmiDpCoreSelect && top_reg::kMdpVsyncSel == dpu_reg::top_map::kMdpVsyncSel &&
              top_reg::kMdpDpPhyIntfSel == dpu_reg::top_map::kMdpDpPhyIntfSel);
static_assert(top_reg::kSplitCommand == dpu_reg::top::kFldSplitDisplayCmd && top_reg::kSmartPanelFreeRun == dpu_reg::top::kFldSmartPanelFreeRun &&
              top_reg::kIntf1SwTriggerMux == dpu_reg::top::kFldIntf1SwTrgMux && top_reg::kIntf2SwTriggerMux == dpu_reg::top::kFldIntf2SwTrgMux);
static_assert(top_reg::watchdog_base(0) == dpu_reg::top_map::kMdpWdTimer0Ctl && top_reg::watchdog_base(1) == dpu_reg::top_map::kMdpWdTimer1Ctl &&
              top_reg::watchdog_base(2) == dpu_reg::top_map::kMdpWdTimer2Ctl && top_reg::watchdog_base(3) == dpu_reg::top_map::kMdpWdTimer3Ctl &&
              top_reg::watchdog_base(4) == dpu_reg::top_map::kMdpWdTimer4Ctl);
static_assert(top_reg::watchdog_base(4) + top_reg::kWatchdogLoad == dpu_reg::top_map::kMdpWdTimer4LoadValue &&
              top_reg::watchdog_base(0) + top_reg::kWatchdogCtl2 == dpu_reg::top_map::kMdpWdTimer0Ctl2);
static_assert(watchdog_load_for_fps(60) == 20000);

namespace {
// MDP_VSYNC_SEL field shift of PINGPONG 0..4 (5.3); every field is 4 bits.
constexpr uint8_t kVsyncSelShift[5] = {12, 8, 4, 19, 24};
// MDP_DP_PHY_INTF_SEL: INTF0 [2:0], INTF1 [5:3], PHY0 [8:6], PHY1 [11:9], PHY2 [14:12].
constexpr uint32_t kDpPhyFieldMask = dpu_reg::top_map::kMdpDpPhyIntfSelIntf0 | dpu_reg::top_map::kMdpDpPhyIntfSelIntf1 |
                                     dpu_reg::top_map::kMdpDpPhyIntfSelPhy0 | dpu_reg::top_map::kMdpDpPhyIntfSelPhy1 |
                                     dpu_reg::top_map::kMdpDpPhyIntfSelPhy2;
}  // namespace

BlockError encode_split_display(const SplitDisplayConfig& config, SplitPipeWords* out) {
  *out = SplitPipeWords{0, 0};
  if (!config.enable) return BlockError::None;
  if (config.master_intf != 1 && config.master_intf != 2) [[unlikely]] return BlockError::BadArgument;
  const bool master2 = config.master_intf == 2;
  if (config.command_mode) {
    // Both words: command split plus the software trigger mux of the other INTF.
    const uint32_t word = top_reg::kSplitCommand | (master2 ? top_reg::kIntf1SwTriggerMux : top_reg::kIntf2SwTriggerMux);
    *out = SplitPipeWords{word, word};
  } else {
    *out = master2 ? SplitPipeWords{top_reg::kIntf1SwTriggerMux, top_reg::kIntf2SwTriggerMux}
                   : SplitPipeWords{top_reg::kIntf2SwTriggerMux, top_reg::kIntf1SwTriggerMux};
  }
  return BlockError::None;
}

QosStatusLevels decode_qos_status(uint32_t raw) {
  QosStatusLevels out{};
  const auto level = [raw](uint32_t shift) { return static_cast<uint8_t>((raw >> shift) & 3u); };
  out.mdp = level(0);
  for (uint32_t i = 0; i < 4; ++i) {
    out.vig[i] = level(4 + 2 * i);
    out.rgb[i] = level(12 + 2 * i);
  }
  out.dma[0] = level(20);
  out.dma[1] = level(22);
  out.cursor[0] = level(24);
  out.cursor[1] = level(26);
  out.dma[2] = level(28);
  out.dma[3] = level(30);
  return out;
}

BlockError encode_dp_phy_intf_sel(const uint8_t (&phy_of_dp)[2], uint32_t* out) {
  *out = 0;
  uint32_t value = 0;
  for (uint32_t dp = 0; dp < 2; ++dp) {
    const uint8_t phy = phy_of_dp[dp];
    if (phy == kNoBlock) continue;
    if (phy > 2) [[unlikely]] return BlockError::BadArgument;
    if (dp == 1 && phy == phy_of_dp[0]) [[unlikely]] return BlockError::BadArgument;   // one PHY, one controller
    value |= field(uint32_t{phy} + 1, 3 * dp, 3);
    value |= field(dp + 1, 6 + 3 * uint32_t{phy}, 3);
  }
  *out = value;
  return BlockError::None;
}

uint32_t Top::stop_splash(driver::ITimeSource& time) {
  uint32_t stopped = 0;
  for (const IntfConfig& intf : catalog_.intf) {
    const uint32_t enable = intf.base + dpu_reg::intf::kIntfTimingEngineEn;
    // Bit 0 tells a running engine. (A block without power reads all ones and is written 0 too, which is harmless.)
    if ((mdp_.read32(enable) & 1u) == 0) continue;
    mdp_.write32(enable, 0);
    ++stopped;
  }
  if (stopped != 0) {
    io_store_barrier();
    time.delay_us(top_reg::kSplashStopWaitUs);
  }
  return stopped;
}

ClockForceLocation Top::clock_force_location(const ClockClientRef& client) const {
  switch (client.kind) {
    case ClockClientRef::Kind::Sspp: {
      const SsppConfig* pipe = catalog_.find_sspp(client.pipe);
      if (pipe == nullptr) [[unlikely]] return ClockForceLocation{false, 0, 0};
      // DPU 13: CMN_CLK_CTRL at the start of the pipe's common block (5.6.2); DPU 9..12: SSPP_CLK_CTRL (0x330).
      if (catalog_.sspp_v13()) return ClockForceLocation{true, pipe->base + top_reg::kSsppV13ClkCtrl, 0};
      if (catalog_.per_pipe_clock()) return ClockForceLocation{true, pipe->base + top_reg::kSsppClkCtrl, 0};
      return ClockForceLocation{pipe->clock.reg != 0, pipe->clock.reg, pipe->clock.bit};
    }
    case ClockClientRef::Kind::Wb: {
      const WbConfig* wb = catalog_.find_wb(client.wb);
      if (wb == nullptr) [[unlikely]] return ClockForceLocation{false, 0, 0};
      if (catalog_.per_pipe_clock()) return ClockForceLocation{true, wb->base + top_reg::kWbClkCtrl, 0};
      return ClockForceLocation{wb->clock.reg != 0, wb->clock.reg, wb->clock.bit};
    }
    case ClockClientRef::Kind::None:
      break;
  }
  return ClockForceLocation{false, 0, 0};
}

BlockError Top::force_clock(const ClockClientRef& client, bool on, bool* changed) {
  *changed = false;
  const ClockForceLocation where = clock_force_location(client);
  if (!where.present) [[unlikely]] return BlockError::NoSuchBlock;
  const uint32_t bit = 1u << where.bit;
  const uint32_t old = mdp_.read32(where.offset);
  const uint32_t next = on ? (old | bit) : (old & ~bit);
  if (next == old) return BlockError::None;   // already in that state: no write (and nothing for the caller to undo)
  mdp_.write32(where.offset, next);
  io_store_barrier();   // the clock is forced before the next access to the client (section 6)
  *changed = true;
  return BlockError::None;
}

BlockError Top::setup_split_display(const SplitDisplayConfig& config) {
  SplitPipeWords words;
  const BlockError error = encode_split_display(config, &words);
  if (error != BlockError::None) [[unlikely]] return error;
  const uint32_t enable = config.enable ? 1u : 0u;
  mdp_.update32(top_reg::kSsppSpare, 1u, enable);
  mdp_.update32(top_reg::kSplitLowerPipeCtrl, top_reg::kSplitPipeFields, words.lower);
  mdp_.update32(top_reg::kSplitUpperPipeCtrl, top_reg::kSplitPipeFields, words.upper);
  mdp_.update32(top_reg::kSplitDisplayEn, 1u, enable);
  return BlockError::None;
}

BlockError Top::set_pingpong_vsync_source(uint8_t pp, uint8_t source) {
  if (catalog_.tear_in_intf()) [[unlikely]] return BlockError::Unsupported;   // DPU >= 5 selects in the INTF
  if (pp >= 5 || catalog_.find_pingpong(pp) == nullptr) [[unlikely]] return BlockError::NoSuchBlock;
  if (source > 0xf) [[unlikely]] return BlockError::BadArgument;
  const uint32_t shift = kVsyncSelShift[pp];
  mdp_.update32(top_reg::kMdpVsyncSel, 0xfu << shift, uint32_t{source} << shift);
  return BlockError::None;
}

BlockError Top::start_watchdog(uint8_t timer, uint32_t fps) {
  if (catalog_.watchdog_in_intf()) [[unlikely]] return BlockError::Unsupported;   // DPU >= 8: timer 0 of the INTF
  if (timer >= top_reg::kWatchdogTimers) [[unlikely]] return BlockError::NoSuchBlock;
  const uint32_t load = watchdog_load_for_fps(fps);
  if (load == 0) [[unlikely]] return BlockError::BadArgument;
  const uint32_t base = top_reg::watchdog_base(timer);
  mdp_.write32(base + top_reg::kWatchdogLoad, load);
  mdp_.write32(base + top_reg::kWatchdogCtl, top_reg::kWatchdogCtlClear);
  mdp_.set_bits32(base + top_reg::kWatchdogCtl2, top_reg::kWatchdogHeartbeat | top_reg::kWatchdogEnable);
  return BlockError::None;
}

BlockError Top::stop_watchdog(uint8_t timer) {
  if (catalog_.watchdog_in_intf()) [[unlikely]] return BlockError::Unsupported;
  if (timer >= top_reg::kWatchdogTimers) [[unlikely]] return BlockError::NoSuchBlock;
  mdp_.clear_bits32(top_reg::watchdog_base(timer) + top_reg::kWatchdogCtl2, top_reg::kWatchdogEnable);
  return BlockError::None;
}

BlockError Top::select_audio_core_for_dp(bool dp) {
  if (!catalog_.hdmi_dp_core_select()) [[unlikely]] return BlockError::Unsupported;
  mdp_.write32(top_reg::kHdmiDpCoreSelect, dp ? 1u : 0u);
  return BlockError::None;
}

BlockError Top::set_dp_phy_routing(const uint8_t (&phy_of_dp)[2]) {
  if (!catalog_.ctl_v1()) [[unlikely]] return BlockError::Unsupported;   // the register exists from DPU 5
  uint32_t value;
  const BlockError error = encode_dp_phy_intf_sel(phy_of_dp, &value);
  if (error != BlockError::None) [[unlikely]] return error;
  mdp_.update32(top_reg::kMdpDpPhyIntfSel, kDpPhyFieldMask, value);
  return BlockError::None;
}

}  // namespace hardware::qcom_display
