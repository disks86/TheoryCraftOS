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

// The firmware take-over of document 7.2: an Ice Lake left by a "firmware" (the unit's own classes programming the register model as
// the GOP would: BIOS power requests, a CD clock, two PLLs routed to a combo and a Type-C port, three transcoders, a plane with its
// DBUF allocation) is read back field by field, kept (the PLLs adopted, then released as a normal disable would) and turned into the
// configuration of a disable. TRANS_DDI_FUNC_CTL decoding per version (port fields, modes, bpc, EDP input, MST master, widths), the
// joiner roles, the PLL routing read-back for every PLL family (Skylake DPLL_CTRL2, Broxton, DG2, combo DPCLKA with DG1's second
// register, MG/Dekel, Thunderbolt with each port's rate), adopt/disown, conflicts and a dead device. Version 14: the PLL inside the
// C10 PHY read through the message bus (FakeIntelDisplaySklCx0Phy.hpp) as the port's PLL and link rate, off, and a dead device.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeIntelDisplaySklCore.hpp"
#include "FakeIntelDisplaySklCx0Phy.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklBxtDsiRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDcStates.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklPhyRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklTakeover.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklCx0Phy.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::FakeDriverTime;
using drivertest::FakeIntelDisplaySklCore;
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

constexpr uint32_t kEnable = 1u << 31, kLock = 1u << 30, kPowerEnable = 1u << 27, kPowerState = 1u << 26;
constexpr uint32_t kDpclka = 0x164280;

DisplayInfo info_for(uint16_t id, uint8_t version, uint32_t ref = 0, Stepping stepping = Stepping{}) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, 0, stepping, &info);
  CHECK(ok);
  if (ref) info.reference_khz = ref;
  return info;
}

struct Hooks final : IPowerWellHooks, IDcStateHooks, ICdclkHooks {
  void pipe_interrupts_restore(uint8_t) override {}
  void pipe_interrupts_reset(uint8_t) override {}
  void vga_disable() override {}
  bool dpio_common_power(uint8_t, bool) override { return true; }
  bool dpio_common_enabled(uint8_t) override { return false; }
  bool aux_drives_edp(uint8_t) override { return false; }
  bool tc_port_legacy(uint8_t) override { return false; }
  bool verify_after_dc_exit() override { return true; }
  void psr_dc_possible(bool) override {}
  void pps_reset_all() override {}
  void pps_unlock() override {}
  void wait_vblank(uint8_t) override {}
};

// PLL enable registers that follow their requests (power enable -> power state, enable -> lock).
void pll_follows(RegisterModel& r, uint32_t offset) {
  r.define(offset).on_write([&r, offset](uint64_t v) {
    uint64_t s = v & ~uint64_t(kPowerState | kLock);
    if (v & kPowerEnable) s |= kPowerState;
    if (v & kEnable) s |= kLock;
    r.poke(offset, s);
  });
}

// The display stack of an Ice Lake on the core model.
struct Rig {
  FakeIntelDisplaySklCore hw;
  RegisterModel& r = hw.r;
  FakeDriverTime time;
  DisplayInfo info;
  Hooks hooks;
  IntelDisplaySklPcode pcode{r, time};
  IntelDisplaySklDekel dekel{r};
  IntelDisplaySklWakelock wakelock{r, time, false};
  IntelDisplaySklDcStates dc{r, time, info, wakelock, hooks, dc_caps(info).default_level};
  IntelDisplaySklPowerWells wells{r, time, info, pcode, dekel, dc, hooks};
  IntelDisplaySklDbuf dbuf{r, time, info};
  IntelDisplaySklCdclk cdclk{r, time, info, pcode, &dbuf, hooks};
  IntelDisplaySklTranscoder transcoder{r, time, info};
  IntelDisplaySklPlane planes{r, info, PchType::Icp};
  IntelDisplaySklPll pll{r, time, info, &dekel};
  explicit Rig(const DisplayInfo& display) : info(display) {
    for (const uint32_t e : {0x46010u, 0x46014u, 0x46020u}) pll_follows(r, e);
    for (uint32_t tc = 0; tc < 4; ++tc) pll_follows(r, reg::MgPllEnable(tc));
  }
  TakeoverParts parts() { return TakeoverParts{transcoder, planes, dbuf, &cdclk, &pll, &wells}; }
};

PllRequest request(uint8_t port, PllOutput output, uint32_t clock, bool tbt = false) {
  PllRequest q;
  q.port = port, q.output = output, q.port_clock = clock, q.tbt = tbt;
  return q;
}

