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

// The RP1 scanout DMA engine, the VIDEO_OUT block, the RP1 DPI and the RP1 VEC of Vc4Display (docs/Hardware/Broadcom/Vc4Display.Rp1.md sections 2 to 5
// and 9) against register models: the input format codes, every DPI bus format (with the BGR permutation), the timing words and their enables, the
// engine set-up, flip, interrupt and stop sequences with their timeouts, the VIDEO_OUT selections, the DPI clock plan and its whole enable, the VEC mode
// rules at their boundaries, the VEC plan of a 480i, 576i, 240p, fake 31 kHz and System A mode worked out by hand, every TV-standard variation, the
// exact VEC enable writes, the field flip from MATCH, and every failure path leaving the clock off and VIDEO_OUT powered down.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Dpi.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayRp1Vec.hpp"
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayTables.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::vc4_display;
using namespace hardware::vc4_display::rp1reg;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t imask(uint32_t r, uint32_t g, uint32_t b) { return r | g << 10 | b << 20; }
constexpr uint32_t ishift(uint32_t r, uint32_t g, uint32_t b) { return r | g << 5 | b << 10; }
constexpr uint32_t oshift(uint32_t r, uint32_t g, uint32_t b) { return r << 15 | g << 20 | b << 25; }

const DisplayMode kPanel{33000, 800, 840, 888, 928, 480, 493, 496, 525, false, false, true, true};

Rp1Framebuffer fb(Rp1Format format, uint64_t address, uint32_t width = 800, uint32_t height = 480) {
  Rp1Framebuffer f;
  f.format = format;
  f.address = address;
  f.width = width;
  f.height = height;
  f.pitch = width * rp1_input_format(format).bytes_per_pixel;
  return f;
}

// --- formats and words

void formats() {
  // Input codes (section 2 table).
  const Rp1ColourWords xrgb = rp1_input_words(Rp1Format::Xrgb8888, false);
  CHECK(xrgb.shift == ishift(23, 15, 7) && xrgb.imask == imask(0x3fc, 0x3fc, 0x3fc) && xrgb.rgbsz == (3u << 16) && xrgb.omask == 0);
  CHECK(rp1_input_words(Rp1Format::Argb8888, false).shift == xrgb.shift);
  CHECK(rp1_input_words(Rp1Format::Xbgr8888, false).shift == ishift(7, 15, 23) && rp1_input_words(Rp1Format::Abgr8888, false).shift == ishift(7, 15, 23));
  CHECK(rp1_input_words(Rp1Format::Rgb888, false).rgbsz == (2u << 16) && rp1_input_words(Rp1Format::Bgr888, false).shift == ishift(7, 15, 23));
  const Rp1ColourWords rgb565 = rp1_input_words(Rp1Format::Rgb565, false);
  CHECK(rgb565.shift == ishift(15, 10, 4) && rgb565.imask == imask(0x3e0, 0x3f0, 0x3e0) && rgb565.rgbsz == (5u | 6u << 4 | 5u << 8 | 1u << 16));
  // The BGR permutation swaps R and B.
  CHECK(rp1_input_words(Rp1Format::Xrgb8888, true).shift == ishift(7, 15, 23));
  for (uint32_t i = 0; i < kRp1FormatCount; ++i) CHECK(rp1_format_name(static_cast<Rp1Format>(i))[0] != '?');

  // DPI bus formats (section 4 table).
  Rp1ColourWords w = rp1_dpi_colour(Rp1Format::Rgb565, Rp1DpiBus::Rgb565_1x16);
  CHECK(w.shift == (ishift(15, 7, 0) | oshift(19, 9, 0)) && w.imask == imask(0x3fc, 0x3fc, 0) && w.omask == imask(0x3fc, 0x3fc, 0) && w.rgbsz == (1u << 16));
  w = rp1_dpi_colour(Rp1Format::Xrgb8888, Rp1DpiBus::Rgb565_1x16);
  CHECK(w.shift == (ishift(23, 15, 7) | oshift(19, 14, 6)) && w.imask == imask(0x3e0, 0x380, 0x3e0) && w.omask == imask(0x3e0, 0x39c, 0x3e0));
  CHECK(w.rgbsz == (5u << 4 | 3u << 16));
  w = rp1_dpi_colour(Rp1Format::Xrgb8888, Rp1DpiBus::Rgb666_1x18);
  CHECK(w.shift == (ishift(23, 15, 7) | oshift(23, 15, 7)) && w.imask == imask(0x3c0, 0x3c0, 0x3c0) && w.omask == imask(0x330, 0x3c0, 0x3c0));
  CHECK(w.rgbsz == (2u | 3u << 16));
  w = rp1_dpi_colour(Rp1Format::Xrgb8888, Rp1DpiBus::Bgr666_1x18);
  CHECK(w.shift == (ishift(7, 15, 23) | oshift(23, 15, 7)));
  for (Rp1DpiBus bus : {Rp1DpiBus::Rgb888_1x24, Rp1DpiBus::Rgb101010_1x30}) {
    w = rp1_dpi_colour(Rp1Format::Rgb565, bus);
    CHECK(w.shift == (ishift(15, 10, 4) | oshift(29, 19, 9)) && w.imask == imask(0x3e0, 0x3f0, 0x3e0) && w.omask == imask(0x3fc, 0x3fc, 0x3fc));
    CHECK(w.rgbsz == (5u | 6u << 4 | 5u << 8 | 1u << 16));   // a narrow input is scaled up to the full 8 bits
  }
  w = rp1_dpi_colour(Rp1Format::Xbgr8888, Rp1DpiBus::Bgr888_1x24);
  CHECK(w.shift == (ishift(23, 15, 7) | oshift(29, 19, 9)));   // two swaps: red leaves on the highest pins
  w = rp1_dpi_colour(Rp1Format::Rgb565, Rp1DpiBus::Rgb565_1x24Cpadhi);
  CHECK(w.shift == (ishift(15, 10, 4) | oshift(26, 17, 6)) && w.omask == imask(0x3e0, 0x3f0, 0x3e0) && w.rgbsz == (1u << 16));
  for (Rp1DpiBus bus : {Rp1DpiBus::Rgb666_1x24Cpadhi, Rp1DpiBus::Bgr666_1x24Cpadhi}) {
    w = rp1_dpi_colour(Rp1Format::Xrgb8888, bus);
    CHECK((w.shift & 0x3fff8000u) == oshift(27, 17, 7) && w.omask == imask(0x3f0, 0x3f0, 0x3f0) && w.rgbsz == (3u << 16));
  }
  CHECK(rp1_dpi_bus_is_bgr(Rp1DpiBus::Bgr666_1x24Cpadhi) && !rp1_dpi_bus_is_bgr(Rp1DpiBus::Rgb888_1x24));

  // Timing words: interval - 1, back porch with the sync; empty intervals 0xfff with the enable clear.
  const Optional<Rp1DmaTiming> t = rp1_dma_timing(kPanel);
  CHECK(t.has_value());
  CHECK(t.value().visible_area == (479u | 799u << 16) && t.value().sync_width == (2u | 47u << 16));
  CHECK(t.value().back_porch == (31u | 87u << 16) && t.value().front_porch == (12u | 39u << 16));
  CHECK(t.value().enables == (0x3fu << 17));
  DisplayMode tight = kPanel;
  tight.hsync_start = tight.hdisplay;   // no horizontal front porch
  tight.vsync_end = tight.vtotal = tight.vsync_start;   // no vertical sync, no vertical back porch
  const Optional<Rp1DmaTiming> e = rp1_dma_timing(tight);
  CHECK(e.has_value() && (e.value().front_porch >> 16) == 0xfff && (e.value().sync_width & 0xfff) == 0xfff && (e.value().back_porch & 0xfff) == 0xfff);
  CHECK(e.value().enables == (kDmaControlHbpEn.mask() | kDmaControlVfpEn.mask() | kDmaControlHsyncEn.mask()));
  DisplayMode wide = kPanel;
  wide.hdisplay = 4096, wide.hsync_start = 4100, wide.hsync_end = 4110, wide.htotal = 4200;
  CHECK(rp1_dma_timing(wide).has_value());
  wide.hdisplay = 4097;
  CHECK(!rp1_dma_timing(wide).has_value());
  DisplayMode disorder = kPanel;
  disorder.hsync_start = 700;
  CHECK(!rp1_dma_timing(disorder).has_value());

  // Framebuffers.
  CHECK(rp1_framebuffer_fits(fb(Rp1Format::Xrgb8888, 0x1000), kPanel));
  Rp1Framebuffer f = fb(Rp1Format::Xrgb8888, 0x1000);
  f.pitch = 3199;
  CHECK(!rp1_framebuffer_fits(f, kPanel));
  CHECK(!rp1_framebuffer_fits(fb(Rp1Format::Xrgb8888, 0), kPanel));
  CHECK(!rp1_framebuffer_fits(fb(Rp1Format::Xrgb8888, 0x1000, 799), kPanel));
  CHECK(!rp1_framebuffer_fits(fb(Rp1Format::Xrgb8888, 0x1000, 800, 479), kPanel));
  f = fb(Rp1Format::Xrgb8888, 0x1000);
  f.pitch = 1u << 31;
  CHECK(!rp1_framebuffer_fits(f, kPanel));
  for (uint32_t i = 0; i <= static_cast<uint32_t>(Rp1Status::ReadFailed); ++i) CHECK(rp1_status_name(static_cast<Rp1Status>(i))[0] != '?');
}

