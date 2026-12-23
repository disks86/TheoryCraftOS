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

// The MDP4 display path (QcomDisplayMdp4Scanout, DisplayMdpDpu.md 5.17, 7.4, 10.4, 14.3) against FakeQcomDisplayMdp4Model: SRC_FORMAT in
// the MDP4 layout, the pipe registers and refusals, the block choice (HDMI on DTV / DMA_E / OVLP1 / RGB2, DSI 0 on DSI / DMA_P / OVLP0 /
// RGB1), a whole HDMI path on APQ8064 with its completion by the EXTERNAL_VSYNC interrupt, both delivered (the test calls the interrupt
// part as the line would) and polled, flip, the underrun count, disable, the vsync time-out and the refusals.
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayMdp.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp4Scanout.hpp"

using namespace hardware::qcom_display;
using namespace drivertest;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
namespace r = hardware::qcom_display::mdp_reg::mdp4;
namespace irq = hardware::qcom_display::mdp_reg::mdp4_irq;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kFb = 0x80000000;
const DisplayMode k1080p{1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 60, false, false};
const DisplayMode k720p{1280, 1390, 1430, 1650, 720, 725, 730, 750, 60, true, true};

const PixelFormat& xrgb() { return *find_format(FormatId::Xrgb8888, false); }
uint32_t pipe_reg(Mdp4Pipe pipe, uint32_t offset) { return offset + static_cast<uint32_t>(pipe) * r::kPipeStride; }

PlatformDevice make_mdp() {
  PlatformDevice d = FakePlatformBus::make("mdp@5100000", "qcom,mdp4");
  for (const char* c : {"core_clk", "iface_clk", "bus_clk", "lut_clk"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  return d;
}

struct Rig {
  EventLog log;
  FakeDriverTime time;
  FakeResourceControl resources{log};
  FakeQcomDisplayMdp4Model model;
  PlatformDevice device = make_mdp();
  Mdp4Core core{model.mdp, resources, device, time};
  Mdp4Scanout scanout;
  // `delivered`: the model's interrupts reach the path's interrupt part at once, as the MDP4 line would.
  explicit Rig(bool delivered, bool up = true) : model(time, 2), scanout(model.mdp, core, time, delivered) {
    if (delivered) model.on_raise = [this] {
      if (model.any_pending()) (void)scanout.handle_interrupt();
    };
    if (up) CHECK(core.bring_up(Mdp4Platform{266'666'667}) == Mdp4Error::None);
  }
  uint32_t peek(uint64_t offset) const { return static_cast<uint32_t>(model.mdp.peek(offset)); }
};

ScanoutRequest request(const DisplayMode& mode, uint32_t pixel_khz, IntfType type = IntfType::Hdmi, uint8_t controller = 0) {
  ScanoutRequest q;
  q.mode = mode;
  q.pixel_khz = pixel_khz;
  q.type = type;
  q.controller = controller;
  q.surface = ScanoutSurface{kFb, ((mode.hdisplay * 4 + 63) / 64) * 64, mode.hdisplay, mode.vdisplay};
  return q;
}

}  // namespace

static void test_src_format() {
  uint32_t v = 0;
  // XRGB8888: 8-bit codes, 4 bytes, unpack count 4 at [14:13], tight.
  CHECK(mdp4_src_format(xrgb(), &v) && v == (0xffu | 3u << r::kPipeSrcFormatCppShift | 3u << r::kPipeSrcFormatUnpackCountShift |
                                              r::kPipeSrcFormatUnpackTight));
  CHECK(mdp4_src_format(*find_format(FormatId::Argb8888, false), &v) && (v & r::kPipeSrcFormatAlphaEnable) != 0);
  // NV12: the MDP4 positions of FETCH_PLANES and CHROMA_SAMP.
  CHECK(mdp4_src_format(*find_format(FormatId::Nv12, false), &v) && ((v >> r::kPipeSrcFormatFetchPlanesShift) & 3) == 2 &&
        ((v >> r::kPipeSrcFormatChromaSampShift) & 3) == 3);
  CHECK(!mdp4_src_format(*find_format(FormatId::Xrgb8888, true), &v) && v == 0);
  CHECK(!mdp4_src_format(*find_format(FormatId::Xrgb2101010, false), &v));
}

static void test_pipe() {
  Rig g(true);
  CHECK(mdp4_program_pipe(g.model.mdp, Mdp4Pipe::Rgb2, xrgb(), Mdp4PipePlane{kFb, 7680, 1920, 1080}) == Mdp4Error::None);
  CHECK(g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcSize)) == 0x04380780 && g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeDstSize)) == 0x04380780);
  CHECK(g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcp0Base)) == kFb && g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcStrideA)) == 7680);
  CHECK(g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcUnpack)) == encode_unpack_pattern(xrgb()));
  uint32_t format = 0;
  CHECK(mdp4_src_format(xrgb(), &format) && g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcFormat)) == format);
  const size_t before = g.model.mdp.writes().size();
  CHECK(mdp4_program_pipe(g.model.mdp, static_cast<Mdp4Pipe>(6), xrgb(), Mdp4PipePlane{kFb, 7680, 1920, 1080}) == Mdp4Error::BadArgument);
  CHECK(mdp4_program_pipe(g.model.mdp, Mdp4Pipe::Rgb2, *find_format(FormatId::Nv12, false), Mdp4PipePlane{kFb, 7680, 64, 64}) ==
        Mdp4Error::BadArgument);
  CHECK(mdp4_program_pipe(g.model.mdp, Mdp4Pipe::Rgb2, xrgb(), Mdp4PipePlane{kFb, 7680, 0, 64}) == Mdp4Error::BadArgument);
  CHECK(mdp4_program_pipe(g.model.mdp, Mdp4Pipe::Rgb2, xrgb(), Mdp4PipePlane{kFb, 100, 64, 64}) == Mdp4Error::BadArgument);
  CHECK(mdp4_program_pipe(g.model.mdp, Mdp4Pipe::Rgb2, xrgb(), Mdp4PipePlane{kFb, 0x10000, 1920, 64}) == Mdp4Error::BadArgument);
  CHECK(mdp4_program_pipe(g.model.mdp, Mdp4Pipe::Rgb2, xrgb(), Mdp4PipePlane{0xfffff000ull, 7680, 1920, 2}) == Mdp4Error::BadArgument);
  CHECK(g.model.mdp.writes().size() == before);
}

