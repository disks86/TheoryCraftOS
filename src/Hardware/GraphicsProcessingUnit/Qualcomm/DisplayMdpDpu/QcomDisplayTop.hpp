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

// The DPU TOP block (docs/Hardware/Qualcomm/DisplayMdpDpu.md 5.3, 7.2, 12.2, 15.3): the splash-screen stop before the IOMMU is
// attached, the clock-force bits of the fetch and writeback clients, split display, the vsync source selection of DPU < 5, the
// watchdog vsync timers of DPU < 8, the shared HDMI/DP audio core select of DPU 4 and 5, the DP PHY routing of DPU >= 5, and the
// danger/safe status registers.
//
// TOP registers are shared by every display path: the caller serializes calls on one Top (the device lock). The read-modify-write
// registers of section 6 (clock force, MDP_VSYNC_SEL, SPLIT_DISPLAY_*) are only ever updated in their own fields.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayCatalog.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIo.hpp"

namespace hardware::qcom_display {

namespace top_reg {
inline constexpr uint32_t kHwRevision = 0x000;
inline constexpr uint32_t kSsppSpare = 0x028, kSplitDisplayEn = 0x2f4, kSplitUpperPipeCtrl = 0x2f8, kSplitLowerPipeCtrl = 0x3f0;
inline constexpr uint32_t kDangerStatus = 0x360, kSafeStatus = 0x364;
inline constexpr uint32_t kHdmiDpCoreSelect = 0x408, kMdpVsyncSel = 0x414, kMdpDpPhyIntfSel = 0x460;
// SPLIT_DISPLAY_LOWER/UPPER_PIPE_CTRL fields (12.2)
inline constexpr uint32_t kSplitCommand = 1u << 1, kSmartPanelFreeRun = 1u << 2, kIntf1SwTriggerMux = 1u << 4, kIntf2SwTriggerMux = 1u << 8;
inline constexpr uint32_t kSplitPipeFields = kSplitCommand | kSmartPanelFreeRun | kIntf1SwTriggerMux | kIntf2SwTriggerMux;
// Watchdog timer n: CTL, CTL2 (+4), LOAD_VALUE (+8)
constexpr uint32_t watchdog_base(uint32_t n) { return n == 0 ? 0x380 : n == 1 ? 0x390 : 0x420 + 0x10 * (n - 2); }
inline constexpr uint32_t kWatchdogCtl = 0x0, kWatchdogCtl2 = 0x4, kWatchdogLoad = 0x8;
inline constexpr uint32_t kWatchdogCtlClear = 1u << 0, kWatchdogEnable = 1u << 0, kWatchdogHeartbeat = 1u << 8, kWatchdogSelect16 = 1u << 1;
inline constexpr uint32_t kWatchdogTimers = 5;
// Per-client clock force of DPU >= 9 (5.1): SSPP + 0x330 bit 0, WB + 0x178 bit 0.
inline constexpr uint32_t kSsppClkCtrl = 0x330, kWbClkCtrl = 0x178, kSsppV13ClkCtrl = 0x000;
// The splash stop wait (7.2 step 3).
inline constexpr uint32_t kSplashStopWaitUs = 16'000;
}  // namespace top_reg

// Vsync source codes (5.3) for MDP_VSYNC_SEL and INTF TEAR_MDP_VSYNC_SEL.
namespace vsync_source {
constexpr uint8_t gpio(uint8_t n) { return n; }                        // GPIO 0..2
constexpr uint8_t intf(uint8_t n) { return static_cast<uint8_t>(3 + n); }   // INTF0..3
constexpr uint8_t watchdog(uint8_t n) { return static_cast<uint8_t>(15 - n); }   // watchdog timer 0..4 -> 15..11
}  // namespace vsync_source

// The watchdog LOAD_VALUE for a frame rate (15.3): 1000 * 19200 / (16 * fps); 0 for fps 0.
constexpr uint32_t watchdog_load_for_fps(uint32_t fps) { return fps == 0 ? 0 : (1000u * 19200u) / (16u * fps); }

// A fetch or writeback client whose clock can be forced on.
struct ClockClientRef {
  enum class Kind : uint8_t { None, Sspp, Wb } kind = Kind::None;
  SsppId pipe = SsppId::Vig0;
  uint8_t wb = kNoBlock;
  static ClockClientRef for_sspp(SsppId id) { return ClockClientRef{Kind::Sspp, id, kNoBlock}; }
  static ClockClientRef for_wb(uint8_t id) { return ClockClientRef{Kind::Wb, SsppId::Vig0, id}; }
};

// Where the force bit of a client lies in the `mdp` region; `present` false when the client has none.
struct ClockForceLocation {
  bool present;
  uint32_t offset;
  uint32_t bit;
};

struct SplitDisplayConfig {
  bool enable = false;
  bool command_mode = false;
  uint8_t master_intf = 1;   // INTF1 or INTF2
};
struct SplitPipeWords {
  uint32_t lower, upper;
};
// The LOWER and UPPER words of the table of 12.2 (both 0 when the split is off).
[[nodiscard]] BlockError encode_split_display(const SplitDisplayConfig& config, SplitPipeWords* out);

// DANGER_STATUS / SAFE_STATUS decoded: a 2-bit level per client.
struct QosStatusLevels {
  uint8_t mdp;
  uint8_t vig[4], rgb[4], dma[4], cursor[2];
};
QosStatusLevels decode_qos_status(uint32_t raw);

// MDP_DP_PHY_INTF_SEL (5.3): `phy_of_dp[i]` is the DP PHY (0..2) driven by DP controller i through INTF i, or kNoBlock.
// INTF i holds `phy + 1`, PHY p holds `i + 1`.
[[nodiscard]] BlockError encode_dp_phy_intf_sel(const uint8_t (&phy_of_dp)[2], uint32_t* out);

class Top {
 public:
  Top(driver::IRegisterSpace& mdp, const Catalog& catalog) : mdp_(mdp), catalog_(catalog) {}

