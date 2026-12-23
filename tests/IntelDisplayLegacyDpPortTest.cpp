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

// The pre-DDI DisplayPort ports (DisplayLegacy.md sections 12.4 to 12.7, 12.21) against register models and a DP sink that only locks
// when the port really sends the pattern and drives the levels: the layouts and registers per chip, the source drive limits, the level
// and pattern fields, the port value per layout, TRANS_DP_CTL, the eDP PLL (with Ironlake's vblank wait), the Valleyview PPS kick with
// its temporary PLL, link training on G4x, Ibex Peak, port A and Valleyview (with the PHY levels on the sideband), the link fallback, and
// the failure paths: a sink that never locks (the port and panel turned off), a lane wait that times out, a port A without its PLL, a
// disabled sink, a busy sideband, and settings the register cannot hold.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeIntelDisplayLegacyDpSink.hpp"
#include "FakeIntelDisplayLegacyRig.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyDpPort.hpp"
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

static constexpr uint32_t kDpBReg = 0x64100, kPchDpBReg = 0xE4100, kDpAReg = 0x64000, kVlvDpBReg = 0x1E4100;

// The PCH panel power sequencer at `base`: PP_STATUS follows the power request at once.
static void model_pps(Rig& rig, uint64_t base) {
  rig.mmio.define(base + 4).on_write([&rig, base](uint64_t v) { rig.mmio.poke(base, (v & 1u) ? 0x80000008u : 0u); });
}

// The sink checks the source's pattern field and level fields on the port register (G4x/IBX layout: 29:28, 27:25, 24:22): the levels
// driven must be the ones TRAINING_LANEx_SET announces, so a source that cannot drive what it announces does not lock.
static void check_g4x_source(FakeDpSink& sink, Rig& rig, uint32_t reg) {
  sink.source_ok = [&rig, reg](uint8_t pattern, uint8_t lane_set) {
    const uint32_t v = static_cast<uint32_t>(rig.mmio.peek(reg));
    if (!(v & reg::kDpPortEn)) return false;
    if (pattern != 0 && ((v >> 28) & 3) != pattern - 1u) return false;
    return ((v >> 25) & 7) == (lane_set & 3u) && ((v >> 22) & 7) == ((lane_set >> 3) & 3u);
  };
}

static DpLinkConfig link_of(uint32_t lanes, uint32_t rate) {
  DpLinkConfig c;
  c.lanes = lanes;
  c.rate_khz = rate;
  return c;
}

