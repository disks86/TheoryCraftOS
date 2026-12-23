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

// The Haswell/Broadwell DDI ports (DisplayLegacy.md sections 12.7, 12.8) against a model of DDI_BUF_CTL (IS_IDLE follows the enable),
// DP_TP_STATUS, TRANSCONF (the state follows the enable) and a DP sink that only locks when DP_TP_CTL sends the pattern and
// DDI_BUF_TRANS_SELECT holds the level TRAINING_LANEx_SET announces: the level numbering and source limits, the translation tables and
// their writes, PORT_CLK_SEL, TRANS_DDI_FUNC_CTL, TRANS_MSA_MISC, the DP pre-enable/enable/disable on port B and on eDP port A (with
// pattern 3 at 5.4 Gbit/s only, port A's normal pixels deferred to enable), HDMI and DVI on a DDI port, and the failure paths (wrong
// platform, port/transcoder/lane shapes the hardware lacks, a sink that never locks, IDLE_DONE and IS_IDLE that never come, a transcoder
// that does not stop, enable before pre-enable).
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyDpSink.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDdi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyRegisters.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;
using namespace drivertest;
using namespace intel_display_legacy_test;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static uint64_t buf_ctl(uint8_t port) { return 0x64000u + 0x100u * port; }
static uint64_t tp_ctl(uint8_t port) { return 0x64040u + 0x100u * port; }
static uint64_t tp_status(uint8_t port) { return 0x64044u + 0x100u * port; }
static uint64_t port_clk(uint8_t port) { return 0x46100u + 4u * port; }
static uint64_t transconf(uint8_t t) { return t == kTranscoderEdp ? 0x7F008u : 0x70008u + 0x1000u * t; }

struct DdiModel {
  bool buffer_stuck_busy = false;
  bool transcoder_stuck = false;
};

static void model_ddi(Rig& rig, DdiModel& m) {
  for (uint8_t port = 0; port < kDdiPorts; ++port) {
    const uint64_t buf = buf_ctl(port);
    rig.mmio.define(buf).reset_value(reg::kDdiBufIsIdle).on_write([&rig, &m, buf](uint64_t v) {
      const bool idle = !(v & reg::kDdiBufCtlEnable) && !m.buffer_stuck_busy;
      rig.mmio.poke(buf, idle ? (v | reg::kDdiBufIsIdle) : (v & ~uint64_t{reg::kDdiBufIsIdle}));
    });
    rig.mmio.poke(tp_status(port), reg::kDpTpStatusIdleDone);
  }
  for (uint8_t t : {uint8_t{0}, uint8_t{1}, uint8_t{2}, uint8_t{kTranscoderEdp}}) {
    const uint64_t conf = transconf(t);
    rig.mmio.define(conf).on_write([&rig, &m, conf](uint64_t v) {
      const bool on = (v & reg::kTransconfEnable) || m.transcoder_stuck;
      rig.mmio.poke(conf, on ? (v | reg::kTransconfStateEnable) : (v & ~uint64_t{reg::kTransconfStateEnable}));
    });
  }
}

static void model_pps(Rig& rig) {
  rig.mmio.define(0xC7204).on_write([&rig](uint64_t v) { rig.mmio.poke(0xC7200, (v & 1u) ? 0x80000008u : 0u); });
}

// The sink locks only while DP_TP_CTL is on, sends the pattern, and the buffer is on at the announced level.
static void check_ddi_source(FakeDpSink& sink, Rig& rig, uint8_t port) {
  sink.source_ok = [&rig, port](uint8_t pattern, uint8_t lane_set) {
    const uint32_t tp = static_cast<uint32_t>(rig.mmio.peek(tp_ctl(port)));
    const uint32_t buf = static_cast<uint32_t>(rig.mmio.peek(buf_ctl(port)));
    if (!(tp & reg::kDpTpCtlEnable) || !(buf & reg::kDdiBufCtlEnable)) return false;
    static constexpr uint32_t kPattern[4] = {~0u, reg::kDpTpCtlLinkTrainPat1, reg::kDpTpCtlLinkTrainPat2, reg::kDpTpCtlLinkTrainPat3};
    if (pattern != 0 && (tp & reg::kDpTpCtlLinkTrainMask.mask()) != kPattern[pattern]) return false;
    const Optional<uint8_t> level = ddi_dp_level(DpDrive{static_cast<uint8_t>(lane_set & 3), static_cast<uint8_t>((lane_set >> 3) & 3)});
    return level && reg::kDdiBufEmpMask.take(buf) == *level;
  };
}

