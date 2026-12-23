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

// DDI ports (12.5.1, 12.5.2) on a register model: DDI_BUF_CTL and TRANS_DDI_FUNC_CTL values per version, DP_TP_CTL placement, MSA
// MISC, Type-C DP mode, voltage levels; the register steps (prepare link retrain on 9, 12 and 14+, patterns, idle wait, FEC with
// the version 30 retry, buffer disable, VC payload/ACT, WA #1143, the Dekel DP mode rewrite); and the whole DP enable and disable
// against a sink model, with the failures undone in reverse (buffer stays idle, training fails, ACT never comes, the transcoder
// refuses).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDekel.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklDpSink;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

constexpr uint32_t kEnable = 1u << 31, kIdle = 1u << 7;

DisplayInfo info_for(uint16_t id, uint8_t version) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, Stepping{}, &info);
  CHECK(ok);
  return info;
}

uint8_t port_of(const DisplayInfo& info, PhyKind kind) {
  for (uint8_t p = 0; p < kPortCount; ++p)
    if (info.has_port(p) && port_phy_kind(info, p) == kind) return p;
  return 0xFF;
}

// DDI_BUF_CTL leaves idle when enabled (unless stuck), DP_TP_STATUS follows DP_TP_CTL (idle done, FEC) and VC payload (ACT sent).
struct Machine {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  bool buffer_stuck = false, act_stuck = false, fec_stuck = false, idle_stuck = false;
  void ddi(uint8_t port) {
    const uint32_t offset = reg::DdiBufCtl(port);
    r.define(offset).reset_value(kIdle).on_write([=, this](uint64_t v) {
      const bool idle = !(v & kEnable) || buffer_stuck;
      uint64_t s = (v & ~uint64_t(kIdle)) | (idle ? kIdle : 0u);
      // D2D state follows its enable (bit 29 -> 28) on 20+.
      s = (s & ~uint64_t(1u << 28)) | ((v & (1u << 29)) ? (1u << 28) : 0u);
      r.poke(offset, s);
    });
  }
  void tp(uint32_t ctl, uint32_t func) {
    const uint32_t status = ctl + 4;
    r.define(ctl).on_write([=, this](uint64_t v) {
      uint64_t s = r.peek(status) & ~uint64_t((1u << 25) | (1u << 28));
      if (((v >> 8) & 7u) == 2 && !idle_stuck) s |= 1u << 25;
      if ((v & (1u << 30)) && !fec_stuck) s |= 1u << 28;
      r.poke(status, s);
    });
    r.define(status).write_one_to_clear(1u << 24).read_only(~uint64_t(1u << 24));
    r.define(func).on_write([=, this](uint64_t v) {
      if ((v & (1u << 8)) && !act_stuck) r.poke(status, r.peek(status) | (1u << 24));
      (void)v;
    });
  }
  void d2d_port_buf(uint32_t offset) {
    r.define(offset).on_write([=, this](uint64_t v) { r.poke(offset, (v & ~uint64_t(1u << 28)) | ((v & (1u << 29)) ? (1u << 28) : 0u)); });
  }
};

