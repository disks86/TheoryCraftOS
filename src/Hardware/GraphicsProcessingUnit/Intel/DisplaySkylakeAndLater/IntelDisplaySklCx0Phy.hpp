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

// The C10 and C20 PHYs of display versions 14 to 30 (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.5), over the message bus of
// 6.3 (IntelDisplaySklMsgBus) and the per-port MMIO lane registers:
//
//   XELPDP_PORT_BUF_CTL1   [24] SOC_PHY_READY, [16] PORT_REVERSAL
//   XELPDP_PORT_BUF_CTL2   per PHY lane (lane 0 / lane 1): pipe reset 31/30, current status 29/28, power-down update 25/24,
//                          new power-down state [23:20] / [19:16]; the "ready" power state [7:4]
//   XELPDP_PORT_BUF_CTL3   the "active" power state [3:0], PLL lane stagger delay [15:8]
//   XELPDP_PORT_CLOCK_CTL  PCLK PLL request/ack and REFCLK request/ack per lane (bits 31/30/29/28 - 4 x lane), TBT clock
//                          request 19 / ack 18, DDI clock select [15:12] ([16:12] from version 30), forward clock ungate 10, lane 1
//                          PHY clock select 8, SSC enable PLL A 1 / PLL B 0
//   DDI_CLK_VALFREQ        the link symbol clock in kHz
//
// What this layer does: the power-down change and the lane reset, the PLL enable and disable of 12.6.5 (port clock control, lane
// reset, C10 PLL bytes or the C20 context SRAM with the vendor rate registers and the context toggle, transmitter enables, the
// PCLK PLL handshake, Wa_13013502646), the Thunderbolt clock, the signal levels (IPhyLevels for the DDI layer's link trainer), the
// AUX-less ALPM LFPS bits, the version 30 power-saving workaround and the read-out of a PLL that firmware left running (take-over).
//
// Preconditions of 6.3 (DC5/DC6 blocked, PSR paused) and the CD clock voltage switch around the clock change (12.8) are the
// caller's: ICx0PhyHooks brackets every sequence and the clock change. Ports are A, B and TC1-TC4 (IntelDisplaySklPlatform.hpp
// numbering). Each port is driven by one mode set at a time; different ports may run on different threads (the message bus
// serialises its own transactions, and the per-port state here is one byte per port written only by that port's sequence).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMsgBus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllCompute.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPllTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPlatform.hpp"

namespace hardware::intel_display_skl {

enum class [[nodiscard]] Cx0Status : uint8_t {
  Ok,
  NoSuchPort,          // not a C10/C20 port of this part
  BadConfig,           // lane count, output or rate the PHY cannot drive; a state of the other PHY type
  MsgBus,              // a message-bus transaction failed (last_bus_status(port) says how)
  SocPhyNotReady,      // BUF_CTL1.SOC_PHY_READY did not set within 100 us
  ResetAssertTimeout,  // the owned lanes' current-status bits did not set within 10 us of the pipe reset
  RefclkTimeout,       // the REFCLK acknowledge did not follow the request within 10 us
  ResetReleaseTimeout, // the current-status bits did not clear within 15 ms of releasing the pipe reset
  PowerDownTimeout,    // the power-down update bits did not clear within 2 ms
  PllAckTimeout,       // PCLK_PLL_ACK did not set within 3.2 ms
  AckClearTimeout,     // the PLL / REFCLK / TBT acknowledges did not clear after the requests were dropped
  TbtAckTimeout,       // TBT_CLOCK_ACK did not set within 100 us
  HookFailed,          // the caller's transaction or voltage-switch hook refused
  RateChangeTimeout,   // LT: the PHY pulse status did not set within 1 ms (lane reset or rate update not completed)
};
const char* cx0_status_name(Cx0Status status);

// One port's link as far as the PHY is concerned.
struct Cx0PortConfig {
  uint8_t port = kPortA;
  PllOutput output = PllOutput::Dp;   // Dp, Edp, Hdmi (TMDS) or HdmiFrl
  uint32_t port_clock = 0;            // kHz
  uint8_t lanes = 4;                  // DDI lanes 1-4 (HDMI: 4)
  bool reversal = false;              // lane reversal (ignored in DP-alt mode: the Type-C mux handles the flip)
  bool dp_alt = false;                // a Type-C port in DP-alt mode
  bool pin_assignment_d = false;      // DP-alt with pin assignment D: PHY lane 1 carries USB
  bool tc_legacy = false;             // a Type-C port wired as a legacy (fixed DP/HDMI) connector: C20 clears its MPLLB calibration
  bool ssc = false;                   // DP: the VBT allows SSC and the sink supports 0.5 % down-spread
};

// The state to program: a C10 state or a C20 state, matching the port's PHY.
struct Cx0PllState {
  bool c20 = false;
  pll_tables::C10State c10{};
  pll_tables::C20State c20s{};
};

// A PLL found running (take-over).
struct Cx0PllReadout {
  bool pll_enabled = false;   // PCLK_PLL_REQUEST and its acknowledge set on the maxPCLK lane
  bool thunderbolt = false;   // the DDI clock select is a TBT clock
  bool reversal = false;      // BUF_CTL1.PORT_REVERSAL
  uint32_t clock_select = 0;
  Cx0PllState state;          // valid when pll_enabled
  uint32_t port_clock = 0;    // kHz, from the state or the TBT code
  uint32_t valfreq = 0;       // DDI_CLK_VALFREQ
};

// What the PHY layer needs from the layers above it (6.3, 12.8). Every call may refuse, which stops the sequence.
class ICx0PhyHooks {
 public:
  // Before / after a PHY sequence: DC5/DC6 blocked and PSR paused for its whole length (6.3).
  virtual bool transaction_begin(uint8_t port) = 0;
  virtual void transaction_end(uint8_t port) = 0;
  // Steps 7 and 10 of the PLL enable: the voltage/frequency switch before and after the clock change (12.8).
  virtual bool clock_change(uint8_t port, uint32_t port_clock, bool before) = 0;

