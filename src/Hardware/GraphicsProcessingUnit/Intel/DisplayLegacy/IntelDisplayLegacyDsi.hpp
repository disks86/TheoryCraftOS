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

// The Valleyview/Cherryview MIPI DSI output (docs/Hardware/Intel/DisplayLegacy.md section 12.22):
//
//   - parse_dsi_config(): the panel's VBT MIPI configuration (block 52) and the DSI child of block 2 as a plain DsiConfig.
//   - dsi_dphy(): the D-PHY parameters from the VBT times and the bit rate.
//   - plan_dsi(): the pure part of a mode set: the link clock, the DSI PLL, the D-PHY values and every controller register value of
//     "Controller programming", and the mode the pipe runs.
//   - IntelDisplayLegacyDsi: the output as an IModeSetEncoder for the Valleyview/Cherryview mode set (12.2): the enable sequence in
//     pre_enable (all of it runs before the pipe), the disable sequence split around the pipe (disable / post_disable), the VBT
//     sequences through DsiSequenceRunner and the backlight through IDsiPanelBacklight.
//
// Concurrency: under the family unit's mode-set lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiFifo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDsiSequence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyVbt.hpp"

namespace hardware::intel_display_legacy {

// The panel's DSI parameters (VBT blocks 2, 43 and 52).
struct DsiConfig {
  uint8_t ports = kDsiPortA;              // kDsiPortA / kDsiPortC; both for dual link
  uint8_t lanes = 4;                      // lane_cnt + 1
  DsiPixelFormat format = DsiPixelFormat::Rgb888;
  bool command_mode = false;
  DsiVideoMode video_mode = DsiVideoMode::NonBurstSyncPulse;
  DsiDualLink dual_link = DsiDualLink::None;
  uint8_t pixel_overlap = 0;
  uint8_t escape_clock_sel = 0;           // byte_clk_sel: 0, 1, 2 (escape clock divider 1, 2, 4; tlpx 50, 100, 200 ns)
  bool bta_disabled = false;
  bool eot_disabled = false;
  bool clock_stop = false;
  bool rgb_flip = false;
  bool cabc_supported = false;
  DsiBoardControl board = DsiBoardControl::Pmic;   // pwm_blc: 0 PMIC, 1 SoC
  uint8_t dcs_backlight_ports = kDsiPortA;
  uint8_t dcs_cabc_ports = 0;
  uint8_t dcs_precision_bits = 8;         // block 43 (BDB 236+)
  uint32_t target_burst_khz = 0;
  uint32_t lp_rx_timeout = 0;
  uint32_t turnaround_timeout = 0;
  uint32_t device_reset_timer = 0;
  uint32_t master_init_timer = 0;
  uint32_t dbi_bw_timer = 0;
  // D-PHY times in ns.
  uint32_t ths_prepare = 0, tclk_prepare = 0, ths_prepare_hszero = 0, tclk_prepare_clkzero = 0, tclk_trail = 0, ths_trail = 0;
  // mipi_pps_data in ms (the VBT's 100 us units divided by 10).
  uint32_t panel_on_delay_ms = 0, panel_off_delay_ms = 0, backlight_on_delay_ms = 0, backlight_off_delay_ms = 0, power_cycle_delay_ms = 0;
  uint8_t pmic_i2c_bus = 0;               // BDB 190+
};

enum class DsiConfigStatus : uint8_t {
  Ok,
  NoDsiChild,      // block 2 lists no MIPI output (or a MIPI port other than A and C)
  NoConfig,        // block 52 is absent or has no configuration for the panel
  BadValue,        // a value the document does not define (lane count, pixel format, transfer mode, escape clock, dual link)
  BadVbt,          // the block walk failed
};
[[nodiscard]] const char* dsi_config_status_name(DsiConfigStatus status);

// Reads the configuration of panel `info.panel.type`. `info` is the result of Vbt::parse on the same VBT.
[[nodiscard]] DsiConfigStatus parse_dsi_config(const Vbt& vbt, const VbtInfo& info, DsiConfig* out);

// D-PHY parameters ("D-PHY parameters" of 12.22).
struct DsiDphy {
  uint32_t prepare = 0, exit_zero = 0, clk_zero = 0, trail = 0;
  uint32_t dphy_param = 0;               // MIPI_DPHY_PARAM
  uint32_t high_low_switch = 0;          // MIPI_HIGH_LOW_SWITCH_COUNT
  uint32_t clk_lane_switch = 0;          // MIPI_CLK_LANE_SWITCH_TIME_CNT
  uint32_t lp_byte_clk = 0;              // MIPI_LP_BYTECLK
};
// Empty for a zero bit rate or an escape clock selection above 2.
[[nodiscard]] Optional<DsiDphy> dsi_dphy(const DsiConfig& config, uint32_t bit_rate_khz);

// The controller registers of one port ("Controller programming" steps 3 to 9).
struct DsiPortRegisters {
  uint32_t dpi_resolution = 0;
  uint32_t hactive = 0, hfp = 0, hsync = 0, hbp = 0;   // high-speed byte clocks
  uint32_t vfp = 0, vsync = 0, vbp = 0;                // lines
  uint32_t func_prg = 0;
  uint32_t hs_tx_timeout = 0;
  uint32_t init_count_first = 0;         // txclkesc(100) at the escape divider of step 1
  uint32_t eot_disable = 0;
  uint32_t video_mode_format = 0;        // 0 in command mode (not written)
};

enum class DsiPlanCheck : uint8_t { Ok, WrongPlatform, BadPipe, ModeInvalid, ClockRefused, BadDphy };
[[nodiscard]] const char* dsi_plan_check_name(DsiPlanCheck check);

struct DsiPlan {
  DsiConfig config;
  uint8_t pipe = 0;
  DisplayMode panel_mode;                // the VBT panel mode
  DisplayMode pipe_mode;                 // the pipe's mode: the panel mode at the PLL's pipe clock
  uint32_t pipe_bpc = 8;                 // 8 for RGB888, else 6
  DsiLinkClock link;
  DsiPllPlan pll;
  DsiDphy dphy;
  DsiPortRegisters port;                 // the same for both ports of a dual link
};

// Everything of 12.22 that can be worked out before a write. Single link: port A runs on pipe A, port C on pipe B; dual link on pipe A
// or B.
[[nodiscard]] Optional<DsiPlan> plan_dsi(const Chip& chip, const DsiConfig& config, const DisplayMode& panel_mode, uint8_t pipe,
                                         DsiPlanCheck* why = nullptr);

// The pixel-to-byte-clock conversion of step 4: ceil(ceil(pixels * bpp * burst_ratio / 800) / lanes).
[[nodiscard]] uint32_t dsi_txbyteclkhs(uint64_t pixels, uint32_t bpp, uint32_t lanes, uint32_t burst_ratio);

struct DsiOutputSetup {
  DsiSequenceRunner* sequences = nullptr;     // none: the VBT sequences are not run (a panel without block 53)
  IDsiPanelBacklight* backlight = nullptr;    // none: the backlight is not touched
};

class IntelDisplayLegacyDsi final : public IModeSetEncoder {
 public:
  // `plan` from plan_dsi(); the output is taken to have been powered off at construction (the power cycle delay starts there).
  IntelDisplayLegacyDsi(const DisplayIo& io, const DsiPlan& plan, const DsiOutputSetup& setup);