// --- the engine and VIDEO_OUT

void engine() {
  RegisterModel regs("dpi", 0x44);
  FakeDriverTime time;
  Rp1ScanoutDma dma(regs, time);
  Rp1DmaSetup setup;
  setup.colour = rp1_dpi_colour(Rp1Format::Xrgb8888, Rp1DpiBus::Rgb888_1x24);
  setup.timing = rp1_dma_timing(kPanel).value();
  setup.hsync_active_low = true;
  setup.de_active_low = true;
  setup.match_line = 32;
  CHECK(dma.setup(setup));
  const uint32_t control = 1u | 2u | (448u << 3) | (1u << 13) | (1u << 12) | (0x3fu << 17);
  CHECK(regs.wrote_exactly({{kDmaImask, setup.colour.imask}, {kDmaOmask, setup.colour.omask}, {kDmaShift, setup.colour.shift},
                            {kDmaRgbsz, setup.colour.rgbsz}, {kDmaQos, 0 | 0xb << 4 | 2 << 8 | 8 << 12 | 7 << 16},
                            {kDmaVisibleArea, setup.timing.visible_area}, {kDmaSyncWidth, setup.timing.sync_width},
                            {kDmaBackPorch, setup.timing.back_porch}, {kDmaFrontPorch, setup.timing.front_porch}, {kDmaIrqFlags, 0xffffffff},
                            {kDmaIrqEn, 0x8u | 0x2u | 0x1u | (32u << 16)}, {kDmaControl, control}}));
  // Start / flip: stride, high, low.
  regs.clear_log();
  dma.flip(0x12'3456'7000ull, 3200);
  CHECK(regs.wrote_exactly({{kDmaDmaStride, 3200}, {kDmaDmaAddrH, 0x12}, {kDmaDmaAddrL, 0x34567000}}));
  // The DSI form: every enable, no polarity, MATCH off with line 4095.
  regs.clear_log();
  Rp1DmaSetup dsi = setup;
  dsi.all_enables = true;
  dsi.match_line = 4095;
  CHECK(dma.setup(dsi));
  CHECK(regs.writes_to(kDmaControl).back() == (1u | 2u | (448u << 3) | (0x3fu << 17)) && regs.writes_to(kDmaIrqEn).back() == (0xbu | (4095u << 16)));
  // Interlace match.
  Rp1DmaSetup matched = setup;
  matched.match = true;
  CHECK(dma.setup(matched) && regs.writes_to(kDmaIrqEn).back() == (0x4bu | (32u << 16)));
  // Busy: no ARM.
  regs.poke(kDmaStatus, 0x800);
  CHECK(!dma.setup(setup) && (regs.writes_to(kDmaControl).back() & 1u) == 0 && dma.busy());
  regs.poke(kDmaStatus, 0x070);   // bits outside 0xf8f do not count
  CHECK(!dma.busy());
  // Interrupt: read, write the same value back, record.
  regs.define(kDmaIrqFlags).write_one_to_clear();
  regs.poke(kDmaIrqFlags, kRp1DmaReady | kRp1DmaUnderflow);
  regs.clear_log();
  CHECK(dma.interrupt() == (kRp1DmaReady | kRp1DmaUnderflow) && regs.wrote_exactly({{kDmaIrqFlags, kRp1DmaReady | kRp1DmaUnderflow}}));
  CHECK(dma.interrupt() == 0);   // not ours
  CHECK(dma.take_events(kRp1DmaReady) == kRp1DmaReady && dma.take_events(kRp1DmaReady) == 0 && dma.take_events(kRp1DmaUnderflow) == kRp1DmaUnderflow);
  // Stop: ARM and AUTO_REPEAT off, AFIFO_EMPTY within 100 ms (the device drains 3 ms later), IRQ_EN 0.
  regs.poke(kDmaControl, control);
  regs.clear_log();
  time.at(3000, [&] { regs.poke_bits(kDmaIrqFlags, kRp1DmaAfifoEmpty); });
  CHECK(dma.stop(true));
  CHECK(regs.wrote_in_order({{kDmaControl, control & ~3u}, {kDmaIrqFlags, kRp1DmaAfifoEmpty}, {kDmaIrqEn, 0}}));
  CHECK(time.total_delay_us() < 10'000);
  // The routine on another core recorded it already: no polling.
  regs.clear_log();
  CHECK(dma.stop(false) == false);   // nothing recorded, the timeout runs out
  CHECK(regs.writes_to(kDmaIrqEn).back() == 0 && regs.read_count(kDmaIrqFlags) == 0);
  CHECK(regs.violations().empty());

  // VIDEO_OUT.
  RegisterModel vo("video_out", 0x40);
  rp1_video_out_select(vo, Rp1VideoOutUser::Dpi, true);
  CHECK(vo.wrote_exactly({{kVideoOutMemPd, 2}, {kVideoOutTestOverride, 1u << 30}, {kVideoOutSel, 0x10}, {kVideoOutVdacCfg, 0}, {kVideoOutInte, 2}}));
  vo.clear_log();
  rp1_video_out_select(vo, Rp1VideoOutUser::Dpi, false);
  CHECK(vo.writes_to(kVideoOutSel).back() == 0);
  vo.clear_log();
  rp1_video_out_select(vo, Rp1VideoOutUser::Vec, true);
  CHECK(vo.wrote_exactly({{kVideoOutMemPd, 1}, {kVideoOutTestOverride, 0}, {kVideoOutSel, 3}, {kVideoOutVdacCfg, 0x0019ffff}, {kVideoOutInte, 1}}));
  vo.clear_log();
  rp1_video_out_power_off(vo);
  CHECK(vo.wrote_exactly({{kVideoOutInte, 0}, {kVideoOutVdacCfg, 0}, {kVideoOutMemPd, 3}}));
}

// --- DPI

struct Rp1Rig {
  RegisterModel engine{"engine", 0x100};
  RegisterModel video_out{"video_out", 0x40};
  RegisterModel clock_regs{"clocks", kClockGeneratorBytes};
  FakeDriverTime time;
  Rp1ClockGenerator clocks{clock_regs, time};
  bool lock = true;
  Rp1Rig() {
    video_out.poke(kVideoOutBlockId, kRp1VideoOutBlockId);
    clock_regs.define(kPllVideoBase + kPllCs).on_write([this](uint64_t v) {
      if ((v & 1) && lock) clock_regs.poke_bits(kPllVideoBase + kPllCs, kPllCsLock.mask());
    });
    clock_regs.poke(kPllVideoBase + kPllSec, kPllSecImpl.mask());
    engine.define(kDmaIrqFlags).write_one_to_clear();
    engine.define(kVecIrqFlags).write_one_to_clear();
  }
  // Something drains the engine when asked to stop: the flag the stop waits for appears 1 ms later.
  void drains(uint32_t control_offset, uint32_t flag) {
    engine.define(control_offset).on_write([this, flag](uint64_t v) {
      if ((v & 3) == 0) time.at(1000, [this, flag] { engine.poke_bits(kDmaIrqFlags, flag); });
    });
  }
  bool all_off() { return !clocks.enabled(Clock::Dpi) && !clocks.enabled(Clock::Vec) && video_out.peek(kVideoOutMemPd) == 3 && video_out.peek(kVideoOutInte) == 0; }
};

void dpi_clock_plan() {
  // Doubled until at least 100 MHz; the VCO a multiple of twice that, at least 1 GHz... 1.33 GHz.
  Rp1DpiClock c = rp1_dpi_clock(33000);
  CHECK(c.pixel_hz == 33'000'000 && c.divider_hz == 132'000'000 && c.vco_hz == 1'056'000'000);
  c = rp1_dpi_clock(148500);
  CHECK(c.divider_hz == 148'500'000 && c.vco_hz == 148'500'000ull * 2 * 4);
  c = rp1_dpi_clock(200000);
  CHECK(c.divider_hz == 200'000'000 && c.vco_hz == 1'200'000'000);
  c = rp1_dpi_clock(500);
  CHECK(c.pixel_hz == 1'000'000 && c.divider_hz == 128'000'000 && c.vco_hz == 128'000'000ull * 2 * 4);
  c = rp1_dpi_clock(300000);
  CHECK(c.pixel_hz == 200'000'000);
  for (uint32_t khz = 1000; khz <= 200000; khz += 997) {
    c = rp1_dpi_clock(khz);
    CHECK(c.divider_hz >= 100'000'000 && c.divider_hz <= 200'000'000 && c.vco_hz >= 1'000'000'000 && c.vco_hz <= 1'334'000'000);
    CHECK(c.divider_hz % c.pixel_hz == 0 && c.vco_hz % (2 * c.divider_hz) == 0);
  }
}

void dpi_device() {
  {
    Rp1Rig rig;
    rig.drains(kDmaControl, kRp1DmaAfifoEmpty);
    Rp1DpiPanel panel;
    panel.bus = Rp1DpiBus::Rgb888_1x24;
    panel.pixel_clock_inverted = true;
    Rp1Dpi dpi(rig.engine, rig.video_out, rig.clocks, rig.time, panel);
    CHECK(dpi.present());
    // Checks without a write.
    DisplayMode interlaced = kPanel;
    interlaced.interlaced = true;
    CHECK(dpi.enable(interlaced, fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::Interlaced);
    DisplayMode fast = kPanel;
    fast.clock_khz = 200001;
    CHECK(dpi.check(fast, fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::BadMode);
    fast.clock_khz = 0;
    CHECK(dpi.check(fast, fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::BadMode);
    CHECK(dpi.enable(kPanel, fb(Rp1Format::Xrgb8888, 0x10000, 640)) == Rp1Status::BadFramebuffer);
    CHECK(dpi.flip(fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::NotEnabled);
    CHECK(rig.engine.write_count() == 0 && rig.clock_regs.write_count() == 0 && rig.video_out.write_count() == 0);

    // Enable: the video PLL at 1056 MHz, PLL_VIDEO 132 MHz, CLK_DPI 33 MHz from it; VIDEO_OUT for the DPI; the clock on; the set-up; the address.
    CHECK(dpi.enable(kPanel, fb(Rp1Format::Xrgb8888, 0x10'2000'0000ull)) == Rp1Status::Ok && dpi.running());
    CHECK(rig.clocks.pll_core_rate(Rp1Pll::Video) == 1'056'000'000 && rig.clocks.pll_primary_rate(Rp1Pll::Video) == 132'000'000);
    CHECK(rig.clock_regs.peek(0x4014) == 4 && rig.clock_regs.peek(0x4010) == (kClkCtrlAuxsrc.place(2) | kClkCtrlEnable.mask()));
    CHECK(rig.clock_regs.wrote_in_order({{0x4010, kClkCtrlAuxsrc.place(2)}, {0x4014, 4}, {0x4010, kClkCtrlAuxsrc.place(2) | kClkCtrlEnable.mask()}}));
    CHECK(rig.video_out.wrote_exactly({{kVideoOutMemPd, 2}, {kVideoOutTestOverride, 1u << 30}, {kVideoOutSel, 0x10}, {kVideoOutVdacCfg, 0},
                                       {kVideoOutInte, 2}}));
    const Rp1ColourWords colour = rp1_dpi_colour(Rp1Format::Xrgb8888, Rp1DpiBus::Rgb888_1x24);
    const uint32_t control = 1u | 2u | (448u << 3) | (1u << 13) | (1u << 14) | (0x3fu << 17);   // negative syncs
    CHECK(rig.engine.wrote_in_order({{kDmaImask, colour.imask}, {kDmaShift, colour.shift}, {kDmaIrqEn, 0xbu | (32u << 16)}, {kDmaControl, control},
                                     {kDmaDmaStride, 3200}, {kDmaDmaAddrH, 0x10}, {kDmaDmaAddrL, 0x20000000}}));
    CHECK(dpi.enable(kPanel, fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::Busy);
    // Flips: same format; a different format or a framebuffer too small is refused.
    rig.engine.clear_log();
    CHECK(dpi.flip(fb(Rp1Format::Xrgb8888, 0x10'3000'0000ull)) == Rp1Status::Ok);
    CHECK(rig.engine.wrote_exactly({{kDmaDmaStride, 3200}, {kDmaDmaAddrH, 0x10}, {kDmaDmaAddrL, 0x30000000}}));
    CHECK(dpi.flip(fb(Rp1Format::Rgb565, 0x10'3000'0000ull)) == Rp1Status::BadFramebuffer);
    CHECK(dpi.flip(fb(Rp1Format::Xrgb8888, 0x10'3000'0000ull, 800, 100)) == Rp1Status::BadFramebuffer);
    // Interrupts: vblank and underflow counts.
    rig.engine.poke(kDmaIrqFlags, kRp1DmaReady);
    CHECK(dpi.interrupt() == kRp1DmaReady && dpi.vblanks() == 1);
    rig.engine.poke(kDmaIrqFlags, kRp1DmaUnderflow | kRp1DmaReady);
    CHECK(dpi.interrupt() && dpi.vblanks() == 2 && dpi.underflows() == 1);
    CHECK(dpi.interrupt() == 0);
    // Disable: drained, VIDEO_OUT down, clock off.
    CHECK(dpi.disable(true) && !dpi.running() && rig.all_off());
    CHECK(dpi.disable(true));   // already off
    CHECK(rig.engine.violations().empty() && rig.clock_regs.violations().empty() && rig.video_out.violations().empty());
  }
  {
    // A PLL that does not lock: nothing of VIDEO_OUT or the engine was touched, the DPI clock never enabled.
    Rp1Rig rig;
    rig.lock = false;
    Rp1Dpi dpi(rig.engine, rig.video_out, rig.clocks, rig.time, Rp1DpiPanel{});
    CHECK(dpi.enable(kPanel, fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::ClockFailed && !dpi.running());
    CHECK(rig.engine.write_count() == 0 && rig.video_out.write_count() == 0 && !rig.clocks.enabled(Clock::Dpi));
  }
  {
    // The firmware left the engine running: it is stopped first; if it stays busy the enable fails with everything off again.
    Rp1Rig rig;
    rig.drains(kDmaControl, kRp1DmaAfifoEmpty);
    rig.engine.poke(kDmaStatus, 0x1);
    Rp1Dpi dpi(rig.engine, rig.video_out, rig.clocks, rig.time, Rp1DpiPanel{});
    CHECK(dpi.enable(kPanel, fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::Busy && !dpi.running() && rig.all_off());
    CHECK(rig.engine.writes_to(kDmaDmaAddrL).empty() && rig.engine.writes_to(kDmaIrqEn).back() == 0);
    // Once it drains to idle, the enable succeeds (the stop before the set-up is the handover).
    rig.engine.clear_log();
    rig.engine.define(kDmaControl).on_write([&](uint64_t v) {
      if ((v & 3) == 0) {
        rig.engine.poke(kDmaStatus, 0);
        rig.time.at(1000, [&] { rig.engine.poke_bits(kDmaIrqFlags, kRp1DmaAfifoEmpty); });
      }
    });
    rig.engine.poke(kDmaStatus, 0x1);
    CHECK(dpi.enable(kPanel, fb(Rp1Format::Xrgb8888, 0x10000)) == Rp1Status::Ok);
    const uint32_t stopped = static_cast<uint32_t>(rig.engine.writes_to(kDmaControl).front());
    CHECK((stopped & 3u) == 0);   // ARM and AUTO_REPEAT cleared from what was there
    CHECK(rig.engine.wrote_in_order({{kDmaControl, stopped}, {kDmaIrqEn, 0}, {kDmaImask, rp1_dpi_colour(Rp1Format::Xrgb8888, Rp1DpiBus::Rgb666_1x18).imask}}));
    // A stop that never drains: false, and still everything off.
    rig.engine.define(kDmaControl).on_write([](uint64_t) {});
    CHECK(!dpi.disable(true) && rig.all_off());
    CHECK(rig.time.total_delay_us() >= kRp1StopTimeoutUs);
  }
}

// --- VEC

DisplayMode tv(uint32_t khz, uint32_t h, uint32_t hs, uint32_t he, uint32_t ht, uint32_t v, uint32_t vs, uint32_t ve, uint32_t vt, bool i) {
  return DisplayMode{khz, h, hs, he, ht, v, vs, ve, vt, i, false, true, true};
}
const DisplayMode kNtsc480i = tv(13500, 720, 736, 800, 858, 480, 486, 492, 525, true);
const DisplayMode kPal576i = tv(13500, 720, 732, 796, 864, 576, 580, 586, 625, true);

void vec_mode_rules() {
  CHECK(rp1_vec_mode_valid(kNtsc480i) && rp1_vec_mode_valid(kPal576i));
  // The clock range.
  DisplayMode m = kNtsc480i;
  m.clock_khz = 6749;
  CHECK(!rp1_vec_mode_valid(m));
  m.clock_khz = 21601;
  CHECK(!rp1_vec_mode_valid(m));
  // 525 lines: active lines and the 54 us line (37 * hdisplay <= 2 * clock).
  m = kNtsc480i;
  m.vdisplay = 486, m.vsync_start = 488, m.vsync_end = 490;
  CHECK(rp1_vec_mode_valid(m));
  m.vdisplay = 487;
  CHECK(!rp1_vec_mode_valid(m));
  m = kNtsc480i;
  m.hdisplay = 729;   // 37 * 729 = 26973 <= 27000
  CHECK(rp1_vec_mode_valid(m));
  m.hdisplay = 730, m.hsync_start = 736;   // 27010 > 27000
  CHECK(!rp1_vec_mode_valid(m));
  // About 60 Hz: htotal * lines strictly between 32 and 34 times the clock.
  m = kNtsc480i;
  m.htotal = 822;   // 822 * 525 = 431550 < 432000
  CHECK(!rp1_vec_mode_valid(m));
  m.htotal = 823;
  CHECK(rp1_vec_mode_valid(m));
  m.htotal = 874;   // 458850 < 459000
  CHECK(rp1_vec_mode_valid(m));
  m.htotal = 875;
  CHECK(!rp1_vec_mode_valid(m));
  // A progressive 262-line mode counts doubled (524).
  CHECK(rp1_vec_mode_valid(tv(13500, 720, 736, 800, 858, 240, 243, 246, 262, false)));
  CHECK(!rp1_vec_mode_valid(tv(13500, 720, 736, 800, 858, 240, 243, 246, 261, false)));
  // A fake 31 kHz mode: progressive with 500 lines or more, the clock halved.
  CHECK(rp1_vec_mode_valid(tv(27000, 720, 736, 798, 858, 480, 489, 495, 525, false)));
  CHECK(!rp1_vec_mode_valid(tv(13500, 720, 736, 798, 858, 480, 489, 495, 525, false)));
  // 625 lines.
  m = kPal576i;
  m.vdisplay = 577, m.vsync_start = 580;
  CHECK(!rp1_vec_mode_valid(m));
  m = kPal576i;
  m.vtotal = 627;
  CHECK(!rp1_vec_mode_valid(m));
  // System A (405 lines, 81.6 us) and System E (819 lines, 40 us).
  const DisplayMode a = tv(10000, 800, 830, 870, 1000, 376, 380, 384, 405, true);
  CHECK(rp1_vec_mode_valid(a));
  m = a;
  m.vdisplay = 381, m.vsync_start = 382, m.vsync_end = 383;
  CHECK(!rp1_vec_mode_valid(m));
  m = a;
  m.hdisplay = 817, m.hsync_start = 830;   // 49 * 817 = 40033 > 40000
  CHECK(!rp1_vec_mode_valid(m));
  const DisplayMode e = tv(20000, 500, 520, 540, 1000, 736, 740, 744, 819, true);   // 1000 * 819 = 819000 in (780000, 820000); 25 * 500 <= 20000
  CHECK(rp1_vec_mode_valid(e));
  m = e;
  m.vdisplay = 739, m.vsync_start = 740;
  CHECK(!rp1_vec_mode_valid(m));
  m = e;
  m.hdisplay = 801, m.hsync_start = 802, m.hsync_end = 803;
  CHECK(!rp1_vec_mode_valid(m));
  // Disordered.
  m = kNtsc480i;
  m.hsync_start = 700;
  CHECK(!rp1_vec_mode_valid(m));
}

void vec_plans() {
  // 720x480i NTSC, worked out by hand from section 5 step 2 and the NTSC-525 interlaced column.
  Optional<Rp1VecPlan> p = rp1_vec_plan(kNtsc480i, TvStandard::Ntsc, Rp1Format::Xrgb8888);
  CHECK(p.has_value());
  const Rp1VecPlan& n = p.value();
  CHECK(n.system == Rp1VecSystem::Ntsc525i && !n.fake_31khz && n.field_flip && n.first_field_lower);
  CHECK(n.rate == 8 && n.wmax == 728 && n.width == 720 && n.height == 240 && n.hpad_right == 1 && n.vpad_bottom == 1);
  CHECK(n.shift == (7u | 15u << 5 | 23u << 10) && n.imask == (0x3fcu | 0x3fcu << 10 | 0x3fcu << 20) && n.rgbsz == (3u << 16));
  CHECK(n.dma_area == 0x02cf00ef && n.yuv_scaling == 0x1071d0cf && n.back_porch == 0x00060001 && n.front_porch == 0);
  CHECK(n.mode == 0x01c1003c && n.dac_80 == 0x038f1a4f && n.dac_bc == 0x004c020d && n.dac_c8 == 0x38518c9a && n.dac_cc == 0x11195561);
  CHECK(n.nco == 0x087c1f07c1f07c1full && n.dac_ec == 0x00094dec && n.irq_enables == 0x00200029);
  // NTSC-J: lower pedestal and higher luma gain on the NTSC family only.
  p = rp1_vec_plan(kNtsc480i, TvStandard::NtscJ, Rp1Format::Xrgb8888);
  CHECK(p.value().dac_bc == 0x000a020d && p.value().dac_c8 == 0x38519400);
  CHECK(rp1_vec_plan(kPal576i, TvStandard::NtscJ, Rp1Format::Xrgb8888).value().dac_c8 == 0x3c0089d8);
  // NTSC-4.43 on 525 lines: the 4.43 MHz carrier and SEQ_EN off.
  p = rp1_vec_plan(kNtsc480i, TvStandard::Ntsc443, Rp1Format::Xrgb8888);
  CHECK(p.value().system == Rp1VecSystem::Ntsc525i && p.value().nco == 0x0a8262b2cc48c1d1ull && p.value().dac_ec == (0x00094dec & ~(1u << 16)));
  // PAL and PAL-60 on 525 lines: the PAL-525 table with the 4.43 MHz carrier; PAL-M keeps the table's.
  for (TvStandard s : {TvStandard::Pal, TvStandard::Pal60}) {
    p = rp1_vec_plan(kNtsc480i, s, Rp1Format::Xrgb8888);
    CHECK(p.value().system == Rp1VecSystem::Pal525i && p.value().nco == 0x0a8262b2cc48c1d1ull && (p.value().dac_ec & (1u << 16)) == 0);
  }
  p = rp1_vec_plan(kNtsc480i, TvStandard::PalM, Rp1Format::Xrgb8888);
  CHECK(p.value().system == Rp1VecSystem::Pal525i && p.value().nco == 0x0879bbf8d6d33ea8ull && p.value().dac_cc == 0x0d5c53b5);
  CHECK(p.value().dac_ec == (0x0009dc01u | 7u << 6 | 11u << 2));
  // 625 lines: PAL whatever the standard; PAL-N its own carrier; SECAM and monochrome no colour.
  p = rp1_vec_plan(kPal576i, TvStandard::Pal, Rp1Format::Xrgb8888);
  CHECK(p.value().system == Rp1VecSystem::Pal625i && p.value().nco == 0x0a8262b2cc48c1d1ull && p.value().dac_cc == 0x0caf53b5);
  CHECK(p.value().height == 288 && p.value().field_flip && !p.value().first_field_lower);
  CHECK(rp1_vec_plan(kPal576i, TvStandard::Ntsc, Rp1Format::Xrgb8888).value().system == Rp1VecSystem::Pal625i);
  CHECK(rp1_vec_plan(kPal576i, TvStandard::PalN, Rp1Format::Xrgb8888).value().nco == 0x087da5119ce075f7ull);
  CHECK(rp1_vec_plan(kNtsc480i, TvStandard::PalN, Rp1Format::Xrgb8888).value().nco == 0x087c1f07c1f07c1full);   // not on 525 lines
  for (TvStandard s : {TvStandard::Secam, TvStandard::Mono50, TvStandard::Mono60}) CHECK(rp1_vec_plan(kPal576i, s, Rp1Format::Xrgb8888).value().dac_cc == 0);
  // A 263-line progressive mode adds two half lines; a 262-line one does not.
  p = rp1_vec_plan(tv(13500, 720, 736, 800, 858, 240, 243, 246, 263, false), TvStandard::Ntsc, Rp1Format::Xrgb8888);
  CHECK(p.value().system == Rp1VecSystem::Ntsc525p && (p.value().dac_bc & 0x7ff) == 526 && !p.value().field_flip && p.value().irq_enables == 0x9);
  p = rp1_vec_plan(tv(13500, 720, 736, 800, 858, 240, 243, 246, 262, false), TvStandard::Ntsc, Rp1Format::Xrgb8888);
  CHECK((p.value().dac_bc & 0x7ff) == 524 && p.value().height == 240);
  // Fake 31 kHz: the progressive table, half height, the halved clock picks the rate.
  p = rp1_vec_plan(tv(27000, 720, 736, 798, 858, 480, 489, 495, 525, false), TvStandard::Ntsc, Rp1Format::Rgb565);
  CHECK(p.value().system == Rp1VecSystem::Ntsc525p && p.value().fake_31khz && !p.value().field_flip && p.value().rate == 8 && p.value().height == 240);
  CHECK(p.value().rgbsz == (5u << 8 | 6u << 4 | 5u | 1u << 16) && p.value().shift == (4u | 10u << 5 | 15u << 10));
  // A narrow mode: w < wmax, padding both sides, ALIGN16 off when hdisplay is not a multiple of 16.
  p = rp1_vec_plan(tv(13500, 700, 736, 800, 858, 480, 486, 492, 525, true), TvStandard::Ntsc, Rp1Format::Xrgb8888);
  CHECK(p.value().width == 700 && p.value().hpad_right <= 28 && (p.value().mode & (1u << 16)) == 0);
  // System A: the vintage table, no colour carrier; a low clock picks rate 16.
  p = rp1_vec_plan(tv(10000, 800, 830, 870, 1000, 376, 380, 384, 405, true), TvStandard::Pal, Rp1Format::Xrgb8888);
  CHECK(p.value().system == Rp1VecSystem::SystemA && p.value().rate == 10 && p.value().dac_cc == 0 && p.value().nco == 0 && p.value().field_flip);
  CHECK(p.value().height == 188);
  p = rp1_vec_plan(tv(20000, 500, 520, 540, 1000, 736, 740, 744, 819, true), TvStandard::Ntsc, Rp1Format::Xrgb8888);
  CHECK(p.value().system == Rp1VecSystem::SystemE && p.value().rate == 5 && p.value().height == 368);
  // Rates across the clock range stay 4..16 and index the CIC table.
  for (uint32_t khz = 6750; khz <= 21600; khz += 50) {
    DisplayMode m = kNtsc480i;
    m.clock_khz = khz;
    m.htotal = khz * 33 / 525;
    if (m.htotal <= m.hsync_end) continue;
    if (37 * m.hdisplay > 2 * khz) m.hdisplay = 2 * khz / 37, m.hsync_start = m.hdisplay + 1, m.hsync_end = m.hdisplay + 2;
    const Optional<Rp1VecPlan> q = rp1_vec_plan(m, TvStandard::Ntsc, Rp1Format::Xrgb8888);
    if (!q.has_value()) continue;
    CHECK(q.value().rate >= 4 && q.value().rate <= 16 && q.value().width <= q.value().wmax && q.value().wmax <= 1020);
    CHECK(q.value().hpad_right <= q.value().wmax - q.value().width);
  }
  CHECK(!rp1_vec_plan(tv(13500, 720, 736, 800, 858, 480, 486, 492, 600, true), TvStandard::Ntsc, Rp1Format::Xrgb8888).has_value());
}

void vec_device() {
  {
    Rp1Rig rig;
    rig.engine.define(kVecControl).on_write([&](uint64_t v) {
      if (v == 0) rig.time.at(1000, [&] { rig.engine.poke_bits(kVecIrqFlags, 1u << 3); });
    });
    Rp1Vec vec(rig.engine, rig.video_out, rig.clocks, rig.time);
    CHECK(vec.present());
    CHECK(vec.check(kNtsc480i, fb(Rp1Format::Xrgb8888, 0x10000, 720, 480), static_cast<TvStandard>(kTvStandardCount)) == Rp1Status::BadMode);
    CHECK(vec.enable(kPanel, fb(Rp1Format::Xrgb8888, 0x10000), TvStandard::Ntsc) == Rp1Status::BadMode);
    CHECK(vec.enable(kNtsc480i, fb(Rp1Format::Xrgb8888, 0x10000, 640, 480), TvStandard::Ntsc) == Rp1Status::BadFramebuffer);
    CHECK(rig.engine.write_count() == 0 && rig.clock_regs.write_count() == 0);

    const Rp1Framebuffer frame = fb(Rp1Format::Xrgb8888, 0x10'4000'0000ull, 720, 480);
    CHECK(vec.enable(kNtsc480i, frame, TvStandard::Ntsc) == Rp1Status::Ok && vec.running());
    // Clocks: 1188 MHz, the secondary output divided by 11, CLK_VEC from it at 108 MHz.
    CHECK(rig.clocks.pll_core_rate(Rp1Pll::Video) == 1'188'000'000 && rig.clocks.pll_secondary_rate(Rp1Pll::Video) == 108'000'000);
    CHECK(rig.clock_regs.peek(0x4000) == (kClkCtrlAuxsrc.place(1) | kClkCtrlEnable.mask()) && rig.clock_regs.peek(0x4004) == 1);
    CHECK(rig.video_out.writes_to(kVideoOutSel).back() == 3 && rig.video_out.writes_to(kVideoOutVdacCfg).back() == 0x0019ffff);
    // The set-up writes in the document's order.
    const Rp1VecPlan n = rp1_vec_plan(kNtsc480i, TvStandard::Ntsc, Rp1Format::Xrgb8888).value();
    const table::Rp1VecMode& t = table::kRp1VecModes[1];
    std::vector<RegisterModel::Write> want = {
        {kVecImask, n.imask}, {kVecShift, n.shift}, {kVecRgbsz, n.rgbsz}, {kVecApbTimeout, 0x38}, {kVecQos, 0 | 4 << 4 | 7 << 8 | 8 << 12 | 2 << 16},
        {kVecDmaArea, n.dma_area}, {kVecYuvScaling, n.yuv_scaling}, {kVecBackPorch, n.back_porch}, {kVecFrontPorch, n.front_porch},
        {kVecMode, n.mode}, {kVecDac80, n.dac_80}};
    for (uint32_t i = 0; i < 14; ++i) want.push_back({0x84u + 4 * i, t.timing[i]});
    for (RegisterModel::Write w : std::vector<RegisterModel::Write>{
             {kVecDacC0, 0}, {kVecDacC4, 0x007bffff}, {kVecDacBc, n.dac_bc}, {kVecDacC8, n.dac_c8}, {kVecDacCc, n.dac_cc}, {kVecDacD0, 0x02000000},
             {kVecDacD4, 0xc1f07c1f}, {kVecDacD8, 0x087c1f07}, {kVecDacEc, n.dac_ec}, {0xdc, 0}, {0xe0, 0x0be20200}, {0xe4, 0x20f0f800},
             {0xe8, 0x265c7f00}, {kVecIrqFlags, 0xffffffff}, {kVecIrqEnables, 0x00200029}, {kVecControl, 3},
             // The first field is the lower one: base + pitch, twice the pitch.
             {kVecDmaStride, 2 * 2880}, {kVecDmaAddrH, 0x10}, {kVecDmaAddrL, 0x40000000 + 2880}})
      want.push_back(w);
    CHECK(rig.engine.wrote_exactly(want));
    CHECK(vec.lower_field());
    // MATCH: the other field, address base (upper), then base + pitch again.
    rig.engine.clear_log();
    rig.engine.poke(kVecIrqFlags, 1u << 5);
    CHECK(vec.interrupt() == (1u << 5) && !vec.lower_field());
    CHECK(rig.engine.wrote_exactly({{kVecIrqFlags, 1u << 5}, {kVecDmaAddrH, 0x10}, {kVecDmaAddrL, 0x40000000}}));
    rig.engine.clear_log();
    rig.engine.poke(kVecIrqFlags, (1u << 5) | 1u);
    CHECK(vec.interrupt() && vec.lower_field() && vec.vblanks() == 1);
    CHECK(rig.engine.writes_to(kVecDmaAddrL).back() == 0x40000000 + 2880);
    // A flip keeps the field that is showing.
    rig.engine.clear_log();
    CHECK(vec.flip(fb(Rp1Format::Xrgb8888, 0x10'5000'0000ull, 720, 480)) == Rp1Status::Ok);
    CHECK(rig.engine.wrote_exactly({{kVecDmaStride, 5760}, {kVecDmaAddrH, 0x10}, {kVecDmaAddrL, 0x50000000 + 2880}}));
    CHECK(vec.flip(fb(Rp1Format::Rgb565, 0x10'5000'0000ull, 720, 480)) == Rp1Status::BadFramebuffer);
    CHECK(vec.enable(kNtsc480i, frame, TvStandard::Ntsc) == Rp1Status::Busy);
    // Disable: CONTROL 0, DONE, IRQ_ENABLES 0; a MATCH after the stop writes no address.
    rig.engine.clear_log();
    CHECK(vec.disable(true) && !vec.running() && rig.all_off());
    CHECK(rig.engine.wrote_in_order({{kVecControl, 0}, {kVecIrqFlags, 1u << 3}, {kVecIrqEnables, 0}}));
    CHECK(vec.flip(frame) == Rp1Status::NotEnabled);
    CHECK(rig.engine.violations().empty() && rig.clock_regs.violations().empty());
  }
  {
    // A progressive fake 31 kHz mode: always the odd lines, twice the pitch, no MATCH.
    Rp1Rig rig;
    Rp1Vec vec(rig.engine, rig.video_out, rig.clocks, rig.time);
    const DisplayMode fake = tv(27000, 720, 736, 798, 858, 480, 489, 495, 525, false);
    CHECK(vec.enable(fake, fb(Rp1Format::Xrgb8888, 0x20000, 720, 480), TvStandard::Ntsc) == Rp1Status::Ok);
    CHECK(rig.engine.writes_to(kVecDmaStride).back() == 5760 && rig.engine.writes_to(kVecDmaAddrL).back() == 0x20000 + 2880);
    CHECK(rig.engine.writes_to(kVecIrqEnables).back() == 0x9);
    rig.engine.poke(kVecIrqFlags, 1u << 5);
    rig.engine.clear_log();
    CHECK(vec.interrupt() && rig.engine.writes_to(kVecDmaAddrL).empty());   // MATCH without field flipping moves nothing
    // A stop that never sees DONE: the 100 ms run out, still everything off.
    CHECK(!vec.disable(true) && rig.all_off());
  }
  {
    // A PLL without its secondary output: nothing else touched.
    Rp1Rig rig;
    rig.clock_regs.poke(kPllVideoBase + kPllSec, 0);
    Rp1Vec vec(rig.engine, rig.video_out, rig.clocks, rig.time);
    CHECK(vec.enable(kNtsc480i, fb(Rp1Format::Xrgb8888, 0x10000, 720, 480), TvStandard::Ntsc) == Rp1Status::ClockFailed);
    CHECK(rig.engine.write_count() == 0 && rig.video_out.write_count() == 0 && !rig.clocks.enabled(Clock::Vec));
  }
  {
    // The engine stays busy: Busy, stopped and everything off.
    Rp1Rig rig;
    rig.engine.poke(kVecStatus, 1);
    Rp1Vec vec(rig.engine, rig.video_out, rig.clocks, rig.time);
    CHECK(vec.enable(kNtsc480i, fb(Rp1Format::Xrgb8888, 0x10000, 720, 480), TvStandard::Ntsc) == Rp1Status::Busy && !vec.running() && rig.all_off());
    CHECK(rig.engine.writes_to(kVecControl).back() == 0 && rig.engine.writes_to(kVecDmaAddrL).empty());
  }
}

}  // namespace

int main() {
  formats();
  engine();
  dpi_clock_plan();
  dpi_device();
  vec_mode_rules();
  vec_plans();
  vec_device();
  if (g_failed) {
    printf("Vc4DisplayRp1DpiVecTest: %d failed\n", g_failed);
    return 1;
  }
  printf("Vc4DisplayRp1DpiVecTest: all passed\n");
  return 0;
}
