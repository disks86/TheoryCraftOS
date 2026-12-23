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

// The display interrupts (document 14.1-14.4, 15.6) against a model of the interrupt hierarchy: the bit tables per version, hot-plug
// pins per platform, postinstall and reset of every group, the fast routine of each top-level layout (GEN8 master, GEN11 with GU_MISC,
// the DG1 tile register), the thread half's delivery, underrun masking and the version 35 debug registers, pipe wells going off and on
// with Wa_22021048059, hot-plug on SPT, Broxton, ICP with the north Type-C registers and the version 14 PICA, the storm filter, DSI TE,
// pipe DMC, PM demand and register time-out reporting, spurious and dead-device cases; and the vblank counter and scan-out position.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklVblank.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklIrq;
using drivertest::RegisterModel;
using Irq = IntelDisplaySklInterrupts;
using Hw = FakeIntelDisplaySklIrq;
namespace pb = pipe_irq;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, Stepping{}, &info);
  CHECK(ok);
  return info;
}

constexpr uint32_t pin(uint8_t p) { return 1u << p; }

struct Sink final : IDisplayInterruptSink {
  uint32_t vblanks[4] = {}, flips[4] = {}, underruns[4] = {}, faults[4] = {};
  std::vector<uint32_t> dsb, crcs, pipedmc, psr_events, timeouts;
  UnderrunDebug last_debug;
  uint32_t aux = 0, aux_events = 0, gmbus_events = 0, opregion = 0, pm_responses = 0, pm_timeouts = 0, overlaps = 0;
  uint32_t hp_long = 0, hp_short = 0, hp_storm = 0, hp_events = 0;

  void vblank(uint8_t pipe) override { ++vblanks[pipe]; }
  void flip_done(uint8_t pipe) override { ++flips[pipe]; }
  void dsb_done(uint8_t pipe, uint8_t d) override { dsb.push_back(pipe * 16u + d); }
  void crc(uint8_t pipe, bool error) override { crcs.push_back(pipe * 2u + (error ? 1u : 0u)); }
  void fifo_underrun(uint8_t pipe, const UnderrunDebug& debug) override {
    ++underruns[pipe];
    last_debug = debug;
  }
  void plane_fault(uint8_t pipe, uint32_t bits) override { faults[pipe] |= bits; }
  void pipe_dmc(uint8_t pipe, uint32_t interrupt, uint8_t vector) override { pipedmc.push_back(pipe << 24 | interrupt << 8 | vector); }
  void aux_done(uint32_t channels) override {
    aux |= channels;
    ++aux_events;
  }
  void gmbus() override { ++gmbus_events; }
  void psr(uint8_t transcoder, uint32_t iir) override { psr_events.push_back(uint32_t(transcoder) << 24 | iir); }
  void opregion_request() override { ++opregion; }
  void pm_demand(bool timeout) override { ++(timeout ? pm_timeouts : pm_responses); }
  void register_timeout(uint32_t offset) override { timeouts.push_back(offset); }
  void dbuf_overlap() override { ++overlaps; }
  void hotplug(uint32_t l, uint32_t s, uint32_t storm) override {
    hp_long |= l;
    hp_short |= s;
    hp_storm |= storm;
    ++hp_events;
  }
};

struct Gt final : IGtInterrupts {
  uint32_t calls = 0, last = 0;
  void service(uint32_t bits) override {
    ++calls;
    last = bits;
  }
};

struct Rig {
  Hw hw;
  DisplayInfo info;
  PchType pch;
  IntelDisplaySklHotplug hotplug;
  Sink sink;
  Gt gt;
  Irq irq;
  Rig(const DisplayInfo& i, PchType p, bool spt_layout)
      : hw(i.version, i.discrete, spt_layout), info(i), pch(p), hotplug(hw.r, info, pch), irq(hw.r, info, pch, hotplug, sink, &gt) {}
};

// ------------------------------------------------------------------ tables

