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

// The C10/C20 PHY layer (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.5) against FakeIntelDisplaySklCx0Phy (the message bus with
// its PHY byte files and C20 SRAM) and a model of the per-port lane registers written from the document: the current-status bits
// follow the pipe reset, the power-down update bits complete (and record the new state per lane), and every clock acknowledge
// follows its request. PLL enable and disable per PHY, version and mode; the Thunderbolt clock; signal levels; ALPM LFPS; the version
// 30 workaround; read-out of what was programmed; every time-out, bus failure, refused hook and invalid configuration.
#include <stdint.h>
#include <stdio.h>
#include <utility>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklCx0Phy;
using drivertest::RegisterModel;
using Cx0 = IntelDisplaySklCx0Phy;
using Bus = IntelDisplaySklMsgBus;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint8_t kA = kPortA, kB = kPortB, kTc1 = kPortTc1;
constexpr uint32_t kUngate = 1u << 10, kLane1Clock = 1u << 8, kReversal = 1u << 16;

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;
  return info;
}
DisplayInfo mtl() { return info_for(0x7D41, 14); }
DisplayInfo bmg() {
  DisplayInfo i = info_for(0xE20B, 14);
  i.release = 1;
  return i;
}
DisplayInfo lnl() { return info_for(0x6420, 20); }
DisplayInfo ptl() { return info_for(0xB080, 30); }

enum class Reset : uint8_t { Follows, NeverSets, NeverClears };

struct Machine {
  RegisterModel r{"cx0", 0x200000};
  FakeDriverTime time;
  uint8_t version;
  FakeIntelDisplaySklCx0Phy phy;
  Bus bus;
  Reset reset = Reset::Follows;
  bool stuck_update = false, stuck_pll = false, stuck_refclk = false, stuck_tbt = false, acks_stay = false;
  std::vector<std::pair<uint8_t, uint8_t>> power;   // (PHY lane, new state) per completed update

  explicit Machine(uint8_t display_version) : version(display_version), phy(r, display_version), bus(r, time, display_version) {
    static constexpr uint8_t kPorts[] = {0, 1, 3, 4, 5, 6};
    for (const uint8_t port : kPorts) {
      r.poke(Cx0::buf_ctl1(version, port), 1u << 24);   // SOC_PHY_READY
      const uint32_t ctl2 = Cx0::buf_ctl2(version, port), clk = Cx0::clock_ctl(version, port);
      r.define(ctl2).on_write([this, ctl2](uint64_t v) { on_ctl2(ctl2, uint32_t(v)); });
      r.define(clk).on_write([this, clk](uint64_t v) { on_clock(clk, uint32_t(v)); });
    }
  }
  void on_ctl2(uint32_t ctl2, uint32_t v) {
    uint32_t status = v & (3u << 28);
    if (reset == Reset::Follows) status = ((v >> 31) & 1u) << 29 | ((v >> 30) & 1u) << 28;
    else if (reset == Reset::NeverSets) status = 0;
    else status |= ((v >> 31) & 1u) << 29 | ((v >> 30) & 1u) << 28;   // set, never cleared
    v = (v & ~(3u << 28)) | status;
    if (v & (1u << 25)) power.push_back({0, uint8_t((v >> 20) & 0xF)});
    if (v & (1u << 24)) power.push_back({1, uint8_t((v >> 16) & 0xF)});
    if (!stuck_update) v &= ~(3u << 24);
    r.poke(ctl2, v);
  }
  void on_clock(uint32_t clk, uint32_t v) {
    const uint32_t acks = 1u << 30 | 1u << 26 | 1u << 28 | 1u << 24 | 1u << 18;
    if (acks_stay) {
      r.poke(clk, v | acks);
      return;
    }
    v &= ~acks;
    for (uint32_t lane = 0; lane < 2; ++lane) {
      if (!stuck_pll && (v & (1u << (31 - 4 * lane)))) v |= 1u << (30 - 4 * lane);
      if (!stuck_refclk && (v & (1u << (29 - 4 * lane)))) v |= 1u << (28 - 4 * lane);
    }
    if (!stuck_tbt && (v & (1u << 19))) v |= 1u << 18;
    r.poke(clk, v);
  }
  // Index of the first write to `offset` with all of `bits` set (the model's write log), or -1.
  int first_write(uint32_t offset, uint32_t bits) const {
    const auto w = r.writes();
    for (size_t i = 0; i < w.size(); ++i)
      if (w[i].offset == offset && (uint32_t(w[i].value) & bits) == bits) return int(i);
    return -1;
  }
  uint32_t transactions(uint8_t port, uint8_t lane) const {
    uint32_t n = 0;
    for (const auto& t : phy.log) n += t.port == port && t.lane == lane;
    return n;
  }
};

struct Hooks final : ICx0PhyHooks {
  std::vector<int> calls;   // 1 begin, 2 before, 3 after, 4 end
  bool refuse_begin = false, refuse_change = false;
  bool transaction_begin(uint8_t) override {
    calls.push_back(1);
    return !refuse_begin;
  }
  void transaction_end(uint8_t) override { calls.push_back(4); }
  bool clock_change(uint8_t, uint32_t, bool before) override {
    calls.push_back(before ? 2 : 3);
    return !refuse_change;
  }
};