static void test_choice() {
  Mdp4PathBlocks b = choose_mdp4_path(IntfType::Hdmi, 0);
  CHECK(b.valid && b.timing == Mdp4TimingKind::Dtv && b.dma == Mdp4DmaId::E && b.ovlp == 1 && b.pipe == Mdp4Pipe::Rgb2 &&
        b.intf == Mdp4Intf::LcdcDtv && b.vsync_irq == irq::kExternalVsync && b.underrun_irq == irq::kExternalIntfUderrun);
  b = choose_mdp4_path(IntfType::Dsi, 0);
  CHECK(b.valid && b.timing == Mdp4TimingKind::Dsi && b.dma == Mdp4DmaId::P && b.ovlp == 0 && b.pipe == Mdp4Pipe::Rgb1 &&
        b.intf == Mdp4Intf::DsiVideo && b.vsync_irq == irq::kPrimaryVsync);
  CHECK(!choose_mdp4_path(IntfType::Dsi, 1).valid && !choose_mdp4_path(IntfType::Dp, 0).valid && !choose_mdp4_path(IntfType::None, 0).valid);
}

static void check_off(Rig& g) {
  CHECK(!g.model.dtv_on() && !g.scanout.active());
  CHECK(g.peek(r::kIntrEnable) == 0);
  CHECK(((g.peek(r::kLayermixerInCfg) >> (4 * static_cast<uint32_t>(Mdp4Pipe::Rgb2))) & 7) == 0);
}