void test_tables() {
  const DisplayInfo skl = info_for(0x1916, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12), dg2 = info_for(0x56A0, 13);
  const DisplayInfo mtl = info_for(0x7D41, 14), lnl = info_for(0x64A0, 20), glk = info_for(0x3184, 10);
  CHECK(pipe_fault_mask(skl, 0) == 0xF80u);
  CHECK((pipe_fault_mask(icl, 0) & (1u << 20)) != 0 && (pipe_fault_mask(icl, 0) & pb::kPipeDmcFault) == 0);
  CHECK(((pipe_fault_mask(icl, 0) & (1u << 22)) != 0) == (icl.planes_per_pipe[0] >= 7));
  CHECK((pipe_fault_mask(tgl, 0) & pb::kPipeDmcFault) != 0);
  CHECK(pipe_fault_mask(dg2, 0) == (0xF80u | (1u << 20) | pb::kPipeDmcFault));
  CHECK(pipe_fault_mask(mtl, 0) == (0xF80u | (1u << 20) | pb::kPipeDmcFault | pb::kPlaneAtsFault | pb::kPipeDmcAtsFault));
  CHECK(pipe_fault_mask(lnl, 0) == (0xF80u | (1u << 20) | pb::kPlaneAtsFault));
  CHECK((pipe_irq_unmasked(skl, 0) & (pb::kVblank | pb::kFifoUnderrun | pb::kDsbAll)) == 0 && (pipe_irq_unmasked(skl, 0) & pb::kCrcDone));
  CHECK((pipe_irq_unmasked(tgl, 0) & pb::kDsbAll) == pb::kDsbAll && (pipe_irq_unmasked(tgl, 0) & pb::kPipeDmc) == 0);
  CHECK((pipe_irq_unmasked(lnl, 0) & pb::kPipeDmc) != 0);
  CHECK((pipe_irq_enabled(skl, 0) & (pb::kVblank | pb::kFifoUnderrun | pb::kPlane1FlipDone)) == (pb::kVblank | pb::kFifoUnderrun | pb::kPlane1FlipDone));
  // AUX bits.
  CHECK(de_port_aux_mask(skl) == (1u | (7u << 25)));
  CHECK(de_port_aux_mask(icl) == (1u | (31u << 25)));
  CHECK(de_port_aux_mask(tgl) == (7u | (0x3Fu << 8)));
  CHECK(de_port_aux_mask(mtl) == 3u && de_port_aux_mask(lnl) == 0);
  CHECK(de_port_aux_channel(skl, 0) == 0 && de_port_aux_channel(skl, 27) == 3 && de_port_aux_channel(skl, 28) == 0xFF);
  CHECK(de_port_aux_channel(icl, 29) == 5);
  CHECK(de_port_aux_channel(tgl, 2) == 2 && de_port_aux_channel(tgl, 8) == 3 && de_port_aux_channel(tgl, 13) == 8);
  CHECK(de_port_aux_channel(tgl, 3) == 0xFF && de_port_aux_channel(mtl, 2) == 0xFF);
  // DE_MISC.
  CHECK(de_misc_mask(skl) == ((1u << 19) | (1u << 27)) && de_misc_mask(glk) == de_misc_mask(skl));
  CHECK(de_misc_mask(icl) == (1u << 19) && de_misc_mask(dg2) == (1u << 19));
  CHECK(de_misc_mask(mtl) == ((1u << 19) | (1u << 3) | (1u << 27) | (1u << 29)));
  CHECK((de_misc_mask(lnl) & 2u) == (lnl.dbuf_overlap_detection ? 2u : 0u));
  CHECK(sde_gmbus_bit(PchType::Spt) == (1u << 17) && sde_gmbus_bit(PchType::Cnp) == (1u << 17));
  CHECK(sde_gmbus_bit(PchType::Icp) == (1u << 23) && sde_gmbus_bit(PchType::Mtl) == (1u << 23) && sde_gmbus_bit(PchType::None) == 0);
  // Groups.
  CHECK(irq_de_pipe(2).iir == 0x44428 && kIrqSde.ier == 0xC400C && kIrqPica.imr == 0x16FE54 && kIrqGuMisc.iir == 0x444F8);
}

void test_hotplug_pins() {
  const DisplayInfo skl = info_for(0x1916, 9), bxt = info_for(0x5A84, 9), icl = info_for(0x8A52, 11), tgl = info_for(0x9A49, 12);
  const DisplayInfo ehl = info_for(0x4571, 11), mtl = info_for(0x7D41, 14), dg2 = info_for(0x56A0, 13);
  CHECK(hpd_pin_of_port(skl, PchType::Spt, kPortB) == kHpdB && hpd_pin_of_port(skl, PchType::Spt, kPortE) == kHpdE);
  CHECK(hpd_pin_of_port(skl, PchType::Tgp, kPortC) == kHpdTc1);   // a Skylake-class display on a Tiger Lake PCH: the ICL rule
  CHECK(hpd_pin_of_port(bxt, PchType::None, kPortC) == kHpdC);
  CHECK(hpd_pin_of_port(bxt, PchType::None, kPortD) == kHpdNone);   // no port D
  CHECK(hpd_pin_of_port(icl, PchType::Icp, kPortB) == kHpdB && hpd_pin_of_port(icl, PchType::Icp, kPortC) == kHpdTc1);
  CHECK(hpd_pin_of_port(icl, PchType::Icp, kPortF) == (icl.has_port(kPortF) ? kHpdTc4 : kHpdNone));
  CHECK(hpd_pin_of_port(ehl, PchType::Mcc, kPortD) == kHpdA && hpd_pin_of_port(ehl, PchType::Mcc, kPortC) == kHpdC);
  CHECK(hpd_pin_of_port(ehl, PchType::Tgp, kPortC) == kHpdTc1);
  CHECK(hpd_pin_of_port(tgl, PchType::Tgp, kPortB) == kHpdB && hpd_pin_of_port(tgl, PchType::Tgp, kPortTc1) == kHpdTc1);
  CHECK(hpd_pin_of_port(tgl, PchType::Tgp, 8) == kHpdTc6);
  CHECK(hpd_pin_of_port(mtl, PchType::Mtl, kPortTc1) == kHpdTc1 && hpd_pin_of_port(mtl, PchType::Mtl, kPortA) == kHpdA);
  CHECK(hpd_pin_of_port(dg2, PchType::Dg2, kPortDXelpd) == (dg2.has_port(kPortDXelpd) ? kHpdD : kHpdNone));
  CHECK(hpd_pin_of_port(tgl, PchType::Tgp, kPortCount) == kHpdNone);
  // Bits.
  CHECK(hpd_sde_bits(skl, PchType::Spt, pin(kHpdA) | pin(kHpdE)) == ((1u << 24) | (1u << 25)));
  CHECK(hpd_sde_bits(skl, PchType::Spt, pin(kHpdTc1)) == 0);
  CHECK(hpd_sde_bits(icl, PchType::Icp, pin(kHpdB) | pin(kHpdTc2)) == ((1u << 17) | (1u << 25)));
  CHECK(hpd_sde_bits(dg2, PchType::Dg2, pin(kHpdTc1)) == (1u << 25));
  CHECK(hpd_pins_of_sde(icl, PchType::Icp, (1u << 16) | (1u << 29) | (1u << 23)) == (pin(kHpdA) | pin(kHpdTc6)));
  CHECK(hpd_de_port_bits(bxt, pin(kHpdA) | pin(kHpdC)) == ((1u << 3) | (1u << 5)) && hpd_de_port_bits(skl, 7) == 0);
  CHECK(hpd_pins_of_de_port(bxt, 1u << 4) == pin(kHpdB));
  CHECK(hpd_de_hpd_bits(icl, pin(kHpdTc2)) == ((1u << 17) | (1u << 1)) && hpd_de_hpd_bits(mtl, pin(kHpdTc2)) == 0);
  CHECK(hpd_pica_bits(mtl, pin(kHpdTc4)) == ((1u << 19) | (1u << 3)) && hpd_pica_bits(tgl, pin(kHpdTc1)) == 0);
  CHECK(hpd_pins_of_tc((1u << 16) | (1u << 2)) == (pin(kHpdTc1) | pin(kHpdTc3)));
}