static void test_fields() {
  const Chip g45 = make_chip(Platform::G45, Pch::None, false, false);
  const Chip snb = make_chip(Platform::SandyBridge, Pch::CougarPoint, true, false);
  const Chip ilk = make_chip(Platform::Ironlake, Pch::IbexPeak, true, false);
  const Chip ivb = make_chip(Platform::IvyBridge, Pch::CougarPoint, true, false);
  const Chip vlv = make_chip(Platform::Valleyview, Pch::None, true, false);
  const Chip chv = make_chip(Platform::Cherryview, Pch::None, true, false);
  CHECK(*dp_port_layout(g45, kPortB) == DpPortLayout::G4x && !dp_port_layout(g45, kPortA));
  CHECK(*dp_port_layout(ilk, kPortA) == DpPortLayout::IlkPortA && *dp_port_layout(ilk, kPortC) == DpPortLayout::Ibx);
  CHECK(*dp_port_layout(snb, kPortA) == DpPortLayout::SnbPortA && *dp_port_layout(snb, kPortD) == DpPortLayout::Cpt);
  CHECK(*dp_port_layout(ivb, kPortA) == DpPortLayout::IvbPortA);
  CHECK(*dp_port_layout(vlv, kPortB) == DpPortLayout::Vlv && !dp_port_layout(vlv, kPortD) && *dp_port_layout(chv, kPortD) == DpPortLayout::Chv);
  CHECK(!dp_port_layout(make_chip(Platform::Haswell, Pch::LynxPointH, false, false), kPortB));
  CHECK(dp_port_register(g45, kPortC)->offset == 0x64200 && dp_port_register(ilk, kPortB)->offset == kPchDpBReg);
  CHECK(dp_port_register(ivb, kPortA)->offset == kDpAReg && dp_port_register(vlv, kPortB)->offset == kVlvDpBReg);
  CHECK(dp_port_register(chv, kPortD)->offset == 0x1E4300);

  // Source limits: 2/2 on G4x and CPU port A, 3/3 on the PCH and PHY ports.
  CHECK(dp_drive_limits(DpPortLayout::G4x).max_swing == 2 && dp_drive_limits(DpPortLayout::IvbPortA).max_pre_emphasis == 2);
  CHECK(dp_drive_limits(DpPortLayout::Cpt).max_swing == 3 && dp_drive_limits(DpPortLayout::Vlv).max_pre_emphasis == 3);
  const DpDrive c1 = clamp_dp_drive(DpPortLayout::G4x, 0x03 | 0x18);   // swing 3, pre 3
  CHECK(c1.swing == 1 && c1.pre_emphasis == 2);
  const DpDrive c2 = clamp_dp_drive(DpPortLayout::Ibx, 0x03);
  CHECK(c2.swing == 3 && c2.pre_emphasis == 0);
  const DpDrive c3 = clamp_dp_drive(DpPortLayout::Ibx, 0x02 | 0x10);   // swing 2, pre 2: the sum is held to 3
  CHECK(c3.swing == 1 && c3.pre_emphasis == 2);

  CHECK(dp_drive_bits(DpPortLayout::G4x, DpDrive{2, 1}) == (reg::kDpVoltage08 | reg::kDpPreEmphasis35));
  CHECK(dp_drive_bits(DpPortLayout::SnbPortA, DpDrive{1, 1}) == 0x39u << 22 && dp_drive_bits(DpPortLayout::IvbPortA, DpDrive{2, 1}) == 0x3Eu << 22);
  CHECK(snb_port_a_code(DpDrive{0, 1}) == 0x01 && snb_port_a_code(DpDrive{3, 0}) == 0x38 && ivb_port_a_code(DpDrive{0, 0}) == 0x24);
  CHECK(dp_drive_bits(DpPortLayout::Vlv, DpDrive{1, 1}) == 0 && dp_drive_mask(DpPortLayout::Chv) == 0);
  CHECK(dp_drive_mask(DpPortLayout::IvbPortA) == 0x3Fu << 22);
  CHECK(dp_pattern_bits(DpPortLayout::G4x, DpTrainPattern::Pattern2) == reg::kDpLinkTrainPat2);
  CHECK(dp_pattern_bits(DpPortLayout::Cpt, DpTrainPattern::Idle) == reg::kDpLinkTrainPatIdleCpt);
  CHECK(dp_pattern_bits(DpPortLayout::IvbPortA, DpTrainPattern::Normal) == reg::kDpLinkTrainOffCpt && dp_pattern_mask(DpPortLayout::Ibx) == 3u << 28);

  DpPortSettings s;
  s.pipe = 1;
  s.lanes = 4;
  s.enhanced_framing = true;
  s.hsync_high = true;
  s.limited_range = true;
  s.audio = true;
  // G4x: kept DP_DETECTED, width, audio, range, sync, normal pattern, framing, pipe B.
  CHECK(*dp_port_value(DpPortLayout::G4x, 0xFFFFFFFFu, s) ==
        (reg::kDpDetected | 3u << 19 | reg::kDpAudioOutputEnable | reg::kDpColorRange16235 | reg::kDpSyncHsHigh | reg::kDpLinkTrainOff |
         reg::kDpEnhancedFraming | reg::kDpPipeSelMask));
  // Ibex Peak has no range bit.
  CHECK((*dp_port_value(DpPortLayout::Ibx, 0, s) & reg::kDpColorRange16235) == 0);
  // Cougar Point: sync, framing and pipe live in TRANS_DP_CTL.
  CHECK(*dp_port_value(DpPortLayout::Cpt, 0, s) == (3u << 19 | reg::kDpAudioOutputEnable | reg::kDpLinkTrainOffCpt));
  // Ivy Bridge port A keeps the eDP PLL bits and selects the pipe in 30:29.
  s.pipe = 2;
  CHECK(*dp_port_value(DpPortLayout::IvbPortA, reg::kEdpPllEnable | reg::kEdpPllFreq162MHZ, s) ==
        (reg::kEdpPllEnable | reg::kEdpPllFreq162MHZ | 3u << 19 | reg::kDpAudioOutputEnable | reg::kDpSyncHsHigh | reg::kDpLinkTrainOffCpt |
         reg::kDpEnhancedFraming | 2u << 29));
  CHECK((*dp_port_value(DpPortLayout::Chv, 0, s) & reg::kDpPipeSelMaskChv.mask()) == 2u << 16);
  CHECK(!dp_port_value(DpPortLayout::G4x, 0, s));   // pipe C on a two-pipe select
  s.pipe = 0;
  s.lanes = 3;
  CHECK(!dp_port_value(DpPortLayout::G4x, 0, s));

  // TRANS_DP_CTL.
  CHECK(*cpt_trans_dp_ctl(kPortC, 10, true, false, true) ==
        (reg::kTransDpOutputEnable | reg::kTransDpPortSelMask.place(1) | reg::kTransDpBpc10 | reg::kTransDpEnhFraming | reg::kTransDpVsyncActiveHigh));
  CHECK(!cpt_trans_dp_ctl(kPortA, 8, false, false, false) && !cpt_trans_dp_ctl(kPortB, 7, false, false, false));
  {
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    CHECK(cpt_trans_dp_enable(rig.io, 1, *cpt_trans_dp_ctl(kPortD, 8, false, true, true)) == DisplayStatus::Ok);
    CHECK(rig.mmio.peek(0xE1300) == *cpt_trans_dp_ctl(kPortD, 8, false, true, true));
    CHECK(cpt_trans_dp_disable(rig.io, 1) == DisplayStatus::Ok);
    CHECK((rig.mmio.peek(0xE1300) & reg::kTransDpOutputEnable) == 0 && reg::kTransDpPortSelMask.take(static_cast<uint32_t>(rig.mmio.peek(0xE1300))) == 3);
    CHECK(cpt_trans_dp_enable(rig.io, 3, 0) == DisplayStatus::InvalidArgument);
    Rig ilk_rig(Platform::Ironlake, Pch::IbexPeak);
    CHECK(cpt_trans_dp_enable(ilk_rig.io, 0, 0) == DisplayStatus::WrongPlatform);
  }
}