Cx0PllState c10(PllOutput output, uint32_t clock) {
  Cx0PllState s;
  const bool ok = c10_state(output, clock, &s.c10);
  CHECK(ok);
  return s;
}
Cx0PllState c20(const DisplayInfo& info, PllOutput output, uint32_t clock) {
  Cx0PllState s;
  s.c20 = true;
  const bool ok = c20_state(info, C20Variant{}, output, clock, &s.c20s);
  CHECK(ok);
  return s;
}
Cx0PortConfig config(uint8_t port, PllOutput output, uint32_t clock, uint8_t lanes) {
  Cx0PortConfig c;
  c.port = port;
  c.output = output;
  c.port_clock = clock;
  c.lanes = lanes;
  return c;
}

// ---------------------------------------------------------------- tables and offsets

void test_tables() {
  for (const uint8_t version : {uint8_t(14), uint8_t(20), uint8_t(30)}) {
    for (const uint8_t port : {uint8_t(0), uint8_t(1), uint8_t(3), uint8_t(4), uint8_t(5)}) {
      CHECK(Cx0::buf_ctl1(version, port) == phy::XelpdpPortBufCtl1(version, port));
      CHECK(Cx0::buf_ctl2(version, port) == phy::XelpdpPortBufCtl2(version, port));
      CHECK(Cx0::buf_ctl3(version, port) == phy::XelpdpPortBufCtl3(version, port));
      CHECK(Cx0::clock_ctl(version, port) == phy::XelpdpPortClockCtl(version, port));
      CHECK(Cx0::clk_valfreq(port) == phy::DdiClkValfreq(port));
    }
  }
  CHECK(Cx0::buf_ctl1(14, 6) == 0x16F800 && Cx0::clock_ctl(20, 6) == 0x16F860);
  CHECK(Cx0::buf_ctl1(14, 2) == Cx0::kNone && Cx0::buf_ctl1(13, 0) == Cx0::kNone && Cx0::buf_ctl2(14, 7) == Cx0::kNone);
  CHECK(Cx0::tbt_clock_select(14, 162000) == 0xC && Cx0::tbt_clock_select(14, 810000) == 0xF);
  CHECK(Cx0::tbt_clock_select(14, 1000000) == Cx0::kNone && Cx0::tbt_clock_select(30, 1000000) == 0x18);
  CHECK(Cx0::tbt_clock_select(30, 2000000) == 0x19 && Cx0::tbt_clock_select(30, 432000) == Cx0::kNone);
  CHECK(Cx0::tx_disable_mask(4, false, false) == 0x0 && Cx0::tx_disable_mask(2, false, false) == 0xC);
  CHECK(Cx0::tx_disable_mask(1, false, false) == 0xE && Cx0::tx_disable_mask(2, true, false) == 0x3);
  CHECK(Cx0::tx_disable_mask(1, true, false) == 0x7 && Cx0::tx_disable_mask(1, false, true) == 0xD);
  CHECK(Cx0::tx_disable_mask(2, false, true) == 0xC);
  const DisplayInfo m = mtl(), b = bmg();
  CHECK(Cx0::c20_context_base(m, 0, true) == 0xCF2E && Cx0::c20_context_base(m, 0, false) == 0xCF2A);
  CHECK(Cx0::c20_context_base(m, 1, true) == 0xCDAA && Cx0::c20_context_base(m, 2, false) == 0xCCE5);
  CHECK(Cx0::c20_context_base(m, 3, true) == 0xCB5A && Cx0::c20_context_base(m, 3, false) == 0xCB4E);
  CHECK(Cx0::c20_context_base(b, 0, true) == 0xCF5E && Cx0::c20_context_base(b, 1, false) == 0xCE89);
  CHECK(Cx0::c20_context_base(b, 2, true) == 0xCE58 && Cx0::c20_context_base(b, 3, false) == 0xCCB6);
  CHECK(Cx0::c20_hdmi_rate_code(PllOutput::Hdmi, 594000) == 0 && Cx0::c20_hdmi_rate_code(PllOutput::HdmiFrl, 300000) == 1);
  CHECK(Cx0::c20_hdmi_rate_code(PllOutput::HdmiFrl, 1200000) == 1 && Cx0::c20_hdmi_rate_code(PllOutput::HdmiFrl, 800000) == 2);
  CHECK(Cx0::c20_hdmi_rate_code(PllOutput::HdmiFrl, 1000000) == 3);
  CHECK(Cx0::custom_width(PllOutput::Dp, 1350000) == 2 && Cx0::custom_width(PllOutput::Dp, 810000) == 0);
  CHECK(Cx0::custom_width(PllOutput::HdmiFrl, 600000) == 1 && Cx0::custom_width(PllOutput::Hdmi, 594000) == 0);
  // PHY kinds: Meteor Lake A/B C10, Type-C C20; Battlemage C20 everywhere (12.6.5).
  CHECK(port_phy_kind(m, kA) == PhyKind::C10 && port_phy_kind(m, kTc1) == PhyKind::C20);
  CHECK(port_phy_kind(b, kA) == PhyKind::C20);
  RegisterModel r("x", 0x200000);
  FakeDriverTime time;
  Bus bus(r, time, 14);
  Cx0 pm(r, time, m, bus), pb(r, time, b, bus), pp(r, time, ptl(), bus);
  CHECK(pm.disabled_state(kA, PllOutput::Dp) == Cx0::kP2pgDisabled && pm.disabled_state(kTc1, PllOutput::Dp) == Cx0::kP4pgDisabled);
  CHECK(pb.disabled_state(kA, PllOutput::Dp) == Cx0::kP2pgDisabled && pb.disabled_state(kTc1, PllOutput::Dp) == Cx0::kP4pgDisabled);
  CHECK(pp.disabled_state(kTc1, PllOutput::Edp) == Cx0::kP2pgDisabled && pp.disabled_state(kTc1, PllOutput::Dp) == Cx0::kP4pgDisabled);
  CHECK(pm.is_cx0(kA) && pm.is_cx0(kTc1) && !pm.is_cx0(kPortC));
  Cx0 pt(r, time, info_for(0x9A49, 12), bus);
  CHECK(!pt.is_cx0(kA));
}