// ------------------------------------------------------------------ Skylake: GEN8 master, SPT hot-plug

void test_skl_postinstall_and_vblank() {
  Rig rig(info_for(0x1916, 9), PchType::Spt, true);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  CHECK(rig.irq.powered_pipes() == rig.info.pipe_mask);
  CHECK(hw.r.peek(Hw::pipe_imr(0)) == ~pipe_irq_unmasked(rig.info, 0));
  CHECK(hw.r.peek(Hw::pipe_ier(0)) == pipe_irq_enabled(rig.info, 0));
  CHECK(hw.r.peek(kIrqDePort.imr) == ~de_port_aux_mask(rig.info) && hw.r.peek(kIrqDeMisc.ier) == de_misc_mask(rig.info));
  CHECK(hw.r.peek(kIrqSde.ier) == 0xFFFFFFFFu && hw.r.peek(kIrqSde.imr) == ~(1u << 17));
  CHECK(hw.r.writes().back().offset == Irq::kGen8MasterIrq && hw.r.writes().back().value == Irq::kMasterEnable);
  CHECK(rig.irq.unclean_iir() == 0);

  rig.irq.vblank_get(0);
  rig.irq.vblank_get(0);
  CHECK((hw.r.peek(Hw::pipe_imr(0)) & pb::kVblank) == 0);
  rig.irq.set_underrun_reporting(0, true);
  CHECK(rig.irq.underrun_reporting(0) && (hw.r.peek(Hw::pipe_imr(0)) & pb::kFifoUnderrun) == 0);

  hw.raise(Hw::pipe_iir(0), pb::kVblank | pb::kFifoUnderrun);
  CHECK(rig.irq.handle());
  CHECK(hw.r.peek(Hw::pipe_iir(0)) == 0);
  CHECK(rig.gt.calls == 1 && (rig.gt.last & (1u << 16)));
  CHECK(hw.r.writes().back().offset == Irq::kGen8MasterIrq && hw.r.writes().back().value == Irq::kMasterEnable);
  CHECK(rig.sink.vblanks[0] == 0);   // nothing is delivered from the fast routine
  CHECK(rig.irq.process(1000));
  CHECK(rig.sink.vblanks[0] == 1 && rig.sink.underruns[0] == 1 && !rig.sink.last_debug.present);
  CHECK(!rig.irq.underrun_reporting(0) && (hw.r.peek(Hw::pipe_imr(0)) & pb::kFifoUnderrun) != 0);
  CHECK((hw.r.peek(Hw::pipe_imr(0)) & pb::kVblank) == 0);
  // A second underrun before the next mode set is not reported again.
  hw.raise(Hw::pipe_iir(0), pb::kFifoUnderrun);
  CHECK(rig.irq.handle());
  (void)rig.irq.process(1001);
  CHECK(rig.sink.underruns[0] == 1);
  // Vblank refcount.
  rig.irq.vblank_put(0);
  CHECK((hw.r.peek(Hw::pipe_imr(0)) & pb::kVblank) == 0);
  rig.irq.vblank_put(0);
  CHECK((hw.r.peek(Hw::pipe_imr(0)) & pb::kVblank) != 0);
  rig.irq.vblank_put(0);   // unbalanced: ignored
  CHECK(rig.irq.pipe_imr(0) == ~pipe_irq_unmasked(rig.info, 0));
  rig.irq.vblank_get(3);   // Skylake has no pipe D
  CHECK(rig.irq.pipe_imr(3) == 0xFFFFFFFFu);
  // Flip done, CRC, plane fault, AUX, GMBUS.
  rig.irq.set_flip_done(1, true);
  CHECK((hw.r.peek(Hw::pipe_imr(1)) & pb::kPlane1FlipDone) == 0);
  hw.raise(Hw::pipe_iir(1), pb::kPlane1FlipDone | pb::kCrcDone | (1u << 8));
  hw.raise(kIrqDePort.iir, (1u << 26) | 1u);
  hw.raise(kIrqSde.iir, 1u << 17);
  CHECK(rig.irq.handle());
  CHECK(rig.irq.process(1002));
  CHECK(rig.sink.flips[1] == 1 && rig.sink.crcs.size() == 1 && rig.sink.crcs[0] == 2 && rig.sink.faults[1] == (1u << 8));
  CHECK(rig.sink.aux == 5u && rig.sink.gmbus_events == 1);
  CHECK(hw.r.peek(kIrqDePort.iir) == 0 && hw.r.peek(kIrqSde.iir) == 0);
  // GSE through DE_MISC on 9-10.
  hw.raise(kIrqDeMisc.iir, 1u << 27);
  CHECK(rig.irq.handle());
  (void)rig.irq.process(1003);
  CHECK(rig.sink.opregion == 1);
  // Nothing pending: not ours, master enabled again.
  CHECK(!rig.irq.handle());
  CHECK(hw.r.writes().back().value == Irq::kMasterEnable);
  CHECK(!rig.irq.process(1004));
  // A device that fell off the bus.
  hw.r.set_dead(true);
  CHECK(!rig.irq.handle());
  hw.r.set_dead(false);
}