static void test_edp_pll_and_vblank() {
  {  // Ivy Bridge at 1.62 GHz: frequency, 500 us, enable, 200 us.
    Rig rig(Platform::IvyBridge, Pch::CougarPoint);
    rig.mmio.poke(kDpAReg, reg::kDpDetected);
    CHECK(edp_pll_enable(rig.io, 0, 162000) == DisplayStatus::Ok && edp_pll_enabled(rig.io));
    const std::vector<uint64_t> w = rig.mmio.writes_to(kDpAReg);
    CHECK(w.size() == 2 && w[0] == (reg::kDpDetected | reg::kEdpPllFreq162MHZ) && w[1] == (w[0] | reg::kEdpPllEnable));
    CHECK(rig.time.total_delay_us() == 700);
    CHECK(edp_pll_disable(rig.io) == DisplayStatus::Ok && !edp_pll_enabled(rig.io) && (rig.mmio.peek(kDpAReg) & reg::kEdpPllFreq162MHZ));
    // Refused with the port or the pipe running, and at an unknown rate.
    rig.mmio.poke(0x70008, reg::kTransconfEnable);
    CHECK(edp_pll_enable(rig.io, 0, 270000) == DisplayStatus::WrongState);
    CHECK(edp_pll_enable(rig.io, 1, 540000) == DisplayStatus::InvalidArgument);
    Rig hsw(Platform::Haswell, Pch::LynxPointH);
    CHECK(edp_pll_enable(hsw.io, 0, 270000) == DisplayStatus::WrongPlatform);
  }
  {  // Ironlake: a vblank on the other pipe (B, running) between the two writes.
    Rig rig(Platform::Ironlake, Pch::IbexPeak);
    rig.mmio.poke(0x71008, reg::kTransconfEnable | reg::kTransconfStateEnable);
    rig.mmio.poke(0x71040, 7);
    rig.time.at(1500, [&] { rig.mmio.poke(0x71040, 8); });
    CHECK(edp_pll_enable(rig.io, 0, 270000) == DisplayStatus::Ok && rig.time.now_us() >= 1500);
    CHECK(rig.mmio.writes_to(kDpAReg).size() == 2);
    // A frame counter that never moves: Timeout, the PLL left off.
    Rig stuck(Platform::Ironlake, Pch::IbexPeak);
    stuck.mmio.poke(0x71008, reg::kTransconfStateEnable);
    CHECK(edp_pll_enable(stuck.io, 0, 270000) == DisplayStatus::Timeout && !edp_pll_enabled(stuck.io));
    CHECK(stuck.time.now_us() >= kVblankWaitTimeoutUs);
    // A pipe that is off has no vblank to wait for.
    CHECK(wait_vblank_if_active(stuck.io, 0) == DisplayStatus::Ok && wait_vblank_if_active(stuck.io, 2) == DisplayStatus::InvalidArgument);
  }
}