 protected:
  ~ICx0PhyHooks() = default;
};

class IntelDisplaySklCx0Phy final : public IPhyLevels {
 public:
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  static constexpr uint64_t kSocReadyUs = 100, kResetAssertUs = 10, kRefclkUs = 10, kResetReleaseUs = 15'000, kPowerDownUs = 2'000;
  static constexpr uint64_t kPllAckUs = 3'200, kAckClearUs = 20, kTbtAckUs = 100, kTbtClearUs = 10, kPendingUs = 1'000;
  static constexpr uint64_t kProtocolSwitchUs = 4'000, kPollUs = 1;
  // Power states (BUF_CTL2/3 values).
  static constexpr uint8_t kP0 = 0, kP2Ready = 2, kP2Reset = 2, kP2pgDisabled = 9, kP4pgDisabled = 0xC;
  // DDI clock select codes.
  static constexpr uint32_t kClockNone = 0, kClockMaxPclk = 8, kClockDiv18 = 9;
  // PHY (message bus) addresses of 12.6.5.
  static constexpr uint16_t kC10Pll0 = 0xC00, kC10Cmn0 = 0xC20, kC10Cmn3 = 0xC23, kC10Tx0 = 0xC30, kC10Tx1 = 0xC31, kCustomWidth = 0xD02;
  static constexpr uint16_t kC20SerdesRate = 0xD00, kC20HdmiRate = 0xD01, kOverrideEnable = 0xD71, kOverrideBase = 0xD80;
  static constexpr uint16_t kTxControlBase = 0x400, kLfpsBase = 0x800, kMpllbCalDoneBank = 0x303D;

  IntelDisplaySklCx0Phy(driver::IRegisterSpace& registers, driver::ITimeSource& time, const DisplayInfo& info, IntelDisplaySklMsgBus& bus,
                        ICx0PhyHooks* hooks = nullptr)
      : r_(registers), time_(time), info_(info), bus_(bus), hooks_(hooks) {}

  // MMIO offsets per version and port (kNone for a port without the register).
  static uint32_t buf_ctl1(uint8_t version, uint8_t port);
  static uint32_t buf_ctl2(uint8_t version, uint8_t port);
  static uint32_t buf_ctl3(uint8_t version, uint8_t port);
  static uint32_t clock_ctl(uint8_t version, uint8_t port);
  static constexpr uint32_t clk_valfreq(uint8_t port) { return 0x64030u + 0x100u * port; }

  // The C20 context SRAM word base (word i is at base - i): kind 0 TX, 1 common, 2 MPLLA, 3 MPLLB; context A or B.
  static uint16_t c20_context_base(const DisplayInfo& info, uint8_t kind, bool context_a);
  // The DP rate code / HDMI rate code / custom width of the C20 vendor registers.
  static uint8_t c20_hdmi_rate_code(PllOutput output, uint32_t port_clock);
  static uint8_t custom_width(PllOutput output, uint32_t port_clock);
  // TBT clock select for a link rate; kNone where the version has none.
  static uint32_t tbt_clock_select(uint8_t version, uint32_t port_clock);
  // The transmitters to disable (bit per TX: lane 0 TX1, TX2, lane 1 TX1, TX2), step 6.
  static uint8_t tx_disable_mask(uint8_t lanes, bool reversal, bool dp_alt);
  // The PHY's power state when its PLL is off.
  [[nodiscard]] uint8_t disabled_state(uint8_t port, PllOutput output) const;

