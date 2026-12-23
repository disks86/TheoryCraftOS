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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCx0Phy.hpp"

namespace hardware::intel_display_skl {
namespace {

using Bus = IntelDisplaySklMsgBus;
using Self = IntelDisplaySklCx0Phy;

// Ports A/B: below version 20 at legacy_base + 0x100 x port; from version 20, and for TC1-TC4 always, at tc_base + 0x200 x (index - 3)
// with index 7/8 for A/B (the same rule as the message-bus registers of 6.3).
uint32_t port_register(uint8_t version, uint8_t port, uint32_t legacy_base, uint32_t tc_base) {
  if (version < 14) [[unlikely]] return Self::kNone;
  uint32_t index;
  if (port == kPortA || port == kPortB) {
    if (version < 20) return legacy_base + 0x100u * port;
    index = port + 7u;
  } else if (port >= kPortTc1 && port <= kPortTc1 + 3u) {
    index = port;
  } else [[unlikely]] {
    return Self::kNone;
  }
  return tc_base + 0x200u * (index - 3u);
}

// BUF_CTL1
constexpr uint32_t kSocPhyReady = 1u << 24, kPortReversal = 1u << 16;
// BUF_CTL2, per PHY lane mask (bit 0 = lane 0).
constexpr uint32_t lane_bits(uint8_t mask, uint32_t lane0_bit, uint32_t lane1_bit) {
  return (mask & kCx0Lane0 ? lane0_bit : 0u) | (mask & kCx0Lane1 ? lane1_bit : 0u);
}
constexpr uint32_t pipe_reset(uint8_t mask) { return lane_bits(mask, 1u << 31, 1u << 30); }
constexpr uint32_t current_status(uint8_t mask) { return lane_bits(mask, 1u << 29, 1u << 28); }
constexpr uint32_t powerdown_update(uint8_t mask) { return lane_bits(mask, 1u << 25, 1u << 24); }
constexpr uint32_t new_state_mask(uint8_t mask) { return lane_bits(mask, 0xFu << 20, 0xFu << 16); }
constexpr uint32_t new_state(uint8_t mask, uint8_t state) { return lane_bits(mask, uint32_t(state) << 20, uint32_t(state) << 16); }
constexpr uint32_t kReadyStateMask = 0xFu << 4;
// BUF_CTL3
constexpr uint32_t kActiveStateMask = 0xFu, kStaggerMask = 0xFFu << 8;
// PORT_CLOCK_CTL
constexpr uint32_t pll_request(uint8_t lane) { return 1u << (31u - 4u * lane); }
constexpr uint32_t pll_ack(uint8_t lane) { return 1u << (30u - 4u * lane); }
constexpr uint32_t refclk_request(uint8_t lane) { return 1u << (29u - 4u * lane); }
constexpr uint32_t refclk_ack(uint8_t lane) { return 1u << (28u - 4u * lane); }
constexpr uint32_t kTbtRequest = 1u << 19, kTbtAck = 1u << 18, kForwardUngate = 1u << 10, kLane1ClockSelect = 1u << 8;
constexpr uint32_t kSscPllA = 1u << 1, kSscPllB = 1u << 0;
// PHY (message-bus) bits.
constexpr uint8_t kDisableSingleTx = 1u << 6, kMacTransmitLfps = 1u << 1, kOverrideTx1 = 1u << 0, kOverrideTx2 = 1u << 2;
constexpr uint8_t kLevelMask = 0x3F, kC10TxVboostMask = 0x7u << 5, kC10TermMask = 0x7u << 5, kCustomWidthMask = 0x3;
constexpr uint8_t kC20ContextToggle = 1u << 0, kC20IsDp = 1u << 6, kC20IsFrl = 1u << 7, kC20DpRateMask = 0xFu << 1, kC20HdmiRateMask = 0x3;
constexpr uint16_t kC20UseMpllb = 1u << 7;

struct TbtClock {
  uint32_t code, clock;
  bool version30;
};
constexpr TbtClock kTbtClocks[] = {
    {0xC, 162000, false}, {0xD, 270000, false}, {0xE, 540000, false}, {0xF, 810000, false}, {0x18, 1000000, true}, {0x19, 2000000, true},
};

constexpr bool is_dp(PllOutput o) { return o == PllOutput::Dp || o == PllOutput::Edp; }
constexpr bool is_hdmi(PllOutput o) { return o == PllOutput::Hdmi || o == PllOutput::HdmiFrl; }

}  // namespace

const char* cx0_status_name(Cx0Status status) {
  switch (status) {
    case Cx0Status::Ok: return "ok";
    case Cx0Status::NoSuchPort: return "no C10/C20 PHY on this port";
    case Cx0Status::BadConfig: return "configuration the PHY cannot drive";
    case Cx0Status::MsgBus: return "message bus failed";
    case Cx0Status::SocPhyNotReady: return "SOC PHY not ready";
    case Cx0Status::ResetAssertTimeout: return "lane reset not acknowledged";
    case Cx0Status::RefclkTimeout: return "reference clock request not acknowledged";
    case Cx0Status::ResetReleaseTimeout: return "lane reset release timed out";
    case Cx0Status::PowerDownTimeout: return "power-down change timed out";
    case Cx0Status::PllAckTimeout: return "PLL request not acknowledged";
    case Cx0Status::AckClearTimeout: return "clock acknowledges did not clear";
    case Cx0Status::TbtAckTimeout: return "TBT clock request not acknowledged";
    case Cx0Status::HookFailed: return "transaction or voltage switch refused";
    case Cx0Status::RateChangeTimeout: return "PHY rate change not completed";
  }
  return "?";
}

uint32_t IntelDisplaySklCx0Phy::buf_ctl1(uint8_t version, uint8_t port) { return port_register(version, port, 0x64004, 0x16F200); }
uint32_t IntelDisplaySklCx0Phy::buf_ctl2(uint8_t version, uint8_t port) { return port_register(version, port, 0x64008, 0x16F204); }
uint32_t IntelDisplaySklCx0Phy::buf_ctl3(uint8_t version, uint8_t port) { return port_register(version, port, 0x6400C, 0x16F208); }
uint32_t IntelDisplaySklCx0Phy::clock_ctl(uint8_t version, uint8_t port) { return port_register(version, port, 0x640E0, 0x16F260); }

uint16_t IntelDisplaySklCx0Phy::c20_context_base(const DisplayInfo& info, uint8_t kind, bool context_a) {
  // [kind][A, B]: TX, common, MPLLA, MPLLB (12.6.5 step 5).
  static constexpr uint16_t kMtl[4][2] = {{0xCF2E, 0xCF2A}, {0xCDAA, 0xCDA5}, {0xCCF0, 0xCCE5}, {0xCB5A, 0xCB4E}};
  static constexpr uint16_t kBmg[4][2] = {{0xCF5E, 0xCF5A}, {0xCE8E, 0xCE89}, {0xCE58, 0xCE4D}, {0xCCC2, 0xCCB6}};
  const uint32_t k = kind < 4 ? kind : 0;
  const uint32_t c = context_a ? 0 : 1;
  return info.platform == Platform::Battlemage ? kBmg[k][c] : kMtl[k][c];
}

uint8_t IntelDisplaySklCx0Phy::c20_hdmi_rate_code(PllOutput output, uint32_t port_clock) {
  if (output != PllOutput::HdmiFrl) return 0;   // TMDS
  if (port_clock == 800000) return 2;
  if (port_clock == 1000000) return 3;
  return 1;                                     // 3, 6 and 12 Gbit/s per lane
}

uint8_t IntelDisplaySklCx0Phy::custom_width(PllOutput output, uint32_t port_clock) {
  if (output == PllOutput::HdmiFrl) return 1;
  return is_dp(output) && port_clock >= 1000000 ? 2 : 0;
}

uint32_t IntelDisplaySklCx0Phy::tbt_clock_select(uint8_t version, uint32_t port_clock) {
  for (const TbtClock& t : kTbtClocks) {
    if (t.clock == port_clock) return !t.version30 || version >= 30 ? t.code : kNone;
  }
  return kNone;
}

uint8_t IntelDisplaySklCx0Phy::tx_disable_mask(uint8_t lanes, bool reversal, bool dp_alt) {
  const uint8_t n = lanes > 4 ? 4 : lanes;
  uint8_t disables = reversal ? uint8_t(0xFu >> n) : uint8_t((0xFu << n) & 0xFu);
  // DP-alt with one lane: within the lower pair the second transmitter carries the lane (see the status file: the document's
  // wording names the first; the reference implementation and the LT rule of 12.6.6 use the second).
  if (dp_alt && n == 1) disables = uint8_t((disables & ~0x3u) | 0x1u);
  return disables;
}

uint8_t IntelDisplaySklCx0Phy::disabled_state(uint8_t port, PllOutput output) const {
  if (is_c10(port)) return kP2pgDisabled;
  const bool battlemage_a = info_.platform == Platform::Battlemage && port == kPortA;
  const bool edp_30 = info_.version >= 30 && output == PllOutput::Edp;
  return battlemage_a || edp_30 ? kP2pgDisabled : kP4pgDisabled;
}

bool IntelDisplaySklCx0Phy::is_cx0(uint8_t port) const {
  if (info_.version < 14 || info_.version >= 35 || !info_.has_port(port)) return false;
  const PhyKind kind = port_phy_kind(info_, port);
  return (kind == PhyKind::C10 || kind == PhyKind::C20) && buf_ctl1(info_.version, port) != kNone;
}

Cx0Status IntelDisplaySklCx0Phy::bus(uint8_t port, MsgBusStatus status) {
  if (status == MsgBusStatus::Ok) return Cx0Status::Ok;
  if (port < kPortCount) last_bus_[port] = status;
  return Cx0Status::MsgBus;
}

void IntelDisplaySklCx0Phy::set_port_mode(uint8_t port, bool dp_alt, bool pin_assignment_d) {
  if (port < kPortCount) owned_[port] = Bus::display_lane_mask(dp_alt, pin_assignment_d);
}

// ---------------------------------------------------------------- lane power and reset

Cx0Status IntelDisplaySklCx0Phy::power_change(driver::IRegisterSpace& r, driver::ITimeSource& time, IntelDisplaySklMsgBus& bus, uint8_t version,
                                              uint8_t port, uint8_t lane_mask, uint8_t state, MsgBusStatus* bus_status) {
  lane_mask &= kCx0BothLanes;
  const uint32_t ctl2 = buf_ctl2(version, port);
  if (ctl2 == kNone) [[unlikely]] return Cx0Status::NoSuchPort;
  r.update32(ctl2, new_state_mask(lane_mask), new_state(lane_mask, state));
  // No message-bus transaction may be in flight on those lanes; a stuck one is cleared with a bus reset.
  for (uint8_t lane = 0; lane < 2; ++lane) {
    if (!(lane_mask & (1u << lane))) continue;
    if (!r.poll32(Bus::control_offset(version, port, lane), Bus::kPending, 0, time, kPendingUs, kPollUs)) {
      const MsgBusStatus s = bus.bus_reset(port, lane);
      if (s != MsgBusStatus::Ok) [[unlikely]] {
        *bus_status = s;
        return Cx0Status::MsgBus;
      }
    }
  }
  r.update32(ctl2, powerdown_update(lane_mask), powerdown_update(lane_mask));
  if (!r.poll32(ctl2, powerdown_update(lane_mask), 0, time, kPowerDownUs, kPollUs)) [[unlikely]] return Cx0Status::PowerDownTimeout;
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklCx0Phy::change_power(uint8_t port, uint8_t lane_mask, uint8_t state) {
  if (!is_cx0(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  MsgBusStatus s = MsgBusStatus::Ok;
  const Cx0Status status = power_change(r_, time_, bus_, info_.version, port, lane_mask, state, &s);
  if (status == Cx0Status::MsgBus) [[unlikely]] last_bus_[port] = s;
  return status;
}

Cx0Status IntelDisplaySklCx0Phy::lane_reset(const Cx0PortConfig& config) {
  const uint8_t port = config.port;
  if (!is_cx0(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  const uint8_t lanes = Bus::display_lane_mask(config.dp_alt, config.pin_assignment_d);
  const uint8_t max_lane = maxpclk_lane(config);
  const uint32_t ctl1 = buf_ctl1(info_.version, port), ctl2 = buf_ctl2(info_.version, port), ctl3 = buf_ctl3(info_.version, port);
  const uint32_t clk = clock_ctl(info_.version, port);
  if (!r_.poll32(ctl1, kSocPhyReady, kSocPhyReady, time_, kSocReadyUs, kPollUs)) [[unlikely]] return Cx0Status::SocPhyNotReady;
  r_.update32(ctl2, pipe_reset(lanes), pipe_reset(lanes));
  if (!r_.poll32(ctl2, current_status(lanes), current_status(lanes), time_, kResetAssertUs, kPollUs)) [[unlikely]] {
    return Cx0Status::ResetAssertTimeout;
  }
  // Reference clock on the maxPCLK lane only.
  r_.update32(clk, refclk_request(0) | refclk_request(1), refclk_request(max_lane));
  if (!r_.poll32(clk, refclk_ack(0) | refclk_ack(1), refclk_ack(max_lane), time_, kRefclkUs, kPollUs)) [[unlikely]] {
    return Cx0Status::RefclkTimeout;
  }
  if (const Cx0Status s = change_power(port, kCx0BothLanes, kP2Reset); s != Cx0Status::Ok) [[unlikely]] return s;
  r_.update32(ctl2, kReadyStateMask, uint32_t{kP2Ready} << 4);
  r_.update32(ctl3, kActiveStateMask | kStaggerMask, kP0);
  r_.update32(ctl2, pipe_reset(lanes), 0);
  if (!r_.poll32(ctl2, current_status(lanes), 0, time_, kResetReleaseUs, kPollUs)) [[unlikely]] return Cx0Status::ResetReleaseTimeout;
  return Cx0Status::Ok;
}

// ---------------------------------------------------------------- PLL enable / disable

void IntelDisplaySklCx0Phy::program_clock_ctl(const Cx0PortConfig& config) {
  const bool reversed = config.reversal && !config.dp_alt;
  r_.update32(buf_ctl1(info_.version, config.port), kPortReversal, reversed ? kPortReversal : 0u);
  uint32_t value = (reversed ? kLane1ClockSelect : 0u) | kForwardUngate;
  value |= (config.output == PllOutput::HdmiFrl ? kClockDiv18 : kClockMaxPclk) << 12;
  if (config.ssc && is_dp(config.output)) {
    // UHBR10 and UHBR20 run on PLL A, every other rate on PLL B.
    value |= config.port_clock == 1000000 || config.port_clock == 2000000 ? kSscPllA : kSscPllB;
  }
  r_.update32(clock_ctl(info_.version, config.port), kLane1ClockSelect | kForwardUngate | clock_select_mask() | kSscPllA | kSscPllB, value);
}

Cx0Status IntelDisplaySklCx0Phy::program_c10(const Cx0PortConfig& config, const pll_tables::C10State& state) {
  const uint8_t port = config.port;
  if (const Cx0Status s = bus(port, bus_.c10_vdr_begin(port, kCx0BothLanes)); s != Cx0Status::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < 20; ++i) {
    // Without SSC the spread bytes 4-8 are zero.
    const uint8_t value = !config.ssc && i >= 4 && i <= 8 ? 0 : state.pll[i];
    if (const Cx0Status s = bus(port, bus_.write(port, kCx0Lane0, uint16_t(kC10Pll0 + i), value, i % 4 == 0)); s != Cx0Status::Ok) [[unlikely]] {
      return s;
    }
  }
  if (const Cx0Status s = bus(port, bus_.write(port, kCx0Lane0, kC10Cmn0, state.cmn, true)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (const Cx0Status s = bus(port, bus_.write(port, kCx0Lane0, kC10Tx0, state.tx, true)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (const Cx0Status s = bus(port, bus_.rmw(port, kCx0BothLanes, kCustomWidth, kCustomWidthMask, 0, true)); s != Cx0Status::Ok) [[unlikely]] {
    return s;
  }
  return bus(port, bus_.c10_vdr_commit(port, kCx0Lane0, true));
}

Cx0Status IntelDisplaySklCx0Phy::program_c20(const Cx0PortConfig& config, const pll_tables::C20State& state) {
  const uint8_t port = config.port;
  const uint8_t lanes = owned(port);
  uint8_t serdes = 0;
  if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, kC20SerdesRate, &serdes)); s != Cx0Status::Ok) [[unlikely]] return s;
  const bool toggle = (serdes & kC20ContextToggle) != 0;
  if (config.tc_legacy) {
    // A legacy connector may switch between HDMI and DP: clear the MPLLB calibration banks and let the PHY settle.
    for (uint16_t i = 0; i < 4; ++i) {
      if (const Cx0Status s = bus(port, bus_.c20_sram_write(port, kCx0Lane0, uint16_t(kMpllbCalDoneBank + i), 0)); s != Cx0Status::Ok) [[unlikely]] {
        return s;
      }
    }
    time_.delay_us(kProtocolSwitchUs);
  }
  // The context not in use: A when the toggle is set, else B.
  const bool use_mpllb = (state.tx[0] & kC20UseMpllb) != 0;
  struct Block {
    uint8_t kind;
    const uint16_t* words;
    uint32_t count;
  };
  const Block blocks[3] = {{0, state.tx, 3}, {1, state.cmn, 4}, {uint8_t(use_mpllb ? 3 : 2), state.pll, use_mpllb ? 11u : 10u}};
  for (const Block& b : blocks) {
    const uint16_t base = c20_context_base(info_, b.kind, toggle);
    for (uint32_t i = 0; i < b.count; ++i) {
      if (const Cx0Status s = bus(port, bus_.c20_sram_write(port, kCx0Lane0, uint16_t(base - i), b.words[i])); s != Cx0Status::Ok) [[unlikely]] {
        return s;
      }
    }
  }
  // Vendor rate registers on the owned lanes.
  const uint8_t width = custom_width(config.output, config.port_clock);
  if (const Cx0Status s = bus(port, bus_.rmw(port, lanes, kCustomWidth, kCustomWidthMask, width, true)); s != Cx0Status::Ok) [[unlikely]] return s;
  uint8_t rate = 0;
  if (is_dp(config.output)) rate = uint8_t(kC20IsDp | (c20_dp_rate_code(config.port_clock) << 1));
  else if (config.output == PllOutput::HdmiFrl) rate = kC20IsFrl;
  if (const Cx0Status s = bus(port, bus_.rmw(port, lanes, kC20SerdesRate, kC20IsDp | kC20IsFrl | kC20DpRateMask, rate, true)); s != Cx0Status::Ok) [[unlikely]] {
    return s;
  }
  if (is_hdmi(config.output)) {
    const uint8_t hdmi_rate = c20_hdmi_rate_code(config.output, config.port_clock);
    if (const Cx0Status s = bus(port, bus_.rmw(port, lanes, kC20HdmiRate, kC20HdmiRateMask, hdmi_rate, true)); s != Cx0Status::Ok) [[unlikely]] {
      return s;
    }
  }
  // Flip the toggle: the PHY loads the context just written.
  return bus(port, bus_.rmw(port, lanes, kC20SerdesRate, kC20ContextToggle, toggle ? 0 : kC20ContextToggle, true));
}

Cx0Status IntelDisplaySklCx0Phy::program_lanes(const Cx0PortConfig& config) {
  const uint8_t port = config.port;
  if (!is_cx0(port) || config.lanes == 0 || config.lanes > 4) [[unlikely]] return Cx0Status::BadConfig;
  const uint8_t lanes = Bus::display_lane_mask(config.dp_alt, config.pin_assignment_d);
  const bool c10 = is_c10(port);
  const uint8_t disables = tx_disable_mask(config.lanes, config.reversal && !config.dp_alt, config.dp_alt);
  if (c10) {
    if (const Cx0Status s = bus(port, bus_.c10_vdr_begin(port, lanes)); s != Cx0Status::Ok) [[unlikely]] return s;
  }
  for (uint8_t i = 0; i < 4; ++i) {
    const uint8_t lane_bit = i < 2 ? kCx0Lane0 : kCx0Lane1;
    if (!(lanes & lane_bit)) continue;
    const uint16_t address = uint16_t(kTxControlBase + (i % 2) * 0x200u + 2u);
    const uint8_t set = (disables >> i) & 1u ? kDisableSingleTx : 0;
    if (const Cx0Status s = bus(port, bus_.rmw(port, lane_bit, address, kDisableSingleTx, set, true)); s != Cx0Status::Ok) [[unlikely]] return s;
  }
  return c10 ? bus(port, bus_.c10_vdr_commit(port, lanes, false)) : Cx0Status::Ok;
}

Cx0Status IntelDisplaySklCx0Phy::drop_clocks(uint8_t port) {
  const uint32_t clk = clock_ctl(info_.version, port);
  r_.update32(clk, pll_request(0) | pll_request(1) | refclk_request(0) | refclk_request(1), 0);
  r_.write32(clk_valfreq(port), 0);
  const uint32_t acks = pll_ack(0) | pll_ack(1) | refclk_ack(0) | refclk_ack(1);
  const bool cleared = r_.poll32(clk, acks, 0, time_, kAckClearUs, kPollUs);
  r_.update32(clk, clock_select_mask(), 0);
  r_.update32(clk, kForwardUngate, 0);
  return cleared ? Cx0Status::Ok : Cx0Status::AckClearTimeout;
}

Cx0Status IntelDisplaySklCx0Phy::sequence_enable(const Cx0PortConfig& config, const Cx0PllState& state) {
  const uint8_t port = config.port;
  const bool c10 = is_c10(port);
  // 1. Reversal and port clock control.
  program_clock_ctl(config);
  // 2. Lane reset; 3. both lanes to P2 ready.
  if (const Cx0Status s = lane_reset(config); s != Cx0Status::Ok) [[unlikely]] return s;
  if (const Cx0Status s = change_power(port, kCx0BothLanes, kP2Ready); s != Cx0Status::Ok) [[unlikely]] return s;
  // 5. The PLL.
  if (const Cx0Status s = c10 ? program_c10(config, state.c10) : program_c20(config, state.c20s); s != Cx0Status::Ok) [[unlikely]] return s;
  // 6. Transmitters.
  if (const Cx0Status s = program_lanes(config); s != Cx0Status::Ok) [[unlikely]] return s;
  // 7-10. Voltage switch, link symbol clock, PLL request on the maxPCLK lane, voltage switch.
  if (hooks_ != nullptr && !hooks_->clock_change(port, config.port_clock, true)) [[unlikely]] return Cx0Status::HookFailed;
  r_.write32(clk_valfreq(port), cx0_symbol_clock(config.output, config.port_clock));
  const uint8_t max_lane = maxpclk_lane(config);
  const uint32_t clk = clock_ctl(info_.version, port);
  r_.update32(clk, pll_request(0) | pll_request(1), pll_request(max_lane));
  if (!r_.poll32(clk, pll_ack(max_lane), pll_ack(max_lane), time_, kPllAckUs, kPollUs)) [[unlikely]] return Cx0Status::PllAckTimeout;
  if (hooks_ != nullptr && !hooks_->clock_change(port, config.port_clock, false)) [[unlikely]] return Cx0Status::HookFailed;
  // 11. Wa_13013502646 (C10 HDMI lane-to-lane skew): P0 and back to P2.
  if (c10 && is_hdmi(config.output)) {
    if (const Cx0Status s = change_power(port, kCx0BothLanes, kP0); s != Cx0Status::Ok) [[unlikely]] return s;
    if (const Cx0Status s = change_power(port, kCx0BothLanes, kP2Ready); s != Cx0Status::Ok) [[unlikely]] return s;
  }
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklCx0Phy::enable_pll(const Cx0PortConfig& config, const Cx0PllState& state) {
  const uint8_t port = config.port;
  if (!is_cx0(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  const bool c10 = is_c10(port);
  bool valid = state.c20 == !c10 && config.lanes >= 1 && config.lanes <= 4 && config.port_clock != 0;
  valid &= is_dp(config.output) || is_hdmi(config.output);
  valid &= !(c10 && config.output == PllOutput::HdmiFrl);
  valid &= !(config.dp_alt && port < kPortTc1);
  if (!c10) {
    valid &= ((state.c20s.tx[0] & kC20UseMpllb) != 0) == state.c20s.mpllb;
    valid &= !is_dp(config.output) || c20_dp_rate_code(config.port_clock) != 0xFF;
  }
  if (!valid) [[unlikely]] return Cx0Status::BadConfig;
  set_port_mode(port, config.dp_alt, config.pin_assignment_d);
  if (const Cx0Status s = bus(port, bus_.init_timers(port, owned(port))); s != Cx0Status::Ok) [[unlikely]] return s;
  if (hooks_ != nullptr && !hooks_->transaction_begin(port)) [[unlikely]] return Cx0Status::HookFailed;
  const Cx0Status status = sequence_enable(config, state);
  if (status != Cx0Status::Ok) [[unlikely]] (void)drop_clocks(port);   // the first failure is what is reported
  if (hooks_ != nullptr) hooks_->transaction_end(port);
  return status;
}

Cx0Status IntelDisplaySklCx0Phy::disable_pll(uint8_t port, PllOutput output) {
  if (!is_cx0(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  if (const Cx0Status s = bus(port, bus_.init_timers(port, owned(port))); s != Cx0Status::Ok) [[unlikely]] return s;
  if (hooks_ != nullptr && !hooks_->transaction_begin(port)) [[unlikely]] return Cx0Status::HookFailed;
  // The clocks are dropped even when the lanes refuse the power-down: the first failure is reported.
  const Cx0Status power = change_power(port, kCx0BothLanes, disabled_state(port, output));
  const Cx0Status clocks = drop_clocks(port);
  if (hooks_ != nullptr) hooks_->transaction_end(port);
  return power != Cx0Status::Ok ? power : clocks;
}

// ---------------------------------------------------------------- Thunderbolt clock

Cx0Status IntelDisplaySklCx0Phy::enable_tbt_clock(uint8_t port, uint32_t port_clock) {
  if (!is_cx0(port) || port < kPortTc1) [[unlikely]] return Cx0Status::NoSuchPort;
  const uint32_t code = tbt_clock_select(info_.version, port_clock);
  if (code == kNone) [[unlikely]] return Cx0Status::BadConfig;
  const uint32_t clk = clock_ctl(info_.version, port);
  r_.update32(clk, clock_select_mask() | kForwardUngate, (code << 12) | kForwardUngate);
  r_.update32(clk, kTbtRequest, kTbtRequest);
  if (!r_.poll32(clk, kTbtAck, kTbtAck, time_, kTbtAckUs, kPollUs)) [[unlikely]] {
    r_.update32(clk, kTbtRequest | clock_select_mask() | kForwardUngate, 0);
    return Cx0Status::TbtAckTimeout;
  }
  r_.write32(clk_valfreq(port), cx0_symbol_clock(PllOutput::Dp, port_clock));
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklCx0Phy::disable_tbt_clock(uint8_t port) {
  if (!is_cx0(port) || port < kPortTc1) [[unlikely]] return Cx0Status::NoSuchPort;
  const uint32_t clk = clock_ctl(info_.version, port);
  r_.update32(clk, kTbtRequest, 0);
  const bool cleared = r_.poll32(clk, kTbtAck, 0, time_, kTbtClearUs, kPollUs);
  r_.update32(clk, clock_select_mask() | kForwardUngate, 0);
  r_.write32(clk_valfreq(port), 0);
  return cleared ? Cx0Status::Ok : Cx0Status::AckClearTimeout;
}

// ---------------------------------------------------------------- ALPM, workaround, read-out

Cx0Status IntelDisplaySklCx0Phy::set_lfps(const Cx0PortConfig& config, bool on) {
  const uint8_t port = config.port;
  if (!is_cx0(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  if (info_.version < 20) [[unlikely]] return Cx0Status::BadConfig;
  const uint8_t lanes = Bus::display_lane_mask(config.dp_alt, config.pin_assignment_d);
  const bool c10 = is_c10(port);
  if (c10) {
    if (const Cx0Status s = bus(port, bus_.c10_vdr_begin(port, lanes)); s != Cx0Status::Ok) [[unlikely]] return s;
  }
  for (uint8_t i = 0; i < 4; ++i) {
    const uint8_t lane_bit = i < 2 ? kCx0Lane0 : kCx0Lane1;
    if (!(lanes & lane_bit)) continue;
    const uint16_t address = uint16_t(kLfpsBase + (i % 2) * 0x200u);
    if (const Cx0Status s = bus(port, bus_.rmw(port, lane_bit, address, kMacTransmitLfps, on ? kMacTransmitLfps : 0, true)); s != Cx0Status::Ok) [[unlikely]] {
      return s;
    }
  }
  return c10 ? bus(port, bus_.c10_vdr_commit(port, lanes, false)) : Cx0Status::Ok;
}

Cx0Status IntelDisplaySklCx0Phy::power_save_workaround(uint16_t* cycled) {
  *cycled = 0;
  if (info_.version != 30) return Cx0Status::Ok;
  Cx0PllState state;
  if (!c10_state(PllOutput::Edp, 162000, &state.c10)) [[unlikely]] return Cx0Status::BadConfig;
  for (uint8_t port = 0; port < kPortCount; ++port) {
    if (!is_cx0(port) || !is_c10(port)) continue;
    const uint32_t ctl = r_.read32(clock_ctl(info_.version, port));
    if (ctl & (pll_request(0) | pll_request(1))) continue;   // in use
    Cx0PortConfig config;
    config.port = port;
    config.output = PllOutput::Edp;
    config.port_clock = 162000;
    config.lanes = 4;
    if (const Cx0Status s = enable_pll(config, state); s != Cx0Status::Ok) [[unlikely]] return s;
    if (const Cx0Status s = disable_pll(port, PllOutput::Edp); s != Cx0Status::Ok) [[unlikely]] return s;
    *cycled = uint16_t(*cycled | (1u << port));
  }
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklCx0Phy::readout(uint8_t port, Cx0PllReadout* out) {
  *out = Cx0PllReadout{};
  if (!is_cx0(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  const uint32_t ctl = r_.read32(clock_ctl(info_.version, port));
  out->reversal = (r_.read32(buf_ctl1(info_.version, port)) & kPortReversal) != 0;
  out->clock_select = (ctl & clock_select_mask()) >> 12;
  out->valfreq = r_.read32(clk_valfreq(port));
  for (const TbtClock& t : kTbtClocks) {
    if (t.code == out->clock_select) {
      out->thunderbolt = true;
      out->port_clock = (ctl & kTbtAck) != 0 ? t.clock : 0;
      return Cx0Status::Ok;
    }
  }
  const uint8_t max_lane = out->reversal ? 1 : 0;
  out->pll_enabled = (ctl & (pll_request(max_lane) | pll_ack(max_lane))) == (pll_request(max_lane) | pll_ack(max_lane));
  if (!out->pll_enabled) return Cx0Status::Ok;
  if (const Cx0Status s = bus(port, bus_.init_timers(port, kCx0Lane0)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (is_c10(port)) {
    pll_tables::C10State& c = out->state.c10;
    if (const Cx0Status s = bus(port, bus_.c10_vdr_begin(port, kCx0Lane0)); s != Cx0Status::Ok) [[unlikely]] return s;
    for (uint32_t i = 0; i < 20; ++i) {
      if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, uint16_t(kC10Pll0 + i), &c.pll[i])); s != Cx0Status::Ok) [[unlikely]] return s;
    }
    if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, kC10Cmn0, &c.cmn)); s != Cx0Status::Ok) [[unlikely]] return s;
    if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, kC10Tx0, &c.tx)); s != Cx0Status::Ok) [[unlikely]] return s;
    if (const Cx0Status s = bus(port, bus_.c10_vdr_commit(port, kCx0Lane0, false)); s != Cx0Status::Ok) [[unlikely]] return s;
    out->port_clock = c10_port_clock(c);
    return Cx0Status::Ok;
  }
  pll_tables::C20State& c = out->state.c20s;
  out->state.c20 = true;
  uint8_t serdes = 0;
  if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, kC20SerdesRate, &serdes)); s != Cx0Status::Ok) [[unlikely]] return s;
  // The context in use: B when the toggle is set, else A.
  const bool context_a = (serdes & kC20ContextToggle) == 0;
  auto read_words = [&](uint8_t kind, uint16_t* words, uint32_t count) {
    const uint16_t base = c20_context_base(info_, kind, context_a);
    for (uint32_t i = 0; i < count; ++i) {
      const MsgBusStatus s = bus_.c20_sram_read(port, kCx0Lane0, uint16_t(base - i), &words[i]);
      if (s != MsgBusStatus::Ok) [[unlikely]] return s;
    }
    return MsgBusStatus::Ok;
  };
  if (const Cx0Status s = bus(port, read_words(0, c.tx, 3)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (const Cx0Status s = bus(port, read_words(1, c.cmn, 4)); s != Cx0Status::Ok) [[unlikely]] return s;
  c.mpllb = (c.tx[0] & kC20UseMpllb) != 0;
  if (const Cx0Status s = bus(port, read_words(c.mpllb ? 3 : 2, c.pll, c.mpllb ? 11u : 10u)); s != Cx0Status::Ok) [[unlikely]] return s;
  out->port_clock = c20_port_clock(c);
  return Cx0Status::Ok;
}

// ---------------------------------------------------------------- signal levels

Cx0Status IntelDisplaySklCx0Phy::apply_levels(const BufTransView& view, const SignalLevelRequest& q) {
  const uint8_t port = q.port;
  if (!is_cx0(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  if (q.thunderbolt) return Cx0Status::Ok;   // the PHY belongs to the Thunderbolt controller
  if (view.kind != BufTransKind::Snps || q.lanes == 0 || q.lanes > 4) [[unlikely]] return Cx0Status::BadConfig;
  for (uint8_t ln = 0; ln < q.lanes; ++ln) {
    if (view.entry(q.level[ln]) == nullptr) [[unlikely]] return Cx0Status::BadConfig;
  }
  const uint8_t lanes = owned(port);
  const bool c10 = is_c10(port);
  if (const Cx0Status s = bus(port, bus_.init_timers(port, lanes)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (c10) {
    if (const Cx0Status s = bus(port, bus_.c10_vdr_begin(port, lanes)); s != Cx0Status::Ok) [[unlikely]] return s;
    const bool hdmi = output_is_hdmi(q.output);
    const bool dp_high = q.output == DdiOutput::Dp && (q.port_clock == 540000 || q.port_clock == 810000);
    const uint8_t vboost = dp_high || hdmi ? 5 : 4;
    const uint8_t term = hdmi ? 6 : dp_high ? 5 : 2;
    if (const Cx0Status s = bus(port, bus_.rmw(port, lanes, kC10Cmn3, kC10TxVboostMask, uint8_t(vboost << 5), false)); s != Cx0Status::Ok) [[unlikely]] {
      return s;
    }
    if (const Cx0Status s = bus(port, bus_.rmw(port, lanes, kC10Tx1, kC10TermMask, uint8_t(term << 5), true)); s != Cx0Status::Ok) [[unlikely]] return s;
  }
  for (uint8_t ln = 0; ln < q.lanes; ++ln) {
    const uint8_t lane = ln / 2, tx = ln % 2;
    const uint8_t lane_bit = uint8_t(1u << lane);
    if (!(lanes & lane_bit)) continue;
    const BufTransEntry* e = view.entry(q.level[ln]);
    // Override registers: n = 0 pre-cursor, 1 swing, 2 post-cursor (Snps columns: v[0] swing, v[1] pre-cursor, v[2] post-cursor).
    const uint8_t values[3] = {uint8_t(e->v[1] & kLevelMask), uint8_t(e->v[0] & kLevelMask), uint8_t(e->v[2] & kLevelMask)};
    for (uint8_t n = 0; n < 3; ++n) {
      const uint16_t address = uint16_t(kOverrideBase + (lane ^ tx) * 0x10u + n);
      if (const Cx0Status s = bus(port, bus_.rmw(port, lane_bit, address, kLevelMask, values[n], true)); s != Cx0Status::Ok) [[unlikely]] return s;
    }
  }
  if (const Cx0Status s = bus(port, bus_.rmw(port, lanes, kOverrideEnable, kOverrideTx1 | kOverrideTx2, kOverrideTx1 | kOverrideTx2, true));
      s != Cx0Status::Ok) [[unlikely]] {
    return s;
  }
  return c10 ? bus(port, bus_.c10_vdr_commit(port, lanes, false)) : Cx0Status::Ok;
}

bool IntelDisplaySklCx0Phy::set_levels(const BufTransView& view, const SignalLevelRequest& request) {
  return apply_levels(view, request) == Cx0Status::Ok;
}

}  // namespace hardware::intel_display_skl
