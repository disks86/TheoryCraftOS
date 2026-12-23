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

// DP MST (12.5.5) on a register model with a sink model: PBN and time slots, where MST is offered, two streams on a Tiger Lake port
// (the port with the first, slots and VC ids, the sink's payload table, TRANS_DDI_FUNC_CTL in MST mode with the master, ACT, the
// FEC stall bit), the ADL-P CHICKEN_MISC_3 workarounds, the master going last, the last stream taking the port down, and failures
// (no slots, ACT never sent, the sink never handles ACT, a busy transcoder, a port that does not train).
#include <stdint.h>
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklMst.hpp"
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

DisplayInfo info_for(uint16_t id, uint8_t version, Stepping stepping = Stepping{}) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, stepping, &info);
  CHECK(ok);
  info.stepping = stepping;
  return info;
}

struct Machine {
  RegisterModel r{"display", 0x200000};
  FakeDriverTime time;
  bool act_stuck = false;
  void setup(uint8_t port, uint32_t tp_ctl) {
    const uint32_t buf = reg::DdiBufCtl(port);
    r.define(buf).reset_value(kIdle).on_write([=, this](uint64_t v) { r.poke(buf, (v & ~uint64_t(kIdle)) | ((v & kEnable) ? 0u : kIdle)); });
    const uint32_t status = tp_ctl + 4;
    r.define(tp_ctl).on_write([=, this](uint64_t v) {
      uint64_t s = r.peek(status) & ~uint64_t((1u << 25) | (1u << 28));
      if (((v >> 8) & 7u) == 2) s |= 1u << 25;
      if (v & (1u << 30)) s |= 1u << 28;
      r.poke(status, s);
    });
    r.define(status).write_one_to_clear(1u << 24).read_only(~uint64_t(1u << 24));
    // VC payload changes of any transcoder's TRANS_DDI_FUNC_CTL send an ACT.
    for (uint32_t t : {0x60400u, 0x61400u, 0x62400u, 0x63400u}) {
      r.define(t).on_write([=, this](uint64_t) {
        if (!act_stuck) r.poke(status, r.peek(status) | (1u << 24));
      });
    }
  }
};