static void test_vlv_pps() {
  VlvPpsAllocator a;
  CHECK(*a.acquire(kPortC) == 0 && *a.acquire(kPortB) == 1 && *a.acquire(kPortC) == 0 && !a.acquire(kPortD));
  a.release(kPortC);
  CHECK(!a.instance_of(kPortC) && *a.instance_of(kPortB) == 1 && *a.acquire(kPortC) == 0);
  {  // The pipe's PLL runs: three port writes only.
    Rig rig(Platform::Valleyview);
    rig.mmio.poke(0x186018, reg::kDpllVcoEnable);
    rig.mmio.poke(kVlvDpBReg, reg::kDpDetected);
    CHECK(vlv_pps_kick(rig.io, kPortB, 1, nullptr, nullptr) == DisplayStatus::Ok);
    const uint32_t v = reg::kDpDetected | reg::kDpLinkTrainPat1 | reg::kDpPipeSelMask;
    const std::vector<uint64_t> w = rig.mmio.writes_to(kVlvDpBReg);
    CHECK(w.size() == 3 && w[0] == v && w[1] == (v | reg::kDpPortEn) && w[2] == v);
    CHECK(rig.mmio.writes_to(0x186018).empty());
  }
  {  // The PLL is off: a temporary 1.62 GHz PLL around the writes.
    Rig rig(Platform::Valleyview);
    rig.mmio.define(0x186014).on_write([&rig](uint64_t v) {
      rig.mmio.poke(0x186014, (v & reg::kDpllVcoEnable) ? (v | reg::kDpllLockVlv) : (v & ~uint64_t{reg::kDpllLockVlv}));
    });
    CHECK(vlv_pps_kick(rig.io, kPortC, 0, nullptr, nullptr) == DisplayStatus::Ok);
    const std::vector<uint64_t> pll = rig.mmio.writes_to(0x186014);
    CHECK(pll.size() >= 3 && (pll[pll.size() - 2] & reg::kDpllVcoEnable) && !(pll.back() & reg::kDpllVcoEnable));
    CHECK(rig.mmio.writes_to(0x1E4200).size() == 3 && !rig.boxes.iosf_requests().empty());
  }
  {  // Failures.
    Rig rig(Platform::Valleyview);
    rig.mmio.poke(kVlvDpBReg, reg::kDpPortEn);
    CHECK(vlv_pps_kick(rig.io, kPortB, 0, nullptr, nullptr) == DisplayStatus::WrongState);
    CHECK(vlv_pps_kick(rig.io, kPortC, 2, nullptr, nullptr) == DisplayStatus::InvalidArgument);
    Rig chv(Platform::Cherryview);
    CHECK(vlv_pps_kick(chv.io, kPortB, 0, nullptr, nullptr) == DisplayStatus::InvalidArgument);
    Rig snb(Platform::SandyBridge, Pch::CougarPoint);
    CHECK(vlv_pps_kick(snb.io, kPortB, 0, nullptr, nullptr) == DisplayStatus::WrongPlatform);
    // The temporary PLL never locks: Timeout, no port writes.
    Rig nolock(Platform::Valleyview);
    CHECK(vlv_pps_kick(nolock.io, kPortB, 0, nullptr, nullptr) == DisplayStatus::Timeout && nolock.mmio.writes_to(kVlvDpBReg).empty());
  }
  {  // Cherryview pipe B with its PLL running and the CL2 override free: nothing to take.
    Rig rig(Platform::Cherryview);
    rig.mmio.poke(0x186018, reg::kDpllVcoEnable);
    ChvPhyControl control;
    ChvDpllMdShadow shadow;
    CHECK(vlv_pps_kick(rig.io, kPortB, 1, &control, &shadow) == DisplayStatus::Ok && control.value() == 0);
    const std::vector<uint64_t> w = rig.mmio.writes_to(kVlvDpBReg);
    CHECK(w.size() == 3 && (w[0] & reg::kDpPipeSelMaskChv.mask()) == 1u << 16);
  }
}

