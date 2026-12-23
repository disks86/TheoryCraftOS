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

// The built-in MIPI DSI panel as a display device lights and stops it (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.7, 12.1.3,
// 12.9, 12.10, 12.15, 12.16.5):
//
//   IntelDisplaySklDsiPanel   one panel of a VBT MIPI child, on versions 11-13 (12.15.1, IntelDisplaySklDsi over the combo PHYs of
//                             ports A/B and a combo DPLL) or Broxton/Gemini Lake (12.15.2, IntelDisplaySklBxtDsi with its own DSI
//                             PLL). It owns the DSI host, the VBT sequence runner and the engine, and implements the hooks they
//                             call: the DDI IO power and the DPLL with its DPCLKA mapping and gate (12.4), combo lane power (12.6.1),
//                             the DSC engines and the PPS / compression-mode packets (12.10), the backlight (the PWM of 12.16.5, or
//                             DCS over the DSI link when VBT block 43 asks for it, IntelDisplaySklDcsBacklight), and the panel side
//                             of the sequences: on version 11+ the "native" GPIOs of 8.6.7 (panel reset on the HPD pins of DDI A/B,
//                             AVDD and backlight enable through PP_CONTROL, AVEE and VIO on the clock and data pins of GPIO(1)/(2)),
//                             every other GPIO, the I2C and the PMIC elements through the family unit's IIntelDisplaySklPanelBus.
//
// The pipe side is this file's too: the pipe's DMC, PIPESRC and PIPE_MISC, WM_LINETIME, plane 1's watermarks and DBUF share of the
// final set of pipes (12.9.5), the DBOX credits, then plane 1 on the framebuffer from (fb_x, fb_y). The CD clock for the set is raised
// by the device before the first pipe of a commit (skl_layout_cdclk on the plans, this panel's included); enable() checks that it
// suffices. The plan is an SklOutputPlan with drive Dsi (so that the device's layout code, the CD clock and the DBUF split treat it
// like any output): its mode is the panel's own timing (the pipe's pixel rate), its transcoder DSI 0 or DSI 1 (port A or the second
// port), its port clock the DDI clock (AFE / 5 on 11+, 0 on Broxton/Gemini Lake), DSC from VBT block 56.
//
// Command mode on version 11+: periodic frame updates are switched on once the panel runs (DSI_CMD_FRMCTL bit 29), so that the
// panel's own memory follows the framebuffer without a request per present(). There is no self refresh on DSI (12.11.1: PSR is eDP's).
//
// Not synchronised: the device's mutex serialises commits; the host serialises its command FIFO itself. Thread context only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklAuxBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBacklight.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDeviceHost.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklOutput.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_skl {

// MIPI DSI data types of the DSC packets (the MIPI DSI specification's; 12.10.4 names the commands without their codes).
namespace dsidt {
inline constexpr uint8_t kCompressionMode = 0x07, kPpsLongWrite = 0x0A;
}  // namespace dsidt

// Native GPIO numbers of 8.6.7 on version 11+ (two panels: n and n + 5).
namespace dsigpio {
inline constexpr uint8_t kPanelReset = 0, kPanelPower = 1, kBacklightEnable = 2, kAvee = 3, kVio = 4, kSecond = 5, kNativeCount = 10;
inline constexpr uint32_t kShotplugCtlDdi = 0xC4030, kPpControl0 = 0xC7204, kPpControl1 = 0xC7304, kGpio1 = 0xC5014, kGpio2 = 0xC5018;
inline constexpr uint32_t kPpPowerOn = 1u << 0, kPpBacklightEnable = 1u << 2;
// SHOTPLUG_CTL_DDI: 4 bits per pin, [1:0] the write-1-to-clear status, bit 2 output data, bit 3 HPD enable.
inline constexpr uint32_t kHpdStatusAll = 0x33333333u;
constexpr uint32_t hpd_enable(uint8_t pin) { return 1u << (3 + 4 * pin); }
constexpr uint32_t hpd_output(uint8_t pin) { return 1u << (2 + 4 * pin); }
// GPIO(n): the clock pin [5:0] and the data pin [13:8]: direction mask, direction out, value mask, value out.
inline constexpr uint32_t kClockOut = (1u << 0) | (1u << 1) | (1u << 2), kClockValue = 1u << 3;
inline constexpr uint32_t kDataOut = (1u << 8) | (1u << 9) | (1u << 10), kDataValue = 1u << 11;
}  // namespace dsigpio