// The firmware's mode, programmed with a PLL manager of its own.
void firmware_mode(Rig& rig, uint32_t* pll_b, uint32_t* pll_c) {
  rig.hw.power.foreign_request(0, 0, 1, true);   // BIOS: PW_2
  CHECK(rig.cdclk.init() == CdclkStatus::Ok);
  CHECK(rig.dbuf.set_slices(1) == DbufStatus::Ok);
  rig.r.poke(kDpclka, 0xFFFFFFFFu);   // every clock gated
  IntelDisplaySklPll firmware(rig.r, rig.time, rig.info, &rig.dekel);
  CHECK(firmware.init());
  PllHwState s;
  CHECK(firmware.compute(request(kPortB, PllOutput::Dp, 540000), &s) == PllStatus::Ok && firmware.acquire(request(kPortB, PllOutput::Dp, 540000), s, pll_b) == PllStatus::Ok);
  CHECK(firmware.route(kPortB) == PllStatus::Ok);
  CHECK(firmware.compute(request(kPortC, PllOutput::Dp, 270000), &s) == PllStatus::Ok && firmware.acquire(request(kPortC, PllOutput::Dp, 270000), s, pll_c) == PllStatus::Ok);
  CHECK(firmware.route(kPortC) == PllStatus::Ok);
  // Transcoder A: DP SST on port B, 10 bpc, 4 lanes, +hsync.
  rig.r.poke(reg::TransDdiFuncCtl(0), (1u << 31) | (1u << 28) | (2u << 24) | (1u << 20) | (1u << 16) | (3u << 1));
  rig.r.poke(reg::Transconf(0), 1u << 31);
  rig.r.poke(reg::TransHtotal(0), (2199u << 16) | 1919u);
  DpMn mn;
  mn.data_m = 0x123456, mn.data_n = 0x800000, mn.link_m = 0x2345, mn.link_n = 0x8000;
  rig.transcoder.write_m_n(0, mn, false);
  rig.r.poke(reg::Pipesrc(0), (1919u << 16) | 1079u);
  rig.r.poke(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kCtl, 0, 0), 1u << 31);
  rig.r.poke(IntelDisplaySklPlane::reg(IntelDisplaySklPlane::kSurf, 0, 0), 0x100000);
  rig.r.poke(reg::PlaneBufCfg(0, 0), (500u << 16) | 0u);
  // Transcoder EDP: DP SST on port A, driving pipe B ("on/off" input 5).
  rig.r.poke(reg::TransDdiFuncCtl(kTranscoderEdp), (1u << 31) | (2u << 24) | (5u << 12) | (1u << 1));
  rig.r.poke(0x7F008, 1u << 31);   // TRANSCONF of transcoder EDP
  // Transcoder C: DP SST on port C (Type-C, MG PLL).
  rig.r.poke(reg::TransDdiFuncCtl(2), (1u << 31) | (2u << 28) | (2u << 24));
  rig.r.poke(reg::Transconf(2), 1u << 31);
  // Transcoder B: function enabled but TRANSCONF off: not running.
  rig.r.poke(reg::TransDdiFuncCtl(1), (1u << 31) | (3u << 28));
}