static void test_g4x_training() {
  {  // G45 port B, two lanes at 2.7 GHz: the sink asks for swing 2 then pre-emphasis 1.
    Rig rig(Platform::G45);
    rig.mmio.poke(kDpBReg, reg::kDpDetected);
    FakeDpSink sink;
    sink.set_caps(0x11, 0x0A, 2, true, true);
    sink.cr_swing = 2;
    sink.eq_pre = 1;
    check_g4x_source(sink, rig, kDpBReg);
    IntelDisplayLegacyDpPort port(rig.io, kPortB);
    CHECK(port.exists() && port.detected() && !port.enabled() && port.layout() == DpPortLayout::G4x);
    DpPortSettings s;
    s.lanes = 2;
    s.enhanced_framing = true;
    CHECK(port.prepare(s) == DisplayStatus::Ok);
    CHECK(rig.mmio.writes_to(kDpBReg).empty());   // prepare writes nothing
    DpLinkTrainer::Outcome outcome;
    CHECK(port.enable(sink, sink.caps(), link_of(2, 270000), DpPanel{}, &outcome) == DisplayStatus::Ok && outcome.trained());
    const uint32_t v = static_cast<uint32_t>(rig.mmio.peek(kDpBReg));
    CHECK((v & reg::kDpPortEn) && (v & reg::kDpLinkTrainMask.mask()) == reg::kDpLinkTrainOff && ((v >> 25) & 7) == 2 && ((v >> 22) & 7) == 1);
    CHECK((v & reg::kDpEnhancedFraming) && ((v >> 19) & 7) == 1 && (v & reg::kDpDetected));
    // The first two writes: pattern 1 at level 0, without and then with DP_PORT_EN.
    const std::vector<uint64_t> w = rig.mmio.writes_to(kDpBReg);
    CHECK(w.size() > 4 && !(w[0] & reg::kDpPortEn) && (w[1] == (w[0] | reg::kDpPortEn)) && (w[0] & 0x3FC00000u) == 0);
    // Pattern 3 never on a pre-DDI port, even though the sink has it.
    for (uint8_t p : sink.patterns()) CHECK((p & 3) != 3);
    CHECK(sink.dpcd(0x100) == 0x0A && sink.dpcd(0x101) == (2 | 0x80));
    CHECK(port.drive().swing == 2 && port.drive().pre_emphasis == 1);
    // Disable and post-disable: SET_POWER D3, then the port off.
    bool told = false;
    CHECK(port.disable(&sink, DpPanel{}, &told) == DisplayStatus::Ok && told && sink.power_states().back() == 2);
    CHECK(port.post_disable(DpPanel{}) == DisplayStatus::Ok && !port.enabled());
  }
  {  // The sink asks for swing 3, which G4x cannot drive: training fails, the port is turned off.
    Rig rig(Platform::G45);
    FakeDpSink sink;
    sink.set_caps(0x11, 0x0A, 4, false, false);
    sink.cr_swing = 3;
    check_g4x_source(sink, rig, kDpBReg);
    IntelDisplayLegacyDpPort port(rig.io, kPortB);
    DpPortSettings s;
    s.lanes = 4;
    CHECK(port.prepare(s) == DisplayStatus::Ok);
    DpLinkTrainer::Outcome outcome;
    CHECK(port.enable(sink, sink.caps(), link_of(4, 270000), DpPanel{}, &outcome) == DisplayStatus::LinkFailed && !outcome.trained());
    CHECK(!port.enabled() && port.drive().swing == 2);
  }
  {  // Failures before training: not prepared, a lane count other than the prepared width, 5.4 GHz, a port the chip lacks.
    Rig rig(Platform::GM45);
    FakeDpSink sink;
    sink.set_caps(0x12, 0x14, 4, false, false);
    IntelDisplayLegacyDpPort port(rig.io, kPortC);
    CHECK(port.enable(sink, sink.caps(), link_of(4, 270000), DpPanel{}) == DisplayStatus::WrongState);
    DpPortSettings s;
    CHECK(port.prepare(s) == DisplayStatus::Ok);
    CHECK(port.enable(sink, sink.caps(), link_of(2, 270000), DpPanel{}) == DisplayStatus::InvalidArgument);
    CHECK(port.enable(sink, sink.caps(), link_of(4, 540000), DpPanel{}) == DisplayStatus::InvalidArgument);
    CHECK(rig.mmio.writes_to(0x64200).empty());
    IntelDisplayLegacyDpPort a(rig.io, kPortA);
    CHECK(!a.exists() && a.prepare(s) == DisplayStatus::WrongPlatform && a.post_disable(DpPanel{}) == DisplayStatus::WrongPlatform);
    s.lanes = 0;
    CHECK(port.prepare(s) == DisplayStatus::InvalidArgument);
  }
  {  // A sink that does not answer SET_POWER: the trainer stops, the port is off again.
    Rig rig(Platform::G45);
    FakeDpSink sink;
    sink.set_caps(0x11, 0x0A, 1, false, false);
    sink.fail_writes.insert(0x600);
    IntelDisplayLegacyDpPort port(rig.io, kPortD);
    DpPortSettings s;
    s.lanes = 1;
    CHECK(port.prepare(s) == DisplayStatus::Ok);
    CHECK(port.enable(sink, sink.caps(), link_of(1, 162000), DpPanel{}) == DisplayStatus::LinkFailed && !port.enabled());
    bool told = true;
    CHECK(port.disable(&sink, DpPanel{}, &told) == DisplayStatus::Ok && !told);
  }
}

