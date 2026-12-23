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

// MDP4 (DisplayMdpDpu.md 5.17, 7.4, 10.4, 12.6, 14.3) against a register model of the MDP4 region and FakeResourceControl: the
// bring-up per revision and core clock, mixer staging and flush bits, overlay stages, DMA engines and DISP_INTF_SEL, the timing
// engines, the LVDS PLL (lock, time-out) and PHY (18/24 bpp, one/two channels), interrupts, and the failure paths.
#include <stdio.h>
#include <string>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeResourceControl;
using drivertest::RegisterModel;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;
namespace r = hardware::qcom_display::mdp_reg::mdp4;
namespace irq = hardware::qcom_display::mdp_reg::mdp4_irq;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

struct Rig {
  EventLog log;
  FakeDriverTime time{&log};
  RegisterModel mdp{"mdp", 0x100000, &log};
};

static void test_staging_and_overlay() {
  Rig g;
  CHECK(mdp4_stage_pipe(g.mdp, Mdp4Pipe::Vg1, 0, 1) == Mdp4Error::None);
  CHECK(mdp4_stage_pipe(g.mdp, Mdp4Pipe::Rgb2, 1, 3) == Mdp4Error::None);
  CHECK(g.mdp.peek(r::kLayermixerInCfg) == (1u | (0xbu << 12)));
  CHECK(mdp4_stage_pipe(g.mdp, Mdp4Pipe::Vg1, 0, 0) == Mdp4Error::None && g.mdp.peek(r::kLayermixerInCfg) == (0xbu << 12));
  CHECK(mdp4_stage_pipe(g.mdp, Mdp4Pipe::Vg3, 1, 5) == Mdp4Error::None && (g.mdp.peek(r::kLayermixerInCfg) >> 20) == 0xd);
  CHECK(mdp4_stage_pipe(g.mdp, Mdp4Pipe::Vg1, 2, 1) == Mdp4Error::BadArgument && mdp4_stage_pipe(g.mdp, Mdp4Pipe::Vg1, 0, 6) == Mdp4Error::BadArgument);
  CHECK(mdp4_stage_pipe(g.mdp, static_cast<Mdp4Pipe>(6), 0, 1) == Mdp4Error::BadArgument);
  CHECK(mdp4_pipe_flush(Mdp4Pipe::Vg1) == 4 && mdp4_pipe_flush(Mdp4Pipe::Vg2) == 8 && mdp4_pipe_flush(Mdp4Pipe::Rgb1) == 16 &&
        mdp4_pipe_flush(Mdp4Pipe::Rgb2) == 32 && mdp4_pipe_flush(Mdp4Pipe::Rgb3) == 0 && mdp4_pipe_flush(Mdp4Pipe::Vg3) == 0);
  CHECK(mdp4_overlay_flush(0) == 1 && mdp4_overlay_flush(1) == 2 && mdp4_overlay_flush(2) == 0);
  mdp4_flush(g.mdp, 0x15);
  CHECK(g.mdp.peek(r::kOverlayFlush) == 0x15);

  Mdp4Overlay ovlp1(g.mdp, 1);   // base 0x18000
  CHECK(ovlp1.set_output(1280, 720) == Mdp4Error::None);
  CHECK(g.mdp.wrote_in_order({{0x1800c, 0}, {0x18008, 720u << 16 | 1280}, {0x18010, 0}, {0x18004, 1}}));
  CHECK(ovlp1.set_stage(2, true) == Mdp4Error::None);   // STAGE0
  CHECK(g.mdp.peek(0x18104) == (2u | 2u << 4 | 1u << 6) && g.mdp.peek(0x18108) == 0xff && g.mdp.peek(0x1810c) == 0 && g.mdp.peek(0x19004) == 1);
  CHECK(ovlp1.set_stage(5, false) == Mdp4Error::None);   // STAGE3: 0x160, CO3 0x1b84
  CHECK(g.mdp.peek(0x18160) == (1u << 4) && g.mdp.peek(0x18164) == 0xff && g.mdp.peek(0x19b84) == 1 && g.mdp.writes_to(0x18178) == std::vector<uint64_t>{0});
  CHECK(ovlp1.set_stage(1, true) == Mdp4Error::BadArgument && ovlp1.set_stage(6, true) == Mdp4Error::BadArgument);
  CHECK(ovlp1.set_output(0, 10) == Mdp4Error::BadArgument && Mdp4Overlay(g.mdp, 3).set_output(1, 1) == Mdp4Error::BadArgument);
  CHECK(ovlp1.flush_bit() == r::kOverlayFlushOvlp1);
  Mdp4Overlay ovlp2(g.mdp, 2);   // 0x88000
  CHECK(ovlp2.set_output(64, 64) == Mdp4Error::None && g.mdp.peek(0x88008) == (64u << 16 | 64));
}