  [[nodiscard]] bool is_c10(uint8_t port) const { return port_phy_kind(info_, port) == PhyKind::C10; }
  [[nodiscard]] bool is_cx0(uint8_t port) const;

  // The power-down change of 12.6.5 for a PHY-lane mask.
  [[nodiscard]] Cx0Status change_power(uint8_t port, uint8_t lane_mask, uint8_t state);
  // The same sequence for any message-bus PHY (C10, C20, LT); `bus_status` receives the bus failure behind Cx0Status::MsgBus.
  [[nodiscard]] static Cx0Status power_change(driver::IRegisterSpace& registers, driver::ITimeSource& time, IntelDisplaySklMsgBus& bus,
                                              uint8_t version, uint8_t port, uint8_t lane_mask, uint8_t state, MsgBusStatus* bus_status);
  // Step 2: the lane reset.
  [[nodiscard]] Cx0Status lane_reset(const Cx0PortConfig& config);
  // The whole PLL enable (steps 1-11) and disable. A failed enable drops the clock requests again before returning.
  [[nodiscard]] Cx0Status enable_pll(const Cx0PortConfig& config, const Cx0PllState& state);
  [[nodiscard]] Cx0Status disable_pll(uint8_t port, PllOutput output);
  // The Thunderbolt clock of a Type-C port in TBT-alt mode.
  [[nodiscard]] Cx0Status enable_tbt_clock(uint8_t port, uint32_t port_clock);
  [[nodiscard]] Cx0Status disable_tbt_clock(uint8_t port);
  // Step 6 alone (also used after a lane-count change).
  [[nodiscard]] Cx0Status program_lanes(const Cx0PortConfig& config);
  // Version 20+ AUX-less ALPM: CONTROL0_MAC_TRANSMIT_LFPS on the owned transmitters during a link retrain.
  [[nodiscard]] Cx0Status set_lfps(const Cx0PortConfig& config, bool on);
  // Version 30: every C10 port whose PLL is off gets its PLL enabled and disabled once with the eDP 162000 state and 4 lanes.
  // Returns the ports that were cycled (bit per port).
  [[nodiscard]] Cx0Status power_save_workaround(uint16_t* cycled);
  // The PLL of a port as firmware left it.
  [[nodiscard]] Cx0Status readout(uint8_t port, Cx0PllReadout* out);

  // The ownership of a port's PHY lanes for the signal levels (set by enable_pll; call it for a port taken over).
  void set_port_mode(uint8_t port, bool dp_alt, bool pin_assignment_d);
  // IPhyLevels (12.6.5 signal levels, for the C10/C20 ports): false for a wrong table, a level beyond it, or a bus failure.
  bool set_levels(const BufTransView& view, const SignalLevelRequest& request) override;
  [[nodiscard]] Cx0Status apply_levels(const BufTransView& view, const SignalLevelRequest& request);

  // The message-bus status behind the last Cx0Status::MsgBus of a port.
  MsgBusStatus last_bus_status(uint8_t port) const { return port < kPortCount ? last_bus_[port] : MsgBusStatus::InvalidPort; }

 private:
  [[nodiscard]] Cx0Status bus(uint8_t port, MsgBusStatus status);
  [[nodiscard]] uint8_t maxpclk_lane(const Cx0PortConfig& config) const { return config.reversal && !config.dp_alt ? 1 : 0; }
  [[nodiscard]] uint8_t owned(uint8_t port) const { return port < kPortCount ? owned_[port] : kCx0BothLanes; }
  [[nodiscard]] Cx0Status sequence_enable(const Cx0PortConfig& config, const Cx0PllState& state);
  void program_clock_ctl(const Cx0PortConfig& config);
  [[nodiscard]] Cx0Status program_c10(const Cx0PortConfig& config, const pll_tables::C10State& state);
  [[nodiscard]] Cx0Status program_c20(const Cx0PortConfig& config, const pll_tables::C20State& state);
  [[nodiscard]] Cx0Status drop_clocks(uint8_t port);
  [[nodiscard]] uint32_t clock_select_mask() const { return info_.version >= 30 ? 0x1Fu << 12 : 0xFu << 12; }

  driver::IRegisterSpace& r_;
  driver::ITimeSource& time_;
  DisplayInfo info_;
  IntelDisplaySklMsgBus& bus_;
  ICx0PhyHooks* hooks_;
  MsgBusStatus last_bus_[kPortCount] = {};
  uint8_t owned_[kPortCount] = {kCx0BothLanes, kCx0BothLanes, kCx0BothLanes, kCx0BothLanes, kCx0BothLanes,
                                kCx0BothLanes, kCx0BothLanes, kCx0BothLanes, kCx0BothLanes};
};

}  // namespace hardware::intel_display_skl