static void test_ibx() {
  // Ibex Peak port C on pipe B, swing 3 (allowed on the PCH ports); post-disable runs the pipe B workaround with a vblank wait on pipe A.
  Rig rig(Platform::Ironlake, Pch::IbexPeak);
  const uint32_t reg = 0xE4200;
  FakeDpSink sink;
  sink.set_caps(0x11, 0x0A, 4, false, false);
  sink.cr_swing = 3;
  check_g4x_source(sink, rig, reg);
  IntelDisplayLegacyDpPort port(rig.io, kPortC);
  DpPortSettings s;
  s.pipe = 1;
  s.lanes = 4;
  CHECK(port.prepare(s) == DisplayStatus::Ok);
  CHECK(port.enable(sink, sink.caps(), link_of(4, 162000), DpPanel{}) == DisplayStatus::Ok);
  CHECK(((rig.mmio.peek(reg) >> 25) & 7) == 3);
  rig.mmio.clear_log();
  rig.mmio.poke(0x70008, reg::kTransconfStateEnable);
  rig.time.at(300, [&] { rig.mmio.poke(0x70040, 1); });
  CHECK(port.post_disable(DpPanel{}) == DisplayStatus::Ok);
  const std::vector<uint64_t> w = rig.mmio.writes_to(reg);
  CHECK(w.size() == 3 && !(w[0] & reg::kDpPortEn) && (w[0] & reg::kDpPipeSelMask));
  CHECK((w[1] & reg::kDpPortEn) && !(w[1] & reg::kDpPipeSelMask) && (w[1] & reg::kDpLinkTrainMask.mask()) == reg::kDpLinkTrainPat1);
  CHECK(w[2] == (w[1] & ~reg::kDpPortEn));
  // A pipe A whose frame counter never moves: the workaround reports the timeout.
  CHECK(port.prepare(s) == DisplayStatus::Ok && port.enable(sink, sink.caps(), link_of(4, 162000), DpPanel{}) == DisplayStatus::Ok);
  rig.mmio.poke(0x70040, 1);
  CHECK(port.post_disable(DpPanel{}) == DisplayStatus::Timeout && !port.enabled());
}