void test_icelake_takeover() {
  Rig rig(info_for(0x8A52, 11, 24000));
  uint32_t pll_b = 99, pll_c = 99;
  firmware_mode(rig, &pll_b, &pll_c);
  CdclkConfig firmware_cdclk;
  CHECK(rig.cdclk.read_out(&firmware_cdclk) == CdclkStatus::Ok);
  CHECK(rig.pll.init());
  IntelDisplaySklTakeover takeover(rig.r, rig.info, rig.parts());
  FirmwareState state;
  CHECK(takeover.read(&state) == TakeoverStatus::Ok);
  // 15.1: the BIOS request moved to the driver register.
  CHECK(rig.hw.power.request(0, 0) == 0 && (rig.hw.power.request(0, 1) & (2u << 2)));
  CHECK(state.cdclk_known && state.cdclk == firmware_cdclk && state.dbuf_slices == 1);
  const FirmwareTranscoder& a = state.transcoder[0];
  CHECK(a.present && a.running && a.pipe == 0 && a.function.port == kPortB && a.function.mode == DdiMode::DpSst);
  CHECK(a.function.bpc == 10 && a.function.lanes == 4 && a.function.hsync_high && !a.function.vsync_high);
  CHECK(a.timings.htotal == ((2199u << 16) | 1919u) && a.m_n.data_m == 0x123456 && a.m_n.link_n == 0x8000);
  const FirmwareTranscoder& edp = state.transcoder[kTranscoderEdp];
  CHECK(edp.running && edp.pipe == 1 && edp.function.port == kPortA && edp.function.lanes == 2);
  CHECK(state.transcoder[2].running && state.transcoder[2].function.port == kPortC);
  CHECK(state.transcoder[1].present && !state.transcoder[1].running && state.transcoder[1].function.enabled && !state.transcoder[3].present);
  CHECK(state.active_pipes() == 0x7 && state.pipe[1].transcoder == kTranscoderEdp && state.pipe[2].transcoder == 2);
  CHECK(state.pipe[0].src_width == 1920 && state.pipe[0].src_height == 1080 && state.pipe[0].joiner == JoinerRole::None);
  CHECK(state.pipe[0].plane[0].plane.enabled && state.pipe[0].plane[0].plane.surface == 0x100000 && state.pipe[0].plane[0].buf_end == 500);
  CHECK(!state.pipe[0].plane[1].plane.enabled);
  // Ports: B on the combo PLL the firmware picked, C on MG PLL 0, A not routed (its clock stays gated).
  CHECK(state.ports == 3);
  const FirmwarePort* b = state.find_port(kPortB);
  const FirmwarePort* c = state.find_port(kPortC);
  const FirmwarePort* pa = state.find_port(kPortA);
  CHECK(b && b->pll == int(pll_b) && b->pll_enabled && b->state.kind == PllKind::Combo && b->state.port_clock == 540000);
  CHECK(c && c->pll == int(pll_c) && rig.pll.desc(uint32_t(c->pll)).kind == PllKind::Mg && c->state.port_clock == 270000);
  CHECK(pa && pa->pll == -1);
  CHECK(!state.find_port(kPortD));
  // Keep: the PLLs are the ports' now, without one write to the hardware.
  rig.r.clear_log();
  CHECK(takeover.keep(state) == TakeoverStatus::Ok);
  CHECK(rig.r.write_count() == 0);
  CHECK(rig.pll.pll_of_port(kPortB) == int(pll_b) && rig.pll.users(pll_b) == 1 && rig.pll.pll_of_port(kPortC) == int(pll_c));
  CHECK(rig.pll.port_clock(kPortB) == 540000);
  // Keeping twice: the second adopt is refused and nothing it did stays.
  CHECK(takeover.keep(state) == TakeoverStatus::PllFailed && rig.pll.users(pll_b) == 1);
  // The normal disable later: the last user switches the PLL off.
  CHECK(rig.pll.release(kPortB) == PllStatus::Ok && (rig.r.peek(rig.pll.desc(pll_b).enable) & kEnable) == 0);
  // A disable instead of keeping: the configuration of each primary pipe.
  ModesetConfig config;
  CHECK(takeover.modeset_config(state, 0, &config) && config.pipe == 0 && config.transcoder == 0 && config.dp && config.joiner.pipes == 1);
  CHECK(config.src_width == 1920 && config.m_n.data_m == 0x123456);
  CHECK(takeover.modeset_config(state, 1, &config) && config.transcoder == kTranscoderEdp);
  CHECK(!takeover.modeset_config(state, 3, &config));
  CHECK(rig.r.violations().empty());
}

void test_keep_failures() {
  Rig rig(info_for(0x8A52, 11, 24000));
  uint32_t pll_b = 0, pll_c = 0;
  firmware_mode(rig, &pll_b, &pll_c);
  CHECK(rig.pll.init());
  IntelDisplaySklTakeover takeover(rig.r, rig.info, rig.parts());
  FirmwareState state;
  CHECK(takeover.read(&state) == TakeoverStatus::Ok);
  // Two ports claiming one combo PLL with different states.
  FirmwareState conflict = state;
  FirmwarePort& extra = conflict.port[conflict.ports++];
  extra.port = kPortD;
  extra.pll = int(pll_b);
  extra.state = state.find_port(kPortB)->state;
  extra.state.port_clock = 270000;
  extra.state.combo.cfgcr1 ^= 1u;
  CHECK(takeover.keep(conflict) == TakeoverStatus::Conflict && rig.pll.pll_of_port(kPortB) == -1);
  // A refused adopt in the middle: what came before it is disowned again and every PLL still runs.
  FirmwareState refused = state;
  FirmwarePort& bad = refused.port[refused.ports++];
  bad.port = kPortE;
  bad.pll = rig.pll.find(PllKind::Tbt, 2);   // the TBT PLL, which no port uses
  bad.state.kind = PllKind::Combo;      // with a combo state
  CHECK(takeover.keep(refused) == TakeoverStatus::PllFailed);
  CHECK(rig.pll.pll_of_port(kPortB) == -1 && rig.pll.users(pll_b) == 0 && rig.pll.pll_of_port(kPortC) == -1);
  CHECK((rig.r.peek(rig.pll.desc(pll_b).enable) & kEnable) && (rig.r.peek(rig.pll.desc(pll_c).enable) & kEnable));
  // Without a PLL manager nothing is kept or read.
  TakeoverParts parts{rig.transcoder, rig.planes, rig.dbuf, nullptr, nullptr, nullptr};
  IntelDisplaySklTakeover bare(rig.r, rig.info, parts);
  FirmwareState s2;
  CHECK(bare.read(&s2) == TakeoverStatus::Ok && !s2.cdclk_known && s2.find_port(kPortB) && s2.find_port(kPortB)->pll == -1);
  CHECK(bare.keep(s2) == TakeoverStatus::Ok);
  // A dead device.
  rig.r.set_dead(true);
  CHECK(takeover.read(&s2) == TakeoverStatus::DeviceNotAnswering);
}