// ---------------------------------------------------------------- C10

void test_c10_dp() {
  Machine m(14);
  Hooks hooks;
  Cx0 phy(m.r, m.time, mtl(), m.bus, &hooks);
  const Cx0PllState s = c10(PllOutput::Dp, 270000);
  CHECK(phy.enable_pll(config(kA, PllOutput::Dp, 270000, 2), s) == Cx0Status::Ok);
  CHECK((hooks.calls == std::vector<int>{1, 2, 3, 4}));
  const uint32_t clk = m.r.peek(0x640E0);
  CHECK((clk & (0xFu << 12)) == 8u << 12 && (clk & kUngate) && !(clk & kLane1Clock) && !(clk & 3u));
  CHECK((clk & (1u << 31)) && (clk & (1u << 30)) && (clk & (1u << 29)) && !(clk & (1u << 27)) && !(clk & (1u << 25)));
  CHECK(!(m.r.peek(0x64004) & kReversal));
  CHECK(m.r.peek(0x64030) == 270000);
  CHECK(m.first_write(0x64030, 270000) >= 0 && m.first_write(0x64030, 270000) < m.first_write(0x640E0, 1u << 31));
  CHECK(m.first_write(0x640E0, 1u << 29) < m.first_write(0x640E0, 1u << 31));
  // Reset state then P2 ready on both lanes; ready/active states programmed.
  CHECK((m.power == std::vector<std::pair<uint8_t, uint8_t>>{{0, 2}, {1, 2}, {0, 2}, {1, 2}}));
  CHECK((m.r.peek(0x64008) & 0xF0u) == 0x20u && (m.r.peek(0x6400C) & 0xFF0Fu) == 0);
  CHECK((m.r.peek(0x64008) & 0xF0000000u) == 0);   // pipe reset released, status clear
  // PLL bytes on lane 0, every fourth committed; SSC bytes zero without SSC.
  for (uint16_t i = 0; i < 20; ++i) {
    const uint8_t want = i >= 4 && i <= 8 ? 0 : s.c10.pll[i];
    CHECK(m.phy.reg(kA, 0, uint16_t(0xC00 + i)) == want);
  }
  for (const auto& t : m.phy.log) {
    if (t.address >= 0xC00 && t.address < 0xC14 && t.command != 3) CHECK(t.lane == 0 && t.command == ((t.address - 0xC00) % 4 == 0 ? 2u : 1u));
  }
  CHECK(m.phy.reg(kA, 0, 0xC20) == s.c10.cmn && m.phy.reg(kA, 0, 0xC30) == s.c10.tx);
  CHECK(m.phy.reg(kA, 1, 0xC00) == 0);   // the PLL is the master lane's
  // MSGBUS_ACCESS on both lanes; UPDATE_CFG | MASTER_LANE on lane 0.
  CHECK((m.phy.reg(kA, 0, 0xC70) & 0x7) == 0x7 && (m.phy.reg(kA, 1, 0xC70) & 0x5) == 0x5);
  // Two lanes: lane 1's transmitters disabled, lane 0's enabled.
  CHECK(m.phy.reg(kA, 1, 0x402) == 0x40 && m.phy.reg(kA, 1, 0x602) == 0x40);
  CHECK(m.phy.reg(kA, 0, 0x402) == 0 && m.phy.reg(kA, 0, 0x602) == 0);
  // Read-out returns what was written.
  Cx0PllReadout out;
  CHECK(phy.readout(kA, &out) == Cx0Status::Ok);
  CHECK(out.pll_enabled && !out.thunderbolt && !out.state.c20 && out.clock_select == 8 && out.valfreq == 270000);
  for (uint32_t i = 0; i < 20; ++i) CHECK(out.state.c10.pll[i] == (i >= 4 && i <= 8 ? 0 : s.c10.pll[i]));
  CHECK(out.state.c10.cmn == s.c10.cmn && out.state.c10.tx == s.c10.tx);
  CHECK(out.port_clock == c10_port_clock(s.c10) && out.port_clock == 270000);
  // Disable: P2-PG on both lanes, clocks dropped.
  m.power.clear();
  CHECK(phy.disable_pll(kA, PllOutput::Dp) == Cx0Status::Ok);
  CHECK((m.power == std::vector<std::pair<uint8_t, uint8_t>>{{0, 9}, {1, 9}}));
  CHECK((m.r.peek(0x640E0) & 0xF000FFFFu & ~0xFFu) == 0 && (m.r.peek(0x640E0) & 0xFF000000u) == 0);
  CHECK(m.r.peek(0x64030) == 0);
  CHECK(phy.readout(kA, &out) == Cx0Status::Ok && !out.pll_enabled);
}