void test_values() {
  const DisplayInfo skl = info_for(0x1916, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12), adlp = info_for(0x46A6, 13);
  const DisplayInfo mtl = info_for(0x7D41, 14), dg2 = info_for(0x56A0, 13);
  uint32_t v = 0;
  DdiPortConfig c;
  c.port = kPortA, c.lanes = 4, c.port_clock = 270000, c.lane_reversal = true, c.ddi_a_4_lanes = true;
  CHECK(ddi_buf_ctl_value(skl, c, &v) && v == (3u << 1 | 1u << 16 | 1u << 4));
  c.lanes = 3;
  CHECK(!ddi_buf_ctl_value(skl, c, &v));
  c.output = DdiOutput::Hdmi, c.lane_reversal = false, c.ddi_a_4_lanes = false;
  CHECK(ddi_buf_ctl_value(skl, c, &v) && v == 0);   // TMDS: no DP width below 14
  c.port = 12;
  CHECK(!ddi_buf_ctl_value(skl, c, &v));
  // ADL-P Type-C: the link rate code and PHY ownership; the 11-13 Type-C lane stagger.
  const uint8_t adlp_tc = port_of(adlp, PhyKind::Dekel);
  c = DdiPortConfig{};
  c.port = adlp_tc, c.lanes = 2, c.port_clock = 540000;
  CHECK(ddi_buf_ctl_value(adlp, c, &v) && ((v >> 20) & 0xF) == 2 && (v & (1u << 6)) && ((v >> 8) & 0xFF) == 54 && ((v >> 1) & 7) == 1);
  c.thunderbolt = true;
  CHECK(ddi_buf_ctl_value(adlp, c, &v) && !(v & (1u << 6)));
  c.port_clock = 300000;
  CHECK(!ddi_buf_ctl_value(adlp, c, &v));   // no code for that rate
  uint32_t code = 0;
  CHECK(adlp_phy_link_rate_code(432000, &code) && code == 7 && !adlp_phy_link_rate_code(1000000, &code));
  // 14+: data width 40 bits on UHBR, port width encoding of 3 lanes (HDMI FRL) is 4.
  c = DdiPortConfig{};
  c.port = kPortA, c.lanes = 4, c.port_clock = 1000000;
  CHECK(ddi_buf_ctl_value(mtl, c, &v) && (v & reg::kDdiBufPortDataMask.mask()) == reg::kDdiBufPortData40bit);
  CHECK(ddi_port_width_encode(3) == 4 && ddi_port_width_encode(1) == 0);
  CHECK(port_buf_ctl1_offset(14, kPortA) == 0x64004 && port_buf_ctl1_offset(14, kPortB) == 0x64104 &&
        port_buf_ctl1_offset(20, kPortA) == 0x16F200 + 0x200 * 4 && port_buf_ctl1_offset(14, kPortTc1) == 0x16F200 &&
        port_buf_ctl1_offset(13, kPortA) == 0xFFFFFFFF && port_buf_ctl1_offset(14, kPortC) == 0xFFFFFFFF);

  // TRANS_DDI_FUNC_CTL.
  TransDdiConfig f;
  uint32_t ctl = 0, ctl2 = 0;
  f.transcoder = kTranscoderB, f.port = kPortC, f.mode = DdiMode::DpSst, f.bpc = 10, f.hsync_high = true, f.lanes = 4;
  CHECK(trans_ddi_func_ctl(skl, f, &ctl, &ctl2) == FuncCtlStatus::Ok && ctl == (2u << 28 | 2u << 24 | 1u << 20 | 1u << 16 | 3u << 1));
  TransDdiConfig ft = f;
  ft.port = kPortB;
  CHECK(trans_ddi_func_ctl(tgl, ft, &ctl, &ctl2) == FuncCtlStatus::Ok && ((ctl >> 27) & 0xF) == 2);
  CHECK(trans_ddi_func_ctl(tgl, f, &ctl, &ctl2) == (tgl.has_port(kPortC) ? FuncCtlStatus::Ok : FuncCtlStatus::NoSuchPort));
  f.mode = DdiMode::Hdmi, f.hdmi_scrambling = true, f.high_tmds_char_rate = true, f.lanes = 3;
  CHECK(trans_ddi_func_ctl(icl, f, &ctl, &ctl2) == FuncCtlStatus::Ok && (ctl & 1u) && (ctl & (1u << 4)) && ((ctl >> 1) & 7) == 0);
  f.mode = DdiMode::DpMst, f.mst_master = kTranscoderA, f.lanes = 4, f.port = kPortB;
  CHECK(trans_ddi_func_ctl(tgl, f, &ctl, &ctl2) == FuncCtlStatus::Ok && ((ctl >> 10) & 3) == 0 && ((ctl >> 24) & 7) == 3);
  f.mode = DdiMode::Dp128b132b;
  CHECK(trans_ddi_func_ctl(tgl, f, &ctl, &ctl2) == FuncCtlStatus::BadMode && trans_ddi_func_ctl(dg2, f, &ctl, &ctl2) == FuncCtlStatus::Ok);
  f.mode = DdiMode::DpSst, f.bpc = 7;
  CHECK(trans_ddi_func_ctl(tgl, f, &ctl, &ctl2) == FuncCtlStatus::BadBpc);
  f.bpc = 8, f.transcoder = kTranscoderEdp, f.pipe = kPipeB;
  CHECK(trans_ddi_func_ctl(skl, f, &ctl, &ctl2) == FuncCtlStatus::Ok && ((ctl >> 12) & 7) == 5);
  f.pipe = kPipeA, f.edp_a_on = true;
  CHECK(trans_ddi_func_ctl(skl, f, &ctl, &ctl2) == FuncCtlStatus::Ok && ((ctl >> 12) & 7) == 0);
  f.transcoder = kTranscoderDsi0;
  CHECK(trans_ddi_func_ctl(icl, f, &ctl, &ctl2) == FuncCtlStatus::NoSuchTranscoder);
  // Port sync: CTL2 on 11+, CTL bits below.
  f.transcoder = kTranscoderB, f.port_sync_master = kTranscoderA;
  CHECK(trans_ddi_func_ctl(icl, f, &ctl, &ctl2) == FuncCtlStatus::Ok && ctl2 == (1u << 4 | 1u));
  CHECK(trans_ddi_func_ctl(skl, f, &ctl, &ctl2) == FuncCtlStatus::Ok && (ctl & (1u << 15)) && ctl2 == 0);

  // DP_TP_CTL placement.
  CHECK(dp_tp_ctl_offset(skl, kPortB, kTranscoderA) == 0x64140 && dp_tp_ctl_offset(tgl, kPortB, kTranscoderC) == 0x62540 &&
        dp_tp_status_offset(tgl, kPortB, kTranscoderEdp) == 0x6F544 && dp_tp_ctl_offset(tgl, kPortB, kTranscoderDsi0) == 0xFFFFFFFF);
  CHECK(dp_tp_pattern_bits(DpPattern::Tps4) == 5u << 8 && dp_tp_pattern_bits(DpPattern::Normal) == 3u << 8);
  // MSA MISC.
  CHECK(msa_misc_value(8, MsaColor::RgbFull, false, &v) && v == (1u | 1u << 5));
  CHECK(msa_misc_value(10, MsaColor::Ycbcr444Bt709, false, &v) && v == (1u | 2u << 5 | 2u << 1 | 1u << 4));
  CHECK(msa_misc_value(6, MsaColor::Ycbcr420, false, &v) && (v & (1u << 14)));
  CHECK(!msa_misc_value(9, MsaColor::RgbFull, false, &v));
  // Type-C DP mode.
  TcDpMode m = tc_dp_mode(PinAssignment::None, 1);
  CHECK(m.lane1_x1 && !m.lane0_x1 && !m.lane0_x2 && !m.lane1_x2);
  m = tc_dp_mode(PinAssignment::C, 4);
  CHECK(m.lane0_x2 && m.lane1_x2 && !m.lane0_x1);
  m = tc_dp_mode(PinAssignment::D, 1);
  CHECK(m.lane0_x1 && m.lane1_x1);
  m = tc_dp_mode(PinAssignment::B, 4);
  CHECK(!m.lane0_x1 && !m.lane0_x2 && !m.lane1_x1 && !m.lane1_x2);
  // Voltage levels.
  CHECK(ddi_min_voltage_level(icl, 594000) == 0 && ddi_min_voltage_level(icl, 810000) == 1 && ddi_min_voltage_level(tgl, 810000) == 2 &&
        ddi_min_voltage_level(info_for(0x4E71, 11), 810000) == 3 && ddi_min_voltage_level(mtl, 1000000) == 1);
  CHECK(mso_allowed(adlp, kPipeB) && !mso_allowed(tgl, kPipeB) && mso_allowed(tgl, kPipeA) && !mso_allowed(icl, kPipeA));
  CHECK(ddi_status_name(DdiStatus::ActTimeout)[0] != '?' && dp_port_status_name(DpPortStatus::IoSelect)[0] != '?');
}

