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

// One full-screen video-mode display path of the DPU (DisplayMdpDpu.md 10.1, 12.8, 15.1) against tests/FakeQcomDisplayBoard.hpp:
// SC7280 (DPU 7.2) and SM8650 (DPU 10) DisplayPort INTFs, one mixer and a MERGE_3D pair, the flush before the timing engine, the
// bandwidth vote and its return to the wrapper's own vote, flips, disable and re-enable, and every refusal (surface, INTF, bandwidth,
// resources, a stuck first frame) leaving nothing reserved, voted or running.
#include <stdio.h>
#include <string>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayBoard.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdssPower.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayScanout.hpp"

using namespace hardware::qcom_display;
using drivertest::EventLog;
using drivertest::FakeDriverTime;
using drivertest::FakePlatformBus;
using drivertest::FakeQcomDisplayDpuModel;
using drivertest::FakeResourceControl;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
using hardware::driver::ResourceStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

PlatformDevice make_mdss(bool two_paths) {
  PlatformDevice d = FakePlatformBus::make("display-subsystem@ae00000", "qcom,sc7280-mdss");
  FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "mdp0-mem", 3);
  if (two_paths) FakePlatformBus::add_reference(d, PlatformReferenceKind::Interconnect, "mdp1-mem", 3);
  return d;
}

struct Rig {
  const Catalog& catalog;
  EventLog log;
  FakeDriverTime time;
  FakeQcomDisplayDpuModel model;
  FakeResourceControl resources{log};
  PlatformDevice mdss;
  DpuInterrupts irqs;
  IrqEvents events;
  Top top;
  Vbif vbif;
  ResourceManager rm;
  DpuScanout scanout;

  explicit Rig(const char* soc = "sc7280", bool two_paths = false)
      : catalog(*find_catalog_by_soc(soc)), model(catalog, time), mdss(make_mdss(two_paths)), irqs(model.mdp, catalog), top(model.mdp, catalog),
        vbif(model.vbif, *catalog.vbif, time), rm(catalog),
        scanout(model.mdp, catalog, top, vbif, irqs, events, rm, time, false, 0, ScanoutBus{&resources, &mdss, 506'666'667}) {
    irqs.reset();
  }
  bool bandwidth_logged(const std::string& line) const {
    for (const std::string& e : log.events)
      if (e.find(line) != std::string::npos) return true;
    return false;
  }
};

DisplayMode mode_1080p60() {
  DisplayMode m{};
  m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
  m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vtotal = 1125;
  m.refresh_hz = 60;
  return m;
}

DisplayMode mode_2160p30() {
  DisplayMode m{};
  m.hdisplay = 3840, m.hsync_start = 4016, m.hsync_end = 4104, m.htotal = 4400;
  m.vdisplay = 2160, m.vsync_start = 2168, m.vsync_end = 2178, m.vtotal = 2250;
  m.refresh_hz = 30;
  return m;
}

ScanoutRequest request_for(const DisplayMode& m, uint32_t pixel_khz, uint64_t address = 0x8000'0000) {
  ScanoutRequest r;
  r.mode = m;
  r.pixel_khz = pixel_khz;
  r.type = IntfType::Dp;
  r.controller = 0;
  r.periph_flush = true;
  r.surface = ScanoutSurface{address, m.hdisplay * 4, m.hdisplay, m.vdisplay};
  return r;
}

}  // namespace