void test_c10_ssc_reversal_hdmi() {
  Machine m(14);
  Cx0 phy(m.r, m.time, mtl(), m.bus);
  Cx0PortConfig c = config(kB, PllOutput::Dp, 540000, 4);
  c.reversal = true;
  c.ssc = true;
  const Cx0PllState s = c10(PllOutput::Dp, 540000);
  CHECK(phy.enable_pll(c, s) == Cx0Status::Ok);
  const uint32_t clk = m.r.peek(0x641E0);
  CHECK((clk & kLane1Clock) && (clk & 1u) && !(clk & 2u));   // SSC on PLL B
  CHECK((clk & (1u << 27)) && (clk & (1u << 26)) && !(clk & (1u << 31)));   // PLL request on lane 1
  CHECK((clk & (1u << 25)) && !(clk & (1u << 29)));                       // REFCLK on lane 1
  CHECK(m.r.peek(0x64104) & kReversal);
  for (uint16_t i = 4; i <= 8; ++i) CHECK(m.phy.reg(kB, 0, uint16_t(0xC00 + i)) == s.c10.pll[i]);
  for (const uint16_t a : {uint16_t(0x402), uint16_t(0x602)}) CHECK(m.phy.reg(kB, 0, a) == 0 && m.phy.reg(kB, 1, a) == 0);
  // HDMI on port A: Wa_13013502646 ends the enable with P0 then P2 on both lanes; TMDS keeps MAXPCLK.
  m.power.clear();
  CHECK(phy.enable_pll(config(kA, PllOutput::Hdmi, 148500, 4), c10(PllOutput::Hdmi, 148500)) == Cx0Status::Ok);
  CHECK(m.power.size() == 8);
  CHECK(m.power.size() == 8 && m.power[4] == std::make_pair(uint8_t(0), uint8_t(0)) && m.power[6] == std::make_pair(uint8_t(0), uint8_t(2)));
  CHECK((m.r.peek(0x640E0) & (0xFu << 12)) == 8u << 12 && !(m.r.peek(0x640E0) & 3u));
  CHECK(m.r.peek(0x64030) == 148500);
}

// ---------------------------------------------------------------- C20

void check_context(Machine& m, const DisplayInfo& info, uint8_t port, const pll_tables::C20State& s, bool context_a) {
  for (uint16_t i = 0; i < 3; ++i) CHECK(m.phy.sram(port, 0, uint16_t(Cx0::c20_context_base(info, 0, context_a) - i)) == s.tx[i]);
  for (uint16_t i = 0; i < 4; ++i) CHECK(m.phy.sram(port, 0, uint16_t(Cx0::c20_context_base(info, 1, context_a) - i)) == s.cmn[i]);
  const uint8_t kind = s.mpllb ? 3 : 2;
  for (uint16_t i = 0; i < (s.mpllb ? 11 : 10); ++i) CHECK(m.phy.sram(port, 0, uint16_t(Cx0::c20_context_base(info, kind, context_a) - i)) == s.pll[i]);
}

void test_c20_dp_alt() {
  Machine m(14);
  const DisplayInfo info = mtl();
  Cx0 phy(m.r, m.time, info, m.bus);
  Cx0PortConfig c = config(kTc1, PllOutput::Dp, 1000000, 2);
  c.dp_alt = true;
  c.pin_assignment_d = true;
  c.reversal = true;   // ignored in DP-alt mode
  c.ssc = true;
  const Cx0PllState s = c20(info, PllOutput::Dp, 1000000);
  CHECK(phy.enable_pll(c, s) == Cx0Status::Ok);
  check_context(m, info, kTc1, s.c20s, false);   // toggle was clear: context B
  CHECK(m.phy.reg(kTc1, 0, 0xD02) == 2);
  CHECK(m.phy.reg(kTc1, 0, 0xD00) == (0x40 | 8 << 1 | 1));
  CHECK(m.transactions(kTc1, 1) == 0);           // lane 1 carries USB
  const uint32_t clk = m.r.peek(0x16F260);
  CHECK((clk & 2u) && !(clk & 1u) && !(clk & kLane1Clock) && (clk & (1u << 31)));
  CHECK(!(m.r.peek(0x16F200) & kReversal));
  CHECK(m.r.peek(0x64330) == 312500);
  for (const uint64_t w : m.r.writes_to(0x16F204)) CHECK(!(w & (1u << 30)));   // lane 1's pipe reset never touched
  CHECK(m.phy.reg(kTc1, 0, 0x402) == 0 && m.phy.reg(kTc1, 0, 0x602) == 0);
  // The context in use is read back.
  Cx0PllReadout out;
  CHECK(phy.readout(kTc1, &out) == Cx0Status::Ok);
  CHECK(out.pll_enabled && out.state.c20 && out.port_clock == c20_port_clock(s.c20s) && out.port_clock == 1000000);
  for (uint32_t i = 0; i < 3; ++i) CHECK(out.state.c20s.tx[i] == s.c20s.tx[i]);
  for (uint32_t i = 0; i < (s.c20s.mpllb ? 11u : 10u); ++i) CHECK(out.state.c20s.pll[i] == s.c20s.pll[i]);
  // A second enable writes context A and clears the toggle.
  const Cx0PllState s2 = c20(info, PllOutput::Dp, 270000);
  c.port_clock = 270000;
  c.ssc = false;
  CHECK(phy.enable_pll(c, s2) == Cx0Status::Ok);
  check_context(m, info, kTc1, s2.c20s, true);
  CHECK(m.phy.reg(kTc1, 0, 0xD00) == (0x40 | 1 << 1));
  CHECK(m.phy.reg(kTc1, 0, 0xD02) == 0);
  CHECK(phy.readout(kTc1, &out) == Cx0Status::Ok && out.port_clock == 270000);
}