void test_skl_pipe_power() {
  Rig rig(info_for(0x1916, 9), PchType::Spt, true);
  Hw& hw = rig.hw;
  rig.irq.postinstall(1, InterruptConfig{});
  CHECK(rig.irq.powered_pipes() == 1);
  CHECK(hw.r.writes_to(Hw::pipe_imr(1)).empty());   // pipe B's group was not touched while its well was off
  rig.irq.vblank_get(1);
  CHECK(hw.r.writes_to(Hw::pipe_imr(1)).empty());
  hw.raise(Hw::pipe_iir(1), pb::kVblank);   // stale state left by the well
  rig.irq.pipe_power_on(2);
  CHECK(rig.irq.unclean_iir() == 1 && hw.r.peek(Hw::pipe_iir(1)) == 0);
  CHECK((hw.r.peek(Hw::pipe_imr(1)) & pb::kVblank) == 0 && hw.r.peek(Hw::pipe_ier(1)) == pipe_irq_enabled(rig.info, 1));
  CHECK(hw.r.writes_to(Irq::kClkgateDisDssdsc).empty());   // Wa_22021048059 is for 14+
  rig.irq.pipe_power_off(2);
  CHECK(hw.r.peek(Hw::pipe_imr(1)) == 0xFFFFFFFFu && hw.r.peek(Hw::pipe_ier(1)) == 0 && rig.irq.powered_pipes() == 1);
  rig.irq.reset(1);
  CHECK(hw.r.peek(Irq::kGen8MasterIrq) == 0 && hw.r.peek(kIrqSde.ier) == 0 && hw.r.peek(kIrqDePort.imr) == 0xFFFFFFFFu);
}

void test_spt_hotplug_and_storm() {
  Rig rig(info_for(0x1916, 9), PchType::Spt, true);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  hw.r.poke(0xC4030, 2u << 8);   // a stale pin C status must survive enabling (write-one-to-clear)
  rig.irq.enable_hotplug(pin(kHpdB) | pin(kHpdC) | pin(kHpdE));
  CHECK((hw.r.peek(0xC4030) & ((1u << 4) | (1u << 12) | (1u << 28) | (1u << 20))) == ((1u << 4) | (1u << 12)));
  CHECK((hw.r.peek(0xC4030) & (3u << 8)) == (2u << 8));
  CHECK(hw.r.peek(0xC403C) == (1u << 4));
  CHECK(hw.r.peek(kIrqSde.imr) == ~((1u << 17) | (1u << 21) | (1u << 22) | (1u << 25)));
  CHECK(rig.hotplug.active_pins() == (pin(kHpdB) | pin(kHpdC) | pin(kHpdE)));
  // Long pulse on B, short on E.
  hw.r.poke_bits(0xC4030, 2u << 0);
  hw.r.poke_bits(0xC403C, 1u);
  hw.raise(kIrqSde.iir, (1u << 21) | (1u << 25));
  CHECK(rig.irq.handle());
  CHECK((hw.r.peek(0xC4030) & 3u) == 0 && (hw.r.peek(0xC4030) & (1u << 4)) && (hw.r.peek(0xC403C) & 3u) == 0);
  CHECK(rig.irq.process(1'000'000));
  CHECK(rig.sink.hp_long == pin(kHpdB) && rig.sink.hp_short == pin(kHpdE) && rig.sink.hp_storm == 0);
  // Storm: long pulses count 10; the sixth within a second crosses 50.
  rig.sink.hp_long = 0;
  for (uint32_t i = 1; i <= 5; ++i) {
    hw.r.poke_bits(0xC4030, 2u << 0);
    hw.raise(kIrqSde.iir, 1u << 21);
    CHECK(rig.irq.handle());
    (void)rig.irq.process(1'000'000 + i * 1000);
  }
  CHECK(rig.sink.hp_long == pin(kHpdB) && rig.sink.hp_storm == pin(kHpdB));
  CHECK(rig.hotplug.storm_disabled() == pin(kHpdB) && (hw.r.peek(kIrqSde.imr) & (1u << 21)) != 0);
  CHECK((hw.r.peek(kIrqSde.imr) & (1u << 22)) == 0);
  // Two minutes later the pin is enabled again.
  (void)rig.irq.process(1'000'000 + 60'000'000);
  CHECK(rig.hotplug.storm_disabled() == pin(kHpdB));
  uint64_t next = 0;
  CHECK(rig.hotplug.reenable_due(1'000'000 + 60'000'000, &next) == 0 && next == 60'005'000);   // disabled at 1.005 s
  (void)rig.irq.process(1'000'000 + 125'000'000);
  CHECK(rig.hotplug.storm_disabled() == 0 && (hw.r.peek(kIrqSde.imr) & (1u << 21)) == 0);
  // Pulses spread over more than a second never storm; MST short pulses do not count at all.
  rig.sink.hp_storm = 0;
  for (uint32_t i = 0; i < 20; ++i) {
    hw.r.poke_bits(0xC4030, 2u << 8);
    hw.raise(kIrqSde.iir, 1u << 22);
    CHECK(rig.irq.handle());
    (void)rig.irq.process(200'000'000 + uint64_t(i) * 1'100'000);
  }
  rig.irq.set_mst_pins(pin(kHpdE));
  for (uint32_t i = 0; i < 100; ++i) {
    hw.r.poke_bits(0xC403C, 1u);
    hw.raise(kIrqSde.iir, 1u << 25);
    CHECK(rig.irq.handle());
    (void)rig.irq.process(300'000'000 + i);
  }
  CHECK(rig.sink.hp_storm == 0);
  // Short pulses on a single-stream pin do count.
  rig.irq.set_mst_pins(0);
  for (uint32_t i = 0; i < 51; ++i) {
    hw.r.poke_bits(0xC403C, 1u);
    hw.raise(kIrqSde.iir, 1u << 25);
    CHECK(rig.irq.handle());
    (void)rig.irq.process(400'000'000 + i);
  }
  CHECK(rig.sink.hp_storm == pin(kHpdE));
  // Live state from SDEISR.
  hw.r.poke(0xC4000, 1u << 22);
  CHECK(rig.hotplug.live(kHpdC) && !rig.hotplug.live(kHpdB) && !rig.hotplug.live(kHpdTc1));
  // Disabled detection clears every enable and keeps pending status.
  hw.r.poke_bits(0xC4030, 1u << 8);
  rig.hotplug.disable_detection();
  CHECK((hw.r.peek(0xC4030) & ((1u << 4) | (1u << 12))) == 0 && (hw.r.peek(0xC4030) & (1u << 8)));
  CHECK(rig.hotplug.active_pins() == 0);
}