static void test_port_a() {
  // Ivy Bridge eDP on port A: the PLL must run at the link rate; the panel comes on before training and goes off at disable.
  Rig rig(Platform::IvyBridge, Pch::CougarPoint, true);
  model_pps(rig, 0xC7200);
  IntelDisplayLegacyPps pps(rig.io, 0);
  PpsDelays delays = kEdpSpecDelays;
  CHECK(pps.program(PpsPort::DpA, delays, 125000) == DisplayStatus::Ok);
  DpPanel panel;
  panel.pps = &pps;
  FakeDpSink sink;
  sink.set_caps(0x11, 0x0A, 2, true, false);
  sink.cr_swing = 1;
  sink.eq_pre = 1;
  sink.source_ok = [&rig](uint8_t pattern, uint8_t lane_set) {
    const uint32_t v = static_cast<uint32_t>(rig.mmio.peek(kDpAReg));
    if (!(v & reg::kDpPortEn) || !(rig.mmio.peek(0xC7200) & 0x80000000u)) return false;
    if (pattern != 0 && ((v >> 8) & 7) != pattern - 1u) return false;
    return ((v >> 22) & 0x3F) == ivb_port_a_code(clamp_dp_drive(DpPortLayout::IvbPortA, lane_set));
  };
  IntelDisplayLegacyDpPort port(rig.io, kPortA);
  DpPortSettings s;
  s.lanes = 2;
  CHECK(port.prepare(s) == DisplayStatus::Ok);
  CHECK(port.enable(sink, sink.caps(), link_of(2, 270000), panel) == DisplayStatus::WrongState);   // no PLL
  CHECK(edp_pll_enable(rig.io, 0, 162000) == DisplayStatus::Ok);
  CHECK(port.prepare(s) == DisplayStatus::Ok);
  CHECK(port.enable(sink, sink.caps(), link_of(2, 270000), panel) == DisplayStatus::WrongState);   // PLL at the other rate
  CHECK(port.enable(sink, sink.caps(), link_of(2, 162000), panel) == DisplayStatus::Ok);
  const uint32_t v = static_cast<uint32_t>(rig.mmio.peek(kDpAReg));
  CHECK((v & reg::kEdpPllEnable) && (v & reg::kDpLinkTrainMaskCpt.mask()) == reg::kDpLinkTrainOffCpt && ((v >> 22) & 0x3F) == 0x36);
  CHECK(pps.panel_on());
  CHECK(port.disable(&sink, panel) == DisplayStatus::Ok && !pps.panel_on());
  const uint64_t before = rig.time.total_delay_us();
  CHECK(port.post_disable(panel) == DisplayStatus::Ok && !port.enabled() && !edp_pll_enabled(rig.io));
  CHECK(rig.time.total_delay_us() - before >= uint64_t{pps.delays().power_down} * 100);
}