static void test_dma_and_timing() {
  Rig g;
  Mdp4Dma p(g.mdp, Mdp4DmaId::P), e(g.mdp, Mdp4DmaId::E), s(g.mdp, Mdp4DmaId::S);
  CHECK(p.set_config({6, true, true}) == Mdp4Error::None && g.mdp.peek(0x90000) == (0x2au | 0x21u << 8 | 0x80u | 1u << 24));
  CHECK(e.set_config({8, false, false}) == Mdp4Error::None && g.mdp.peek(0xb0000) == (0x3fu | 0x21u << 8));
  CHECK(s.set_config({7, false, false}) == Mdp4Error::BadArgument);
  CHECK(p.set_source_overlay(800, 480) == Mdp4Error::None && g.mdp.peek(0x90004) == (480u << 16 | 800) && g.mdp.writes_to(r::kDmaEQuant).empty());
  CHECK(e.set_source_overlay(1920, 1080) == Mdp4Error::None && g.mdp.peek(0xb0004) == (1080u << 16 | 1920));
  CHECK(g.mdp.peek(r::kDmaEQuant) == 0x00ff0000 && g.mdp.peek(r::kDmaEQuant + 8) == 0x00ff0000 && g.mdp.peek(0xb0008) == 0);
  CHECK(e.set_source_overlay(0, 1) == Mdp4Error::BadArgument);
  p.select_interface(Mdp4Intf::DsiVideo);
  CHECK(g.mdp.peek(r::kDispIntfSel) == (1u | r::kDispIntfSelDsiVideo));
  e.select_interface(Mdp4Intf::LcdcDtv);
  s.select_interface(Mdp4Intf::DsiCmd);
  CHECK(g.mdp.peek(r::kDispIntfSel) == (1u | 2u << 2 | r::kDispIntfSelDsiCmd));   // DSI command replaces DSI video
  CHECK(p.done_irq() == irq::kDmaPDone && s.done_irq() == irq::kDmaSDone && e.done_irq() == irq::kDmaEDone);

  const DisplayMode m{1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 60, true, false};
  Mdp4Timing dtv(g.mdp, Mdp4TimingKind::Dtv);
  CHECK(dtv.program(m) == Mdp4Error::None);
  CHECK(g.mdp.peek(r::kDtvHsyncCtrl) == (2200u << 16 | 44) && g.mdp.peek(r::kDtvVsyncPeriod) == 2'475'000 && g.mdp.peek(r::kDtvVsyncLen) == 11'000);
  CHECK(g.mdp.peek(r::kDtvDisplayHctrl) == (2111u << 16 | 192) && g.mdp.peek(r::kDtvDisplayVstart) == 90'200 && g.mdp.peek(r::kDtvDisplayVend) == 2'466'199);
  CHECK(g.mdp.peek(r::kDtvUnderflowClr) == 0x800000ff && g.mdp.peek(r::kDtvCtrlPolarity) == 1 && g.mdp.writes_to(r::kDtvActiveVend) == std::vector<uint64_t>{0});
  dtv.set_enabled(true);
  CHECK(g.mdp.peek(r::kDtvEnable) == 1 && g.mdp.writes_to(r::kLcdcEnable).empty());
  Mdp4Timing lcdc(g.mdp, Mdp4TimingKind::Lcdc), dsi(g.mdp, Mdp4TimingKind::Dsi);
  CHECK(lcdc.program(m) == Mdp4Error::None && g.mdp.peek(r::kLcdcDisplayVend) == 2'466'199);
  CHECK(dsi.program(m) == Mdp4Error::None && g.mdp.peek(r::kDsiHsyncCtrl) == (2200u << 16 | 44));
  DisplayMode bad = m;
  bad.vsync_end = 1200;
  CHECK(lcdc.program(bad) == Mdp4Error::BadArgument);
}

static void test_lvds() {
  Rig g;
  g.mdp.define(r::kLvdsPhyPllLocked).script({0, 0, 1});
  Mdp4Lvds lvds(g.mdp, g.time);
  CHECK(lvds.pll_enable(72'000'000) == Mdp4Error::None);
  CHECK(g.mdp.wrote_exactly({{r::kLcdcLvdsPhyReset, 0x33}, {r::kLcdcLvdsPhyReset, 0}, {r::kLvdsPhyPllCtrl1, 0x8f}, {r::kLvdsPhyPllCtrl2, 0x30},
                              {r::kLvdsPhyPllCtrl3, 0xc6}, {r::kLvdsPhyPllCtrl5, 0x10}, {r::kLvdsPhyPllCtrl6, 0x07}, {r::kLvdsPhyPllCtrl7, 0x62},
                              {r::kLvdsPhyPllCtrl8, 0x41}, {r::kLvdsPhyPllCtrl9, 0x0d}, {r::kLvdsPhyPllCtrl0, 1}}));
  CHECK(g.mdp.read_count(r::kLvdsPhyPllLocked) == 3);
  CHECK(lvds.pll_enable(65'000'000) == Mdp4Error::Unsupported);
  RegisterModel never("never", 0x100000, &g.log);
  Mdp4Lvds stuck(never, g.time);
  CHECK(stuck.pll_enable(72'000'000) == Mdp4Error::Timeout && never.read_count(r::kLvdsPhyPllLocked) == 1000 && never.peek(r::kLvdsPhyPllCtrl0) == 0);

  // 24 bpp, one channel.
  g.mdp.clear_log();
  g.log.clear();
  CHECK(lvds.phy_enable(24, 1, false) == Mdp4Error::None);
  CHECK(g.mdp.peek(r::kLcdcLvdsMuxCtl3To0) == 0x03040508 && g.mdp.peek(r::kLcdcLvdsMuxCtl6To4) == 0x000102);
  CHECK(g.mdp.peek(r::kLcdcLvdsMuxCtl3To0 + 24) == 0x0f16171b && g.mdp.peek(r::kLcdcLvdsMuxCtl6To4 + 24) == 0x06070e);
  const uint32_t intf24 = 0xf00u | r::kLcdcLvdsIntfCtlCh1ClkLaneEn | r::kLcdcLvdsIntfCtlModeSel | r::kLcdcLvdsIntfCtlEnable;
  CHECK(g.mdp.peek(r::kLcdcLvdsIntfCtl) == intf24 && g.mdp.peek(r::kLvdsPhyCfg2) == 0x30);
  CHECK(g.mdp.wrote_in_order({{r::kLvdsPhyCfg0, 0x40}, {r::kLcdcLvdsIntfCtl, intf24}, {r::kLvdsPhyCfg2, 0x30}, {r::kLvdsPhyCfg0, 0x50}}));
  CHECK(g.log.in_order({"mdp w 0xc3108 0x30", "delay 1", "mdp w 0xc3100 0x50"}));
  // 18 bpp, two channels, swapped: three mux rows, lanes 0..2 on both channels, RGB_OUT.
  RegisterModel two("two", 0x100000, &g.log);
  Mdp4Lvds dual(two, g.time);
  CHECK(dual.phy_enable(18, 2, true) == Mdp4Error::None);
  CHECK(two.peek(r::kLcdcLvdsMuxCtl3To0 + 16) == 0x1718191a && two.writes_to(r::kLcdcLvdsMuxCtl3To0 + 24).empty());
  CHECK(two.peek(r::kLcdcLvdsIntfCtl) == (0x700u | 0x7000u | r::kLcdcLvdsIntfCtlRgbOut | r::kLcdcLvdsIntfCtlCh1ClkLaneEn |
                                         r::kLcdcLvdsIntfCtlCh2ClkLaneEn | r::kLcdcLvdsIntfCtlChSwap | r::kLcdcLvdsIntfCtlEnable));
  CHECK(two.peek(r::kLvdsPhyCfg0) == 0xd0);
  CHECK(dual.phy_enable(16, 1, false) == Mdp4Error::Unsupported && dual.phy_enable(24, 3, false) == Mdp4Error::BadArgument);
  dual.phy_disable();
  dual.pll_disable();
  CHECK(two.peek(r::kLvdsPhyCfg0) == 0 && two.peek(r::kLcdcLvdsIntfCtl) == 0 && two.peek(r::kLvdsPhyPllCtrl0) == 0);
}

static void test_interrupts() {
  Rig g;
  g.mdp.define(r::kIntrClear).write_one_to_clear().clears(r::kIntrStatus);
  Mdp4Interrupts i(g.mdp);
  i.reset();
  CHECK(g.mdp.wrote_in_order({{r::kIntrClear, 0xffffffff}, {r::kIntrEnable, 0}}));
  g.mdp.clear_log();
  i.enable(irq::kDmaPDone | irq::kPrimaryVsync);
  CHECK(g.mdp.wrote_exactly({{r::kIntrClear, irq::kDmaPDone | irq::kPrimaryVsync}, {r::kIntrEnable, irq::kDmaPDone | irq::kPrimaryVsync}}));
  g.mdp.poke(r::kIntrStatus, irq::kDmaPDone | irq::kExternalVsync);
  CHECK(i.handle() == irq::kDmaPDone && g.mdp.peek(r::kIntrStatus) == irq::kExternalVsync && i.handle() == 0);
  i.disable(irq::kDmaPDone);
  CHECK(i.enabled() == irq::kPrimaryVsync && g.mdp.peek(r::kIntrEnable) == irq::kPrimaryVsync);
}

static PlatformDevice make_mdp(bool lut) {
  PlatformDevice d = FakePlatformBus::make("mdp@5100000", "qcom,mdp4");
  for (const char* c : {"core_clk", "iface_clk", "bus_clk"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  if (lut) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, "lut_clk", 2);
  return d;
}

struct CoreRig {
  EventLog log;
  FakeDriverTime time{&log};
  FakeResourceControl resources{log};
  RegisterModel mdp{"mdp", 0x100000, &log};
  PlatformDevice device;
  Mdp4Core core;
  int attaches = 0, detaches = 0;
  bool refuse = false;
  CoreRig(uint32_t version, bool lut) : device(make_mdp(lut)), core(mdp, resources, device, time) {
    mdp.define(r::kVersion).reset_value(version).read_only();
  }
  Mdp4Platform platform(uint64_t hz) {
    Mdp4Platform p;
    p.max_core_clk_hz = hz;
    p.iommu_context = this;
    p.attach_iommu = [](void* c) {
      CoreRig* rig = static_cast<CoreRig*>(c);
      ++rig->attaches;
      rig->log.add("attach_iommu");
      return !rig->refuse;
    };
    p.detach_iommu = [](void* c) { ++static_cast<CoreRig*>(c)->detaches; };
    return p;
  }
};

static void test_core() {
  {
    // APQ8064: revision 2, LUT clock, 266.667 MHz.
    CoreRig g(0x04020000, true);
    CHECK(g.core.bring_up(g.platform(266'667'000)) == Mdp4Error::None && g.core.running() && g.core.revision() == 2 && g.core.core_clk_hz() == 266'667'000);
    CHECK(g.log.in_order({"clock_set_rate mdp@5100000 core_clk 266667000", "clock_enable mdp@5100000 core_clk", "clock_enable mdp@5100000 iface_clk",
                          "clock_enable mdp@5100000 bus_clk", "mdp r 0x0 0x4020000", "clock_enable mdp@5100000 lut_clk", "mdp w 0xc0 0x707ffff",
                          "mdp w 0xc4 0x3073f3f", "mdp w 0x70 0x3", "mdp w 0x4c 0x2222", "mdp w 0x91004 0x47", "mdp w 0xa1004 0x47",
                          "mdp w 0xb1004 0x47", "mdp w 0x21004 0x47", "mdp w 0x31004 0x47", "mdp w 0x100fc 0x1", "mdp w 0x10100 0x0",
                          "mdp w 0x20058 0x0", "mdp w 0x30058 0x0", "mdp w 0x90070 0x0", "mdp w 0xa0028 0x0", "mdp w 0x10200 0x0",
                          "mdp w 0x18200 0x0", "mdp w 0x3c 0x1", "mdp w 0x58 0xffffffff", "mdp w 0x50 0x0", "mdp w 0xd0000 0x0",
                          "mdp w 0xc0000 0x0", "mdp w 0xe0000 0x0", "delay 16000", "attach_iommu"}));
    g.core.suspend();
    CHECK(g.core.suspended() && g.resources.all_off());
    CHECK(g.core.resume() == Mdp4Error::None && g.resources.enable_count(g.device, "lut_clk") == 1);
    g.core.shut_down();
    CHECK(g.resources.all_off() && g.resources.unbalanced == 0 && g.detaches == 1 && g.core.resume() == Mdp4Error::NotRunning);
  }
  {
    // MSM8x60 revision 0 at a slow clock: the slow fetch values, no CS controllers, no update method, no RESET_STATUS, no LUT.
    CoreRig g(0x04000000, true);
    g.resources.set_rate(g.device, "core_clk", 85'330'000);
    CHECK(g.core.bring_up(g.platform(0)) == Mdp4Error::None && g.core.core_clk_hz() == 85'330'000);
    CHECK(g.mdp.peek(0x91004) == 0x27 && g.mdp.peek(0x21004) == 0x43 && g.mdp.writes_to(r::kCsController0).empty() &&
          g.mdp.writes_to(r::kLayermixerInCfgUpdateMethod).empty() && g.mdp.writes_to(r::kResetStatus).empty());
    CHECK(g.resources.enable_count(g.device, "lut_clk") == 0);
    // Revision 0 at 90 MHz or more: the fast values.
    CoreRig f(0x04000000, false);
    CHECK(f.core.bring_up(f.platform(200'000'000)) == Mdp4Error::None && f.mdp.peek(0x91004) == 0x47 && f.mdp.peek(0x31004) == 0x47);
    // Revision 1: fast values whatever the clock, no CS controllers.
    CoreRig o(0x04010000, false);
    o.resources.set_rate(o.device, "core_clk", 50'000'000);
    CHECK(o.core.bring_up(o.platform(0)) == Mdp4Error::None && o.mdp.peek(0xa1004) == 0x47 && o.mdp.writes_to(r::kCsController0).empty());
  }
}

static void test_core_failures() {
  {
    CoreRig g(0xffffffff, false);
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::DeviceGone && g.resources.all_off());
  }
  {
    CoreRig g(0x05000000, false);
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::WrongVersion && g.resources.all_off());
    CoreRig h(0x04030000, false);
    CHECK(h.core.bring_up(h.platform(200'000'000)) == Mdp4Error::WrongVersion && h.resources.all_off());
  }
  {
    CoreRig g(0x04020000, false);   // revision 2 without lut_clk
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::Clock && g.resources.all_off());
  }
  {
    CoreRig g(0x04020000, true);
    g.resources.fail("clock_enable", "lut_clk", ResourceStatus::Failed);
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::Clock && g.resources.all_off() && g.resources.unbalanced == 0);
  }
  {
    CoreRig g(0x04020000, true);
    g.resources.fail("clock_set_rate", "core_clk", ResourceStatus::Failed);
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::Clock && g.resources.all_off());
  }
  {
    CoreRig g(0x04020000, true);
    g.resources.fail("clock_enable", "iface_clk", ResourceStatus::Unsupported);
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::None && g.core.unsupported_clocks() == 2);
  }
  {
    CoreRig g(0x04020000, true);
    g.refuse = true;
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::Iommu && g.resources.all_off() && g.detaches == 0);
  }
  {
    CoreRig g(0x04020000, true);
    CHECK(g.core.bring_up(g.platform(200'000'000)) == Mdp4Error::None);
    g.core.suspend();
    g.resources.fail("clock_enable", "bus_clk", ResourceStatus::Failed);
    CHECK(g.core.resume() == Mdp4Error::Clock && g.core.suspended() && g.resources.all_off());
    CHECK(g.core.resume() == Mdp4Error::None);
  }
}

int main() {
  test_staging_and_overlay();
  test_dma_and_timing();
  test_lvds();
  test_interrupts();
  test_core();
  test_core_failures();
  if (g_failed) {
    printf("QcomDisplayMdp4Test: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayMdp4Test: all passed\n");
  return 0;
}