void test_cnp_hotplug_setup() {
  Rig rig(info_for(0x3E9B, 9), PchType::Cnp, true);
  rig.irq.enable_hotplug(pin(kHpdB));
  CHECK(rig.hw.r.peek(0xC4038) == IntelDisplaySklHotplug::kFilterCnp);
  CHECK(((rig.hw.r.peek(0xC2000) >> 8) & 0xFu) == 0xF);
}

// ------------------------------------------------------------------ Broxton: DE_PORT hot-plug and GMBUS

void test_bxt() {
  Rig rig(info_for(0x5A84, 9), PchType::None, true);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  CHECK(hw.r.peek(kIrqDePort.ier) == (de_port_aux_mask(rig.info) | 2u | (7u << 3)));
  CHECK(hw.r.writes_to(kIrqSde.imr).empty());   // no south display
  rig.irq.enable_hotplug(pin(kHpdA) | pin(kHpdB), pin(kHpdA));
  CHECK((hw.r.peek(0xC4030) & ((1u << 28) | (1u << 4) | (1u << 27) | (1u << 3))) == ((1u << 28) | (1u << 4) | (1u << 27)));
  CHECK(hw.r.peek(kIrqDePort.imr) == ~(de_port_aux_mask(rig.info) | 2u | (3u << 3)));
  hw.r.poke_bits(0xC4030, 1u);   // pin B short
  hw.raise(kIrqDePort.iir, (1u << 4) | (1u << 1) | (1u << 25));
  CHECK(rig.irq.handle());
  CHECK(rig.irq.process(5));
  CHECK(rig.sink.hp_short == pin(kHpdB) && rig.sink.hp_long == 0 && rig.sink.gmbus_events == 1 && rig.sink.aux == 2u);
  hw.r.poke(0x44440, 1u << 3);
  CHECK(rig.hotplug.live(kHpdA) && !rig.hotplug.live(kHpdB));
}

// ------------------------------------------------------------------ Ice Lake: GEN11 layout, DE_HPD, DSI TE

void test_icl() {
  Rig rig(info_for(0x8A52, 11), PchType::Icp, false);
  Hw& hw = rig.hw;
  InterruptConfig config;
  config.dsi_te = true;
  rig.irq.postinstall(rig.info.pipe_mask, config);
  CHECK((hw.r.peek(kIrqDePort.imr) & (Irq::kDsiTe0 | Irq::kDsiTe1)) == 0);
  CHECK(hw.r.peek(kIrqGuMisc.imr) == ~Irq::kGuMiscGse && hw.r.peek(kIrqGuMisc.ier) == Irq::kGuMiscGse);
  const uint32_t tc_bits = hw.r.peek(kIrqDeHpd.ier);
  CHECK((tc_bits & 0xFu) == 0xFu && (tc_bits >> 16 & 0xFu) == 0xFu);
  CHECK(hw.r.peek(kIrqDeHpd.imr) == 0xFFFFFFFFu);   // nothing enabled yet
  const auto writes = hw.r.writes();
  CHECK(writes.back().offset == Irq::kGen11GfxMstrIrq && writes.back().value == Irq::kMasterEnable);
  CHECK(writes[writes.size() - 2].offset == Irq::kGen11DisplayIntCtl);
  CHECK(hw.r.peek(0xC4038) == 0);   // detection not set up yet

  rig.irq.enable_hotplug(pin(kHpdB) | pin(kHpdTc1) | pin(kHpdTc2));
  CHECK(hw.r.peek(0xC4038) == IntelDisplaySklHotplug::kFilterIcp);
  CHECK(hw.r.peek(0xC4030) == 0x80u && hw.r.peek(0xC4034) == 0x88u);
  CHECK(hw.r.peek(0x44038) == 0x88u && hw.r.peek(0x44030) == 0x88u);
  CHECK(hw.r.peek(kIrqDeHpd.imr) == ~((3u << 16) | 3u));
  CHECK(hw.r.peek(kIrqSde.imr) == ~((1u << 23) | (1u << 17) | (1u << 24) | (1u << 25)));
  // DP-alt long on TC1 and Thunderbolt short on TC2.
  hw.r.poke_bits(0x44038, 0x2u);
  hw.r.poke_bits(0x44030, 0x10u);
  hw.raise(kIrqDeHpd.iir, (1u << 16) | (1u << 1));
  // Legacy-mode TC2 long through the south display at the same time.
  hw.r.poke_bits(0xC4034, 0x20u);
  hw.raise(kIrqSde.iir, 1u << 25);
  CHECK(rig.irq.handle());
  CHECK(hw.r.peek(0x44038) == 0x88u && hw.r.peek(0x44030) == 0x88u && hw.r.peek(0xC4034) == 0x88u);
  CHECK(rig.irq.process(10));
  CHECK(rig.sink.hp_long == (pin(kHpdTc1) | pin(kHpdTc2)) && rig.sink.hp_short == 0);

  // DSI TE: DSI transcoder 0 in TE-gated command mode on pipe B.
  hw.r.poke(0x6B030, 1u << 28);
  hw.r.poke(0x6B400, 5u << 12);
  hw.r.poke(0x6B074, 0x80000000u);
  hw.raise(kIrqDePort.iir, Irq::kDsiTe0);
  CHECK(rig.irq.handle());
  CHECK(hw.r.peek(0x6B074) == 0);
  (void)rig.irq.process(11);
  CHECK(rig.sink.vblanks[1] == 1);
  // Dual link: a TE on port 1 belongs to transcoder 0.
  hw.r.poke(0x6B404, 1u << 4);
  hw.r.poke(0x6B074, 0x80000000u);
  hw.raise(kIrqDePort.iir, Irq::kDsiTe1);
  CHECK(rig.irq.handle());
  (void)rig.irq.process(12);
  CHECK(rig.sink.vblanks[1] == 2 && hw.r.peek(0x6B074) == 0);
  // Video mode: no vblank from TE.
  hw.r.poke(0x6B030, 0);
  hw.raise(kIrqDePort.iir, Irq::kDsiTe0);
  CHECK(rig.irq.handle());
  (void)rig.irq.process(13);
  CHECK(rig.sink.vblanks[1] == 2);
  // AUX E and F.
  hw.raise(kIrqDePort.iir, (1u << 28) | (1u << 29));
  CHECK(rig.irq.handle());
  (void)rig.irq.process(14);
  CHECK((rig.sink.aux & 0x30u) == 0x30u);
  // GT only: the display is not touched.
  hw.gt_level = 1u << 0;
  const size_t before = hw.r.read_count(Irq::kGen11DisplayIntCtl);
  CHECK(rig.irq.handle());
  CHECK(hw.r.read_count(Irq::kGen11DisplayIntCtl) == before && rig.gt.last == 1u);
  hw.gt_level = 0;
}