void test_decode() {
  const DisplayInfo skl = info_for(0x1916, 9), tgl = info_for(0x9A49, 12, 19200), mtl = info_for(0x7D41, 14, 38400);
  // 9-11: the port is [30:28] itself.
  DdiFunction f = decode_ddi_func_ctl(skl, 0, (1u << 31) | (4u << 28) | (0u << 24) | (3u << 20) | (1u << 17));
  CHECK(f.enabled && f.port == 4 && f.mode == DdiMode::Hdmi && f.bpc == 12 && f.vsync_high && f.lanes == 0);
  CHECK(decode_ddi_func_ctl(skl, 0, 1u << 24).mode == DdiMode::Dvi && decode_ddi_func_ctl(skl, 0, 2u << 20).bpc == 6);
  // EDP input: 0 and 4 pipe A, 5-7 pipes B-D, 1-3 none; only for transcoder EDP.
  CHECK(decode_ddi_func_ctl(skl, kTranscoderEdp, 0u).edp_pipe == 0 && decode_ddi_func_ctl(skl, kTranscoderEdp, 4u << 12).edp_pipe == 0);
  CHECK(decode_ddi_func_ctl(skl, kTranscoderEdp, 7u << 12).edp_pipe == 3 && decode_ddi_func_ctl(skl, kTranscoderEdp, 2u << 12).edp_pipe == kNoPipeAssigned);
  CHECK(decode_ddi_func_ctl(skl, 0, 7u << 12).edp_pipe == kNoPipeAssigned);
  // 12+: [30:27] = port + 1 (TC1 = 3 -> 4), 0 = none; MST master [11:10].
  f = decode_ddi_func_ctl(tgl, 1, (1u << 31) | (4u << 27) | (3u << 24) | (1u << 10) | (1u << 1));
  CHECK(f.port == 3 && f.mode == DdiMode::DpMst && f.mst_master == 1 && f.lanes == 2);
  CHECK(decode_ddi_func_ctl(tgl, 0, 0).port == kNoPort);
  CHECK(decode_ddi_func_ctl(tgl, 0, (4u << 24) | (2u << 10)).mode == DdiMode::Dp128b132b && decode_ddi_func_ctl(tgl, 0, (4u << 24) | (2u << 10)).mst_master == 2);
  CHECK(decode_ddi_func_ctl(tgl, 0, (2u << 24) | (2u << 10)).mst_master == 0);   // SST: no master
  // Reserved codes.
  CHECK(decode_ddi_func_ctl(tgl, 0, 5u << 24).mode == DdiMode::Reserved && decode_ddi_func_ctl(tgl, 0, 4u << 20).bpc == 0);
  // HDMI carries a width from 14.
  CHECK(decode_ddi_func_ctl(tgl, 0, 3u << 1).lanes == 0 && decode_ddi_func_ctl(mtl, 0, 3u << 1).lanes == 4);
}

void test_joiners() {
  const DisplayInfo tgl = info_for(0x9A49, 12, 19200);
  FakeDriverTime time;
  struct Case {
    uint32_t dss[4];
    JoinerRole roles[4];
    uint8_t joined;
  } cases[] = {
      {{(1u << 29) | (1u << 28), 1u << 29, 0, 0}, {JoinerRole::BigPrimary, JoinerRole::BigSecondary, JoinerRole::None, JoinerRole::None}, 2},
      {{1u << 21, 1u << 20, 0, 0}, {JoinerRole::UncompressedPrimary, JoinerRole::UncompressedSecondary, JoinerRole::None, JoinerRole::None}, 2},
      {{(1u << 29) | (1u << 28) | (1u << 23) | (1u << 22), (1u << 29) | (1u << 23), (1u << 29) | (1u << 28) | (1u << 23), (1u << 29) | (1u << 23)},
       {JoinerRole::UltraPrimary, JoinerRole::UltraSecondary, JoinerRole::UltraSecondary, JoinerRole::UltraSecondary},
       4},
  };
  for (const Case& k : cases) {
    RegisterModel r("display", 0x200000);
    IntelDisplaySklTranscoder transcoder(r, time, tgl);
    IntelDisplaySklPlane planes(r, tgl, PchType::Tgp);
    IntelDisplaySklDbuf dbuf(r, time, tgl);
    for (uint32_t p = 0; p < 4; ++p) r.poke(reg::IclPipeDssCtl1(p), k.dss[p]);
    r.poke(reg::TransDdiFuncCtl(0), (1u << 31) | (1u << 27) | (2u << 24));
    r.poke(reg::Transconf(0), 1u << 31);
    IntelDisplaySklTakeover takeover(r, tgl, TakeoverParts{transcoder, planes, dbuf});
    FirmwareState state;
    CHECK(takeover.read(&state) == TakeoverStatus::Ok);
    for (uint32_t p = 0; p < 4; ++p) CHECK(state.pipe[p].joiner == k.roles[p]);
    CHECK(state.pipe[0].joined_pipes == k.joined);
    for (uint32_t p = 0; p < k.joined; ++p) CHECK(state.pipe[p].active && state.pipe[p].transcoder == 0);
    ModesetConfig config;
    CHECK(takeover.modeset_config(state, 0, &config) && config.joiner.pipes == k.joined);
    CHECK(config.joiner.uncompressed == (k.roles[0] == JoinerRole::UncompressedPrimary) && config.joiner.ultra == (k.joined == 4));
    CHECK(!takeover.modeset_config(state, 1, &config));
  }
}