DdiLink link(uint8_t port, uint8_t transcoder, uint32_t buf_ctl) {
  DdiLink l;
  l.port = port, l.transcoder = transcoder, l.buf_ctl = buf_ctl, l.enhanced_framing = true;
  return l;
}

void test_steps() {
  // Skylake: DP_TP_CTL per port, a fixed wait after the buffer enable, port A has no idle-done wait.
  {
    Machine m;
    const DisplayInfo skl = info_for(0x1916, 9);
    m.ddi(kPortB);
    m.tp(0x64140, 0x61400);
    IntelDisplaySklDdi ddi(m.r, m.time, skl, nullptr);
    const DdiLink l = link(kPortB, kTranscoderB, 3u << 1);
    CHECK(ddi.prepare_link_retrain(l) == DdiStatus::Ok && m.time.total_delay_us() == IntelDisplaySklDdi::kSkylakeBufActiveUs);
    CHECK(m.r.peek(0x64140) == (kEnable | 1u << 18) && (m.r.peek(reg::DdiBufCtl(kPortB)) & kEnable));
    CHECK(ddi.set_pattern(l, DpPattern::Idle) == DdiStatus::Ok && ddi.wait_idle_done(l) == DdiStatus::Ok);
    m.idle_stuck = true;
    CHECK(ddi.set_pattern(l, DpPattern::Idle) == DdiStatus::Ok && ddi.wait_idle_done(l) == DdiStatus::IdleDoneTimeout);
    CHECK(ddi.wait_idle_done(link(kPortA, kTranscoderEdp, 0)) == DdiStatus::Ok);
    CHECK(ddi.disable_buffer(l, true) == DdiStatus::Ok && !(m.r.peek(0x64140) & kEnable) && (m.r.peek(reg::DdiBufCtl(kPortB)) & kIdle));
    // WA #1143: port E uses the DDIE bits of transcoder A's CHICKEN_TRANS, set then cleared.
    CHECK(ddi.hdmi_training_override(kPortE) == DdiStatus::Ok);
    const auto w = m.r.writes_to(0x420C0);
    CHECK(w.size() == 2 && w[0] == (3u << 16) && w[1] == 0);
    CHECK(ddi.set_io_select_tbt(kPortB, true) == DdiStatus::NotApplicable);
  }
  // Tiger Lake: per transcoder, the 10 ms active wait, FEC, the ACT handshake, buffer stuck.
  {
    Machine m;
    const DisplayInfo tgl = info_for(0x9A49, 12);
    m.ddi(kPortB);
    m.tp(0x61540, 0x61400);
    IntelDisplaySklDdi ddi(m.r, m.time, tgl, nullptr);
    DdiLink l = link(kPortB, kTranscoderB, 3u << 1);
    l.mst = true;
    CHECK(ddi.prepare_link_retrain(l) == DdiStatus::Ok && m.r.peek(0x61540) == (kEnable | 1u << 27));
    CHECK(ddi.enable_fec(l) == DdiStatus::Ok && ddi.wait_fec(l, true) == DdiStatus::Ok);
    CHECK(ddi.vc_payload(kTranscoderB, l, true) == DdiStatus::Ok && (m.r.peek(0x61400) & (1u << 8)));
    m.act_stuck = true;
    m.r.poke(0x61544, 0);
    CHECK(ddi.vc_payload(kTranscoderB, l, false) == DdiStatus::ActTimeout);
    m.buffer_stuck = true;
    CHECK(ddi.prepare_link_retrain(l) == DdiStatus::BufferNotActive);
    CHECK(ddi.prepare_link_retrain(link(kPortB, kTranscoderDsi0, 0)) == DdiStatus::NoSuchTranscoder);
    CHECK(ddi.hdmi_training_override(kPortB) == DdiStatus::NotApplicable);
  }
  // Meteor Lake: D2D, PORT_BUF_CTL1 width/data width, IO select.
  {
    Machine m;
    const DisplayInfo mtl = info_for(0x7D41, 14);
    m.ddi(kPortA);
    m.tp(0x60540, 0x60400);
    m.d2d_port_buf(0x64004);
    IntelDisplaySklDdi ddi(m.r, m.time, mtl, nullptr);
    DdiLink l = link(kPortA, kTranscoderA, 0);
    l.uhbr = true, l.lanes = 4;
    CHECK(ddi.prepare_link_retrain(l) == DdiStatus::Ok);
    const uint32_t pbc = uint32_t(m.r.peek(0x64004));
    CHECK((pbc & (1u << 29)) && (pbc & (1u << 28)) && ((pbc >> 1) & 7) == 3 && ((pbc >> 18) & 3) == 2);
    CHECK(ddi.set_io_select_tbt(kPortA, true) == DdiStatus::Ok && (m.r.peek(0x64004) & (1u << 11)));
    ddi.write_dp2(kTranscoderA, true, 0x123456789ull);
    CHECK(m.r.peek(0x600A0) == (1u << 31));
    CHECK(ddi.disable_buffer(l, true) == DdiStatus::Ok && !(m.r.peek(0x64004) & (1u << 29)));
    m.r.define(0x64004).on_write([](uint64_t) {});   // D2D state never follows
    CHECK(ddi.prepare_link_retrain(l) == DdiStatus::D2dTimeout);
  }
  // Version 30: FEC retried three times, then a time-out.
  {
    Machine m;
    DisplayInfo v30 = info_for(0x7D41, 14);
    v30.version = 30;
    m.tp(0x60540, 0x60400);
    m.fec_stuck = true;
    IntelDisplaySklDdi ddi(m.r, m.time, v30, nullptr);
    const DdiLink l = link(kPortA, kTranscoderA, 0);
    CHECK(ddi.enable_fec(l) == DdiStatus::FecTimeout);
    uint32_t sets = 0;
    for (const uint64_t w : m.r.writes_to(0x60540)) sets += (w & (1u << 30)) != 0;
    CHECK(sets == 1 + IntelDisplaySklDdi::kFecRetries);
  }
  // Type-C DP mode on MG (Ice Lake) and Dekel (Tiger Lake), and a value that does not stick.
  {
    Machine m;
    const DisplayInfo icl = info_for(0x8A52, 11);
    IntelDisplaySklDdi ddi(m.r, m.time, icl, nullptr);
    const uint8_t port = port_of(icl, PhyKind::Mg);
    const uint8_t tc = port_to_tc(icl, port);
    CHECK(ddi.write_tc_dp_mode(port, PinAssignment::C, 4) == DdiStatus::Ok);
    CHECK((m.r.peek(phy::MgDpMode(0, tc)) & 0xC0) == 0x80 && (m.r.peek(phy::MgDpMode(1, tc)) & 0xC0) == 0x80);
    CHECK(ddi.write_tc_dp_mode(kPortA, PinAssignment::C, 4) == DdiStatus::NotApplicable);
  }
  {
    Machine m;
    const DisplayInfo tgl = info_for(0x9A49, 12);
    IntelDisplaySklDekel dekel(m.r);
    IntelDisplaySklDdi ddi(m.r, m.time, tgl, &dekel);
    const uint8_t port = port_of(tgl, PhyKind::Dekel);
    const uint8_t tc = port_to_tc(tgl, port);
    CHECK(ddi.write_tc_dp_mode(port, PinAssignment::D, 1) == DdiStatus::Ok);
    CHECK((m.r.peek(IntelDisplaySklDekel::window_address(tc, phy::DklDpMode(tc, 0))) & 0xC0) == 0x40);
    // The register ignores writes: the rewrite does not help.
    m.r.define(IntelDisplaySklDekel::window_address(tc, phy::DklDpMode(tc, 0))).read_only();
    CHECK(ddi.write_tc_dp_mode(port, PinAssignment::C, 4) == DdiStatus::DpModeNotTaken);
    IntelDisplaySklDdi none(m.r, m.time, tgl, nullptr);
    CHECK(none.write_tc_dp_mode(port, PinAssignment::C, 4) == DdiStatus::DekelRefused);
  }
}