// ------------------------------------------------------------------ Tiger Lake: GU_MISC, PSR, DSB

void test_tgl() {
  Rig rig(info_for(0x9A49, 12), PchType::Tgp, false);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  CHECK((hw.r.peek(kIrqDePort.imr) & (Irq::kDsiTe0 | Irq::kDsiTe1)) != 0);   // no DSI panel
  hw.raise(kIrqGuMisc.iir, Irq::kGuMiscGse);
  hw.raise(kIrqDeMisc.iir, 1u << 19);
  hw.r.poke(0x60818, 0x7u);
  hw.r.define(0x60818).write_one_to_clear();
  hw.raise(Hw::pipe_iir(0), pb::kDsb0 << 1 | pb::kCrcError | pb::kPipeDmcFault);
  hw.raise(kIrqDePort.iir, (1u << 9) | (1u << 1));
  CHECK(rig.irq.handle());
  CHECK(hw.r.peek(kIrqGuMisc.iir) == 0 && hw.r.peek(0x60818) == 0);
  CHECK(rig.irq.process(1));
  CHECK(rig.sink.opregion == 1);
  CHECK(rig.sink.psr_events.size() == 1 && rig.sink.psr_events[0] == 0x7u);
  CHECK(rig.sink.dsb.size() == 1 && rig.sink.dsb[0] == 1);
  CHECK(rig.sink.crcs.size() == 1 && rig.sink.crcs[0] == 1);
  CHECK(rig.sink.faults[0] == pb::kPipeDmcFault);
  CHECK(rig.sink.aux == ((1u << 4) | (1u << 1)));
  // Spurious: the display bit was set but the leaf IIR is empty (the model can not show that; count stays 0).
  CHECK(rig.irq.spurious() == 0);
}

// ------------------------------------------------------------------ DG2: the tile register

void test_dg2_tile() {
  Rig rig(info_for(0x56A0, 13), PchType::Dg2, false);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  auto writes = hw.r.writes();
  CHECK(writes.back().offset == Irq::kGen11GfxMstrIrq && writes[writes.size() - 2].offset == Irq::kDg1MstrTileIntr);
  rig.irq.vblank_get(0);
  hw.raise(Hw::pipe_iir(0), pb::kVblank);
  hw.r.clear_log();
  CHECK(rig.irq.handle());
  writes = hw.r.writes();
  CHECK(writes.front().offset == Irq::kDg1MstrTileIntr && writes.front().value == 0);
  CHECK(writes.back().offset == Irq::kDg1MstrTileIntr && writes.back().value == Irq::kMasterEnable);
  (void)rig.irq.process(1);
  CHECK(rig.sink.vblanks[0] == 1);
  CHECK(!rig.irq.handle());
  CHECK(hw.r.writes().back().offset == Irq::kDg1MstrTileIntr && hw.r.writes().back().value == Irq::kMasterEnable);
  // SDE Type-C pins on DG2 start at bit 25.
  rig.irq.enable_hotplug(pin(kHpdTc1));
  CHECK((hw.r.peek(kIrqSde.imr) & (1u << 25)) == 0 && (hw.r.peek(kIrqSde.imr) & (1u << 24)) != 0);
}

// ------------------------------------------------------------------ Meteor Lake: PICA, PM demand, Wa_22021048059