void test_pll_routing() {
  FakeDriverTime time;
  {
    // Skylake: DPLL_CTRL2 per port: clock off [15+n], override [3n], select [3n+2:3n+1].
    const DisplayInfo skl = info_for(0x1916, 9, 24000);
    RegisterModel r("display", 0x200000);
    IntelDisplaySklPll pll(r, time, skl, nullptr);
    CHECK(pll.init());
    r.poke(reg::kDpllCtrl2, (1u << 15) | (1u << 3) | (2u << 4) | (1u << 6));   // A off; B DPLL2; C DPLL0; D no override
    int i = 7;
    CHECK(pll.read_routing(kPortA, &i) == PllStatus::Ok && i == -1);   // clock off
    CHECK(pll.read_routing(kPortB, &i) == PllStatus::Ok && i == pll.find(PllKind::SklDpll, 2));
    CHECK(pll.read_routing(kPortC, &i) == PllStatus::Ok && i == pll.find(PllKind::SklDpll0, 0));
    CHECK(pll.read_routing(kPortD, &i) == PllStatus::Ok && i == -1);   // no override
    r.set_dead(true);
    CHECK(pll.read_routing(kPortB, &i) == PllStatus::DeviceLost);
  }
  {
    // Broxton: the port's own PLL when it runs.
    const DisplayInfo bxt = info_for(0x5A84, 9, 19200);
    RegisterModel r("display", 0x200000);
    IntelDisplaySklPll pll(r, time, bxt, nullptr);
    CHECK(pll.init());
    r.poke(pll.desc(uint32_t(pll.find(PllKind::BxtPort, 1))).enable, kEnable);
    int i = 7;
    CHECK(pll.read_routing(kPortB, &i) == PllStatus::Ok && i == pll.find(PllKind::BxtPort, 1));
    CHECK(pll.read_routing(kPortA, &i) == PllStatus::Ok && i == -1);
  }
  {
    // DG2: the PHY's MPLLB (TC1 is PHY E).
    const DisplayInfo dg2 = info_for(0x56A0, 13, 38400);
    RegisterModel r("display", 0x200000);
    IntelDisplaySklPll pll(r, time, dg2, nullptr);
    CHECK(pll.init());
    r.poke(0x46030, kEnable);
    int i = 7;
    CHECK(pll.read_routing(kPortTc1, &i) == PllStatus::Ok && i == pll.find(PllKind::Snps, kPhyE));
  }
  {
    // DG1: PHYs C/D in the second register select DPLL 2/3.
    const DisplayInfo dg1 = info_for(0x4905, 12, 38400);
    RegisterModel r("display", 0x200000);
    IntelDisplaySklPll pll(r, time, dg1, nullptr);
    CHECK(pll.init());
    r.poke(0x164280, 3u << 10);   // PHYs A and B gated
    r.poke(0x16C280, (0xFFFFFFFFu & ~(1u << 11) & ~(3u << 2)) | (1u << 2));   // PHY D ungated, select 1
    int i = 7;
    const uint8_t port_d = [&] {
      for (uint8_t p = 0; p < kPortCount; ++p)
        if (dg1.has_port(p) && port_to_phy(dg1, p) == kPhyD) return p;
      return uint8_t(0xFF);
    }();
    CHECK(port_d != 0xFF && pll.read_routing(port_d, &i) == PllStatus::Ok && i == pll.find(PllKind::Combo, 3));
    CHECK(pll.read_routing(kPortA, &i) == PllStatus::Ok && i == -1);
  }
  {
    // Ice Lake Type-C: MG, Thunderbolt (adopted with each port's own rate), gated.
    const DisplayInfo icl = info_for(0x8A52, 11, 24000);
    RegisterModel r("display", 0x200000);
    IntelDisplaySklPll pll(r, time, icl, nullptr);
    CHECK(pll.init());
    r.poke(kDpclka, 0xFFFFFFFFu & ~(1u << 13) & ~(1u << 14) & ~(1u << 12));   // TC1-TC3 ungated
    r.poke(reg::DdiClkSel(kPortC), 8u << 28);
    r.poke(reg::DdiClkSel(kPortD), 0xEu << 28);
    r.poke(reg::DdiClkSel(kPortE), 0xCu << 28);
    int i = 7;
    CHECK(pll.read_routing(kPortC, &i) == PllStatus::Ok && i == pll.find(PllKind::Mg, 0));
    CHECK(pll.read_routing(kPortD, &i) == PllStatus::Ok && i == pll.find(PllKind::Tbt, 2));
    CHECK(pll.read_routing(kPortF, &i) == PllStatus::Ok && i == -1);   // TC4 gated
    PllHwState tbt;
    tbt.kind = PllKind::Tbt;
    tbt.port_clock = 540000;
    const uint32_t t = uint32_t(pll.find(PllKind::Tbt, 2));
    CHECK(pll.adopt(kPortD, t, tbt) == PllStatus::Ok && pll.adopt(kPortE, t, tbt) == PllStatus::Ok && pll.users(t) == 2);
    CHECK(pll.port_clock(kPortD) == 540000 && pll.port_clock(kPortE) == 162000);
    CHECK(pll.adopt(kPortD, t, tbt) == PllStatus::InvalidArgument);   // already held
    PllHwState wrong;
    wrong.kind = PllKind::Combo;
    CHECK(pll.adopt(kPortA, t, wrong) == PllStatus::InvalidArgument);
    CHECK(pll.adopt(kPortA, 99, wrong) == PllStatus::InvalidArgument);
    // A Thunderbolt port whose DDI_CLK_SEL is not a TBT rate.
    CHECK(pll.adopt(kPortC, t, tbt) == PllStatus::InvalidArgument);
    // Disown: the use goes, the PLL is untouched.
    r.clear_log();
    CHECK(pll.disown(kPortD) == PllStatus::Ok && pll.disown(kPortE) == PllStatus::Ok && pll.users(t) == 0 && r.write_count() == 0);
    CHECK(pll.disown(kPortD) == PllStatus::NotAcquired);
  }
  {
    // Version 14+: the PLL is the PHY's.
    const DisplayInfo mtl = info_for(0x7D41, 14, 38400);
    RegisterModel r("display", 0x200000);
    IntelDisplaySklPll pll(r, time, mtl, nullptr);
    int i = 7;
    CHECK(pll.read_routing(kPortA, &i) == PllStatus::InvalidArgument && i == -1);   // no PLL list at all
  }
}