void test_c20_battlemage_frl() {
  Machine m(14);
  const DisplayInfo info = bmg();
  Cx0 phy(m.r, m.time, info, m.bus);
  for (uint16_t i = 0; i < 4; ++i) m.phy.sram(kTc1, 0, uint16_t(0x303D + i)) = 0xFFFF;
  Cx0PortConfig c = config(kTc1, PllOutput::HdmiFrl, 600000, 4);
  c.tc_legacy = true;
  const Cx0PllState s = c20(info, PllOutput::HdmiFrl, 600000);
  CHECK(phy.enable_pll(c, s) == Cx0Status::Ok);
  for (uint16_t i = 0; i < 4; ++i) CHECK(m.phy.sram(kTc1, 0, uint16_t(0x303D + i)) == 0);
  CHECK(m.time.total_delay_us() >= Cx0::kProtocolSwitchUs);
  check_context(m, info, kTc1, s.c20s, false);
  for (uint8_t lane = 0; lane < 2; ++lane) {
    CHECK(m.phy.reg(kTc1, lane, 0xD02) == 1 && m.phy.reg(kTc1, lane, 0xD01) == 1);
    CHECK(m.phy.reg(kTc1, lane, 0xD00) == (0x80 | 1));
  }
  CHECK((m.r.peek(0x16F260) & (0xFu << 12)) == 9u << 12);
  CHECK(m.r.peek(0x64330) == 333333);
  CHECK(m.power.size() == 4);   // no C10 HDMI workaround
  // Port A of Battlemage is C20 and powers down to P2-PG.
  m.power.clear();
  CHECK(phy.enable_pll(config(kA, PllOutput::Dp, 810000, 4), c20(info, PllOutput::Dp, 810000)) == Cx0Status::Ok);
  CHECK(phy.disable_pll(kA, PllOutput::Dp) == Cx0Status::Ok);
  CHECK(m.power.back() == std::make_pair(uint8_t(1), uint8_t(9)));
  // Not legacy: no calibration clear, no wait.
  Machine n(14);
  Cx0 p2(n.r, n.time, info, n.bus);
  CHECK(p2.enable_pll(config(kTc1, PllOutput::Hdmi, 594000, 4), c20(info, PllOutput::Hdmi, 594000)) == Cx0Status::Ok);
  CHECK(n.time.total_delay_us() < Cx0::kProtocolSwitchUs);
  CHECK(n.phy.reg(kTc1, 0, 0xD00) == 1 && n.phy.reg(kTc1, 1, 0xD01) == 0);
  CHECK(p2.disable_pll(kTc1, PllOutput::Hdmi) == Cx0Status::Ok);
  CHECK(n.power.back() == std::make_pair(uint8_t(1), uint8_t(0xC)));
}

// ---------------------------------------------------------------- Thunderbolt

void test_tbt() {
  Machine m(14);
  Cx0 phy(m.r, m.time, mtl(), m.bus);
  CHECK(phy.enable_tbt_clock(kTc1, 540000) == Cx0Status::Ok);
  uint32_t clk = m.r.peek(0x16F260);
  CHECK((clk & (0xFu << 12)) == 0xEu << 12 && (clk & kUngate) && (clk & (1u << 19)) && (clk & (1u << 18)));
  CHECK(m.r.peek(0x64330) == 540000);
  Cx0PllReadout out;
  CHECK(phy.readout(kTc1, &out) == Cx0Status::Ok && out.thunderbolt && out.port_clock == 540000 && m.phy.log.empty());
  CHECK(phy.disable_tbt_clock(kTc1) == Cx0Status::Ok);
  clk = m.r.peek(0x16F260);
  CHECK((clk & ((0xFu << 12) | kUngate | (3u << 18))) == 0 && m.r.peek(0x64330) == 0);
  CHECK(phy.enable_tbt_clock(kTc1, 1000000) == Cx0Status::BadConfig);
  CHECK(phy.enable_tbt_clock(kA, 270000) == Cx0Status::NoSuchPort);
  m.stuck_tbt = true;
  CHECK(phy.enable_tbt_clock(kTc1, 270000) == Cx0Status::TbtAckTimeout);
  CHECK((m.r.peek(0x16F260) & ((0xFu << 12) | kUngate | (1u << 19))) == 0);
  m.stuck_tbt = false;
  m.acks_stay = true;
  CHECK(phy.disable_tbt_clock(kTc1) == Cx0Status::AckClearTimeout);
  // Version 30: UHBR over Thunderbolt, with the 5-bit clock select.
  Machine v(30);
  Cx0 p30(v.r, v.time, ptl(), v.bus);
  CHECK(p30.enable_tbt_clock(kTc1, 2000000) == Cx0Status::Ok);
  CHECK((v.r.peek(0x16F260) & (0x1Fu << 12)) == 0x19u << 12 && v.r.peek(0x64330) == 625000);
  CHECK(p30.readout(kTc1, &out) == Cx0Status::Ok && out.thunderbolt && out.clock_select == 0x19 && out.port_clock == 2000000);
}

// ---------------------------------------------------------------- signal levels