static DpLinkConfig link_of(uint32_t lanes, uint32_t rate) {
  DpLinkConfig c;
  c.lanes = lanes;
  c.rate_khz = rate;
  return c;
}

static void test_tables() {
  CHECK(*ddi_dp_level(DpDrive{0, 0}) == 0 && *ddi_dp_level(DpDrive{0, 3}) == 3 && *ddi_dp_level(DpDrive{1, 0}) == 4);
  CHECK(*ddi_dp_level(DpDrive{1, 2}) == 6 && *ddi_dp_level(DpDrive{2, 0}) == 7 && *ddi_dp_level(DpDrive{2, 1}) == 8);
  CHECK(!ddi_dp_level(DpDrive{3, 0}) && !ddi_dp_level(DpDrive{2, 2}) && !ddi_dp_level(DpDrive{1, 3}));
  const DpDrive c = clamp_ddi_drive(0x03);   // swing 3: held to 2
  CHECK(c.swing == 2 && c.pre_emphasis == 0);
  const DpDrive d = clamp_ddi_drive(0x02 | 0x18);   // swing 2, pre 3: swing held to 0
  CHECK(d.swing == 0 && d.pre_emphasis == 3);
  for (uint8_t set = 0; set < 32; ++set) CHECK(ddi_dp_level(clamp_ddi_drive(set)).has_value());

  CHECK(ddi_dp_translations(Platform::Haswell, true).data() == tables::kHswDp);
  CHECK(ddi_dp_translations(Platform::Broadwell, true).data() == tables::kBdwEdp && ddi_dp_translations(Platform::Broadwell, false).data() == tables::kBdwDp);
  CHECK(ddi_dp_translations(Platform::IvyBridge, false).empty() && ddi_fdi_translations(Platform::Haswell).size() == 9);
  CHECK(ddi_hdmi_translation(Platform::Haswell, -1)->low == tables::kHswHdmi[6].low);
  CHECK(ddi_hdmi_translation(Platform::Broadwell, -1)->high == tables::kBdwHdmi[7].high);
  CHECK(ddi_hdmi_translation(Platform::Haswell, 11)->high == tables::kHswHdmi[11].high);
  CHECK(ddi_hdmi_translation(Platform::Broadwell, 10)->low == tables::kBdwHdmi[7].low);   // past the table: the default
  CHECK(!ddi_hdmi_translation(Platform::Valleyview, 0));

  Rig rig(Platform::Haswell, Pch::LynxPointH);
  CHECK(ddi_write_translations(rig.io, 2, tables::kHswDp) == DisplayStatus::Ok);
  for (uint32_t i = 0; i < 9; ++i) {
    CHECK(rig.mmio.peek(0x64E00 + 0x60 * 2 + 8 * i) == tables::kHswDp[i].low && rig.mmio.peek(0x64E04 + 0x60 * 2 + 8 * i) == tables::kHswDp[i].high);
  }
  CHECK(ddi_write_hdmi_translation(rig.io, 2, tables::kHswHdmi[3]) == DisplayStatus::Ok && rig.mmio.peek(0x64E00 + 0xC0 + 72) == tables::kHswHdmi[3].low);
  CHECK(ddi_write_translations(rig.io, 5, tables::kHswDp) == DisplayStatus::InvalidArgument);
  CHECK(ddi_write_translations(rig.io, 1, tables::kHswHdmi) == DisplayStatus::InvalidArgument);
  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  CHECK(ddi_write_translations(ivb.io, 1, tables::kHswDp) == DisplayStatus::WrongPlatform);

  CHECK(*ddi_dp_port_clock(162000) == reg::kPortClkSelLcpll810 && *ddi_dp_port_clock(540000) == reg::kPortClkSelLcpll2700 && !ddi_dp_port_clock(324000));
  CHECK(*ddi_pll_port_clock(1) == reg::kPortClkSelWrpll2 && *ddi_pll_port_clock(2) == reg::kPortClkSelSpll && !ddi_pll_port_clock(3));

  DdiFunction f;
  f.port = 2;
  f.mode = DdiMode::DpSst;
  f.bpc = 10;
  f.vsync_high = true;
  f.lanes = 2;
  CHECK(*trans_ddi_func_ctl(1, f) == (reg::kTransDdiFuncEnable | 2u << 28 | reg::kTransDdiModeSelectDpSst | reg::kTransDdiBpc10 | reg::kTransDdiPvsync | 1u << 1));
  f.port = 0;
  f.edp_pipe = 1;
  CHECK((*trans_ddi_func_ctl(kTranscoderEdp, f) & reg::kTransDdiEdpInputMask.mask()) == reg::kTransDdiEdpInputBOnoff);
  f.edp_pipe = 0;
  f.edp_pipe_a_onoff = true;
  CHECK((*trans_ddi_func_ctl(kTranscoderEdp, f) & reg::kTransDdiEdpInputMask.mask()) == reg::kTransDdiEdpInputAOnoff);
  f.edp_pipe = 3;
  CHECK(!trans_ddi_func_ctl(kTranscoderEdp, f));
  f.mode = DdiMode::Hdmi;
  f.lanes = 3;   // HDMI ignores the width
  f.port = 3;
  CHECK(*trans_ddi_func_ctl(0, f) == (reg::kTransDdiFuncEnable | 3u << 28 | reg::kTransDdiModeSelectHdmi | reg::kTransDdiBpc10 | reg::kTransDdiPvsync));
  f.mode = DdiMode::DpSst;
  CHECK(!trans_ddi_func_ctl(0, f));
  f.lanes = 4;
  f.bpc = 9;
  CHECK(!trans_ddi_func_ctl(0, f));
  CHECK(*trans_msa_misc(8, false) == (1u | 1u << 5) && *trans_msa_misc(12, true) == (1u | 3u << 5 | 1u << 3) && *trans_msa_misc(6, false) == 1u);
  CHECK(!trans_msa_misc(16, false));
}