// What the VBT says of the panel (8.6.7), found by the device at start-up.
struct SklDsiPanelVbt {
  VbtMipiConfig mipi;
  VbtMipiSequences sequences;          // views into the device's VBT copy
  ModeTiming mode;                     // the panel's timing (block 42 DTD or the generic DTD)
  bool hsync_high = false, vsync_high = false;
  bool dsc = false;                    // VBT block 56 names an entry for the child
  VbtDscParams dsc_params;
  bool dcs_backlight = false;          // block 43 control type 3 (DSI DCS)
  uint8_t backlight_precision_bits = 8;
};

// The DSI ports of a child on `port` (11+: bit 0 port A / DSI 0, bit 1 port B / DSI 1; Broxton/Gemini Lake: bit 0 port A, bit 1 port C):
// both for dual link, else the child's own. 0 for a port that is not a DSI port of the part.
[[nodiscard]] uint8_t skl_dsi_ports(const DisplayInfo& info, uint8_t port, uint8_t dual_link);

enum class DsiPanelStep : uint8_t { None, Power, CdClock, PipeDmc, Dsc, Pipe, Watermarks, Engine, Plane };

class IntelDisplaySklDsiPanel final : private IDsiHooks, private IBxtDsiHooks, private IDsiPanelHooks {
 public:
  struct Parts {
    driver::IRegisterSpace& r;
    driver::ITimeSource& time;
    const DisplayInfo& info;
    IntelDisplaySklPowerWells& wells;
    IntelDisplaySklTranscoder& transcoder;
    IntelDisplaySklPlane& planes;
    IntelDisplaySklPll& pll;
    IntelDisplaySklComboPhy& combo;
    IntelDisplaySklCdclk& cdclk;
    IntelDisplaySklDbuf& dbuf;
    const WmContext& wm;
    IntelDisplaySklDmc* dmc = nullptr;
    IntelDisplaySklDsc* dsc = nullptr;            // 11+ (null: a compressed panel cannot be driven)
    IntelDisplaySklBacklight* backlight = nullptr; // the PWM (null: none)
    IIntelDisplaySklPanelBus* bus = nullptr;
  };

  // `connector` is the device's DSI connector (skl_build_dsi_connector), `vbt` its VBT data; both are copied.
  IntelDisplaySklDsiPanel(const Parts& parts, const SklConnector& connector, const SklDsiPanelVbt& vbt);
  IntelDisplaySklDsiPanel(const IntelDisplaySklDsiPanel&) = delete;
  IntelDisplaySklDsiPanel& operator=(const IntelDisplaySklDsiPanel&) = delete;

  // The panel's timing on `pipe` as a plan (drive Dsi): BadMode when a value of 12.15 does not fit (lanes, format, clocks, the
  // timing constraints of step 20, dual-link depth, DSC parameters), NoTranscoder for a pipe the part or the DSI controller lacks
  // (Broxton/Gemini Lake: pipes A-C), LinkTooSlow when no DPLL / DSI PLL state makes the link clock. `mode` must be the panel's.
  [[nodiscard]] OutputStatus plan(uint8_t pipe, const ModeTiming& mode, bool hsync_high, bool vsync_high, SklOutputPlan* out) const;
  // Lights the panel on the plan's pipe (the order of the file comment; 12.15.1 steps 1-23 or 12.15.2 steps 1-10 in the middle).
  // `active_pipes`: the other pipes of the commit's final set, `widths` their weights. On a failure everything is undone.
  [[nodiscard]] OutputStatus enable(const SklOutputPlan& plan, uint8_t active_pipes, const SklPipeWidths& widths);
  // Takes over the pipe the firmware lit with this panel (7.2): wells counted, the PLL kept (11+: adopted by the PLL manager), the
  // engine marks the output as running, plane 1's watermarks and DBUF range written and the plane pointed at the framebuffer.
  [[nodiscard]] OutputStatus adopt(const SklOutputPlan& plan, uint8_t active_pipes, const SklPipeWidths& widths);
  // The reverse of enable(): planes off, the engine's disable order, the pipe's watermarks, DSC, the PLL, the pipe DMC, the wells.
  void disable();
  // Points the running plane at another surface of the same size.
  [[nodiscard]] PlaneStatus flip(uint64_t surface);