BufTransView snps_view() {
  BufTransView v;
  v.kind = BufTransKind::Snps;
  v.count = 3;
  v.from_vbt = true;
  v.custom[0] = {{26, 0, 0, 0, 0}};
  v.custom[1] = {{33, 1, 6, 0, 0}};
  v.custom[2] = {{38, 2, 12, 0, 0}};
  return v;
}

void test_levels() {
  Machine m(14);
  Cx0 phy(m.r, m.time, mtl(), m.bus);
  IPhyLevels& levels = phy;
  const BufTransView view = snps_view();
  SignalLevelRequest q;
  q.port = kA;
  q.output = DdiOutput::Dp;
  q.port_clock = 540000;
  q.lanes = 4;
  q.level[0] = 1;
  q.level[1] = 2;
  q.level[2] = 0;
  q.level[3] = 2;
  CHECK(levels.set_levels(view, q));
  for (uint8_t lane = 0; lane < 2; ++lane) {
    CHECK(m.phy.reg(kA, lane, 0xC23) == 5u << 5 && m.phy.reg(kA, lane, 0xC31) == 5u << 5);
    CHECK(m.phy.reg(kA, lane, 0xD71) == 0x5);
    CHECK((m.phy.reg(kA, lane, 0xC70) & 0x5) == 0x5 && !(m.phy.reg(kA, lane, 0xC70) & 0x2));
  }
  // DDI lane ln -> PHY lane ln/2, TX ln%2, register 0xD80 + (lane ^ tx) * 0x10: pre-cursor, swing, post-cursor.
  CHECK(m.phy.reg(kA, 0, 0xD80) == 1 && m.phy.reg(kA, 0, 0xD81) == 33 && m.phy.reg(kA, 0, 0xD82) == 6);    // ln 0, level 1
  CHECK(m.phy.reg(kA, 0, 0xD90) == 2 && m.phy.reg(kA, 0, 0xD91) == 38 && m.phy.reg(kA, 0, 0xD92) == 12);   // ln 1, level 2
  CHECK(m.phy.reg(kA, 1, 0xD90) == 0 && m.phy.reg(kA, 1, 0xD91) == 26 && m.phy.reg(kA, 1, 0xD92) == 0);    // ln 2, level 0
  CHECK(m.phy.reg(kA, 1, 0xD80) == 2 && m.phy.reg(kA, 1, 0xD81) == 38 && m.phy.reg(kA, 1, 0xD82) == 12);   // ln 3, level 2
  for (const auto& t : m.phy.log) {
    if (t.address == 0xC23 && t.command != 3) CHECK(t.command == 1);   // vboost uncommitted
  }
  // eDP and HDMI vboost / termination; the other bits of the registers are kept.
  m.phy.reg(kA, 0, 0xC23) = 0x1F;
  q.output = DdiOutput::Edp;
  CHECK(levels.set_levels(view, q));
  CHECK(m.phy.reg(kA, 0, 0xC23) == (4u << 5 | 0x1F) && m.phy.reg(kA, 0, 0xC31) == 2u << 5);
  q.output = DdiOutput::Dp;
  q.port_clock = 270000;
  CHECK(levels.set_levels(view, q) && m.phy.reg(kA, 1, 0xC23) == 4u << 5 && m.phy.reg(kA, 1, 0xC31) == 2u << 5);
  q.output = DdiOutput::Hdmi;
  q.port_clock = 148500;
  CHECK(levels.set_levels(view, q) && m.phy.reg(kA, 1, 0xC23) == 5u << 5 && m.phy.reg(kA, 1, 0xC31) == 6u << 5);
  // C20 in DP-alt pin assignment D: lane 0 only, no C10 vendor access.
  phy.set_port_mode(kTc1, true, true);
  SignalLevelRequest t;
  t.port = kTc1;
  t.output = DdiOutput::Dp;
  t.port_clock = 810000;
  t.lanes = 2;
  t.level[0] = 2;
  t.level[1] = 1;
  CHECK(levels.set_levels(view, t));
  CHECK(m.phy.reg(kTc1, 0, 0xD81) == 38 && m.phy.reg(kTc1, 0, 0xD91) == 33 && m.phy.reg(kTc1, 0, 0xD71) == 0x5);
  CHECK(m.transactions(kTc1, 1) == 0 && m.phy.reg(kTc1, 0, 0xC70) == 0 && m.phy.reg(kTc1, 0, 0xC23) == 0);
  // Thunderbolt: nothing written. Wrong table, bad level, bad lane count, wrong port: refused.
  const size_t before = m.phy.log.size();
  t.thunderbolt = true;
  CHECK(levels.set_levels(view, t) && m.phy.log.size() == before);
  t.thunderbolt = false;
  BufTransView combo = view;
  combo.kind = BufTransKind::Combo;
  CHECK(phy.apply_levels(combo, t) == Cx0Status::BadConfig);
  t.level[1] = 3;
  CHECK(phy.apply_levels(view, t) == Cx0Status::BadConfig);
  t.level[1] = 0;
  t.lanes = 5;
  CHECK(phy.apply_levels(view, t) == Cx0Status::BadConfig);
  t.port = kPortC;
  t.lanes = 1;
  CHECK(!levels.set_levels(view, t) && m.phy.log.size() == before);
  // A failing bus transaction is reported.
  m.phy.failure = FakeIntelDisplaySklCx0Phy::Failure::Error;
  m.phy.fail_count = Bus::kTries;   // every try of the first transaction
  CHECK(phy.apply_levels(view, q) == Cx0Status::MsgBus && phy.last_bus_status(kA) == MsgBusStatus::ErrorResponse);
}