// The steps other layers own, recorded.
struct Hooks final : IDdiHooks {
  std::vector<std::string> calls;
  std::string fail;
  bool step(const char* name) {
    calls.push_back(name);
    return fail != name;
  }
  bool panel_power(bool on) override { return step(on ? "panel+" : "panel-"); }
  bool route_clock(bool on) override { return step(on ? "clock+" : "clock-"); }
  bool io_power(bool on) override { return step(on ? "io+" : "io-"); }
  bool trans_clock(bool on) override { return step(on ? "tclk+" : "tclk-"); }
  bool lane_power_up() override { return step("lanes"); }
  bool mso_configure() override { return step("mso"); }
  bool sink_setup() override { return step("sink"); }
  bool alpm_configure() override { return step("alpm"); }
  bool sdp_lines() override { return step("sdp"); }
  bool dsc_pps() override { return step("pps"); }
  bool transcoder_enable(uint32_t) override { return step("trans+"); }
  void transcoder_disable() override { (void)step("trans-"); }
  bool vrr(bool on) override { return step(on ? "vrr+" : "vrr-"); }
  bool stream_extras(bool on) override { return step(on ? "extras+" : "extras-"); }
  size_t index(const char* name) const {
    for (size_t i = 0; i < calls.size(); ++i)
      if (calls[i] == name) return i;
    return 999;
  }
};