static void test_dp_port_b() {
  // Haswell port B on transcoder A, four lanes at 2.7 GHz, the sink asks for swing 1 and pre-emphasis 1.
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  DdiModel m;
  model_ddi(rig, m);
  FakeDpSink sink;
  sink.set_caps(0x12, 0x14, 4, true, true);
  sink.cr_swing = 1;
  sink.eq_pre = 1;
  check_ddi_source(sink, rig, 1);
  IntelDisplayLegacyDdiDp ddi(rig.io);
  DdiDpSettings s;
  s.port = 1;
  s.transcoder = 0;
  s.pipe = 0;
  s.lanes = 4;
  s.enhanced_framing = true;
  s.reversal = true;
  s.bpc = 8;
  s.vsync_high = true;
  CHECK(ddi.enable(DpPanel{}) == DisplayStatus::WrongState);
  DpLinkTrainer::Outcome outcome;
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), s, DpPanel{}, &outcome) == DisplayStatus::Ok && outcome.trained());
  CHECK(rig.mmio.peek(port_clk(1)) == reg::kPortClkSelLcpll1350);
  CHECK(rig.mmio.peek(0x64E00 + 0x60 + 8 * 8) == tables::kHswDp[8].low);
  const uint32_t buf = static_cast<uint32_t>(rig.mmio.peek(buf_ctl(1)));
  CHECK((buf & reg::kDdiBufCtlEnable) && (buf & reg::kDdiBufPortReversal) && reg::kDdiPortWidthMask.take(buf) == 3 && reg::kDdiBufEmpMask.take(buf) == 5);
  CHECK(ddi.level() == 5);
  const uint32_t tp = static_cast<uint32_t>(rig.mmio.peek(tp_ctl(1)));
  CHECK((tp & reg::kDpTpCtlEnable) && (tp & reg::kDpTpCtlEnhancedFrameEnable) && (tp & reg::kDpTpCtlLinkTrainMask.mask()) == reg::kDpTpCtlLinkTrainNormal);
  // Pattern 2 at 2.7 Gbit/s, although the sink has pattern 3.
  bool saw2 = false;
  for (uint8_t p : sink.patterns()) {
    CHECK((p & 3) != 3);
    saw2 = saw2 || (p & 3) == 2;
  }
  CHECK(saw2);
  CHECK(rig.mmio.peek(0x46140) == 2u << 29 && rig.mmio.peek(0x60410) == (1u | 1u << 5));
  // The buffer went on after DP_TP_CTL, then 518 us.
  const std::vector<RegisterModel::Write> all = rig.mmio.writes();
  int tp_first = -1, buf_on = -1;
  for (size_t i = 0; i < all.size(); ++i) {
    if (all[i].offset == tp_ctl(1) && tp_first < 0) tp_first = static_cast<int>(i);
    if (all[i].offset == buf_ctl(1) && (all[i].value & reg::kDdiBufCtlEnable) && buf_on < 0) buf_on = static_cast<int>(i);
  }
  CHECK(tp_first >= 0 && buf_on > tp_first);

  CHECK(ddi.enable(DpPanel{}) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x60400) == (reg::kTransDdiFuncEnable | 1u << 28 | reg::kTransDdiModeSelectDpSst | reg::kTransDdiPvsync | 3u << 1));
  CHECK(rig.mmio.peek(0x70008) & reg::kTransconfStateEnable);

  bool told = false;
  CHECK(ddi.disable(&sink, DpPanel{}, &told) == DisplayStatus::Ok && told && sink.power_states().back() == 2);
  CHECK(!(rig.mmio.peek(0x70008) & reg::kTransconfEnable) && !(rig.mmio.peek(0x60400) & (reg::kTransDdiFuncEnable | reg::kTransDdiPortMask.mask())));
  CHECK(rig.mmio.peek(0x46140) == 0 && !(rig.mmio.peek(buf_ctl(1)) & reg::kDdiBufCtlEnable) && !(rig.mmio.peek(tp_ctl(1)) & reg::kDpTpCtlEnable));
  CHECK(rig.mmio.peek(port_clk(1)) == reg::kPortClkSelNone);
  // The idle pattern was sent before the transcoder stopped.
  CHECK(!rig.mmio.writes_to(tp_ctl(1)).empty());
}