// ---------------------------------------------------------------- LFPS and the version 30 workaround

void test_lfps() {
  Machine m(20);
  Cx0 phy(m.r, m.time, lnl(), m.bus);
  Cx0PortConfig c = config(kTc1, PllOutput::Edp, 810000, 4);
  CHECK(phy.set_lfps(c, true) == Cx0Status::Ok);
  for (uint8_t lane = 0; lane < 2; ++lane) CHECK(m.phy.reg(kTc1, lane, 0x800) == 2 && m.phy.reg(kTc1, lane, 0xA00) == 2);
  CHECK(m.phy.reg(kTc1, 0, 0xC70) == 0);
  CHECK(phy.set_lfps(c, false) == Cx0Status::Ok && m.phy.reg(kTc1, 1, 0xA00) == 0);
  c.port = kA;
  CHECK(phy.set_lfps(c, true) == Cx0Status::Ok);
  CHECK(m.phy.reg(kA, 0, 0x800) == 2 && (m.phy.reg(kA, 0, 0xC70) & 0x5) == 0x5);
  Machine o(14);
  Cx0 old(o.r, o.time, mtl(), o.bus);
  CHECK(old.set_lfps(c, true) == Cx0Status::BadConfig && o.phy.log.empty());
}

void test_power_save_workaround() {
  Machine m(30);
  const DisplayInfo info = ptl();
  Cx0 phy(m.r, m.time, info, m.bus);
  m.r.poke(Cx0::clock_ctl(30, kB), 1u << 31 | 1u << 30);   // port B's PLL is in use
  uint16_t cycled = 0xFFFF;
  CHECK(phy.power_save_workaround(&cycled) == Cx0Status::Ok);
  CHECK(cycled == (1u << kA));
  CHECK((m.r.peek(Cx0::clock_ctl(30, kA)) & 0xFF000000u) == 0 && m.r.peek(Cx0::clk_valfreq(kA)) == 0);
  CHECK(m.power.back() == std::make_pair(uint8_t(1), uint8_t(9)));
  Cx0PllState edp = c10(PllOutput::Edp, 162000);
  for (uint16_t i = 0; i < 4; ++i) CHECK(m.phy.reg(kA, 0, uint16_t(0xC00 + i)) == edp.c10.pll[i]);
  CHECK(m.transactions(kB, 0) == 0);
  Machine o(14);
  Cx0 old(o.r, o.time, mtl(), o.bus);
  CHECK(old.power_save_workaround(&cycled) == Cx0Status::Ok && cycled == 0 && o.r.write_count() == 0);
}

// ---------------------------------------------------------------- failures

void check_dropped(Machine& m, uint32_t clk, uint32_t valfreq) {
  CHECK((m.r.peek(clk) & (0xF0000000u | (0xFu << 12) | kUngate)) == 0);
  CHECK(m.r.peek(valfreq) == 0);
}

