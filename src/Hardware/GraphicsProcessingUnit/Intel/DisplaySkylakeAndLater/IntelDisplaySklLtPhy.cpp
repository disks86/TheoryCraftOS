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

#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLtPhy.hpp"

namespace hardware::intel_display_skl {
namespace {

using Bus = IntelDisplaySklMsgBus;
using Cx0 = IntelDisplaySklCx0Phy;

constexpr uint32_t lane_bits(uint8_t mask, uint32_t lane0_bit, uint32_t lane1_bit) {
  return (mask & kCx0Lane0 ? lane0_bit : 0u) | (mask & kCx0Lane1 ? lane1_bit : 0u);
}
constexpr uint32_t pipe_reset(uint8_t mask) { return lane_bits(mask, 1u << 31, 1u << 30); }
constexpr uint32_t current_status(uint8_t mask) { return lane_bits(mask, 1u << 29, 1u << 28); }
constexpr uint32_t pulse_status(uint8_t mask) { return lane_bits(mask, 1u << 27, 1u << 26); }
constexpr uint32_t kReadyStateMask = 0xFu << 4, kActiveStateMask = 0xFu, kStaggerMask = 0xFFu << 8;
constexpr uint32_t kPhyModeMask = 0xFu << 12, kPhyModeDp = 3u << 12, kPortReversal = 1u << 16;
constexpr uint32_t kMacclkReset = 1u << 11, kMacclkRateMask = 0x1F, kMacclkRateDefault = 0x1F;
constexpr uint32_t kPclkRequest0 = 1u << 31, kPclkAck0 = 1u << 30;
constexpr uint32_t kAllRequests = 1u << 31 | 1u << 27 | 1u << 29 | 1u << 25;
constexpr uint32_t kForwardUngate = 1u << 10, kLane1ClockSelect = 1u << 8, kSscPllA = 1u << 1, kSscPllB = 1u << 0;
constexpr uint8_t kRateControlVdrUpdate = 1u << 0, kTxLaneEnable = 1u << 0, kCursorMask = 0x3F, kSwingMask = 0xF8;

constexpr bool is_dp(PllOutput o) { return o == PllOutput::Dp || o == PllOutput::Edp; }
constexpr uint8_t mode_of(PllOutput o) {
  return is_dp(o) ? IntelDisplaySklLtPhy::kModeDp : o == PllOutput::Hdmi ? IntelDisplaySklLtPhy::kModeHdmi20 : IntelDisplaySklLtPhy::kModeHdmiFrl;
}

}  // namespace

uint32_t IntelDisplaySklLtPhy::buf_ctl5(uint8_t port) {
  const uint32_t ctl1 = Cx0::buf_ctl1(35, port);
  return ctl1 == Cx0::kNone ? Cx0::kNone : ctl1 + 0x34u;
}

uint8_t IntelDisplaySklLtPhy::tx_enable_mask(uint8_t lanes, bool reversal, bool dp_alt, bool pin_assignment_d) {
  switch (lanes) {
    case 1: return dp_alt ? (pin_assignment_d ? 0x1 : 0x2) : reversal ? 0x8 : 0x1;
    case 2: return dp_alt ? 0x3 : reversal ? 0xC : 0x3;
    case 3: return dp_alt ? 0x7 : reversal ? 0xE : 0x7;
    default: return 0xF;
  }
}

bool IntelDisplaySklLtPhy::is_lt(uint8_t port) const {
  return info_.version >= 35 && info_.has_port(port) && port_phy_kind(info_, port) == PhyKind::Lt && Cx0::buf_ctl1(info_.version, port) != Cx0::kNone;
}

Cx0Status IntelDisplaySklLtPhy::bus(uint8_t port, MsgBusStatus status) {
  if (status == MsgBusStatus::Ok) return Cx0Status::Ok;
  if (port < kPortCount) last_bus_[port] = status;
  return Cx0Status::MsgBus;
}

void IntelDisplaySklLtPhy::set_port_mode(uint8_t port, bool dp_alt, bool pin_assignment_d) {
  if (port < kPortCount) owned_[port] = Bus::display_lane_mask(dp_alt, pin_assignment_d);
}

Cx0Status IntelDisplaySklLtPhy::lane_reset(const Cx0PortConfig& config) {
  const uint8_t port = config.port;
  if (!is_lt(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  const uint8_t lanes = Bus::display_lane_mask(config.dp_alt, config.pin_assignment_d);
  const uint8_t v = info_.version;
  const uint32_t ctl2 = Cx0::buf_ctl2(v, port), clk = Cx0::clock_ctl(v, port), ctl5 = buf_ctl5(port);
  r_.update32(ctl5, kMacclkRateMask, kMacclkRateDefault);
  r_.update32(Cx0::buf_ctl1(v, port), kPhyModeMask, kPhyModeDp);
  r_.update32(ctl2, kReadyStateMask, uint32_t{Cx0::kP2Ready} << 4);
  r_.update32(Cx0::buf_ctl3(v, port), kActiveStateMask | kStaggerMask, Cx0::kP0);
  MsgBusStatus bus_status = MsgBusStatus::Ok;
  if (const Cx0Status s = Cx0::power_change(r_, time_, bus_, v, port, lanes, Cx0::kP2Reset, &bus_status); s != Cx0Status::Ok) [[unlikely]] {
    if (s == Cx0Status::MsgBus) last_bus_[port] = bus_status;
    return s;
  }
  r_.update32(ctl5, kMacclkReset, 0);
  r_.update32(clk, kPclkRequest0, kPclkRequest0);
  if (!r_.poll32(clk, kPclkAck0, kPclkAck0, time_, kMacclkOnUs, kPollUs)) [[unlikely]] return Cx0Status::PllAckTimeout;
  r_.update32(clk, kForwardUngate, kForwardUngate);
  // Release the pipe reset and clear the pulse status (write one to clear) in one write.
  r_.update32(ctl2, pipe_reset(lanes) | pulse_status(lanes), pulse_status(lanes));
  if (!r_.poll32(ctl2, current_status(lanes), 0, time_, kResetEndUs, kPollUs)) [[unlikely]] return Cx0Status::ResetReleaseTimeout;
  if (!r_.poll32(ctl2, pulse_status(lanes), pulse_status(lanes), time_, kCalibrationUs, kPollUs)) [[unlikely]] {
    return Cx0Status::RateChangeTimeout;
  }
  r_.update32(ctl2, pulse_status(lanes), pulse_status(lanes));
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklLtPhy::program_pll(uint8_t port, const pll_tables::LtState& state) {
  const uint8_t lanes = owned(port);
  if (const Cx0Status s = bus(port, bus_.write(port, lanes, kVdr0Config, state.config[0], true)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (const Cx0Status s = bus(port, bus_.write(port, kCx0Lane0, kVdr1Config, state.config[1], true)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (const Cx0Status s = bus(port, bus_.write(port, lanes, kVdr2Config, state.config[2], true)); s != Cx0Status::Ok) [[unlikely]] return s;
  for (uint32_t i = 0; i < 13; ++i) {
    const pll_tables::LtGroup& g = state.group[i];
    const uint16_t at = uint16_t(kGroupBase + 6u * i);
    // Address MSB, LSB, then the data bytes most significant first into +5 .. +2.
    const uint8_t bytes[6] = {uint8_t(g.address >> 8), uint8_t(g.address), g.data[0], g.data[1], g.data[2], g.data[3]};
    const uint16_t addresses[6] = {at, uint16_t(at + 1), uint16_t(at + 5), uint16_t(at + 4), uint16_t(at + 3), uint16_t(at + 2)};
    for (uint32_t k = 0; k < 6; ++k) {
      if (const Cx0Status s = bus(port, bus_.write(port, kCx0Lane0, addresses[k], bytes[k], true)); s != Cx0Status::Ok) [[unlikely]] return s;
    }
  }
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklLtPhy::rate_update(const Cx0PortConfig& config) {
  const uint8_t port = config.port, lanes = owned(port);
  const uint32_t ctl2 = Cx0::buf_ctl2(info_.version, port), clk = Cx0::clock_ctl(info_.version, port);
  if (const Cx0Status s = bus(port, bus_.p2p_write(port, lanes, kRateUpdate, kRateControlVdrUpdate)); s != Cx0Status::Ok) [[unlikely]] return s;
  // MacCLK off, the new link symbol clock, MacCLK on.
  r_.update32(clk, kPclkRequest0, 0);
  if (!r_.poll32(clk, kPclkAck0, 0, time_, kMacclkOffUs, kPollUs)) [[unlikely]] return Cx0Status::AckClearTimeout;
  if (hooks_ != nullptr && !hooks_->clock_change(port, config.port_clock, true)) [[unlikely]] return Cx0Status::HookFailed;
  r_.write32(Cx0::clk_valfreq(port), cx0_symbol_clock(config.output, config.port_clock));
  r_.update32(clk, kPclkRequest0, kPclkRequest0);
  if (!r_.poll32(clk, kPclkAck0, kPclkAck0, time_, kMacclkOnUs, kPollUs)) [[unlikely]] return Cx0Status::PllAckTimeout;
  r_.update32(clk, kForwardUngate, kForwardUngate);
  // End the rate update and wait for the PHY's pulse.
  r_.update32(ctl2, pulse_status(lanes), pulse_status(lanes));
  uint8_t update = 0;
  if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, kRateUpdate, &update)); s != Cx0Status::Ok) [[unlikely]] return s;
  if (const Cx0Status s = bus(port, bus_.write(port, lanes, kRateUpdate, uint8_t(update & ~kRateControlVdrUpdate), true)); s != Cx0Status::Ok) [[unlikely]] {
    return s;
  }
  if (!r_.poll32(ctl2, pulse_status(lanes), pulse_status(lanes), time_, kCalibrationUs, kPollUs)) [[unlikely]] {
    return Cx0Status::RateChangeTimeout;
  }
  r_.update32(ctl2, pulse_status(lanes), pulse_status(lanes));
  if (hooks_ != nullptr && !hooks_->clock_change(port, config.port_clock, false)) [[unlikely]] return Cx0Status::HookFailed;
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklLtPhy::program_lanes(const Cx0PortConfig& config) {
  const uint8_t port = config.port;
  if (!is_lt(port) || config.lanes == 0 || config.lanes > 4) [[unlikely]] return Cx0Status::BadConfig;
  const uint8_t lanes = Bus::display_lane_mask(config.dp_alt, config.pin_assignment_d);
  const uint8_t enable = tx_enable_mask(config.lanes, config.reversal && !config.dp_alt, config.dp_alt, config.pin_assignment_d);
  for (uint8_t i = 0; i < 4; ++i) {
    const uint8_t lane_bit = i < 2 ? kCx0Lane0 : kCx0Lane1;
    if (!(lanes & lane_bit)) continue;   // lane 1 carries USB in pin assignment D
    const uint16_t address = uint16_t(kTxEnable + (i % 2) * 0x200u);
    const uint8_t value = (enable >> i) & 1u ? kTxLaneEnable : 0;
    if (const Cx0Status s = bus(port, bus_.p2p_write(port, lane_bit, address, value)); s != Cx0Status::Ok) [[unlikely]] return s;
  }
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklLtPhy::sequence_enable(const Cx0PortConfig& config, const pll_tables::LtState& state) {
  const uint8_t port = config.port, lanes = owned(port);
  const uint8_t v = info_.version;
  // 1. Lane reset; 2. reversal and clock control; 3. P2 ready.
  if (const Cx0Status s = lane_reset(config); s != Cx0Status::Ok) [[unlikely]] return s;
  const bool reversed = config.reversal && !config.dp_alt;
  r_.update32(Cx0::buf_ctl1(v, port), kPortReversal, reversed ? kPortReversal : 0u);
  uint32_t clock = kForwardUngate | (config.output == PllOutput::HdmiFrl ? Cx0::kClockDiv18 : Cx0::kClockMaxPclk) << 12;
  if (config.ssc && is_dp(config.output)) clock |= kSscPllA;
  r_.update32(Cx0::clock_ctl(v, port), kLane1ClockSelect | kForwardUngate | clock_select_mask() | kSscPllA | kSscPllB, clock);
  MsgBusStatus bus_status = MsgBusStatus::Ok;
  if (const Cx0Status s = Cx0::power_change(r_, time_, bus_, v, port, lanes, Cx0::kP2Ready, &bus_status); s != Cx0Status::Ok) [[unlikely]] {
    if (s == Cx0Status::MsgBus) last_bus_[port] = bus_status;
    return s;
  }
  // 4. The PHY starts at DP 1.62 Gbit/s (rate code 0): only another rate or mode needs the PLL programmed.
  uint8_t current = 0;
  if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, kVdr0Config, &current)); s != Cx0Status::Ok) [[unlikely]] return s;
  const bool keep = (state.config[0] & 7u) == kModeDp && (current & 7u) == kModeDp && ((current >> 3) & 0xFu) == 0 && config.port_clock == 162000;
  if (!keep) {
    if (const Cx0Status s = program_pll(port, state); s != Cx0Status::Ok) [[unlikely]] return s;
    if (const Cx0Status s = rate_update(config); s != Cx0Status::Ok) [[unlikely]] return s;
  } else {
    if (hooks_ != nullptr && !hooks_->clock_change(port, config.port_clock, true)) [[unlikely]] return Cx0Status::HookFailed;
    r_.write32(Cx0::clk_valfreq(port), cx0_symbol_clock(config.output, config.port_clock));
    if (hooks_ != nullptr && !hooks_->clock_change(port, config.port_clock, false)) [[unlikely]] return Cx0Status::HookFailed;
    __atomic_fetch_add(&pll_kept_, 1u, __ATOMIC_RELAXED);
  }
  // 6. P0 and the transmitters.
  if (const Cx0Status s = Cx0::power_change(r_, time_, bus_, v, port, lanes, Cx0::kP0, &bus_status); s != Cx0Status::Ok) [[unlikely]] {
    if (s == Cx0Status::MsgBus) last_bus_[port] = bus_status;
    return s;
  }
  return program_lanes(config);
}

void IntelDisplaySklLtPhy::drop_clocks(uint8_t port) {
  const uint32_t clk = Cx0::clock_ctl(info_.version, port);
  r_.update32(clk, kAllRequests, 0);
  r_.write32(Cx0::clk_valfreq(port), 0);
  r_.update32(clk, clock_select_mask() | kForwardUngate, 0);
  r_.update32(buf_ctl5(port), kMacclkReset, kMacclkReset);
}

Cx0Status IntelDisplaySklLtPhy::enable_pll(const Cx0PortConfig& config, const pll_tables::LtState& state) {
  const uint8_t port = config.port;
  if (!is_lt(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  bool valid = config.lanes >= 1 && config.lanes <= 4 && config.port_clock != 0;
  valid &= is_dp(config.output) || config.output == PllOutput::Hdmi || config.output == PllOutput::HdmiFrl;
  valid &= (state.config[0] & 7u) == mode_of(config.output);
  valid &= !(config.dp_alt && port < kPortTc1);
  if (!valid) [[unlikely]] return Cx0Status::BadConfig;
  set_port_mode(port, config.dp_alt, config.pin_assignment_d);
  if (const Cx0Status s = bus(port, bus_.init_timers(port, owned(port))); s != Cx0Status::Ok) [[unlikely]] return s;
  if (hooks_ != nullptr && !hooks_->transaction_begin(port)) [[unlikely]] return Cx0Status::HookFailed;
  const Cx0Status status = sequence_enable(config, state);
  if (status != Cx0Status::Ok) [[unlikely]] drop_clocks(port);
  if (hooks_ != nullptr) hooks_->transaction_end(port);
  return status;
}

Cx0Status IntelDisplaySklLtPhy::disable_pll(uint8_t port) {
  if (!is_lt(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  const uint8_t lanes = owned(port);
  const uint32_t ctl2 = Cx0::buf_ctl2(info_.version, port), clk = Cx0::clock_ctl(info_.version, port);
  if (hooks_ != nullptr && !hooks_->transaction_begin(port)) [[unlikely]] return Cx0Status::HookFailed;
  // Every step runs; the first failure is reported.
  Cx0Status status = Cx0Status::Ok;
  r_.update32(ctl2, pulse_status(lanes), pulse_status(lanes));
  r_.update32(ctl2, pipe_reset(lanes), pipe_reset(lanes));
  if (!r_.poll32(ctl2, current_status(lanes), current_status(lanes), time_, kResetStartUs, kPollUs)) [[unlikely]] {
    status = Cx0Status::ResetAssertTimeout;
  }
  r_.update32(ctl2, pulse_status(lanes), pulse_status(lanes));
  if (hooks_ != nullptr && !hooks_->clock_change(port, 0, true) && status == Cx0Status::Ok) [[unlikely]] status = Cx0Status::HookFailed;
  r_.update32(clk, kPclkRequest0, 0);
  r_.write32(Cx0::clk_valfreq(port), 0);
  if (!r_.poll32(clk, kPclkAck0, 0, time_, kMacclkOffUs, kPollUs) && status == Cx0Status::Ok) [[unlikely]] status = Cx0Status::AckClearTimeout;
  if (hooks_ != nullptr && !hooks_->clock_change(port, 0, false) && status == Cx0Status::Ok) [[unlikely]] status = Cx0Status::HookFailed;
  r_.update32(clk, clock_select_mask() | kForwardUngate, 0);
  r_.update32(buf_ctl5(port), kMacclkReset, kMacclkReset);
  if (hooks_ != nullptr) hooks_->transaction_end(port);
  return status;
}

Cx0Status IntelDisplaySklLtPhy::readout(uint8_t port, Readout* out) {
  *out = Readout{};
  if (!is_lt(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  const uint32_t ctl = r_.read32(Cx0::clock_ctl(info_.version, port));
  out->reversal = (r_.read32(Cx0::buf_ctl1(info_.version, port)) & kPortReversal) != 0;
  out->clock_select = (ctl & clock_select_mask()) >> 12;
  out->valfreq = r_.read32(Cx0::clk_valfreq(port));
  out->pll_enabled = (ctl & (kPclkRequest0 | kPclkAck0)) == (kPclkRequest0 | kPclkAck0) &&
                     (out->clock_select == Cx0::kClockMaxPclk || out->clock_select == Cx0::kClockDiv18);
  if (!out->pll_enabled) return Cx0Status::Ok;
  if (const Cx0Status s = bus(port, bus_.init_timers(port, kCx0Lane0)); s != Cx0Status::Ok) [[unlikely]] return s;
  pll_tables::LtState& st = out->state;
  const uint16_t config_addresses[3] = {kVdr0Config, kVdr1Config, kVdr2Config};
  for (uint32_t i = 0; i < 3; ++i) {
    if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, config_addresses[i], &st.config[i])); s != Cx0Status::Ok) [[unlikely]] return s;
  }
  for (uint32_t i = 0; i < 13; ++i) {
    const uint16_t at = uint16_t(kGroupBase + 6u * i);
    uint8_t bytes[6] = {};
    for (uint32_t k = 0; k < 6; ++k) {
      if (const Cx0Status s = bus(port, bus_.read(port, kCx0Lane0, uint16_t(at + k), &bytes[k])); s != Cx0Status::Ok) [[unlikely]] return s;
    }
    st.group[i].address = uint16_t(bytes[0] << 8 | bytes[1]);
    for (uint32_t d = 0; d < 4; ++d) st.group[i].data[d] = bytes[5 - d];
  }
  out->port_clock = lt_port_clock(st);
  return Cx0Status::Ok;
}

Cx0Status IntelDisplaySklLtPhy::apply_levels(const BufTransView& view, const SignalLevelRequest& q) {
  const uint8_t port = q.port;
  if (!is_lt(port)) [[unlikely]] return Cx0Status::NoSuchPort;
  if (q.thunderbolt) return Cx0Status::Ok;
  if (view.kind != BufTransKind::Lt || q.lanes == 0 || q.lanes > 4) [[unlikely]] return Cx0Status::BadConfig;
  for (uint8_t ln = 0; ln < q.lanes; ++ln) {
    if (view.entry(q.level[ln]) == nullptr) [[unlikely]] return Cx0Status::BadConfig;
  }
  const uint8_t lanes = owned(port);
  if (const Cx0Status s = bus(port, bus_.init_timers(port, lanes)); s != Cx0Status::Ok) [[unlikely]] return s;
  for (uint8_t ln = 0; ln < q.lanes; ++ln) {
    const uint8_t lane_bit = uint8_t(1u << (ln / 2));
    if (!(lanes & lane_bit)) continue;
    const uint16_t tx = uint16_t((ln % 2) * 0x200u);
    const BufTransEntry* e = view.entry(q.level[ln]);
    // Columns: txswing, txswing level, pre-cursor, main cursor, post-cursor.
    const uint8_t swing = uint8_t((e->v[1] & 0xFu) << 4 | (e->v[0] & 1u) << 3);
    struct Write {
      uint16_t address;
      uint8_t mask, value;
    };
    const Write writes[4] = {{uint16_t(kTxSwing + tx), kSwingMask, swing},
                             {uint16_t(kTxPreCursor + tx), kCursorMask, uint8_t(e->v[2] & kCursorMask)},
                             {uint16_t(kTxMainCursor + tx), kCursorMask, uint8_t(e->v[3] & kCursorMask)},
                             {uint16_t(kTxPostCursor + tx), kCursorMask, uint8_t(e->v[4] & kCursorMask)}};
    for (const Write& w : writes) {
      if (const Cx0Status s = bus(port, bus_.rmw(port, lane_bit, w.address, w.mask, w.value, true)); s != Cx0Status::Ok) [[unlikely]] return s;
    }
  }
  return Cx0Status::Ok;
}

bool IntelDisplaySklLtPhy::set_levels(const BufTransView& view, const SignalLevelRequest& request) {
  return apply_levels(view, request) == Cx0Status::Ok;
}

}  // namespace hardware::intel_display_skl
