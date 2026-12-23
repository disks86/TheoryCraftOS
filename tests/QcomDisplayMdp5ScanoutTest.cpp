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

// The MDP5 display path (QcomDisplayMdp5Scanout, DisplayMdpDpu.md 5.16, 7.3, 9.4, 10.4, 14.3) against FakeQcomDisplayMdp5Model: SRC_FORMAT
// in the MDP5 layout from the Formats companion, the pipe programming per capability (scaler, decimation, VIG CSC, software pixel
// extension), the block choice (HDMI on INTF3 of MSM8974, the n-th DSI INTF, no interface), a whole HDMI path on MSM8974 register by
// register (SMP blocks and watermarks, pipe, mixer, CTL_OP, staging, DISP_INTF_SEL, the INTF timing, the underrun interrupt, one flush and
// its completion), disable, flip, the underrun count from the interrupt part, the mode check (mixer width, SMP pool) and every failure
// with what it leaves behind; then MSM8996 on its MDP5 binding (no SMP, the timing flush bit, the pixel extension).
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakePlatformBus.hpp"
#include "FakeQcomDisplayMdp.hpp"
#include "FakeResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayMdp5Scanout.hpp"

using namespace hardware::qcom_display;
using namespace drivertest;
using hardware::driver::PlatformDevice;
using hardware::driver::PlatformReferenceKind;
namespace r = hardware::qcom_display::mdp_reg::mdp5;
namespace pipes = hardware::qcom_display::mdp_reg::mdp5_pipe;
namespace stage = hardware::qcom_display::mdp_reg::mdp_mixer_stage_id;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t k8x74 = 2, k8x96 = 7, k8x16 = 6;
constexpr uint64_t kFb = 0x80000000;
constexpr uint32_t kPitch = 1920 * 4;

const DisplayMode k1080p{1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 60, false, false};
const DisplayMode k480p{640, 656, 752, 800, 480, 490, 492, 525, 60, true, true};

const PixelFormat& xrgb() { return *find_format(FormatId::Xrgb8888, false); }

PlatformDevice make_mdp() {
  PlatformDevice d = FakePlatformBus::make("mdp@fd900100", "qcom,mdp5");
  for (const char* c : {"bus", "iface", "core", "vsync"}) FakePlatformBus::add_reference(d, PlatformReferenceKind::Clock, c, 2);
  return d;
}