  // TOP + 0: the core revision (informational, 7.2 step 2).
  uint32_t hw_revision() { return mdp_.read32(top_reg::kHwRevision); }

  // 7.2 step 3: every INTF whose TIMING_ENGINE_EN reads 1 is stopped; if any was running, wait 16 ms so the last frame's fetches end
  // before the IOMMU is attached. Returns how many were stopped. Not under a spin lock (it may sleep).
  uint32_t stop_splash(driver::ITimeSource& time);

  // --- clock force (5.3; per-client registers on DPU >= 9)
  ClockForceLocation clock_force_location(const ClockClientRef& client) const;
  // Sets or clears the client's force bit, followed by a store barrier (section 6). `changed` tells whether the bit was flipped, so
  // that a caller that forced the clock on undoes only its own forcing. A client without a force control is NoSuchBlock.
  [[nodiscard]] BlockError force_clock(const ClockClientRef& client, bool on, bool* changed);

  // --- split display (12.2): SSPP_SPARE bit 0, LOWER, UPPER, SPLIT_DISPLAY_EN, each in its own fields.
  [[nodiscard]] BlockError setup_split_display(const SplitDisplayConfig& config);

  // --- DPU < 5: the vsync source of PINGPONG `pp` (0..4) in MDP_VSYNC_SEL.
  [[nodiscard]] BlockError set_pingpong_vsync_source(uint8_t pp, uint8_t source);

  // --- DPU < 8: watchdog timer n (0..4): LOAD, CTL = 1, CTL2 |= heartbeat | enable (15.3). stop clears the enable bit.
  [[nodiscard]] BlockError start_watchdog(uint8_t timer, uint32_t fps);
  [[nodiscard]] BlockError stop_watchdog(uint8_t timer);

  // --- DPU 4 and 5: the shared audio core belongs to DP (true) or HDMI (false).
  [[nodiscard]] BlockError select_audio_core_for_dp(bool dp);

  // --- DPU >= 5: DP controller to PHY routing (7.2 step 6, SC8180X).
  [[nodiscard]] BlockError set_dp_phy_routing(const uint8_t (&phy_of_dp)[2]);

  QosStatusLevels danger_status() { return decode_qos_status(mdp_.read32(top_reg::kDangerStatus)); }
  QosStatusLevels safe_status() { return decode_qos_status(mdp_.read32(top_reg::kSafeStatus)); }

 private:
  driver::IRegisterSpace& mdp_;
  const Catalog& catalog_;
};

}  // namespace hardware::qcom_display