static void test_vlv_training() {
  {  // Valleyview port B: the levels go to the PHY, not the port register.
    Rig rig(Platform::Valleyview, Pch::None, true);
    FakeDpSink sink;
    sink.set_caps(0x12, 0x0A, 1, false, false);
    sink.cr_swing = 1;
    sink.eq_pre = 1;
    IntelDisplayLegacyDpPort port(rig.io, kPortB);
    DpPortSettings s;
    s.lanes = 1;
    CHECK(port.prepare(s) == DisplayStatus::Ok);
    CHECK(port.enable(sink, sink.caps(), link_of(1, 270000), DpPanel{}) == DisplayStatus::Ok);
    CHECK(rig.boxes.iosf(0x12, 0x8290) == vlv_dp_signal_level(1, 1)->tx_dw4 && rig.boxes.iosf(0x12, 0x8288) == vlv_dp_signal_level(1, 1)->tx_dw2);
    CHECK((rig.mmio.peek(kVlvDpBReg) & 0x0FC00000u) == 0);
  }
  {  // The lanes never report ready: Timeout and the port off.
    Rig rig(Platform::Valleyview, Pch::None, true);
    rig.mmio.poke(0x186014, 0x1);
    FakeDpSink sink;
    sink.set_caps(0x12, 0x0A, 1, false, false);
    IntelDisplayLegacyDpPort port(rig.io, kPortB);
    DpPortSettings s;
    s.lanes = 1;
    CHECK(port.prepare(s) == DisplayStatus::Ok);
    CHECK(port.enable(sink, sink.caps(), link_of(1, 162000), DpPanel{}) == DisplayStatus::Timeout && !port.enabled());
    CHECK(sink.writes().empty());
  }
  {  // A sideband that stays busy: the trainer cannot set the drive.
    Rig rig(Platform::Valleyview, Pch::None, true);
    FakeDpSink sink;
    sink.set_caps(0x12, 0x0A, 1, false, false);
    IntelDisplayLegacyDpPort port(rig.io, kPortC);
    DpPortSettings s;
    s.lanes = 1;
    CHECK(port.prepare(s) == DisplayStatus::Ok);
    rig.boxes.hold_iosf_busy(true);
    CHECK(port.enable(sink, sink.caps(), link_of(1, 162000), DpPanel{}) == DisplayStatus::LinkFailed && !port.enabled());
  }
}

static void test_fallback() {
  Dpcd::Capabilities caps;
  caps.max_link_rate_code = 0x14;
  caps.max_lanes = 4;
  // 4 x 2.7 failed: 4 x 1.62 still carries 148.5 MHz at 24 bpp.
  Optional<DpLinkConfig> f = dp_fallback_link(link_of(4, 270000), caps, 270000, 148500, 24);
  CHECK(f && f->lanes == 4 && f->rate_khz == 162000);
  // 4 x 1.62 failed: 2 lanes at the source's highest rate (2.7) carry it.
  f = dp_fallback_link(link_of(4, 162000), caps, 270000, 148500, 24);
  CHECK(f && f->lanes == 2 && f->rate_khz == 270000);
  // On a DDI port the highest is 5.4.
  f = dp_fallback_link(link_of(4, 162000), caps, 540000, 148500, 24);
  CHECK(f && f->lanes == 2 && f->rate_khz == 540000);
  // Nothing smaller carries 4K at 30 bpp; one lane at 1.62 has nothing left.
  CHECK(!dp_fallback_link(link_of(4, 270000), caps, 270000, 533250, 30));
  CHECK(!dp_fallback_link(link_of(1, 162000), caps, 270000, 25000, 24));
  CHECK(!dp_fallback_link(link_of(3, 270000), caps, 270000, 25000, 24) && !dp_fallback_link(link_of(4, 270000), caps, 270000, 25000, 0));
}

int main() {
  test_fields();
  test_edp_pll_and_vblank();
  test_vlv_pps();
  test_g4x_training();
  test_ibx();
  test_port_a();
  test_vlv_training();
  test_fallback();
  if (g_failed) {
    printf("IntelDisplayLegacyDpPortTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyDpPortTest: all passed\n");
  return 0;
}