  bool active() const { return active_; }
  const SklOutputPlan& plan() const { return plan_; }
  uint8_t ports() const { return ports_; }
  bool command_mode() const { return vbt_.mipi.command_mode; }
  const SklDsiPanelVbt& vbt() const { return vbt_; }
  DsiStatus dsi_status() const { return dsi_status_; }
  DsiPanelStep failed_step() const { return failed_; }
  PlaneStatus plane_status() const { return plane_status_; }
  // The DCS command interface of the link (the DCS backlight's), for the tests and the user interface's brightness.
  IDsiDcs& dcs() { return bxt_ ? static_cast<IDsiDcs&>(bxt_host_) : static_cast<IDsiDcs&>(host_); }

 private:
  // --- IDsiHooks (11+)
  bool io_power(uint8_t dsi, bool on) override;
  bool pll_enable(uint8_t ports, uint32_t port_clock_khz) override;
  void ddi_clock_gate(uint8_t dsi, bool gated) override;
  bool lanes_power_up(uint8_t dsi, uint32_t lanes) override;
  bool write_dsc_pps() override;
  void disable_dsc_and_scaler() override;
  bool backlight(bool on) override;   // also IBxtDsiHooks
  // --- IDsiPanelHooks
  bool gpio(const MipiElement& element) override;
  bool i2c(const MipiElement& element) override;
  bool spi(const MipiElement& element) override;
  bool pmic(const MipiElement& element) override;

  [[nodiscard]] uint8_t port_of(uint8_t dsi) const;
  [[nodiscard]] DsiOutput dsi_output(const SklOutputPlan& plan) const;
  [[nodiscard]] BxtDsiOutput bxt_output(const SklOutputPlan& plan) const;
  [[nodiscard]] bool program_watermarks();
  [[nodiscard]] PlaneStatus show_plane();
  [[nodiscard]] bool dsc_domain(power::Domain* out) const;
  [[nodiscard]] bool dsc_on();
  void dsc_off();
  void release_plls();
  void pipe_off();
  [[nodiscard]] OutputStatus fail(DsiPanelStep step, OutputStatus status) {
    failed_ = step;
    return status;
  }

  Parts p_;
  SklConnector connector_;
  SklDsiPanelVbt vbt_;
  bool bxt_;
  uint8_t ports_ = 0;
  IntelDisplaySklDsiHost host_;
  IntelDisplaySklBxtDsiHost bxt_host_;
  IntelDisplaySklMipiSequences sequences_;
  IntelDisplaySklMipiSequences bxt_sequences_;
  IntelDisplaySklDsi dsi_;
  IntelDisplaySklBxtDsi bxt_dsi_;
  Optional<IntelDisplaySklDcsBacklight> dcs_backlight_;
  SklOutputPlan plan_;
  uint8_t other_pipes_ = 0;
  SklPipeWidths widths_;
  bool active_ = false, engine_on_ = false, pipe_power_ = false, dsi_power_ = false, dmc_on_ = false, dsc_power_ = false, dsc_on_ = false;
  bool pipe_written_ = false;
  uint8_t io_held_ = 0;      // DSI ports whose DDI IO domain is held
  uint8_t pll_held_ = 0;     // DSI ports with an acquired DPLL
  DsiStatus dsi_status_ = DsiStatus::Ok;
  DsiPanelStep failed_ = DsiPanelStep::None;
  PlaneStatus plane_status_ = PlaneStatus::Ok;
  WmPipeResult wm_;
};

}  // namespace hardware::intel_display_skl