// The DSI outputs (12.15): the two DSI transcoders of version 11+, the MIPI ports of Broxton/Gemini Lake.
void test_dsi_takeover() {
  {
    Rig rig(info_for(0x8A52, 11, 24000));
    CHECK(rig.pll.init());
    // DSI 0 and DSI 1 (dual link) driving pipe B: 4 lanes, video sync pulse, RGB888, 1920x1080 of 2200x1125.
    for (uint8_t d = 0; d < 2; ++d) {
      const uint8_t t = uint8_t(kTranscoderDsi0 + d);
      rig.r.poke(trans_reg(treg::kDdiFuncCtl, t), (1u << 31) | 0x5000u | (3u << 1));
      rig.r.poke(trans_reg(treg::kTransconf, t), 1u << 31);
      rig.r.poke(0x6B030u + 0x800u * d, (3u << 28) | (3u << 16));
      rig.r.poke(trans_reg(treg::kHtotal, t), (2199u << 16) | 1919u);
      rig.r.poke(trans_reg(treg::kVtotal, t), (1124u << 16) | 1079u);
    }
    IntelDisplaySklTakeover takeover(rig.r, rig.info, rig.parts());
    FirmwareState state;
    CHECK(takeover.read(&state) == TakeoverStatus::Ok);
    const FirmwareDsi& d = state.dsi;
    CHECK(d.running && d.ports == 3 && d.pipe == 1 && d.lanes == 4 && !d.command_mode && d.pixel_format == 3);
    CHECK(d.hactive == 1920 && d.vactive == 1080 && d.vtotal == 1125 && d.timings.htotal == ((2199u << 16) | 1919u));
    CHECK(state.pipe[1].active && state.pipe[1].transcoder == kTranscoderDsi0 && state.active_pipes() == 0x2);
    ModesetConfig config;
    CHECK(!takeover.modeset_config(state, 1, &config));   // the DSI unit's disable
    // Command mode (TE gate) on DSI 1 alone; TRANSCONF off on DSI 0.
    rig.r.poke(trans_reg(treg::kTransconf, kTranscoderDsi0), 0);
    rig.r.poke(0x6B830u, (1u << 28) | (3u << 16));
    CHECK(takeover.read(&state) == TakeoverStatus::Ok && state.dsi.running && state.dsi.ports == 2 && state.dsi.command_mode);
    CHECK(state.pipe[1].transcoder == kTranscoderDsi1);
    rig.r.poke(trans_reg(treg::kDdiFuncCtl, kTranscoderDsi1), 0);
    CHECK(takeover.read(&state) == TakeoverStatus::Ok && !state.dsi.running && state.active_pipes() == 0);
    rig.r.set_dead(true);
    CHECK(takeover.read(&state) != TakeoverStatus::Ok);
  }
  {
    using namespace bxtdsi;
    Rig rig(info_for(0x5A84, 9, 19200));
    // Port A video, RGB888 on 4 lanes, pipe C; the PLL locked at ratio 93.
    rig.r.poke(0x46080, (1u << 31) | (1u << 30));
    rig.r.poke(0x161000, 93u | (1u << 8));
    rig.r.poke(MipiDeviceReady(0), 1);
    rig.r.poke(BxtMipiPortCtrl(0), kDpiEnable.mask());
    rig.r.poke(MipiDsiFuncPrg(0), 4u | (4u << 7));
    rig.r.poke(MipiCtrl(0), 2u << 7);
    rig.r.poke(BxtMipiTransHactive(0), 1920);
    rig.r.poke(BxtMipiTransVactive(0), 1080);
    rig.r.poke(BxtMipiTransVtotal(0), 1124);
    IntelDisplaySklTakeover takeover(rig.r, rig.info, rig.parts());
    FirmwareState state;
    CHECK(takeover.read(&state) == TakeoverStatus::Ok);
    const FirmwareDsi& d = state.dsi;
    CHECK(d.running && d.ports == 1 && d.pipe == 2 && d.lanes == 4 && !d.command_mode && d.pixel_format == 4);
    CHECK(d.hactive == 1920 && d.vactive == 1080 && d.vtotal == 1125 && d.link_khz == 892800 && d.pixel_clock_khz == 148800);
    CHECK(state.pipe[2].active && state.pipe[2].transcoder == kTranscoderDsi0);
    // An unlocked PLL: no link clock. A port that is ready but neither scanning out nor in command mode is not running.
    rig.r.poke(0x46080, 0);
    CHECK(takeover.read(&state) == TakeoverStatus::Ok && state.dsi.running && state.dsi.link_khz == 0 && state.dsi.pixel_clock_khz == 0);
    rig.r.poke(BxtMipiPortCtrl(0), 0);
    CHECK(takeover.read(&state) == TakeoverStatus::Ok && !state.dsi.running && !state.pipe[2].active);
    // Port C in command mode (8-bit width, no video format), 2 lanes, pipe A.
    rig.r.poke(MipiDeviceReady(1), 1);
    rig.r.poke(MipiDsiFuncPrg(1), 2u | (3u << 13));
    rig.r.poke(MipiCtrl(1), 0);
    CHECK(takeover.read(&state) == TakeoverStatus::Ok && state.dsi.running && state.dsi.ports == 2 && state.dsi.command_mode);
    CHECK(state.dsi.lanes == 2 && state.pipe[0].active && state.pipe[0].transcoder == kTranscoderDsi1);
    rig.r.set_dead(true);
    CHECK(takeover.read(&state) == TakeoverStatus::DeviceNotAnswering);
  }
}