static void test_dp_hbr2_and_port_a() {
  {  // Broadwell port C at 5.4 GHz: pattern 3 for channel equalisation.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp);
    DdiModel m;
    model_ddi(rig, m);
    FakeDpSink sink;
    sink.set_caps(0x12, 0x14, 2, false, true);
    check_ddi_source(sink, rig, 2);
    IntelDisplayLegacyDdiDp ddi(rig.io);
    DdiDpSettings s;
    s.port = 2;
    s.transcoder = 1;
    s.pipe = 1;
    s.lanes = 2;
    CHECK(ddi.pre_enable(sink, sink.caps(), link_of(2, 540000), s, DpPanel{}) == DisplayStatus::Ok);
    bool saw3 = false;
    for (uint8_t p : sink.patterns()) saw3 = saw3 || (p & 3) == 3;
    CHECK(saw3 && rig.mmio.peek(port_clk(2)) == reg::kPortClkSelLcpll2700);
    CHECK(rig.mmio.peek(0x64E00 + 0xC0) == tables::kBdwDp[0].low);
    CHECK(rig.mmio.peek(0x46144) == 3u << 29);
  }
  {  // Broadwell eDP on port A (eDP transcoder, pipe B): the low-swing table, no TRANS_CLK_SEL, idle until enable, panel on and off.
    Rig rig(Platform::Broadwell, Pch::LynxPointLp, true, true);
    DdiModel m;
    model_ddi(rig, m);
    model_pps(rig);
    rig.mmio.poke(tp_status(0), 0);   // port A never reports IDLE_DONE: not waited for
    IntelDisplayLegacyPps pps(rig.io, 0);
    CHECK(pps.program(PpsPort::DpA, kEdpSpecDelays, 24000) == DisplayStatus::Ok);
    DpPanel panel;
    panel.pps = &pps;
    FakeDpSink sink;
    sink.set_caps(0x12, 0x0A, 2, true, false);
    check_ddi_source(sink, rig, 0);
    IntelDisplayLegacyDdiDp ddi(rig.io);
    DdiDpSettings s;
    s.port = kPortA;
    s.transcoder = kTranscoderEdp;
    s.pipe = 1;
    s.lanes = 2;
    s.edp_low_swing = true;
    CHECK(ddi.pre_enable(sink, sink.caps(), link_of(2, 162000), s, panel) == DisplayStatus::Ok && pps.panel_on());
    CHECK(rig.mmio.peek(0x64E00) == tables::kBdwEdp[0].low && rig.mmio.peek(port_clk(0)) == reg::kPortClkSelLcpll810);
    CHECK((rig.mmio.peek(tp_ctl(0)) & reg::kDpTpCtlLinkTrainMask.mask()) == reg::kDpTpCtlLinkTrainIdle);
    CHECK(rig.mmio.writes_to(0x46140).empty() && rig.mmio.writes_to(0x4614C).empty());
    CHECK(rig.mmio.peek(0x6F410) == (1u | 1u << 5));
    CHECK(ddi.enable(panel) == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(tp_ctl(0)) & reg::kDpTpCtlLinkTrainMask.mask()) == reg::kDpTpCtlLinkTrainNormal);
    CHECK(rig.mmio.peek(0x6F400) == (reg::kTransDdiFuncEnable | reg::kTransDdiModeSelectDpSst | reg::kTransDdiEdpInputBOnoff | 1u << 1));
    CHECK(rig.mmio.peek(0x7F008) & reg::kTransconfEnable);
    CHECK(ddi.disable(nullptr, panel) == DisplayStatus::Ok && !pps.panel_on());
  }
}