struct PortHooks final : IDdiHooks {
  std::vector<std::string> calls;
  bool step(const char* n) {
    calls.push_back(n);
    return true;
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
};

struct StreamHooks final : IMstStreamHooks {
  std::vector<std::string> calls;
  std::vector<uint32_t> slots;
  bool refuse_transcoder = false;
  bool trans_clock(uint8_t t, bool on) override {
    calls.push_back(std::string(on ? "tclk+" : "tclk-") + char('A' + t));
    return true;
  }
  bool m_n(uint8_t, uint32_t s) override {
    slots.push_back(s);
    return true;
  }
  bool vrr(uint8_t t, bool on) override {
    calls.push_back(std::string(on ? "vrr+" : "vrr-") + char('A' + t));
    return true;
  }
  bool transcoder_enable(uint8_t t) override {
    calls.push_back(std::string("trans+") + char('A' + t));
    return !refuse_transcoder;
  }
  void transcoder_disable(uint8_t t) override { calls.push_back(std::string("trans-") + char('A' + t)); }
};

void test_math() {
  // 1080p60 (148.5 MHz) at 24 bpp: 148.5 x 3 x 64/54 x 1.006 = 531.1 -> 532.
  CHECK(dp_pbn(148500, 24 * 16, false) == 532);
  CHECK(dp_pbn(148500, 24 * 16, true) > 532 && dp_pbn(148500, 24 * 16, true) < 550);
  CHECK(dp_pbn(533250, 30 * 16, false) == 2385);   // 4K60 reduced blanking, 10 bpc
  // HBR2 x4: 2160 MB/s, 40 PBN per slot: 532 -> 14 slots. UHBR10 x4: 4848.5 MB/s, about 89.8 PBN per slot -> 6.
  CHECK(dp_mst_slots(532, 540000, 4) == 14 && dp_mst_slots(532, 1000000, 4) == 6 && dp_mst_slots(532, 0, 4) == 0);
  CHECK(dp_mst_slots(40, 540000, 4) == 1 && dp_mst_slots(41, 540000, 4) == 2);
  const DisplayInfo skl = info_for(0x1916, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12);
  CHECK(!mst_allowed(skl, kPortA, DdiOutput::Dp) && !mst_allowed(skl, kPortE, DdiOutput::Dp) && mst_allowed(skl, kPortB, DdiOutput::Dp));
  CHECK(mst_allowed(icl, kPortE, DdiOutput::Dp) && mst_allowed(tgl, kPortA, DdiOutput::Dp) && !mst_allowed(tgl, kPortA, DdiOutput::Edp));
  CHECK(mst_status_name(MstStatus::SinkAct)[0] != '?' && mst_status_name(MstStatus::DscInterface)[0] != '?');
  // The 72-bit DSC-to-DP interface (12.5.5): 5120x2880 at 995.59 MHz on UHBR10 carries 21 bpp; 6016x3384 at 1357.23 MHz on UHBR20
  // 31 bpp; no cap on 8b/10b, without DSC or from version 20.
  const DisplayInfo mtl = info_for(0x7D55, 14), lnl = info_for(0x6420, 20);
  CHECK(mst_dpt_max_bpp_x16(mtl, 1000000, 995590, true) == 21 * 16 && mst_dpt_max_bpp_x16(mtl, 2000000, 1357230, true) == 31 * 16);
  CHECK(mst_dpt_max_bpp_x16(mtl, 1350000, 148500, true) == 192 * 16);
  CHECK(mst_dpt_max_bpp_x16(mtl, 810000, 995590, true) == 0 && mst_dpt_max_bpp_x16(mtl, 1000000, 995590, false) == 0);
  CHECK(mst_dpt_max_bpp_x16(lnl, 1000000, 995590, true) == 0 && mst_dpt_max_bpp_x16(tgl, 1000000, 0, true) == 0);
}

DpPortConfig port_config(const DisplayInfo& info, FakeIntelDisplaySklDpSink& sink, uint8_t port, bool fec) {
  DpPortConfig c;
  c.link.port = port, c.link.transcoder = kTranscoderA, c.link.mst = true, c.link.lanes = 4;
  DdiPortConfig d;
  d.port = port, d.lanes = 4, d.port_clock = 540000;
  CHECK(ddi_buf_ctl_value(info, d, &c.link.buf_ctl));
  c.func.transcoder = kTranscoderA, c.func.port = port, c.func.mode = DdiMode::DpMst, c.func.lanes = 4, c.func.mst_master = kTranscoderA;
  c.port_clock = 540000;
  c.fec = fec;
  c.training.port_clock = 540000, c.training.lanes = 4;
  sink.dp14();
  sink.dpcd[0x021] = 1;
  CHECK(read_sink_caps(sink, false, &c.sink));
  return c;
}

MstStream stream(uint8_t t, uint32_t clock) {
  MstStream s;
  s.transcoder = t, s.pixel_clock_khz = clock;
  return s;
}

void test_two_streams() {
  Machine m;
  const DisplayInfo tgl = info_for(0x9A49, 12);
  m.setup(kPortB, 0x60540);
  FakeIntelDisplaySklDpSink sink;
  const DpPortConfig c = port_config(tgl, sink, kPortB, true);
  IntelDisplaySklDdi ddi(m.r, m.time, tgl, nullptr);
  IntelDisplaySklSignalLevels levels(m.r, tgl, nullptr);
  IntelDisplaySklDpPort port(ddi, levels, sink, m.time, tgl);
  IntelDisplaySklMst mst(m.r, ddi, port, sink, m.time, tgl);
  const BufTransView table = buf_trans_view(BufTransTable::TglComboPhyTransDpHbr2);
  SignalLevelRequest base;
  base.port = kPortB, base.port_clock = 540000;
  PortHooks ph;
  StreamHooks sh;
  const MstStatus first = mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderA, 148500), sh);
  if (first != MstStatus::Ok) printf("first stream: %s\n", mst_status_name(first));
  CHECK(first == MstStatus::Ok);
  // The port came up: MSTM_CTRL before training, DP_TP_CTL in MST mode, buffer on.
  CHECK(sink.writes_to(dpcd::kMstmCtrl) == std::vector<uint8_t>{0x07} && (m.r.peek(0x60540) & (1u << 27)) && (m.r.peek(reg::DdiBufCtl(kPortB)) & kEnable));
  uint8_t start = 0, count = 0;
  CHECK(mst.stream_slots(kTranscoderA, &start, &count) && start == 1 && count == 14);   // slot 0 is the MTP header
  CHECK(sink.payload_writes.size() == 1 && sink.payload_writes[0] == (std::vector<uint8_t>{1, 1, 14}) && sh.slots == std::vector<uint32_t>{14});
  const uint32_t func_a = uint32_t(m.r.peek(0x60400));
  CHECK((func_a & kEnable) && (func_a & (1u << 8)) && ((func_a >> 24) & 7) == 3 && ((func_a >> 27) & 0xF) == kPortB + 1u);
  // 12+: the master's clock is the port's, no stream clock for A; the FEC stall bit in CHICKEN_TRANS A.
  CHECK(sh.calls == (std::vector<std::string>{"vrr+A", "trans+A"}) && (m.r.peek(0x420C0) & (1u << 23)));
  // The second stream: its own clock, slots after the first, VC id 2, the master in its transport select.
  CHECK(mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderB, 148500), sh) == MstStatus::Ok);
  CHECK(mst.stream_slots(kTranscoderB, &start, &count) && start == 15 && count == 14 && mst.stream_count() == 2);
  CHECK(sink.payload_writes.back() == (std::vector<uint8_t>{2, 15, 14}) && sh.calls[2] == "tclk+B");
  const uint32_t func_b = uint32_t(m.r.peek(0x61400));
  CHECK((func_b & kEnable) && ((func_b >> 10) & 3) == kTranscoderA && ((func_b >> 24) & 7) == 3);
  CHECK(sink.writes_to(dpcd::kMstmCtrl).size() == 1);   // the port was not brought up again
  // The same transcoder twice; the master may not go first.
  CHECK(mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderB, 148500), sh) == MstStatus::Busy);
  CHECK(mst.disable_stream(c, ph, kTranscoderA, sh) == MstStatus::Busy);
  // A stream that does not fit.
  CHECK(mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderC, 1200000), sh) == MstStatus::NoSlots);
  // B off: its slots free, payload removed, ACT, clock off; A off: the port goes down.
  sh.calls.clear();
  CHECK(mst.disable_stream(c, ph, kTranscoderB, sh) == MstStatus::Ok && mst.stream_count() == 1);
  CHECK(sink.payload_writes.back() == (std::vector<uint8_t>{2, 0, 0}) && m.r.peek(0x61400) == 0 && sh.calls.back() == "tclk-B");
  CHECK(mst.slot_mask() == (((uint64_t{1} << 14) - 1u) << 1 | 1u));
  ph.calls.clear();
  CHECK(mst.disable_stream(c, ph, kTranscoderA, sh) == MstStatus::Ok && mst.stream_count() == 0 && mst.slot_mask() == 0);
  CHECK(!(m.r.peek(reg::DdiBufCtl(kPortB)) & kEnable) && sink.writes_to(dpcd::kMstmCtrl).back() == 0 && m.r.peek(0x60400) == 0);
  CHECK(mst.disable_stream(c, ph, kTranscoderA, sh) == MstStatus::NotFound);
}