// Meteor Lake: the C10 PHY of port A, its buffer and clock registers answering as the PHY does (reset and power-state updates
// complete, PLL and reference clock requests acknowledged).
struct MtlRig {
  RegisterModel r{"mtl", 0x200000};
  FakeDriverTime time;
  DisplayInfo info = info_for(0x7D41, 14, 38400);
  drivertest::FakeIntelDisplaySklCx0Phy phy{r, 14};
  IntelDisplaySklMsgBus bus{r, time, 14};
  IntelDisplaySklCx0Phy cx0{r, time, info, bus};
  IntelDisplaySklDbuf dbuf{r, time, info};
  IntelDisplaySklTranscoder transcoder{r, time, info};
  IntelDisplaySklPlane planes{r, info, PchType::Mtl};
  MtlRig() {
    for (const uint8_t port : {uint8_t(0), uint8_t(1)}) {
      r.poke(IntelDisplaySklCx0Phy::buf_ctl1(14, port), 1u << 24);   // SOC_PHY_READY
      const uint32_t ctl2 = IntelDisplaySklCx0Phy::buf_ctl2(14, port), clk = IntelDisplaySklCx0Phy::clock_ctl(14, port);
      r.define(ctl2).on_write([this, ctl2](uint64_t raw) {
        uint32_t v = uint32_t(raw);
        v = (v & ~(3u << 28)) | ((v >> 31) & 1u) << 29 | ((v >> 30) & 1u) << 28;   // reset status follows the request
        r.poke(ctl2, v & ~(3u << 24));                                             // power-state updates complete
      });
      r.define(clk).on_write([this, clk](uint64_t raw) {
        uint32_t v = uint32_t(raw) & ~(1u << 30 | 1u << 26 | 1u << 28 | 1u << 24 | 1u << 18);
        for (uint32_t lane = 0; lane < 2; ++lane) {
          if (v & (1u << (31 - 4 * lane))) v |= 1u << (30 - 4 * lane);
          if (v & (1u << (29 - 4 * lane))) v |= 1u << (28 - 4 * lane);
        }
        if (v & (1u << 19)) v |= 1u << 18;
        r.poke(clk, v);
      });
    }
  }
  TakeoverParts parts() { return TakeoverParts{transcoder, planes, dbuf, nullptr, nullptr, nullptr, &cx0, nullptr}; }
  // Transcoder A running DP SST on port A, 4 lanes.
  void transcoder_a() {
    // Port select [30:27] = port A + 1, mode [26:24] 2 (DP SST), 8 bpc, port width [3:1] 3 (4 lanes).
    r.poke(reg::TransDdiFuncCtl(0), kEnable | (1u << 27) | (2u << 24) | (3u << 1));
    r.poke(reg::Transconf(0), kEnable | (1u << 30));
    r.poke(reg::TransHtotal(0), (2199u << 16) | 1919u);
    r.poke(reg::Pipesrc(0), (1919u << 16) | 1079u);
  }
};