void test_dp_port() {
  const DisplayInfo tgl = info_for(0x9A49, 12);
  const uint8_t port = kPortA;   // combo
  auto setup = [&](Machine& m) {
    m.ddi(port);
    m.tp(0x60540, 0x60400);
  };
  auto config = [&](FakeIntelDisplaySklDpSink& sink) {
    DpPortConfig c;
    c.link = link(port, kTranscoderA, 0);
    c.link.lanes = 4;
    uint32_t buf = 0;
    DdiPortConfig d;
    d.port = port, d.lanes = 4, d.port_clock = 540000;
    CHECK(ddi_buf_ctl_value(tgl, d, &buf));
    c.link.buf_ctl = buf;
    c.func.transcoder = kTranscoderA, c.func.port = port, c.func.lanes = 4;
    c.output = DdiOutput::Dp;
    c.port_clock = 540000;
    c.fec = true;
    c.training.port_clock = 540000, c.training.lanes = 4;
    CHECK(msa_misc_value(8, MsaColor::RgbFull, false, &c.msa_misc));
    sink.dp14();
    for (auto& w : sink.hops[0].want_swing) w = 1;
    CHECK(read_sink_caps(sink, false, &c.sink));
    return c;
  };
  const BufTransView table = buf_trans_view(BufTransTable::TglComboPhyTransDpHbr2);
  SignalLevelRequest base;
  base.port = port, base.output = DdiOutput::Dp, base.port_clock = 540000;
  {
    Machine m;
    setup(m);
    FakeIntelDisplaySklDpSink sink;
    const DpPortConfig c = config(sink);
    IntelDisplaySklDdi ddi(m.r, m.time, tgl, nullptr);
    IntelDisplaySklSignalLevels levels(m.r, tgl, nullptr);
    IntelDisplaySklDpPort dp(ddi, levels, sink, m.time, tgl);
    Hooks hooks;
    DpTrainOutcome training;
    CHECK(dp.enable(c, table, base, hooks, nullptr, &training) == DpPortStatus::Ok && training.trained());
    // Order: clock and power, then the transcoder clock before training (12+), sink D0 and FEC ready, then the transcoder.
    CHECK(hooks.index("clock+") < hooks.index("io+") && hooks.index("io+") < hooks.index("tclk+") && hooks.index("tclk+") < hooks.index("lanes"));
    CHECK(hooks.index("sink") < hooks.index("trans+") && hooks.index("vrr+") < hooks.index("trans+") && hooks.index("trans+") < hooks.index("extras+"));
    CHECK(sink.writes_to(dpcd::kSetPower) == std::vector<uint8_t>{1} && sink.writes_to(dpcd::kFecConfiguration) == std::vector<uint8_t>{1});
    // TRANS_DDI_FUNC_CTL: first without enable, then with it; MSA written; DP_TP_CTL normal with FEC.
    const auto func = m.r.writes_to(0x60400);
    CHECK(func.size() == 2 && !(func[0] & kEnable) && (func[1] & kEnable) && ((func[1] >> 27) & 0xF) == port + 1u);
    CHECK(m.r.peek(0x60410) == c.msa_misc);
    CHECK(((m.r.peek(0x60540) >> 8) & 7) == 3 && (m.r.peek(0x60540) & (1u << 30)));
    // The combo PHY took the swing the sink asked for (swing 1, pre 0 = level 4) on every lane.
    const uint32_t swing = table.entry(4)->v[0];
    CHECK(((m.r.peek(phy::IclPortTxDw2Ln(3, port_to_phy(tgl, port))) >> 11) & 7u) == (swing & 7u));
    // Disable: transcoder side, then the buffer, then the clocks.
    hooks.calls.clear();
    dp.disable(c, hooks);
    CHECK(hooks.index("extras-") < hooks.index("trans-") && hooks.index("trans-") < hooks.index("tclk-") && hooks.index("io-") < hooks.index("clock-"));
    CHECK(m.r.peek(0x60400) == 0 && !(m.r.peek(reg::DdiBufCtl(port)) & kEnable) && sink.writes_to(dpcd::kSetPower).back() == 2);
  }
  // Failures: the steps done are undone.
  {
    Machine m;
    setup(m);
    m.buffer_stuck = true;
    FakeIntelDisplaySklDpSink sink;
    const DpPortConfig c = config(sink);
    IntelDisplaySklDdi ddi(m.r, m.time, tgl, nullptr);
    IntelDisplaySklSignalLevels levels(m.r, tgl, nullptr);
    IntelDisplaySklDpPort dp(ddi, levels, sink, m.time, tgl);
    Hooks hooks;
    CHECK(dp.enable(c, table, base, hooks, nullptr, nullptr) == DpPortStatus::Retrain);
    CHECK(hooks.index("tclk-") != 999 && hooks.index("io-") != 999 && hooks.index("clock-") != 999 && hooks.index("trans+") == 999);
    CHECK(sink.writes_to(dpcd::kSetPower).back() == 2 && sink.writes_to(dpcd::kFecConfiguration).back() == 0 && m.r.peek(0x60400) == 0);
  }
  {
    Machine m;
    setup(m);
    FakeIntelDisplaySklDpSink sink;
    DpPortConfig c = config(sink);
    sink.hops[0].never_cr = true;
    IntelDisplaySklDdi ddi(m.r, m.time, tgl, nullptr);
    IntelDisplaySklSignalLevels levels(m.r, tgl, nullptr);
    IntelDisplaySklDpPort dp(ddi, levels, sink, m.time, tgl);
    Hooks hooks;
    DpTrainOutcome training;
    CHECK(dp.enable(c, table, base, hooks, nullptr, &training) == DpPortStatus::Training && training.result == DpTrainResult::ClockRecovery);
    CHECK(!(m.r.peek(reg::DdiBufCtl(port)) & kEnable));
    // A hook that fails: the transcoder refuses.
    sink.hops[0].never_cr = false;
    hooks.calls.clear();
    hooks.fail = "trans+";
    CHECK(dp.enable(c, table, base, hooks, nullptr, nullptr) == DpPortStatus::Transcoder && hooks.index("vrr-") != 999 && m.r.peek(0x60400) == 0);
    hooks.fail = "clock+";
    hooks.calls.clear();
    CHECK(dp.enable(c, table, base, hooks, nullptr, nullptr) == DpPortStatus::Clock && hooks.index("io+") == 999);
    // The sink does not wake.
    hooks.fail.clear();
    sink.fail_write = dpcd::kSetPower;
    CHECK(dp.enable(c, table, base, hooks, nullptr, nullptr) == DpPortStatus::SinkPower);
    // FEC status never comes after the transcoder.
    sink.fail_write = 0xFFFFFFFF;
    m.fec_stuck = true;
    hooks.calls.clear();
    CHECK(dp.enable(c, table, base, hooks, nullptr, nullptr) == DpPortStatus::Fec && hooks.index("trans-") != 999);
  }
}

void test_payload() {
  FakeIntelDisplaySklDpSink sink;
  FakeDriverTime time;
  CHECK(dpcd_write_payload(sink, time, 1, 0, 64) && sink.payload_writes.size() == 1 && sink.payload_writes[0] == (std::vector<uint8_t>{1, 0, 64}));
  CHECK(dpcd_wait_act_handled(sink, time));
  sink.payload_updates = false;
  CHECK(!dpcd_write_payload(sink, time, 2, 1, 10));
  sink.act_handles = false;
  sink.dpcd[0x2C0] = 0;
  CHECK(!dpcd_wait_act_handled(sink, time));
  sink.fail_write = dpcd::kPayloadAllocateSet;
  CHECK(!dpcd_write_payload(sink, time, 1, 0, 0));
}

}  // namespace

int main() {
  test_values();
  test_steps();
  test_dp_port();
  test_payload();
  if (g_failed != 0) {
    printf("IntelDisplaySklDdiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDdiTest: all passed\n");
  return 0;
}