void test_mtl() {
  Rig rig(info_for(0x7D41, 14), PchType::Mtl, false);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  CHECK((hw.r.peek(kIrqSde.imr) & Irq::kSdePicaCascade) == 0 && (hw.r.peek(kIrqSde.imr) & (1u << 23)) == 0);
  CHECK((hw.r.peek(kIrqPica.imr) & (1u << 8)) == 0 && (hw.r.peek(kIrqPica.imr) & (1u << 16)) != 0);
  CHECK((hw.r.peek(kIrqPica.ier) & ((1u << 16) | 1u | (1u << 8))) == ((1u << 16) | 1u | (1u << 8)));
  rig.irq.enable_hotplug(pin(kHpdTc1) | pin(kHpdTc3));
  CHECK(hw.r.peek(0x16F270) == 0x44u && hw.r.peek(0x16F470) == 0 && hw.r.peek(0x16F670) == 0x44u);
  CHECK((hw.r.peek(0xC2000) & ((1u << 15) | (1u << 28))) == ((1u << 15) | (1u << 28)));   // MTP invert bits
  CHECK((hw.r.peek(kIrqPica.imr) & ((1u << 16) | 1u | (1u << 18) | (1u << 2))) == 0);
  const uint32_t pica_ier = uint32_t(hw.r.peek(kIrqPica.ier));
  // Thunderbolt long on TC3, AUX on TC1.
  hw.r.poke_bits(0x16F670, 1u << 5);
  hw.raise(kIrqPica.iir, (1u << 2) | (1u << 8));
  hw.raise(kIrqSde.iir, Irq::kSdePicaCascade);
  hw.r.clear_log();
  CHECK(rig.irq.handle());
  const auto ier_writes = hw.r.writes_to(kIrqPica.ier);
  CHECK(ier_writes.size() == 2 && ier_writes[0] == 0 && ier_writes[1] == pica_ier);
  CHECK(hw.r.peek(0x16F670) == 0x44u && hw.r.peek(kIrqPica.iir) == 0 && hw.r.peek(kIrqSde.iir) == 0);
  CHECK(rig.irq.process(1));
  CHECK(rig.sink.hp_long == pin(kHpdTc3) && rig.sink.aux == (1u << 3));
  // PM demand response, time-out, register time-out capture.
  hw.r.poke(Irq::kRmTimeoutCapture, 0x45230);
  hw.raise(kIrqDeMisc.iir, (1u << 3) | (1u << 27) | (1u << 29));
  CHECK(rig.irq.handle());
  (void)rig.irq.process(2);
  CHECK(rig.sink.pm_responses == 1 && rig.sink.pm_timeouts == 1 && rig.sink.timeouts.size() == 1 && rig.sink.timeouts[0] == 0x45230);
  CHECK(rig.sink.opregion == 0);   // bit 27 is the PM demand time-out from 14 on, not GSE
  // Pipe B well off and on: Wa_22021048059 and the IMR restored with the vblank reference.
  rig.irq.vblank_get(1);
  rig.irq.pipe_power_off(2);
  CHECK((hw.r.peek(Irq::kClkgateDisDssdsc) & Irq::kDssPipeGatingAll) == Irq::kDssPipeGatingAll);
  CHECK(hw.r.peek(Hw::pipe_imr(1)) == 0xFFFFFFFFu);
  rig.irq.pipe_power_on(2);
  CHECK((hw.r.peek(Irq::kClkgateDisDssdsc) & Irq::kDssPipeGatingAll) == 0);
  CHECK((hw.r.peek(Hw::pipe_imr(1)) & pb::kVblank) == 0);
  rig.irq.pipe_power_off(0);   // nothing: no write
  CHECK(hw.r.writes_to(Irq::kClkgateDisDssdsc).size() == 2);
  rig.irq.pipe_power_off(8);   // pipe D goes off
  CHECK(hw.r.writes_to(Irq::kClkgateDisDssdsc).size() == 3 && rig.irq.powered_pipes() == (rig.info.pipe_mask & 7u));
  rig.irq.pipe_power_off(8);   // already off: nothing
  CHECK(hw.r.writes_to(Irq::kClkgateDisDssdsc).size() == 3);
}

// ------------------------------------------------------------------ Lunar Lake: pipe DMC, PICA AUX DDI

void test_lnl() {
  Rig rig(info_for(0x64A0, 20), PchType::Lnl, false);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  CHECK((hw.r.peek(Hw::pipe_imr(0)) & pb::kPipeDmc) == 0);
  CHECK(hw.r.peek(kIrqDePort.ier) == 0);
  CHECK((hw.r.peek(kIrqPica.imr) & (3u << 6)) == 0);
  rig.irq.enable_hotplug(pin(kHpdA) | pin(kHpdTc1));
  CHECK(hw.r.writes_to(0xC4038).empty() && hw.r.writes_to(0xC2000).empty());   // no filter, no invert on 20+
  hw.r.poke(0x5F190, 0x5u);
  hw.r.poke(0x5F06C, 2u << 8);
  hw.raise(Hw::pipe_iir(0), pb::kPipeDmc);
  hw.raise(kIrqPica.iir, 1u << 7);
  hw.raise(kIrqSde.iir, Irq::kSdePicaCascade);
  CHECK(rig.irq.handle());
  CHECK(hw.r.peek(0x5F190) == 0);
  (void)rig.irq.process(1);
  CHECK(rig.sink.pipedmc.size() == 1 && rig.sink.pipedmc[0] == ((0x5u << 8) | 2u));
  CHECK(rig.sink.aux == 2u);
  if (rig.info.dbuf_overlap_detection) {
    hw.raise(kIrqDeMisc.iir, 1u << 1);
    CHECK(rig.irq.handle());
    (void)rig.irq.process(2);
    CHECK(rig.sink.overlaps == 1);
  }
  // CMTG vblank (12.12): DE port IMR bits 14 (A) and 17 (B), kept across a postinstall, the IER untouched.
  const uint32_t port_imr = uint32_t(hw.r.peek(kIrqDePort.imr));
  rig.irq.set_cmtg_vblank(0, true);
  CHECK(hw.r.peek(kIrqDePort.imr) == (port_imr & ~(1u << 14)));
  rig.irq.set_cmtg_vblank(1, true);
  CHECK(hw.r.peek(kIrqDePort.imr) == (port_imr & ~((1u << 14) | (1u << 17))));
  hw.r.clear_log();
  rig.irq.set_cmtg_vblank(1, true);   // no change: no write
  rig.irq.set_cmtg_vblank(2, true);   // no such CMTG
  CHECK(hw.r.writes().empty());
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  CHECK((hw.r.peek(kIrqDePort.imr) & ((1u << 14) | (1u << 17))) == 0 && hw.r.peek(kIrqDePort.ier) == 0);
  rig.irq.set_cmtg_vblank(0, false);
  rig.irq.set_cmtg_vblank(1, false);
  CHECK(hw.r.peek(kIrqDePort.imr) == port_imr);
}

