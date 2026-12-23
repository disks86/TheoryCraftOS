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

// The version 35 LT PHY (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.6.6) against FakeIntelDisplaySklCx0Phy and a lane-register
// model written from the document: current status follows the pipe reset, power-down updates complete and record the new state,
// the PCLK acknowledge follows its request, and the PHY pulse status (write one to clear) sets again after each clear. The PLL
// enable with and without reprogramming, the P2P rate update and transmitter enables, the DP-alt and reversal lane rules, the
// disable, read-out, signal levels and every failure.
#include <stdint.h>
#include <stdio.h>
#include <utility>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklLtPhy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklCx0Phy;
using drivertest::RegisterModel;
using Lt = IntelDisplaySklLtPhy;
using Cx0 = IntelDisplaySklCx0Phy;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint8_t kA = kPortA, kTc1 = kPortTc1;
// Version 35 offsets: port A uses index 7 of the Type-C formula.
constexpr uint32_t kCtl1A = 0x16FA00, kCtl2A = 0x16FA04, kClkA = 0x16FA60, kCtl5A = 0x16FA34, kValA = 0x64030;
constexpr uint32_t kCtl2Tc1 = 0x16F204;

DisplayInfo nvl() {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(0xD750), 35, 0, Stepping{}, &info);
  CHECK(ok);
  info.reference_khz = 38400;
  return info;
}

struct Machine {
  RegisterModel r{"lt", 0x200000};
  FakeDriverTime time;
  FakeIntelDisplaySklCx0Phy phy{r, 35};
  IntelDisplaySklMsgBus bus{r, time, 35};
  bool stuck_pulse = false, stuck_ack = false, stuck_update = false, stuck_status = false;
  std::vector<std::pair<uint8_t, uint8_t>> power;
  uint32_t armed[8] = {};

  Machine() {
    static constexpr uint8_t kPorts[] = {0, 1, 3, 4, 5, 6};
    for (const uint8_t port : kPorts) {
      const uint32_t ctl2 = Cx0::buf_ctl2(35, port), clk = Cx0::clock_ctl(35, port);
      uint32_t* arm = &armed[port];
      r.poke(Lt::buf_ctl5(port), 1u << 11 | 0x3);   // MacCLK in reset, another rate
      r.define(ctl2)
          .write_one_to_clear(3u << 26)
          .on_write([this, ctl2, arm](uint64_t raw) {
            const uint32_t v = uint32_t(raw);
            uint32_t cur = uint32_t(r.peek(ctl2));
            if (!stuck_status) cur = (cur & ~(3u << 28)) | ((cur >> 31) & 1u) << 29 | ((cur >> 30) & 1u) << 28;
            if (v & (1u << 25)) power.push_back({0, uint8_t((v >> 20) & 0xF)});
            if (v & (1u << 24)) power.push_back({1, uint8_t((v >> 16) & 0xF)});
            if (!stuck_update) cur &= ~(3u << 24);
            *arm |= v & (3u << 26);   // a cleared pulse comes back once the PHY has done its part
            r.poke(ctl2, cur);
          })
          .on_read([this, arm](uint64_t v) {
            if (*arm != 0 && !stuck_pulse) {
              v |= *arm;
              *arm = 0;
            }
            return v;
          });
      r.define(clk).on_write([this, clk](uint64_t raw) {
        uint32_t v = uint32_t(raw) & ~(1u << 30 | 1u << 26);
        if (!stuck_ack && (v & (1u << 31))) v |= 1u << 30;
        r.poke(clk, v);
      });
    }
  }
  uint32_t transactions(uint8_t port, uint8_t lane) const {
    uint32_t n = 0;
    for (const auto& t : phy.log) n += t.port == port && t.lane == lane;
    return n;
  }
  bool p2p(uint8_t port, uint8_t lane, uint16_t address, uint8_t data) const {
    for (const auto& t : phy.log)
      if (t.p2p && t.port == port && t.lane == lane && t.address == address && t.data == data) return true;
    return false;
  }
};

struct Hooks final : ICx0PhyHooks {
  std::vector<int> calls;
  bool refuse_change = false;
  bool transaction_begin(uint8_t) override {
    calls.push_back(1);
    return true;
  }
  void transaction_end(uint8_t) override { calls.push_back(4); }
  bool clock_change(uint8_t, uint32_t, bool before) override {
    calls.push_back(before ? 2 : 3);
    return !refuse_change;
  }
};