static void test_single_mixer() {
  Rig rig;
  const IntfConfig* intf = rig.catalog.find_intf_for(IntfType::Dp, 0);
  CHECK(intf != nullptr);
  CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None);
  CHECK(rig.scanout.active() && rig.scanout.intf_id() == intf->id && rig.scanout.pipe_count() == 1);
  CHECK(rig.model.timing_engine_on(intf->id));
  CHECK(rig.scanout.resources().mixers == 1 && rig.scanout.resources().merge_3d == kNoBlock);
  // The first frame waited for its vsync (one model frame), the CTL flush was written once and then latched.
  CHECK(rig.time.total_delay_us() >= FakeQcomDisplayDpuModel::kFrameUs && rig.model.flushes >= 1);
  CHECK(rig.model.mdp.peek(rig.catalog.find_ctl(rig.scanout.resources().ctl)->base + ctl_reg::kFlush) == 0);
  // The vote: the mode's average and at least the wrapper's 400 MB/s peak, in kbit/s, on the one memory path.
  CHECK(rig.scanout.vote().avg_kbps_per_path != 0);
  CHECK(rig.bandwidth_logged("set_bandwidth display-subsystem@ae00000 mdp0-mem"));
  CHECK(rig.scanout.underruns() == 0);
  CHECK(rig.model.mdp.violations().empty() && rig.model.vbif.violations().empty());

  // A flip: the new address, flushed and latched at the next vsync.
  const uint32_t flushes = rig.model.flushes;
  CHECK(rig.scanout.flip(0x9000'0000) == ScanoutError::None && rig.model.flushes == flushes + 1);
  const SsppConfig* pipe = rig.catalog.find_sspp(rig.scanout.pipe(0));
  CHECK(pipe != nullptr && rig.model.mdp.peek(pipe->base + dpu_reg::sspp::kSsppSrc0Addr) == 0x9000'0000);

  // Disable: the timing engine off, back to the wrapper's own vote, blocks free (a second enable gets them again).
  rig.log.events.clear();
  rig.scanout.disable();
  CHECK(!rig.scanout.active() && !rig.model.timing_engine_on(intf->id));
  CHECK(rig.bandwidth_logged("mdp0-mem 0 " + std::to_string(kMdssMemPeakKBps * 8)));
  CHECK(rig.scanout.flip(0x9000'0000) == ScanoutError::NotActive);
  CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None && rig.model.timing_engine_on(intf->id));
  // An underrun is counted.
  rig.model.raise(intf->irq_underrun);
  (void)rig.irqs.dispatch(&IrqEvents::handler, &rig.events);
  CHECK(rig.scanout.underruns() == 1);
}

static void test_merge_pair() {
  // 3840 wide is above SC7280's widest mixer: two mixers joined by MERGE_3D, one pipe on each.
  Rig rig("sc7280", true);
  CHECK(rig.catalog.caps->max_mixer_width < 3840);
  CHECK(rig.scanout.enable(request_for(mode_2160p30(), 297'000)) == ScanoutError::None);
  CHECK(rig.scanout.resources().mixers == 2 && rig.scanout.resources().merge_3d != kNoBlock && rig.scanout.pipe_count() == 2);
  CHECK(rig.bandwidth_logged("mdp0-mem") && rig.bandwidth_logged("mdp1-mem"));
  const Merge3dConfig* merge = rig.catalog.find_merge_3d(rig.scanout.resources().merge_3d);
  CHECK(merge != nullptr && rig.model.mdp.peek(merge->base + dpu_reg::merge_3d::kMerge3dMode) != 0);
  rig.scanout.disable();
  CHECK(!rig.scanout.active());
  // 2560 fits one SC7280 mixer (2560) but not one fetch (2400), and the DPU has no source split: a mixer pair, one pipe each.
  CHECK(rig.catalog.caps->max_linewidth < 2560 && !rig.catalog.caps->has_src_split);
  DisplayMode qhd{};
  qhd.hdisplay = 2560, qhd.hsync_start = 2608, qhd.hsync_end = 2640, qhd.htotal = 2720;
  qhd.vdisplay = 1440, qhd.vsync_start = 1443, qhd.vsync_end = 1448, qhd.vtotal = 1481;
  qhd.refresh_hz = 60;
  CHECK(rig.scanout.enable(request_for(qhd, 241'500)) == ScanoutError::None);
  CHECK(rig.scanout.resources().mixers == 2 && rig.scanout.pipe_count() == 2);
  rig.scanout.disable();
}

static void test_newer_generation() {
  // SM8650 (DPU 10): the same path through the newer CTL; DPU 12 and later stage sources in the mixer (not covered by this SoC).
  Rig rig("sm8650");
  CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None && rig.scanout.active());
  rig.scanout.disable();
}

static void test_refusals() {
  {
    Rig rig;
    ScanoutRequest r = request_for(mode_1080p60(), 148'500);
    r.surface.width = 1280;   // a surface unlike the mode
    CHECK(rig.scanout.enable(r) == ScanoutError::BadArgument && !rig.scanout.active());
    r = request_for(mode_1080p60(), 148'500, 0);
    CHECK(rig.scanout.enable(r) == ScanoutError::BadArgument);
    r = request_for(mode_1080p60(), 0);
    CHECK(rig.scanout.enable(r) == ScanoutError::BadArgument);
    r = request_for(mode_1080p60(), 148'500);
    r.controller = 7;   // no DP INTF for that controller
    CHECK(rig.scanout.enable(r) == ScanoutError::NoIntf);
    DisplayMode odd = mode_2160p30();
    odd.hdisplay = 3841, odd.hsync_start = 4017, odd.hsync_end = 4105, odd.htotal = 4401;
    r = request_for(odd, 297'000);
    CHECK(rig.scanout.enable(r) == ScanoutError::BadArgument);   // a mixer pair needs an even width
    CHECK(rig.log.events.empty());   // nothing voted
    // Still able to run after the refusals.
    CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None);
  }
  {
    // A mode far above the catalog's bandwidth: refused before anything is reserved or written.
    Rig rig;
    DisplayMode huge = mode_1080p60();
    huge.refresh_hz = 2000;
    CHECK(rig.scanout.enable(request_for(huge, 4'950'000)) == ScanoutError::BandwidthExceeded);
    CHECK(rig.model.flushes == 0 && rig.log.events.empty());
    CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None);
  }
  {
    // The first frame never completes: Commit, the timing engine off again, the vote returned, the blocks released.
    Rig rig;
    rig.model.vsync_stopped = true;
    CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::Commit);
    CHECK(rig.scanout.commit_error() == CommitError::Timeout && !rig.scanout.active());
    const IntfConfig* intf = rig.catalog.find_intf_for(IntfType::Dp, 0);
    CHECK(!rig.model.timing_engine_on(intf->id));
    CHECK(rig.bandwidth_logged("mdp0-mem 0 " + std::to_string(kMdssMemPeakKBps * 8)));
    rig.model.vsync_stopped = false;
    CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None);
  }
  {
    // The bandwidth vote Unsupported (no interconnect driver): the display still runs.
    Rig rig;
    rig.resources.fail("set_bandwidth", "mdp0-mem", ResourceStatus::Unsupported, false);
    CHECK(rig.scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None);
  }
  {
    // No resources at all (ScanoutBus without a resource control): no vote, the display still runs.
    EventLog log;
    FakeDriverTime time;
    const Catalog& catalog = *find_catalog_by_soc("sc7280");
    FakeQcomDisplayDpuModel model(catalog, time);
    DpuInterrupts irqs(model.mdp, catalog);
    IrqEvents events;
    Top top(model.mdp, catalog);
    Vbif vbif(model.vbif, *catalog.vbif, time);
    ResourceManager rm(catalog);
    DpuScanout scanout(model.mdp, catalog, top, vbif, irqs, events, rm, time, false, 0, ScanoutBus{});
    irqs.reset();
    CHECK(scanout.enable(request_for(mode_1080p60(), 148'500)) == ScanoutError::None);
    scanout.disable();
  }
  for (const ScanoutError e : {ScanoutError::None, ScanoutError::BadArgument, ScanoutError::NoIntf, ScanoutError::Resources,
                               ScanoutError::BandwidthExceeded, ScanoutError::Block, ScanoutError::Interrupt, ScanoutError::Commit,
                               ScanoutError::NotActive})
    CHECK(std::string(scanout_error_name(e)) != "unknown");
}

int main() {
  test_single_mixer();
  test_merge_pair();
  test_newer_generation();
  test_refusals();
  if (g_failed) {
    printf("QcomDisplayScanoutTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("QcomDisplayScanoutTest: all tests passed\n");
  return 0;
}