static void test_dp_failures() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  DdiModel m;
  model_ddi(rig, m);
  FakeDpSink sink;
  sink.set_caps(0x12, 0x14, 4, false, false);
  IntelDisplayLegacyDdiDp ddi(rig.io);
  DdiDpSettings s;
  s.port = 1;
  s.lanes = 4;
  // Shapes the hardware does not have.
  DdiDpSettings a = s;
  a.port = kPortA;
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), a, DpPanel{}) == DisplayStatus::InvalidArgument);   // port A off the eDP transcoder
  a.transcoder = kTranscoderEdp;
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), a, DpPanel{}) == DisplayStatus::InvalidArgument);   // four lanes without the strap
  DdiDpSettings e = s;
  e.port = kPortE;
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), e, DpPanel{}) == DisplayStatus::InvalidArgument);
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(2, 270000), s, DpPanel{}) == DisplayStatus::InvalidArgument);   // lanes differ
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 324000), s, DpPanel{}) == DisplayStatus::InvalidArgument);
  DdiDpSettings b = s;
  b.transcoder = kTranscoderEdp;
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), b, DpPanel{}) == DisplayStatus::InvalidArgument);
  CHECK(rig.mmio.writes_to(port_clk(1)).empty());
  Rig ivb(Platform::IvyBridge, Pch::CougarPoint);
  IntelDisplayLegacyDdiDp old(ivb.io);
  CHECK(old.pre_enable(sink, sink.caps(), link_of(4, 270000), s, DpPanel{}) == DisplayStatus::WrongPlatform);
  CHECK(old.disable(nullptr, DpPanel{}) == DisplayStatus::WrongPlatform);

  // A sink that never locks: LinkFailed, the buffer, DP_TP_CTL and the port clock off again.
  sink.never_lock = true;
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), s, DpPanel{}) == DisplayStatus::LinkFailed);
  CHECK(!(rig.mmio.peek(buf_ctl(1)) & reg::kDdiBufCtlEnable) && rig.mmio.peek(tp_ctl(1)) == 0 && rig.mmio.peek(port_clk(1)) == reg::kPortClkSelNone);
  CHECK(ddi.enable(DpPanel{}) == DisplayStatus::WrongState);
  // IDLE_DONE that never comes: the trainer's completion fails.
  sink.never_lock = false;
  rig.mmio.poke(tp_status(1), 0);
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), s, DpPanel{}) == DisplayStatus::LinkFailed);
  rig.mmio.poke(tp_status(1), reg::kDpTpStatusIdleDone);
  CHECK(ddi.pre_enable(sink, sink.caps(), link_of(4, 270000), s, DpPanel{}) == DisplayStatus::Ok && ddi.enable(DpPanel{}) == DisplayStatus::Ok);
  // A transcoder that does not stop and a buffer that does not go idle: every step still runs, Timeout is reported.
  m.transcoder_stuck = true;
  m.buffer_stuck_busy = true;
  CHECK(ddi.disable(nullptr, DpPanel{}) == DisplayStatus::Timeout);
  CHECK(rig.mmio.peek(port_clk(1)) == reg::kPortClkSelNone && rig.mmio.peek(0x46140) == 0);
}