pll_tables::LtState state(PllOutput output, uint32_t clock) {
  pll_tables::LtState s{};
  const bool ok = lt_state(output, clock, &s);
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

void test_tables() {
  for (const uint8_t port : {uint8_t(0), uint8_t(1), uint8_t(3), uint8_t(4), uint8_t(5)}) CHECK(Lt::buf_ctl5(port) == phy::Xe3plpdPortBufCtl5(port));
  CHECK(Lt::buf_ctl5(2) == Cx0::kNone);
  CHECK(Lt::tx_enable_mask(1, false, false, false) == 0x1 && Lt::tx_enable_mask(1, true, false, false) == 0x8);
  CHECK(Lt::tx_enable_mask(1, false, true, true) == 0x1 && Lt::tx_enable_mask(1, false, true, false) == 0x2);
  CHECK(Lt::tx_enable_mask(2, true, false, false) == 0xC && Lt::tx_enable_mask(2, false, true, false) == 0x3);
  CHECK(Lt::tx_enable_mask(3, true, false, false) == 0xE && Lt::tx_enable_mask(3, false, false, false) == 0x7);
  CHECK(Lt::tx_enable_mask(4, true, true, false) == 0xF);
  const DisplayInfo info = nvl();
  CHECK(port_phy_kind(info, kA) == PhyKind::Lt);
  RegisterModel r("x", 0x200000);
  FakeDriverTime time;
  IntelDisplaySklMsgBus bus(r, time, 35);
  Lt lt(r, time, info, bus);
  CHECK(lt.is_lt(kA) && lt.is_lt(kTc1) && !lt.is_lt(kPortC));
  DisplayInfo ptl;
  const bool ok = base_capabilities(identify_pci(0xB080), 30, 0, Stepping{}, &ptl);
  CHECK(ok);
  Lt old(r, time, ptl, bus);
  CHECK(!old.is_lt(kA) && old.enable_pll(config(kA, PllOutput::Dp, 270000, 4), state(PllOutput::Dp, 270000)) == Cx0Status::NoSuchPort);
  CHECK(r.write_count() == 0);
}

void test_dp_enable() {
  Machine m;
  Hooks hooks;
  Lt lt(m.r, m.time, nvl(), m.bus, &hooks);
  const pll_tables::LtState s = state(PllOutput::Dp, 270000);
  CHECK(lt.enable_pll(config(kA, PllOutput::Dp, 270000, 4), s) == Cx0Status::Ok);
  CHECK((hooks.calls == std::vector<int>{1, 2, 3, 4}));
  CHECK((m.r.peek(kCtl5A) & 0x1F) == 0x1F && !(m.r.peek(kCtl5A) & (1u << 11)));
  CHECK((m.r.peek(kCtl1A) & (0xFu << 12)) == 3u << 12 && !(m.r.peek(kCtl1A) & (1u << 16)));
  CHECK((m.power == std::vector<std::pair<uint8_t, uint8_t>>{{0, 2}, {1, 2}, {0, 2}, {1, 2}, {0, 0}, {1, 0}}));
  CHECK((m.r.peek(kCtl2A) & 0xF0000000u) == 0);
  // The PLL: config bytes, the thirteen groups on lane 0.
  CHECK(m.phy.reg(kA, 0, 0xC02) == s.config[0] && m.phy.reg(kA, 1, 0xC02) == s.config[0]);
  CHECK(m.phy.reg(kA, 0, 0xC03) == s.config[1] && m.phy.reg(kA, 1, 0xC03) == 0);
  CHECK(m.phy.reg(kA, 0, 0xCC3) == s.config[2] && m.phy.reg(kA, 1, 0xCC3) == s.config[2]);
  for (uint16_t i = 0; i < 13; ++i) {
    const uint16_t at = uint16_t(0xC04 + 6 * i);
    CHECK(m.phy.reg(kA, 0, at) == uint8_t(s.group[i].address >> 8) && m.phy.reg(kA, 0, uint16_t(at + 1)) == uint8_t(s.group[i].address));
    for (uint16_t d = 0; d < 4; ++d) CHECK(m.phy.reg(kA, 0, uint16_t(at + 5 - d)) == s.group[i].data[d]);
  }
  // Rate update by P2P on both lanes, then cleared by a normal write; transmitters by P2P.
  CHECK(m.p2p(kA, 0, 0xCC4, 1) && m.p2p(kA, 1, 0xCC4, 1));
  CHECK(m.phy.reg(kA, 0, 0xCC4) == 0 && m.phy.reg(kA, 1, 0xCC4) == 0);
  for (uint8_t lane = 0; lane < 2; ++lane) CHECK(m.p2p(kA, lane, 0x40A, 1) && m.p2p(kA, lane, 0x60A, 1));
  const uint32_t clk = m.r.peek(kClkA);
  CHECK((clk & (1u << 31)) && (clk & (1u << 30)) && (clk & (1u << 10)) && (clk & (0x1Fu << 12)) == 8u << 12 && !(clk & 3u));
  CHECK(m.r.peek(kValA) == 270000);
  CHECK(lt.pll_kept() == 0);
  // Read-out.
  Lt::Readout out;
  CHECK(lt.readout(kA, &out) == Cx0Status::Ok && out.pll_enabled && out.port_clock == 270000 && out.valfreq == 270000);
  for (uint32_t i = 0; i < 3; ++i) CHECK(out.state.config[i] == s.config[i]);
  for (uint32_t i = 0; i < 13; ++i) {
    CHECK(out.state.group[i].address == s.group[i].address);
    for (uint32_t d = 0; d < 4; ++d) CHECK(out.state.group[i].data[d] == s.group[i].data[d]);
  }
  // Disable.
  CHECK(lt.disable_pll(kA) == Cx0Status::Ok);
  CHECK((m.r.peek(kCtl2A) & (3u << 30)) == 3u << 30 && (m.r.peek(kCtl5A) & (1u << 11)));
  CHECK((m.r.peek(kClkA) & ((1u << 31) | (0x1Fu << 12) | (1u << 10))) == 0 && m.r.peek(kValA) == 0);
  CHECK(lt.readout(kA, &out) == Cx0Status::Ok && !out.pll_enabled);
}

void test_default_rate_kept() {
  Machine m;
  Lt lt(m.r, m.time, nvl(), m.bus);
  m.phy.reg(kA, 0, 0xC02) = 3;   // DP at rate code 0: the PHY's default
  CHECK(lt.enable_pll(config(kA, PllOutput::Dp, 162000, 4), state(PllOutput::Dp, 162000)) == Cx0Status::Ok);
  CHECK(lt.pll_kept() == 1 && m.r.peek(kValA) == 162000);
  for (const auto& t : m.phy.log) CHECK(t.address != 0xC04 && t.address != 0xCC4);
  // Another rate reprograms.
  CHECK(lt.enable_pll(config(kA, PllOutput::Dp, 540000, 4), state(PllOutput::Dp, 540000)) == Cx0Status::Ok);
  CHECK(lt.pll_kept() == 1 && m.p2p(kA, 0, 0xCC4, 1));
}

void test_lane_rules() {
  {  // DP-alt pin assignment D, one lane: lane 0 only, TX0.
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    Cx0PortConfig c = config(kTc1, PllOutput::Dp, 810000, 1);
    c.dp_alt = c.pin_assignment_d = true;
    c.reversal = true;   // ignored in DP-alt mode
    CHECK(lt.enable_pll(c, state(PllOutput::Dp, 810000)) == Cx0Status::Ok);
    CHECK(m.transactions(kTc1, 1) == 0);
    CHECK(m.p2p(kTc1, 0, 0x40A, 1) && m.p2p(kTc1, 0, 0x60A, 0));
    for (const uint64_t w : m.r.writes_to(kCtl2Tc1)) CHECK(!(w & (1u << 30 | 1u << 24)));
    CHECK(!(m.r.peek(0x16F200) & (1u << 16)));
    CHECK(m.r.peek(0x64330) == 810000);
  }
  {  // DP-alt, other pin assignment, one lane: TX1.
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    Cx0PortConfig c = config(kTc1, PllOutput::Dp, 270000, 1);
    c.dp_alt = true;
    CHECK(lt.enable_pll(c, state(PllOutput::Dp, 270000)) == Cx0Status::Ok);
    CHECK(m.p2p(kTc1, 0, 0x40A, 0) && m.p2p(kTc1, 0, 0x60A, 1) && m.p2p(kTc1, 1, 0x40A, 0) && m.p2p(kTc1, 1, 0x60A, 0));
  }
  {  // Reversed, two lanes, with SSC: lane 1's transmitters, PLL A spread.
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    Cx0PortConfig c = config(kA, PllOutput::Edp, 540000, 2);
    c.reversal = true;
    c.ssc = true;
    CHECK(lt.enable_pll(c, state(PllOutput::Edp, 540000)) == Cx0Status::Ok);
    CHECK(m.p2p(kA, 1, 0x40A, 1) && m.p2p(kA, 1, 0x60A, 1) && m.p2p(kA, 0, 0x40A, 0) && m.p2p(kA, 0, 0x60A, 0));
    CHECK((m.r.peek(kCtl1A) & (1u << 16)) && (m.r.peek(kClkA) & 3u) == 2u && !(m.r.peek(kClkA) & (1u << 8)));
  }
  {  // HDMI: mode 4 state; the output must match the state's mode.
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    const pll_tables::LtState h = state(PllOutput::Hdmi, 148500);
    CHECK(lt.enable_pll(config(kA, PllOutput::Hdmi, 148500, 4), h) == Cx0Status::Ok);
    CHECK(m.r.peek(kValA) == 148500 && (m.r.peek(kClkA) & (0x1Fu << 12)) == 8u << 12);
    CHECK(lt.enable_pll(config(kA, PllOutput::Dp, 148500, 4), h) == Cx0Status::BadConfig);
    CHECK(lt.enable_pll(config(kA, PllOutput::Dp, 270000, 0), state(PllOutput::Dp, 270000)) == Cx0Status::BadConfig);
    Cx0PortConfig alt = config(kA, PllOutput::Dp, 270000, 4);
    alt.dp_alt = true;
    CHECK(lt.enable_pll(alt, state(PllOutput::Dp, 270000)) == Cx0Status::BadConfig);
    CHECK(lt.program_lanes(config(kA, PllOutput::Dp, 270000, 5)) == Cx0Status::BadConfig);
  }
}

void test_levels() {
  Machine m;
  Lt lt(m.r, m.time, nvl(), m.bus);
  IPhyLevels& levels = lt;
  BufTransView v;
  v.kind = BufTransKind::Lt;
  v.count = 2;
  v.from_vbt = true;
  v.custom[0] = {{1, 0, 0, 21, 0}};
  v.custom[1] = {{1, 2, 3, 28, 7}};
  m.phy.reg(kA, 0, 0x408) = 0x05;   // bits outside swing are kept
  SignalLevelRequest q;
  q.port = kA;
  q.output = DdiOutput::Dp;
  q.port_clock = 810000;
  q.lanes = 4;
  q.level[0] = 1;
  q.level[1] = 0;
  q.level[2] = 0;
  q.level[3] = 1;
  CHECK(levels.set_levels(v, q));
  CHECK(m.phy.reg(kA, 0, 0x408) == (0x2u << 4 | 0x8 | 0x5) && m.phy.reg(kA, 0, 0x402) == 3 && m.phy.reg(kA, 0, 0x403) == 28 && m.phy.reg(kA, 0, 0x404) == 7);
  CHECK(m.phy.reg(kA, 0, 0x608) == 0x8 && m.phy.reg(kA, 0, 0x603) == 21);
  CHECK(m.phy.reg(kA, 1, 0x408) == 0x8 && m.phy.reg(kA, 1, 0x403) == 21);
  CHECK(m.phy.reg(kA, 1, 0x608) == (0x2u << 4 | 0x8) && m.phy.reg(kA, 1, 0x604) == 7);
  const size_t before = m.phy.log.size();
  q.thunderbolt = true;
  CHECK(levels.set_levels(v, q) && m.phy.log.size() == before);
  q.thunderbolt = false;
  BufTransView snps = v;
  snps.kind = BufTransKind::Snps;
  CHECK(lt.apply_levels(snps, q) == Cx0Status::BadConfig);
  q.level[2] = 2;
  CHECK(!levels.set_levels(v, q) && m.phy.log.size() == before);
  // Pin assignment D: lane 1 untouched.
  lt.set_port_mode(kTc1, true, true);
  SignalLevelRequest t = q;
  t.port = kTc1;
  t.level[2] = 0;
  CHECK(levels.set_levels(v, t) && m.transactions(kTc1, 1) == 0 && m.phy.reg(kTc1, 0, 0x403) == 28);
}

void test_failures() {
  const pll_tables::LtState s = state(PllOutput::Dp, 270000);
  const Cx0PortConfig a = config(kA, PllOutput::Dp, 270000, 4);
  auto dropped = [](Machine& m) {
    CHECK((m.r.peek(kClkA) & ((1u << 31) | (0x1Fu << 12) | (1u << 10))) == 0 && m.r.peek(kValA) == 0 && (m.r.peek(kCtl5A) & (1u << 11)));
  };
  {
    Machine m;
    m.stuck_pulse = true;
    Lt lt(m.r, m.time, nvl(), m.bus);
    CHECK(lt.enable_pll(a, s) == Cx0Status::RateChangeTimeout);
    dropped(m);
  }
  {
    Machine m;
    m.stuck_ack = true;
    Lt lt(m.r, m.time, nvl(), m.bus);
    CHECK(lt.enable_pll(a, s) == Cx0Status::PllAckTimeout);
    dropped(m);
  }
  {
    Machine m;
    m.stuck_update = true;
    Lt lt(m.r, m.time, nvl(), m.bus);
    CHECK(lt.enable_pll(a, s) == Cx0Status::PowerDownTimeout);
    dropped(m);
  }
  {
    Machine m;
    m.stuck_status = true;
    m.r.poke(kCtl2A, 3u << 28);
    Lt lt(m.r, m.time, nvl(), m.bus);
    CHECK(lt.enable_pll(a, s) == Cx0Status::ResetReleaseTimeout);
  }
  {  // A message bus that stops answering: the first transaction (the VDR_0 read) fails every try.
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    m.phy.failure = FakeIntelDisplaySklCx0Phy::Failure::Error;
    m.phy.fail_count = 1000;
    CHECK(lt.enable_pll(a, s) == Cx0Status::MsgBus);
    CHECK(lt.last_bus_status(kA) == MsgBusStatus::ErrorResponse);
    dropped(m);
  }
  {  // The P2P rate update fails every try: 1 read, 5 configuration writes (two on both lanes) and 78 group writes go through.
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    m.phy.failure = FakeIntelDisplaySklCx0Phy::Failure::Error;
    m.phy.fail_skip = 1 + 5 + 13 * 6;
    m.phy.fail_count = 1000;
    CHECK(lt.enable_pll(a, s) == Cx0Status::MsgBus);
    bool p2p_tried = false, tx_written = false;
    for (const auto& t : m.phy.log) {
      p2p_tried |= t.p2p && t.address == 0xCC4;
      tx_written |= t.address == 0x40A;
    }
    CHECK(p2p_tried && !tx_written);
    CHECK(m.phy.reg(kA, 0, 0xC04 + 6 * 12 + 2) == s.group[12].data[3]);   // the groups went out
    dropped(m);
  }
  {  // A refused voltage switch.
    Machine m;
    Hooks hooks;
    hooks.refuse_change = true;
    Lt lt(m.r, m.time, nvl(), m.bus, &hooks);
    CHECK(lt.enable_pll(a, s) == Cx0Status::HookFailed);
    CHECK((hooks.calls == std::vector<int>{1, 2, 4}));
    dropped(m);
    hooks.calls.clear();
    CHECK(lt.disable_pll(kA) == Cx0Status::HookFailed);
    CHECK((hooks.calls == std::vector<int>{1, 2, 3, 4}));
    dropped(m);
  }
  {  // Disable with the lane reset unacknowledged and the MacCLK acknowledge stuck: every step still runs.
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    CHECK(lt.enable_pll(a, s) == Cx0Status::Ok);
    m.stuck_status = true;
    m.r.poke(kCtl2A, 0);
    CHECK(lt.disable_pll(kA) == Cx0Status::ResetAssertTimeout);
    dropped(m);
    m.stuck_status = false;
    CHECK(lt.enable_pll(a, s) == Cx0Status::Ok);
    m.r.poke_bits(kClkA, 1u << 30);
    m.stuck_ack = true;
    m.r.define(kClkA).on_write([&m](uint64_t raw) { m.r.poke(kClkA, uint32_t(raw) | 1u << 30); });
    CHECK(lt.disable_pll(kA) == Cx0Status::AckClearTimeout);
    CHECK((m.r.peek(kCtl5A) & (1u << 11)) && m.r.peek(kValA) == 0);
  }
  {
    Machine m;
    Lt lt(m.r, m.time, nvl(), m.bus);
    CHECK(lt.disable_pll(kPortC) == Cx0Status::NoSuchPort);
    Lt::Readout out;
    CHECK(lt.readout(kPortC, &out) == Cx0Status::NoSuchPort);
    CHECK(m.r.write_count() == 0);
  }
}

}  // namespace

int main() {
  test_tables();
  test_dp_enable();
  test_default_rate_kept();
  test_lane_rules();
  test_levels();
  test_failures();
  if (g_failed) {
    printf("IntelDisplaySklLtPhyTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklLtPhyTest: all passed\n");
  return 0;
}