void test_failures() {
  const DisplayInfo info = mtl();
  const Cx0PllState s = c10(PllOutput::Dp, 270000);
  const Cx0PortConfig a = config(kA, PllOutput::Dp, 270000, 4);
  {
    Machine m(14);
    m.r.poke(0x64004, 0);
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(a, s) == Cx0Status::SocPhyNotReady);
    check_dropped(m, 0x640E0, 0x64030);
  }
  {
    Machine m(14);
    m.reset = Reset::NeverSets;
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(a, s) == Cx0Status::ResetAssertTimeout);
  }
  {
    Machine m(14);
    m.reset = Reset::NeverClears;
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(a, s) == Cx0Status::ResetReleaseTimeout);
    CHECK(m.time.now_us() >= Cx0::kResetReleaseUs);
  }
  {
    Machine m(14);
    m.stuck_refclk = true;
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(a, s) == Cx0Status::RefclkTimeout);
  }
  {
    Machine m(14);
    m.stuck_update = true;
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(a, s) == Cx0Status::PowerDownTimeout);
    CHECK(phy.change_power(kA, kCx0Lane1, 2) == Cx0Status::PowerDownTimeout);
    CHECK(phy.change_power(kPortC, kCx0Lane1, 2) == Cx0Status::NoSuchPort);
  }
  {
    Machine m(14);
    m.stuck_pll = true;
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(a, s) == Cx0Status::PllAckTimeout);
    check_dropped(m, 0x640E0, 0x64030);
  }
  {  // A bus error while the PLL bytes go out.
    Machine m(14);
    Cx0 phy(m.r, m.time, info, m.bus);
    m.phy.failure = FakeIntelDisplaySklCx0Phy::Failure::NoResponse;
    m.phy.fail_count = 3;   // every try of one transaction
    CHECK(phy.enable_pll(a, s) == Cx0Status::MsgBus);
    CHECK(phy.last_bus_status(kA) != MsgBusStatus::Ok);
    check_dropped(m, 0x640E0, 0x64030);
  }
  {  // A transaction left pending on a lane is cleared with a bus reset before the power-down change.
    Machine m(14);
    Cx0 phy(m.r, m.time, info, m.bus);
    m.r.poke(Bus::control_offset(14, kA, 1), Bus::kPending);
    CHECK(phy.change_power(kA, kCx0BothLanes, 2) == Cx0Status::Ok);
    CHECK(m.phy.resets == 1);
    m.phy.stuck_reset = true;
    m.r.poke(Bus::control_offset(14, kA, 0), Bus::kPending);
    CHECK(phy.change_power(kA, kCx0BothLanes, 2) == Cx0Status::MsgBus);
    CHECK(phy.last_bus_status(kA) == MsgBusStatus::ResetTimeout);
  }
  {  // Configurations the PHY cannot drive: nothing written.
    Machine m(14);
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(config(kTc1, PllOutput::Dp, 270000, 4), s) == Cx0Status::BadConfig);    // C10 state, C20 port
    CHECK(phy.enable_pll(config(kA, PllOutput::Dp, 270000, 4), c20(info, PllOutput::Dp, 270000)) == Cx0Status::BadConfig);
    CHECK(phy.enable_pll(config(kA, PllOutput::HdmiFrl, 600000, 4), s) == Cx0Status::BadConfig);
    CHECK(phy.enable_pll(config(kA, PllOutput::Dp, 270000, 0), s) == Cx0Status::BadConfig);
    CHECK(phy.enable_pll(config(kA, PllOutput::Dsi, 270000, 4), s) == Cx0Status::BadConfig);
    Cx0PortConfig alt = a;
    alt.dp_alt = true;
    CHECK(phy.enable_pll(alt, s) == Cx0Status::BadConfig);
    Cx0PllState bad = c20(info, PllOutput::Dp, 270000);
    CHECK(phy.enable_pll(config(kTc1, PllOutput::Dp, 300000, 4), bad) == Cx0Status::BadConfig);   // no serdes rate code
    bad.c20s.mpllb = !bad.c20s.mpllb;
    CHECK(phy.enable_pll(config(kTc1, PllOutput::Dp, 270000, 4), bad) == Cx0Status::BadConfig);
    CHECK(phy.enable_pll(config(kPortC, PllOutput::Dp, 270000, 4), s) == Cx0Status::NoSuchPort);
    CHECK(phy.disable_pll(kPortC, PllOutput::Dp) == Cx0Status::NoSuchPort);
    Cx0PllReadout out;
    CHECK(phy.readout(kPortC, &out) == Cx0Status::NoSuchPort);
    CHECK(phy.program_lanes(config(kA, PllOutput::Dp, 270000, 5)) == Cx0Status::BadConfig);
    CHECK(m.r.write_count() == 0 && m.phy.log.empty());
  }
  {  // Hooks: a refused transaction writes nothing; a refused voltage switch drops the clocks again.
    Machine m(14);
    Hooks hooks;
    hooks.refuse_begin = true;
    Cx0 phy(m.r, m.time, info, m.bus, &hooks);
    const uint64_t timer_writes = m.r.write_count();
    CHECK(phy.enable_pll(a, s) == Cx0Status::HookFailed);
    CHECK(phy.disable_pll(kA, PllOutput::Dp) == Cx0Status::HookFailed);
    CHECK(m.first_write(0x640E0, 0) < 0 && m.r.write_count() >= timer_writes && m.phy.log.empty());
    hooks.refuse_begin = false;
    hooks.refuse_change = true;
    hooks.calls.clear();
    CHECK(phy.enable_pll(a, s) == Cx0Status::HookFailed);
    CHECK((hooks.calls == std::vector<int>{1, 2, 4}));
    check_dropped(m, 0x640E0, 0x64030);
  }
  {  // Acknowledges that stay set on disable: reported, the clock select and ungate still cleared.
    Machine m(14);
    Cx0 phy(m.r, m.time, info, m.bus);
    CHECK(phy.enable_pll(a, s) == Cx0Status::Ok);
    m.acks_stay = true;
    CHECK(phy.disable_pll(kA, PllOutput::Dp) == Cx0Status::AckClearTimeout);
    CHECK((m.r.peek(0x640E0) & ((0xFu << 12) | kUngate)) == 0 && m.r.peek(0x64030) == 0);
    // Power-down refused on disable: the clocks are still dropped and the first failure reported.
    m.acks_stay = false;
    m.stuck_update = true;
    CHECK(phy.disable_pll(kA, PllOutput::Dp) == Cx0Status::PowerDownTimeout);
    CHECK((m.r.peek(0x640E0) & ((0xFu << 12) | kUngate | 0xF0000000u)) == 0);
  }
  {  // A C20 read of the context toggle that fails.
    Machine m(14);
    Cx0 phy(m.r, m.time, info, m.bus);
    m.phy.failure = FakeIntelDisplaySklCx0Phy::Failure::WrongResponse;
    m.phy.fail_count = 100;
    CHECK(phy.enable_pll(config(kTc1, PllOutput::Dp, 270000, 4), c20(info, PllOutput::Dp, 270000)) == Cx0Status::MsgBus);
    CHECK(phy.last_bus_status(kTc1) == MsgBusStatus::UnexpectedResponse);
  }
}

}  // namespace

int main() {
  test_tables();
  test_c10_dp();
  test_c10_ssc_reversal_hdmi();
  test_c20_dp_alt();
  test_c20_battlemage_frl();
  test_tbt();
  test_levels();
  test_lfps();
  test_power_save_workaround();
  test_failures();
  if (g_failed) {
    printf("IntelDisplaySklCx0PhyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklCx0PhyTest: all passed\n");
  return 0;
}