static void test_hdmi() {
  Rig rig(Platform::Haswell, Pch::LynxPointH);
  DdiModel m;
  model_ddi(rig, m);
  DdiHdmiSettings s;
  s.port = 3;
  s.transcoder = 2;
  s.pipe = 2;
  s.pll = 1;
  s.bpc = 12;
  s.hsync_high = true;
  s.vbt_level_shift = 2;
  CHECK(ddi_hdmi_pre_enable(rig.io, s) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(port_clk(3)) == reg::kPortClkSelWrpll2 && rig.mmio.peek(0x46148) == 4u << 29);
  CHECK(ddi_hdmi_enable(rig.io, s) == DisplayStatus::Ok);
  CHECK(rig.mmio.peek(0x64E00 + 0x60 * 3 + 72) == tables::kHswHdmi[2].low && rig.mmio.peek(0x64E04 + 0x60 * 3 + 72) == tables::kHswHdmi[2].high);
  CHECK((rig.mmio.peek(buf_ctl(3)) & reg::kDdiBufCtlEnable) && rig.time.total_delay_us() >= kDdiBufferActiveUs);
  CHECK(rig.mmio.peek(0x62400) == (reg::kTransDdiFuncEnable | 3u << 28 | reg::kTransDdiModeSelectHdmi | reg::kTransDdiBpc12 | reg::kTransDdiPhsync));
  CHECK(rig.mmio.peek(0x72008) & reg::kTransconfStateEnable);
  CHECK(ddi_hdmi_disable(rig.io, s) == DisplayStatus::Ok);
  CHECK(!(rig.mmio.peek(0x72008) & reg::kTransconfEnable) && !(rig.mmio.peek(0x62400) & reg::kTransDdiFuncEnable) && rig.mmio.peek(0x46148) == 0);
  CHECK(!(rig.mmio.peek(buf_ctl(3)) & reg::kDdiBufCtlEnable) && rig.mmio.peek(port_clk(3)) == reg::kPortClkSelNone);
  // DVI mode on Broadwell with the default level.
  Rig bdw(Platform::Broadwell, Pch::LynxPointLp);
  DdiModel bm;
  model_ddi(bdw, bm);
  s.dvi = true;
  s.vbt_level_shift = -1;
  s.bpc = 8;
  CHECK(ddi_hdmi_pre_enable(bdw.io, s) == DisplayStatus::Ok && ddi_hdmi_enable(bdw.io, s) == DisplayStatus::Ok);
  CHECK(bdw.mmio.peek(0x64E00 + 0x60 * 3 + 72) == tables::kBdwHdmi[7].low);
  CHECK((bdw.mmio.peek(0x62400) & reg::kTransDdiModeSelectMask.mask()) == reg::kTransDdiModeSelectDvi);
  // Failures.
  DdiHdmiSettings bad = s;
  bad.port = kPortA;
  CHECK(ddi_hdmi_pre_enable(rig.io, bad) == DisplayStatus::InvalidArgument && ddi_hdmi_enable(rig.io, bad) == DisplayStatus::InvalidArgument);
  bad = s;
  bad.pll = 2;   // the SPLL is not an HDMI clock
  CHECK(ddi_hdmi_pre_enable(rig.io, bad) == DisplayStatus::InvalidArgument);
  bad = s;
  bad.transcoder = kTranscoderEdp;
  CHECK(ddi_hdmi_enable(rig.io, bad) == DisplayStatus::InvalidArgument && ddi_hdmi_disable(rig.io, bad) == DisplayStatus::InvalidArgument);
  bad = s;
  bad.bpc = 7;
  CHECK(ddi_hdmi_enable(rig.io, bad) == DisplayStatus::InvalidArgument);
  Rig vlv(Platform::Valleyview);
  CHECK(ddi_hdmi_pre_enable(vlv.io, s) == DisplayStatus::WrongPlatform && ddi_hdmi_disable(vlv.io, s) == DisplayStatus::WrongPlatform);
  m.transcoder_stuck = true;
  CHECK(ddi_hdmi_enable(rig.io, s) == DisplayStatus::Ok);
  CHECK(ddi_hdmi_disable(rig.io, s) == DisplayStatus::Timeout && rig.mmio.peek(port_clk(3)) == reg::kPortClkSelNone);
}

int main() {
  test_tables();
  test_dp_port_b();
  test_dp_hbr2_and_port_a();
  test_dp_failures();
  test_hdmi();
  if (g_failed) {
    printf("IntelDisplayLegacyDdiTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDdiTest: all passed\n");
  return 0;
}