struct Rig {
  EventLog log;
  FakeDriverTime time;
  FakeResourceControl resources{log};
  const Mdp5Config& config;
  FakeQcomDisplayMdp5Model model;
  PlatformDevice device = make_mdp();
  Mdp5Core core{model.mdp, resources, device, time};
  Mdp5Scanout scanout{model.mdp, core, time};
  explicit Rig(uint32_t minor, bool up = true) : config(*mdp5_config_for_minor(minor)), model(config, time) {
    if (up) CHECK(core.bring_up(Mdp5Platform{}) == Mdp5Error::None);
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
  // XRGB8888: 8-bit G, B, R and A codes, 4 bytes, unpack count 4, tight; no alpha fetch.
  CHECK(mdp5_src_format(xrgb(), &v) && v == (0xffu | 3u << 9 | 3u << 12 | r::kPipeSrcFormatUnpackTight));
  CHECK(encode_unpack_pattern(xrgb()) == 0x03020001);
  CHECK(mdp5_src_format(*find_format(FormatId::Argb8888, false), &v) && (v & r::kPipeSrcFormatAlphaEnable) != 0);
  // RGB565: 2 bytes, G 6 bits, B and R 5 bits, three components.
  CHECK(mdp5_src_format(*find_format(FormatId::Rgb565, false), &v) && v == (2u | 1u << 2 | 1u << 4 | 1u << 9 | 2u << 12 | r::kPipeSrcFormatUnpackTight));
  // NV12: pseudo-planar, 4:2:0 in the MDP5 fields.
  CHECK(mdp5_src_format(*find_format(FormatId::Nv12, false), &v) && ((v >> r::kPipeSrcFormatFetchTypeShift) & 3) == 2 &&
        ((v >> r::kPipeSrcFormatChromaSampShift) & 3) == 3);
  // UBWC and 10-bit formats are not MDP5 formats.
  CHECK(!mdp5_src_format(*find_format(FormatId::Xrgb8888, true), &v) && v == 0);
  CHECK(!mdp5_src_format(*find_format(FormatId::Xrgb2101010, false), &v));
}

static void test_pipe() {
  Rig g(k8x74);
  const uint32_t rgb0 = g.config.pipe_base(pipes::kSsppRgb0);
  Mdp5Pipe rgb(g.model.mdp, g.config, pipes::kSsppRgb0);
  CHECK(rgb.present() && rgb.flush_bit() == r::kCtlFlushRgb0);
  CHECK(rgb.program(xrgb(), Mdp5PipePlane{kFb, kPitch, 1920, 1080}) == Mdp5Error::None);
  CHECK(g.peek(rgb0 + r::kPipeSrcImgSize) == 0x04380780 && g.peek(rgb0 + r::kPipeSrcSize) == 0x04380780 &&
        g.peek(rgb0 + r::kPipeOutSize) == 0x04380780 && g.peek(rgb0 + r::kPipeSrcXy) == 0 && g.peek(rgb0 + r::kPipeOutXy) == 0);
  CHECK(g.peek(rgb0 + r::kPipeSrc0Addr) == kFb && g.peek(rgb0 + r::kPipeSrcStrideA) == kPitch && g.peek(rgb0 + r::kPipeSrcStrideB) == 0);
  CHECK(g.peek(rgb0 + r::kPipeSrcFormat) == 0x236ff && g.peek(rgb0 + r::kPipeSrcUnpack) == 0x03020001);
  // No pixel extension on MSM8974; decimation off, the scaler off with unity steps.
  CHECK(g.peek(rgb0 + r::kPipeSrcOpMode) == 0 && g.peek(rgb0 + r::kPipeDecimation) == 0 && g.peek(rgb0 + r::kPipeScaleConfig) == 0);
  CHECK(g.peek(rgb0 + r::kPipeScalePhaseStepX) == 1u << 21 && g.peek(rgb0 + r::kPipeScalePhaseStepY) == 1u << 21 &&
        g.peek(rgb0 + r::kPipeScaleCrPhaseStepX) == 1u << 21 && g.model.mdp.writes_to(rgb0 + r::kPipeScaleInitPhaseX).size() == 1);
  CHECK(g.model.mdp.writes_to(rgb0 + r::kPipeOpMode).empty());   // no CSC on an RGB pipe
  // A VIG pipe: its CSC off. A DMA pipe: no scaler, no decimation registers.
  const uint32_t vig0 = g.config.pipe_base(pipes::kSsppVig0), dma0 = g.config.pipe_base(pipes::kSsppDma0);
  g.model.mdp.poke(vig0 + r::kPipeOpMode, r::kPipeOpModeCsc1En);
  CHECK(Mdp5Pipe(g.model.mdp, g.config, pipes::kSsppVig0).program(xrgb(), Mdp5PipePlane{kFb, kPitch, 1920, 1080}) == Mdp5Error::None);
  CHECK(g.peek(vig0 + r::kPipeOpMode) == 0);
  CHECK(Mdp5Pipe(g.model.mdp, g.config, pipes::kSsppDma0).program(xrgb(), Mdp5PipePlane{kFb, kPitch, 1920, 1080}) == Mdp5Error::None);
  CHECK(g.model.mdp.writes_to(dma0 + r::kPipeScaleConfig).empty() && g.model.mdp.writes_to(dma0 + r::kPipeDecimation).empty());
  // Refusals write nothing.
  const size_t before = g.model.mdp.writes().size();
  CHECK(Mdp5Pipe(g.model.mdp, g.config, pipes::kSsppVig3).program(xrgb(), Mdp5PipePlane{kFb, kPitch, 64, 64}) == Mdp5Error::NotPresent);
  CHECK(rgb.program(*find_format(FormatId::Nv12, false), Mdp5PipePlane{kFb, kPitch, 64, 64}) == Mdp5Error::BadArgument);
  CHECK(rgb.program(*find_format(FormatId::Xrgb8888, true), Mdp5PipePlane{kFb, kPitch, 64, 64}) == Mdp5Error::BadArgument);
  CHECK(rgb.program(xrgb(), Mdp5PipePlane{kFb, kPitch, 0, 64}) == Mdp5Error::BadArgument);
  CHECK(rgb.program(xrgb(), Mdp5PipePlane{kFb, 1919 * 4, 1920, 64}) == Mdp5Error::BadArgument);        // pitch below the row
  CHECK(rgb.program(xrgb(), Mdp5PipePlane{kFb, 0x10000, 1920, 64}) == Mdp5Error::BadArgument);         // pitch beyond 16 bits
  CHECK(rgb.program(xrgb(), Mdp5PipePlane{0x100000000ull, kPitch, 1920, 64}) == Mdp5Error::BadArgument);
  CHECK(rgb.program(xrgb(), Mdp5PipePlane{0xffffff00ull, kPitch, 1920, 2}) == Mdp5Error::BadArgument);  // runs past 4 GiB
  CHECK(rgb.program(xrgb(), Mdp5PipePlane{0x100000000ull - kPitch, kPitch, 1920, 1}) == Mdp5Error::None);   // ends exactly at 4 GiB
  CHECK(g.model.mdp.writes().size() > before);
  CHECK(rgb.set_address(0x1000) == Mdp5Error::None && g.peek(rgb0 + r::kPipeSrc0Addr) == 0x1000);
  CHECK(rgb.set_address(0x100000000ull) == Mdp5Error::BadArgument);
}

static void test_choice() {
  const Mdp5Config& c = *mdp5_config_for_minor(k8x74);
  Mdp5PathBlocks b = choose_mdp5_path(c, IntfType::Hdmi, 0);
  CHECK(b.intf == 3 && b.pipe == pipes::kSsppRgb0 && b.lm == 0 && b.intf_type == mdp_reg::mdp5_intf_type::kIntfHdmi &&
        b.kind == Mdp5IntfKind::Hdmi);
  b = choose_mdp5_path(c, IntfType::Dsi, 0);
  CHECK(b.intf == 1 && b.kind == Mdp5IntfKind::Dsi);
  CHECK(choose_mdp5_path(c, IntfType::Dsi, 1).intf == 2 && choose_mdp5_path(c, IntfType::Dsi, 2).intf == -1);
  CHECK(choose_mdp5_path(c, IntfType::Dp, 0).intf == 0 && choose_mdp5_path(c, IntfType::Dp, 0).kind == Mdp5IntfKind::Edp);
  CHECK(choose_mdp5_path(c, IntfType::None, 0).intf == -1);
  // MSM8916 has no HDMI interface.
  CHECK(choose_mdp5_path(*mdp5_config_for_minor(k8x16), IntfType::Hdmi, 0).intf == -1);
}

static void check_path_off(Rig& g, uint32_t intf_base) {
  CHECK((g.peek(intf_base + r::kIntfTimingEngineEn) & 1) == 0);
  CHECK(g.peek(g.config.ctl.base[0] + r::kCtlOp) == 0 && g.peek(g.config.mdp_base + r::kDispIntfSel) == 0);
  CHECK((g.peek(g.config.ctl.base[0] + r::kCtlLayerInstances[0]) & ~r::kCtlLayerRegBorderColor) == 0);   // nothing staged
  CHECK(!g.core.smp() || __builtin_popcountll(g.core.smp()->free_blocks()) == g.config.smp.mmb_count);
  CHECK(g.peek(g.config.mdp_base + r::kIntrEn) == 0);
}

static void test_enable_8974() {
  Rig g(k8x74);
  const uint32_t intf3 = g.config.intf.base[3], rgb0 = g.config.pipe_base(pipes::kSsppRgb0), ctl0 = g.config.ctl.base[0];
  CHECK(g.scanout.mode_fits(k1080p, 148'500));
  const ScanoutRequest q = request(k1080p, 148'500);
  CHECK(g.scanout.enable(q) == ScanoutError::None && g.scanout.active() && g.model.timing_engine_on(3));
  // SMP: ceil(1920 * 4 * 2 / 4096) = 4 MMBs (0..3) for client 16 (RGB0), watermarks 256 / 512 / 768.
  CHECK(g.peek(r::kSmpAllocWReg) == 0x101010 && g.peek(r::kSmpAllocWReg + 4) == 0x10 && g.peek(r::kSmpAllocRReg) == 0x101010);
  CHECK(g.peek(rgb0 + r::kPipeReqprioFifoWm0) == 256 && g.peek(rgb0 + r::kPipeReqprioFifoWm1) == 512 && g.peek(rgb0 + r::kPipeReqprioFifoWm2) == 768);
  CHECK(g.peek(rgb0 + r::kPipeSrc0Addr) == kFb && g.peek(rgb0 + r::kPipeSrcFormat) == 0x236ff);
  // Mixer 0: the mode's size, black border, no blend stage.
  CHECK(g.peek(g.config.lm.base[0] + r::kLmOutSize) == 0x04380780 && g.peek(g.config.lm.base[0] + r::kLmBorderColor0) == 0 &&
        g.peek(g.config.lm.base[0] + r::kLmBlendColorOut) == 0);
  // CTL 0: INTF3 in video mode, RGB0 on the base stage of LM0; DISP_INTF_SEL INTF3 = HDMI.
  uint32_t op = 0;
  Mdp5CtlOpSetup setup;
  setup.intf = 3;
  CHECK(mdp5_ctl_op(setup, &op) == Mdp5Error::None && g.peek(ctl0 + r::kCtlOp) == op && op == 4u << r::kCtlOpIntfNumShift);
  Mdp5LayerRegisters layers{};
  const Mdp5StagedPipe staged{pipes::kSsppRgb0, stage::kStageBase};
  CHECK(mdp5_encode_layers(g.config, ArrayView<const Mdp5StagedPipe>(&staged, 1), &layers) == Mdp5Error::None);
  CHECK(g.peek(ctl0 + r::kCtlLayerInstances[0]) == layers.layer && g.peek(ctl0 + r::kCtlLayerExtInstances[0]) == layers.layer_ext);
  CHECK(g.peek(g.config.mdp_base + r::kDispIntfSel) == mdp_reg::mdp5_intf_type::kIntfHdmi << 24);
  // INTF3: the formulas of 5.16, 8 bits per component.
  Mdp5IntfTimingRegisters t{};
  CHECK(mdp5_intf_timing(k1080p, Mdp5IntfKind::Hdmi, 8, &t) == Mdp5Error::None);
  CHECK(g.peek(intf3 + r::kIntfHsyncCtl) == t.hsync_ctl && g.peek(intf3 + r::kIntfVsyncPeriodF0) == t.vsync_period &&
        g.peek(intf3 + r::kIntfDisplayHctl) == t.display_hctl && g.peek(intf3 + r::kIntfPanelFormat) == 0x213f &&
        g.peek(intf3 + r::kIntfPolarityCtl) == 0);
  // The underrun interrupt of INTF3 is on; the one flush: RGB0, LM0 and the CTL bit (the timing bit is not in MSM8974's mask), and it
  // completed.
  CHECK(g.peek(g.config.mdp_base + r::kIntrEn) == mdp5_irq_intf_underrun(3));
  const std::vector<uint64_t> flushes = g.model.mdp.writes_to(ctl0 + r::kCtlFlush);
  CHECK(!flushes.empty() && flushes[0] == (r::kCtlFlushRgb0 | r::kCtlFlushLm0 | r::kCtlFlushCtl) && g.peek(ctl0 + r::kCtlFlush) == 0);
  // The order: the pipe before the mixer, the CTL path before the flush, the flush before the timing engine.
  CHECK(g.model.mdp.wrote_in_order({{rgb0 + r::kPipeSrcFormat, 0x236ff}, {g.config.lm.base[0] + r::kLmOutSize, 0x04380780},
                                    {ctl0 + r::kCtlOp, op}, {intf3 + r::kIntfPanelFormat, 0x213f},
                                    {ctl0 + r::kCtlFlush, r::kCtlFlushRgb0 | r::kCtlFlushLm0 | r::kCtlFlushCtl}, {intf3 + r::kIntfTimingEngineEn, 1}}));
  // The interrupt part counts underruns and acknowledges them; a vsync (not enabled) is not ours.
  g.model.raise(mdp5_irq_intf_underrun(3));
  CHECK(g.scanout.handle_interrupt() && g.scanout.underruns() == 1 && (g.peek(g.config.mdp_base + r::kIntrStatus) & mdp5_irq_intf_underrun(3)) == 0);
  CHECK(!g.scanout.handle_interrupt() && g.scanout.underruns() == 1);
  // Flip: the new address and the pipe's flush, completed at the next frame.
  CHECK(g.scanout.flip(kFb + 0x1000000) == ScanoutError::None && g.peek(rgb0 + r::kPipeSrc0Addr) == kFb + 0x1000000);
  CHECK(g.model.mdp.writes_to(ctl0 + r::kCtlFlush).back() == r::kCtlFlushRgb0);
  CHECK(g.scanout.flip(0x100000000ull) == ScanoutError::BadArgument && g.scanout.mdp5_error() == Mdp5Error::BadArgument);
  // A second enable replaces the path (a smaller mode: two MMBs).
  CHECK(g.scanout.enable(request(k480p, 25'175)) == ScanoutError::None && g.peek(g.config.lm.base[0] + r::kLmOutSize) == (480u << 16 | 640));
  CHECK(__builtin_popcountll(g.core.smp()->blocks_of_client(16)) == 2 && g.peek(intf3 + r::kIntfPolarityCtl) == 3);
  // Disable: the engine off after one frame, the mixer on its border colour, CTL_OP and DISP_INTF_SEL cleared, the SMP blocks back.
  const uint64_t before = g.time.total_delay_us();
  g.scanout.disable();
  CHECK(!g.scanout.active() && g.time.total_delay_us() - before >= 16'000);
  check_path_off(g, intf3);
  CHECK(g.peek(ctl0 + r::kCtlLayerInstances[0]) == r::kCtlLayerRegBorderColor);   // the mixer back on its border colour
  g.scanout.disable();   // twice is harmless
  CHECK(g.scanout.flip(kFb) == ScanoutError::NotActive);
}

static void test_failures_8974() {
  {
    // The flush never completes: Commit after 84 ms, everything undone.
    Rig g(k8x74);
    g.model.latch_flushes = false;
    const uint64_t start = g.time.now_us();
    CHECK(g.scanout.enable(request(k1080p, 148'500)) == ScanoutError::Commit && g.scanout.mdp5_error() == Mdp5Error::Timeout);
    CHECK(g.time.now_us() - start >= Mdp5Ctl::kFlushTimeoutUs && !g.scanout.active());
    check_path_off(g, g.config.intf.base[3]);
  }
  {
    // No such interface, a request unlike its surface, a mode whose syncs are out of order: nothing written to the path.
    Rig g(k8x74);
    const size_t before = g.model.mdp.writes().size();
    CHECK(g.scanout.enable(request(k1080p, 148'500, IntfType::Dsi, 2)) == ScanoutError::NoIntf);
    CHECK(g.scanout.enable(request(k1080p, 148'500, IntfType::None)) == ScanoutError::NoIntf);
    ScanoutRequest q = request(k1080p, 148'500);
    q.surface.width = 1280;
    CHECK(g.scanout.enable(q) == ScanoutError::BadArgument);
    q = request(k1080p, 0);
    CHECK(g.scanout.enable(q) == ScanoutError::BadArgument);
    DisplayMode bad = k1080p;
    bad.hsync_end = bad.hsync_start;
    CHECK(g.scanout.enable(request(bad, 148'500)) == ScanoutError::BadArgument && g.scanout.mdp5_error() == Mdp5Error::BadArgument);
    CHECK(g.model.mdp.writes().size() == before);
    // A surface beyond 4 GiB: refused at the pipe, the SMP blocks given back.
    q = request(k1080p, 148'500);
    q.surface.address = 0xfff00000;
    CHECK(g.scanout.enable(q) == ScanoutError::BadArgument && __builtin_popcountll(g.core.smp()->free_blocks()) == 22);
    // Wider than a mixer: refused by the mixer, and not offered.
    DisplayMode wide = k1080p;
    wide.hdisplay = 2560, wide.hsync_start = 2608, wide.hsync_end = 2640, wide.htotal = 2720;
    CHECK(!g.scanout.mode_fits(wide, 241'500));
    CHECK(g.scanout.enable(request(wide, 241'500)) == ScanoutError::BadArgument);
    check_path_off(g, g.config.intf.base[3]);
  }
  {
    // The SMP pool taken by another client: Resources, and the mode is not offered while a small one still is.
    Rig g(k8x74);
    const uint32_t twenty = 20;
    CHECK(g.core.smp()->assign(pipes::kSsppVig0, ArrayView<const uint32_t>(&twenty, 1)) == Mdp5Error::None);
    CHECK(!g.scanout.mode_fits(k1080p, 148'500) && g.scanout.mode_fits(k480p, 25'175));
    CHECK(g.scanout.enable(request(k1080p, 148'500)) == ScanoutError::Resources && g.scanout.mdp5_error() == Mdp5Error::NoSpace);
    CHECK(g.scanout.enable(request(k480p, 25'175)) == ScanoutError::None);
  }
  {
    // The core not brought up (or suspended): nothing is touched.
    Rig g(k8x74, false);
    CHECK(!g.scanout.mode_fits(k1080p, 148'500));
    CHECK(g.scanout.enable(request(k1080p, 148'500)) == ScanoutError::Block && g.scanout.mdp5_error() == Mdp5Error::NotRunning);
    Rig s(k8x74);
    s.core.suspend();
    CHECK(s.scanout.enable(request(k1080p, 148'500)) == ScanoutError::Block);
  }
}

static void test_8996_binding() {
  // MSM8996 on its MDP5 binding: no SMP, the pixel extension on every pipe, the timing flush bit in the CTL mask.
  Rig g(k8x96);
  CHECK(g.core.smp() == nullptr);
  const uint32_t rgb0 = g.config.pipe_base(pipes::kSsppRgb0), ctl0 = g.config.ctl.base[0];
  CHECK(g.scanout.enable(request(k1080p, 148'500)) == ScanoutError::None && g.model.timing_engine_on(3));
  CHECK(g.peek(rgb0 + r::kPipeSrcOpMode) == r::kPipeSrcOpModeSwPixExtOverride);
  for (const uint32_t group : r::kPipeSwPixExtInstances) {
    const uint32_t delta = group - r::kPipeSwPixExtInstances[0];
    CHECK(g.peek(rgb0 + r::kPipeSwPixExtLr + delta) == 0 && g.peek(rgb0 + r::kPipeSwPixExtTb + delta) == 0 &&
          g.peek(rgb0 + r::kPipeSwPixExtReqPixels + delta) == 0x04380780);
  }
  CHECK(g.model.mdp.writes_to(ctl0 + r::kCtlFlush)[0] == (r::kCtlFlushRgb0 | r::kCtlFlushLm0 | r::kCtlFlushCtl | r::kCtlFlushTiming3));
  // 2560 fits one mixer here.
  DisplayMode wide = k1080p;
  wide.hdisplay = 2560, wide.hsync_start = 2608, wide.hsync_end = 2640, wide.htotal = 2720;
  CHECK(g.scanout.mode_fits(wide, 241'500));
  g.scanout.disable();
  CHECK(!g.model.timing_engine_on(3));
}

int main() {
  test_src_format();
  test_pipe();
  test_choice();
  test_enable_8974();
  test_failures_8974();
  test_8996_binding();
  if (g_failed) {
    printf("QcomDisplayMdp5ScanoutTest: %d failure(s)\n", g_failed);
    return 1;
  }
  printf("QcomDisplayMdp5ScanoutTest: all tests passed\n");
  return 0;
}