// ------------------------------------------------------------------ version 35: underrun debug registers

void test_underrun_debug() {
  Rig rig(info_for(0xD750, 35), PchType::Lnl, false);
  Hw& hw = rig.hw;
  rig.irq.postinstall(rig.info.pipe_mask, InterruptConfig{});
  hw.r.poke(0x70064, 0x12);
  hw.r.poke(0x70068, 0x80000000u | (5u << 20) | 100u);
  hw.r.poke(0x46440, 1u << 21);
  rig.irq.set_underrun_reporting(0, true);
  CHECK(hw.r.peek(0x70064) == 0 && hw.r.peek(0x70068) == 0 && hw.r.peek(0x46440) == 0);
  hw.r.poke(0x70064, 0x3);
  hw.r.poke(0x70068, 0x80000000u | (7u << 20) | 640u);
  hw.r.poke(0x46440, 1u << 21);
  hw.raise(Hw::pipe_iir(0), pb::kFifoUnderrun);
  CHECK(rig.irq.handle());
  (void)rig.irq.process(1);
  CHECK(rig.sink.underruns[0] == 1 && rig.sink.last_debug.present && rig.sink.last_debug.dbg1 == 0x3);
  CHECK(rig.sink.last_debug.dbg2 == (0x80000000u | (7u << 20) | 640u) && rig.sink.last_debug.package_c_blocking);
  CHECK(hw.r.peek(0x70064) == 0 && hw.r.peek(0x70068) == 0 && hw.r.peek(0x46440) == 0);
  CHECK((hw.r.peek(Hw::pipe_imr(0)) & pb::kFifoUnderrun) != 0);
}

// ------------------------------------------------------------------ vblank counter and scan-out position

void test_vblank() {
  const DisplayInfo skl = info_for(0x1916, 9), lnl = info_for(0x64A0, 20), bmg = info_for(0xE20B, 14, 1);
  CHECK(scanline_offset(skl, true) == 2 && scanline_offset(skl, false) == 1);
  CHECK(scanline_offset(lnl, true) == 1 && scanline_offset(bmg, true) == 1);
  CHECK(scanline_from_dsl(1079, 1125, 1) == 1080 && scanline_from_dsl(1124, 1125, 2) == 1 && scanline_from_dsl(5, 0, 1) == 0);

  RegisterModel r("vblank", 0x100000);
  FakeDriverTime time;
  IntelDisplaySklVblank vb(r, time, skl);
  r.poke(0x70040, 77);
  r.poke(0x70044, 9);
  CHECK(vb.counter(0) == 77 && vb.flip_counter(0) == 9 && vb.counter(3) == 0);
  vb.set_software_counter(0, true);
  vb.vblank_event(0);
  r.poke(0x70040, 500);
  CHECK(vb.counter(0) == 78);
  vb.vblank_event(1);   // pipe 1 counts in hardware: ignored
  vb.set_software_counter(0, false);
  CHECK(vb.counter(0) == 500);

  VblankTiming timing;
  timing.htotal = 2200;
  timing.vtotal = 1125;
  timing.vblank_start = 1084;
  timing.pixel_clock_khz = 148500;
  uint32_t line = 0;
  r.define(0x70000).script({0, 0, 500});
  CHECK(vb.scanline(0, timing, &line) && line == 501 && time.total_delay_us() == 2);
  // Stuck at 0: gives up after 100 retries.
  CHECK(vb.scanline(1, timing, &line) && line == 1 && time.total_delay_us() == 102);
  CHECK(!vb.scanline(3, timing, &line));
  VblankTiming none;
  CHECK(!vb.scanline(0, none, &line));
  timing.hdmi = true;
  r.poke(0x70000, 1124);
  CHECK(vb.scanline(0, timing, &line) && line == 1);
  timing.hdmi = false;

  // From the timestamps, with a vblank between the first pair of reads.
  r.define(0x70048).script({1000, 1001, 1001, 1001});
  r.define(0x44070).script({1050, 1101});
  CHECK(vb.scanline_from_timestamps(0, timing, &line) && line == 1090);
  r.define(0x70048).script({0xFFFFFFF0u, 0xFFFFFFF0u});
  r.define(0x44070).script({0x10});
  CHECK(vb.scanline_from_timestamps(0, timing, &line) && line == 1086);
  r.define(0x70048).script({100, 100});
  r.define(0x44070).script({1'000'100});
  CHECK(vb.scanline_from_timestamps(0, timing, &line) && line == 1083);   // clamped to vtotal - 1 lines
  uint32_t frame = 0;
  r.define(0x70048).on_read([&frame](uint64_t) { return ++frame; });
  CHECK(!vb.scanline_from_timestamps(0, timing, &line));
  CHECK(!vb.scanline_from_timestamps(0, none, &line));

  // Time of the vblank start.
  r.poke(0x70000, 1099);
  uint64_t start = 0;
  const uint64_t now = time.now_us();
  CHECK(vb.vblank_start_time(0, timing, &start));
  CHECK(start == now - (16ull * (2200ull * 1'000'000ull / 148500ull)) / 1000ull);
  timing.vblank_start = timing.vtotal;
  CHECK(!vb.vblank_start_time(0, timing, &start));
}

}  // namespace

int main() {
  test_tables();
  test_hotplug_pins();
  test_skl_postinstall_and_vblank();
  test_skl_pipe_power();
  test_spt_hotplug_and_storm();
  test_cnp_hotplug_setup();
  test_bxt();
  test_icl();
  test_tgl();
  test_dg2_tile();
  test_mtl();
  test_lnl();
  test_underrun_debug();
  test_vblank();
  if (g_failed) {
    printf("IntelDisplaySklInterruptTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklInterruptTest: all passed\n");
  return 0;
}