  [[nodiscard]] uint32_t outputs() const override;
  [[nodiscard]] PllOutput pll_output() const override { return PllOutput::Dsi; }
  // Enable steps 1 to 8: the power-cycle wait, the PLL off and on with the DPO clock gate disabled, the controller programming, the
  // power-on sequences, device ready, init OTP, the display-on steps and the port enable, the backlight. A failure that leaves the
  // panel unusable (PLL lock, device ready) undoes the PLL and the clock gate and powers the panel off again.
  [[nodiscard]] DisplayStatus pre_enable(const EncoderContext& context) override;
  [[nodiscard]] DisplayStatus enable(const EncoderContext&) override { return DisplayStatus::Ok; }
  // Disable step 1 (before the pipe stops): the backlight off and, in video mode, SHUTDOWN on each port.
  [[nodiscard]] DisplayStatus disable(const EncoderContext& context) override;
  // Disable steps 2 to 7 (after the pipe stopped). Every step runs; the first failure is returned.
  [[nodiscard]] DisplayStatus post_disable(const EncoderContext& context) override;

  const DsiPlan& plan() const { return plan_; }
  bool panel_on() const { return panel_on_; }

  static constexpr uint64_t kUlpsWaitUs = 2500;
  static constexpr uint64_t kHoldWaitUs = 1000;
  static constexpr uint64_t kClearReadyWaitUs = 2000;
  static constexpr uint64_t kBandGapWaitUs = 150;
  static constexpr uint64_t kAfeLatchTimeoutUs = 30000;
  static constexpr uint64_t kVideoSettleUs = 20000;
  static constexpr uint64_t kTurnOnWaitUs = 100000;
  static constexpr uint64_t kShutdownWaitUs = 10000;
  static constexpr uint64_t kPortOffWaitUs = 2000;

 private:
  template <typename F>
  void for_each_port(F&& f) const {
    for (uint8_t port = 0; port < 2; ++port) {
      if (plan_.config.ports & (1u << port)) f(port);
    }
  }
  [[nodiscard]] DisplayStatus run_sequence(DsiSequenceId id);
  void prepare();
  [[nodiscard]] DisplayStatus device_ready();
  void port_enable(uint8_t pipe);
  void port_disable();
  void unprepare();
  [[nodiscard]] DisplayStatus clear_device_ready();
  void power_off_panel();

  DisplayIo io_;
  DsiPlan plan_;
  DsiOutputSetup setup_;
  DsiPll pll_;
  DsiPacketFifo fifo_;
  uint64_t power_off_us_ = 0;
  bool panel_on_ = false;
};

}  // namespace hardware::intel_display_legacy