void test_failures() {
  const DisplayInfo tgl = info_for(0x9A49, 12);
  const BufTransView table = buf_trans_view(BufTransTable::TglComboPhyTransDpHbr2);
  SignalLevelRequest base;
  base.port = kPortB, base.port_clock = 540000;
  // ACT never sent: the stream is undone and the port goes down again.
  {
    Machine m;
    m.setup(kPortB, 0x60540);
    m.act_stuck = true;
    FakeIntelDisplaySklDpSink sink;
    const DpPortConfig c = port_config(tgl, sink, kPortB, false);
    IntelDisplaySklDdi ddi(m.r, m.time, tgl, nullptr);
    IntelDisplaySklSignalLevels levels(m.r, tgl, nullptr);
    IntelDisplaySklDpPort port(ddi, levels, sink, m.time, tgl);
    IntelDisplaySklMst mst(m.r, ddi, port, sink, m.time, tgl);
    PortHooks ph;
    StreamHooks sh;
    CHECK(mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderA, 148500), sh) == MstStatus::Act);
    CHECK(mst.stream_count() == 0 && mst.slot_mask() == 0 && !(m.r.peek(reg::DdiBufCtl(kPortB)) & kEnable) && m.r.peek(0x60400) == 0);
    CHECK(sink.payload_writes.back() == (std::vector<uint8_t>{1, 0, 0}));
    // The sink never handles ACT.
    m.act_stuck = false;
    sink.act_handles = false;
    CHECK(mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderA, 148500), sh) == MstStatus::SinkAct);
    sink.act_handles = true;
    sh.refuse_transcoder = true;
    CHECK(mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderA, 148500), sh) == MstStatus::Transcoder);
    sh.refuse_transcoder = false;
    // A DSC stream over the 72-bit interface cap on UHBR10: refused before anything is touched.
    {
      DpPortConfig u = c;
      u.port_clock = 1000000, u.link.uhbr = true;
      MstStream big = stream(kTranscoderA, 995590);
      big.dsc = true, big.bpp_x16 = 22 * 16;
      const size_t writes = m.r.writes_to(reg::DdiBufCtl(kPortB)).size();
      CHECK(mst.enable_stream(u, table, base, ph, nullptr, big, sh) == MstStatus::DscInterface);
      CHECK(mst.stream_count() == 0 && m.r.writes_to(reg::DdiBufCtl(kPortB)).size() == writes);
    }
    // The port does not train.
    sink.hops[0].never_cr = true;
    CHECK(mst.enable_stream(c, table, base, ph, nullptr, stream(kTranscoderA, 148500), sh) == MstStatus::Port);
    // Not MST / eDP.
    DpPortConfig sst = c;
    sst.link.mst = false;
    CHECK(mst.enable_stream(sst, table, base, ph, nullptr, stream(kTranscoderA, 148500), sh) == MstStatus::NotAllowed);
  }
  // ADL-P E0: the CHICKEN_MISC_3 bits of the transcoder with FEC, cleared on disable.
  {
    const DisplayInfo adlp = info_for(0x46A6, 13, step('E', 0));
    Machine m;
    m.setup(kPortA, 0x60540);
    FakeIntelDisplaySklDpSink sink;
    const DpPortConfig c = port_config(adlp, sink, kPortA, true);
    IntelDisplaySklDdi ddi(m.r, m.time, adlp, nullptr);
    IntelDisplaySklSignalLevels levels(m.r, adlp, nullptr);
    IntelDisplaySklDpPort port(ddi, levels, sink, m.time, adlp);
    IntelDisplaySklMst mst(m.r, ddi, port, sink, m.time, adlp);
    PortHooks ph;
    StreamHooks sh;
    SignalLevelRequest b = base;
    b.port = kPortA;
    CHECK(mst.enable_stream(c, buf_trans_view(BufTransTable::AdlpComboPhyTransDpHbr2Hbr3), b, ph, nullptr, stream(kTranscoderA, 148500), sh) ==
          MstStatus::Ok);
    CHECK(m.r.peek(reg::kChickenMisc3) == (reg::DpMstFecBsJitterWa(0) | reg::DpMstDptDptpAlignWa(0)));
    CHECK(mst.disable_stream(c, ph, kTranscoderA, sh) == MstStatus::Ok && m.r.peek(reg::kChickenMisc3) == 0);
  }
}

}  // namespace

int main() {
  test_math();
  test_two_streams();
  test_failures();
  if (g_failed != 0) {
    printf("IntelDisplaySklMstTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklMstTest: all passed\n");
  return 0;
}