void test_version14_phy_pll() {
  MtlRig rig;
  Cx0PortConfig config;
  config.port = kPortA, config.output = PllOutput::Dp, config.port_clock = 270000, config.lanes = 4;
  Cx0PllState state;
  CHECK(c10_state(PllOutput::Dp, 270000, &state.c10));
  CHECK(rig.cx0.enable_pll(config, state) == Cx0Status::Ok);
  rig.transcoder_a();
  IntelDisplaySklTakeover takeover(rig.r, rig.info, rig.parts());
  FirmwareState fw;
  CHECK(takeover.read(&fw) == TakeoverStatus::Ok);
  const FirmwarePort* a = fw.find_port(kPortA);
  CHECK(a != nullptr && a->phy == PhyPll::Cx0 && a->pll_enabled && a->port_clock == 270000 && a->pll < 0);
  CHECK(a != nullptr && !a->cx0.thunderbolt && a->cx0.valfreq == 270000);
  CHECK(fw.active_pipes() == 1);
  // keep(): nothing for the PLL manager to adopt on 14+.
  CHECK(takeover.keep(fw) == TakeoverStatus::Ok);
  // The PLL off: known, not running, no link rate.
  CHECK(rig.cx0.disable_pll(kPortA, PllOutput::Dp) == Cx0Status::Ok);
  CHECK(takeover.read(&fw) == TakeoverStatus::Ok);
  a = fw.find_port(kPortA);
  CHECK(a != nullptr && a->phy == PhyPll::Cx0 && !a->pll_enabled && a->port_clock == 0);
  // Without the PHY layer the PLL stays unknown.
  IntelDisplaySklTakeover blind(rig.r, rig.info, TakeoverParts{rig.transcoder, rig.planes, rig.dbuf});
  CHECK(blind.read(&fw) == TakeoverStatus::Ok);
  a = fw.find_port(kPortA);
  CHECK(a != nullptr && a->phy == PhyPll::None && a->port_clock == 0);
  // A lost device: the PHY's rate register reads all ones.
  rig.r.poke(IntelDisplaySklCx0Phy::clock_ctl(14, kPortA) + 0, 0xFFFFFFFFu);
  rig.r.poke(0x64030, 0xFFFFFFFFu);
  CHECK(takeover.read(&fw) == TakeoverStatus::DeviceNotAnswering);
}

}  // namespace

int main() {
  test_icelake_takeover();
  test_version14_phy_pll();
  test_dsi_takeover();
  test_keep_failures();
  test_decode();
  test_joiners();
  test_pll_routing();
  if (g_failed) {
    printf("IntelDisplaySklTakeoverTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklTakeoverTest: all passed\n");
  return 0;
}