static void run_hdmi(bool delivered) {
  Rig g(delivered);
  CHECK(g.scanout.mode_fits(k1080p, 148'500));
  const uint64_t start = g.time.now_us();
  CHECK(g.scanout.enable(request(k1080p, 148'500)) == ScanoutError::None && g.scanout.active() && g.model.dtv_on());
  // Done at the first vsync (16 ms in the model), well inside the 84 ms limit.
  CHECK(g.time.now_us() - start >= FakeQcomDisplayMdp4Model::kFrameUs && g.time.now_us() - start < Mdp4Scanout::kVsyncTimeoutUs);
  CHECK(g.scanout.vsyncs() >= 1 && g.model.vsyncs >= 1);
  // RGB2 on the base stage of mixer 1, RGB2 and OVLP1 flushed, DMA_E on the LCDC/DTV interface; only the underrun interrupt stays on.
  const uint32_t nibble = (g.peek(r::kLayermixerInCfg) >> (4 * static_cast<uint32_t>(Mdp4Pipe::Rgb2))) & 0xf;
  CHECK((nibble & 7) == hardware::qcom_display::mdp_reg::mdp_mixer_stage_id::kStageBase && (nibble & 8) != 0);
  CHECK(g.model.mdp.writes_to(r::kOverlayFlush).size() == 1 &&
        g.model.mdp.writes_to(r::kOverlayFlush)[0] == (r::kOverlayFlushRgb2 | r::kOverlayFlushOvlp1));
  CHECK(g.peek(r::kIntrEnable) == irq::kExternalIntfUderrun);
  CHECK(g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcp0Base)) == kFb);
  // The order: pipe, stage, flush, then the timing engine.
  CHECK(g.model.mdp.wrote_in_order({{pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcp0Base), kFb},
                                    {r::kOverlayFlush, r::kOverlayFlushRgb2 | r::kOverlayFlushOvlp1}, {r::kDtvEnable, 1}}));
  // Underruns are counted; a vsync while it is not enabled is not ours.
  g.model.on_raise = nullptr;
  g.model.raise(irq::kExternalIntfUderrun);
  CHECK(g.scanout.handle_interrupt() && g.scanout.underruns() == 1 && (g.peek(r::kIntrStatus) & irq::kExternalIntfUderrun) == 0);
  g.model.mdp.poke(r::kIntrStatus, 0);
  CHECK(!g.scanout.handle_interrupt());
  if (delivered) g.model.on_raise = [&g] {
    if (g.model.any_pending()) (void)g.scanout.handle_interrupt();
  };
  // Flip: the new address, RGB2 flushed, done at the next vsync.
  CHECK(g.scanout.flip(kFb + 0x800000) == ScanoutError::None && g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcp0Base)) == kFb + 0x800000);
  CHECK(g.model.mdp.writes_to(r::kOverlayFlush).back() == r::kOverlayFlushRgb2 && g.peek(r::kIntrEnable) == irq::kExternalIntfUderrun);
  CHECK(g.scanout.flip(0x100000000ull) == ScanoutError::BadArgument);
  // Another mode replaces the path.
  CHECK(g.scanout.enable(request(k720p, 74'250)) == ScanoutError::None && g.peek(pipe_reg(Mdp4Pipe::Rgb2, r::kPipeSrcSize)) == (720u << 16 | 1280));
  g.scanout.disable();
  check_off(g);
  CHECK(g.scanout.flip(kFb) == ScanoutError::NotActive);
  g.time.advance(100'000);   // the engine is off: no more vsyncs
}

static void test_hdmi() {
  run_hdmi(true);
  run_hdmi(false);
}

static void test_failures() {
  {
    // No vsync: Commit after 84 ms, everything undone.
    Rig g(true);
    g.model.vsync_stopped = true;
    const uint64_t start = g.time.now_us();
    CHECK(g.scanout.enable(request(k1080p, 148'500)) == ScanoutError::Commit && g.scanout.mdp4_error() == Mdp4Error::Timeout);
    CHECK(g.time.now_us() - start >= Mdp4Scanout::kVsyncTimeoutUs);
    check_off(g);
  }
  {
    Rig g(false);
    const size_t before = g.model.mdp.writes().size();
    CHECK(g.scanout.enable(request(k1080p, 148'500, IntfType::Dp)) == ScanoutError::NoIntf);
    CHECK(g.scanout.enable(request(k1080p, 148'500, IntfType::Dsi, 1)) == ScanoutError::NoIntf);
    ScanoutRequest q = request(k1080p, 148'500);
    q.surface.height = 720;
    CHECK(g.scanout.enable(q) == ScanoutError::BadArgument);
    CHECK(g.scanout.enable(request(k1080p, 0)) == ScanoutError::BadArgument);
    CHECK(g.model.mdp.writes().size() == before);
    DisplayMode bad = k1080p;
    bad.vsync_end = bad.vsync_start;
    CHECK(!g.scanout.mode_fits(bad, 148'500) && g.scanout.enable(request(bad, 148'500)) == ScanoutError::BadArgument);
    DisplayMode huge = k1080p;
    huge.htotal = 0x10000;
    CHECK(!g.scanout.mode_fits(huge, 148'500));
    // A surface past 4 GiB: refused at the pipe, nothing left on.
    q = request(k1080p, 148'500);
    q.surface.address = 0xfff00000;
    CHECK(g.scanout.enable(q) == ScanoutError::BadArgument);
    check_off(g);
  }
  {
    Rig g(true, false);
    CHECK(g.scanout.enable(request(k1080p, 148'500)) == ScanoutError::Block && g.scanout.mdp4_error() == Mdp4Error::NotRunning);
  }
}

static void test_dsi_path() {
  // The DSI video path runs on the primary vsync (the panel itself is not driven by this unit, N10).
  Rig g(true);
  CHECK(g.scanout.enable(request(k720p, 74'250, IntfType::Dsi, 0)) == ScanoutError::None && g.model.dsi_on());
  CHECK(g.peek(r::kIntrEnable) == irq::kPrimaryIntfUderrun);
  CHECK(g.model.mdp.writes_to(r::kOverlayFlush)[0] == (r::kOverlayFlushRgb1 | r::kOverlayFlushOvlp0));
  g.scanout.disable();
  CHECK(!g.model.dsi_on() && g.peek(r::kIntrEnable) == 0);
}

int main() {
  test_src_format();
  test_pipe();
  test_choice();
  test_hdmi();
  test_failures();
  test_dsi_path();
  if (g_failed) {
    printf("QcomDisplayMdp4ScanoutTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("QcomDisplayMdp4ScanoutTest: all tests passed\n");
  return 0;
}
