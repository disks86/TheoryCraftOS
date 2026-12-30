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

// Host test of the display engine as the GPU driver touches it (docs/Hardware/AMD/SouthernSeaIslands.md section 12, 7.4 steps 3 / 10 / 11,
// 14.2 / 14.3) and of the 12.1 bandwidth programming, against FakeAmdSiGpu with a CRTC model written from the document:
//   - the DCE version per chip and the register offsets the DisplayCore map gives (CRTC 0 to 5 at the section 12 block offsets);
//   - the posting test (CRTC_MASTER_EN);
//   - the MC stop and resume: VGA state saved and restored, enabled CRTCs blanked at a vertical blank under CRTC_UPDATE_LOCK and unblanked,
//     an already blanked CRTC left alone, the surface and master update locks, the master update mode, the frame waits, every time-out
//     (counted, not fatal), a second stop while stopped;
//   - the VGA renderer off, the interrupt masks, the enables (vertical blank / line, page flip, HPD with polarity from the sense and RX),
//     the acknowledgements and counters of every display source, refusals for CRTCs and pads the chip does not have, threads;
//   - 12.1: the line-buffer choice of both DCE generations, the watermark arithmetic against a floating-point model of the formulas,
//     the register writes of the whole programme on DCE 6 and DCE 8 (select register saved and restored, priority marks), the DMIF poll and
//     its time-out, every refusal writing nothing, a random sweep.
#include <math.h>
#include <stdio.h>
#include <atomic>
#include <random>
#include <thread>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplayBandwidth.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisters.hpp"

using namespace hardware;
using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
namespace g6 = hardware::amd_si::reg::gfx6;
namespace g7 = hardware::amd_si::reg::gfx7;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// The registers of CRTC n (byte offsets, DisplayCore.RegistersDce.md dword offsets * 4, and section 12's block offsets).
constexpr uint32_t kBlock[6] = {0x0, 0xC00, 0x9800, 0xA400, 0xB000, 0xBC00};
constexpr uint32_t crtc_control(uint32_t n) { return 0x6E70 + kBlock[n]; }
constexpr uint32_t crtc_blank(uint32_t n) { return 0x6E74 + kBlock[n]; }
constexpr uint32_t crtc_status(uint32_t n) { return 0x6E8C + kBlock[n]; }
constexpr uint32_t crtc_frames(uint32_t n) { return 0x6E98 + kBlock[n]; }
constexpr uint32_t crtc_update_lock(uint32_t n) { return 0x6ED4 + kBlock[n]; }
constexpr uint32_t master_lock(uint32_t n) { return 0x6EF4 + kBlock[n]; }
constexpr uint32_t master_mode(uint32_t n) { return 0x6EF8 + kBlock[n]; }
constexpr uint32_t grph_update(uint32_t n) { return 0x6844 + kBlock[n]; }
constexpr uint32_t grph_int_control(uint32_t n) { return 0x685C + kBlock[n]; }
constexpr uint32_t grph_int_status(uint32_t n) { return 0x6858 + kBlock[n]; }
constexpr uint32_t int_mask(bool gfx7, uint32_t n) { return (gfx7 ? 0x6B20 : 0x6B40) + kBlock[n]; }
constexpr uint32_t vblank_status(bool gfx7, uint32_t n) { return (gfx7 ? 0x6B2C : 0x6BBC) + kBlock[n]; }
constexpr uint32_t vline_status(bool gfx7, uint32_t n) { return (gfx7 ? 0x6B24 : 0x6BB8) + kBlock[n]; }
constexpr uint32_t hpd_int_status(uint32_t pad) { return 0x601C + 0xC * pad; }
constexpr uint32_t hpd_int_control(uint32_t pad) { return 0x6020 + 0xC * pad; }
constexpr uint32_t kVgaRender = 0x300, kVgaHdp = 0x328;

// A GPU with a CRTC model: frame counters that advance on every read (unless frozen), CRTC_STATUS reading in vertical blank (unless never).
struct Board {
  explicit Board(Chip chip)
      : info(chip_info(chip)), gfx7(info.generation == Generation::Gfx7), gpu(gfx7 ? Gen::Gfx7 : Gen::Gfx6),
        access(gpu.bar, info.generation, time) {
    for (uint32_t n = 0; n < 6; ++n) {
      gpu.bar.define(crtc_frames(n)).on_read([this, n](uint64_t) { return uint64_t{frozen ? frames[n] : ++frames[n]}; });
      gpu.bar.define(crtc_status(n)).on_read([this](uint64_t v) { return never_vblank ? v & ~uint64_t{1} : v | 1; });
    }
  }
  const ChipInfo& info;
  bool gfx7;
  drivertest::FakeDriverTime time;
  FakeAmdSiGpu gpu;
  AmdSiRegisterAccess access;
  uint32_t frames[6] = {};
  bool frozen = false;
  bool never_vblank = false;
};

void test_versions() {
  using amd_display::AmdDisplayVersion;
  CHECK(display_version(chip_info(Chip::Tahiti)) == AmdDisplayVersion::Dce60);
  CHECK(display_version(chip_info(Chip::Pitcairn)) == AmdDisplayVersion::Dce60);
  CHECK(display_version(chip_info(Chip::CapeVerde)) == AmdDisplayVersion::Dce60);
  CHECK(display_version(chip_info(Chip::Oland)) == AmdDisplayVersion::Dce64);
  CHECK(display_version(chip_info(Chip::Hainan)) == AmdDisplayVersion::Unknown);
  CHECK(display_version(chip_info(Chip::Bonaire)) == AmdDisplayVersion::Dce80);
  CHECK(display_version(chip_info(Chip::Hawaii)) == AmdDisplayVersion::Dce80);
  CHECK(display_version(chip_info(Chip::Kaveri)) == AmdDisplayVersion::Dce81);
  CHECK(display_version(chip_info(Chip::Kabini)) == AmdDisplayVersion::Dce83);
  CHECK(display_version(chip_info(Chip::Mullins)) == AmdDisplayVersion::Dce83);
  for (uint32_t c = 0; c < kChipCount; ++c) {
    const Chip chip = static_cast<Chip>(c);
    Board board(chip);
    AmdSiDisplay display(board.access, board.info);
    CHECK(display.ready() == has_display(board.info));
    CHECK_EQ(display.crtc_count(), has_display(board.info) ? board.info.crtcs : 0);
  }
  // Hainan: nothing to do, nothing written, every call refused.
  Board hainan(Chip::Hainan);
  AmdSiDisplay none(hainan.access, hainan.info);
  CHECK(!none.stop());
  none.resume();
  none.disable_vga_renderer();
  none.mask_interrupts();
  CHECK(!none.any_crtc_enabled());
  CHECK(!none.set_vblank_interrupt(0, true));
  CHECK(!none.set_hotplug_interrupt(0, true, false));
  IhEvent vblank;
  vblank.source = IhSource::VerticalBlank;
  CHECK(!none.handle_interrupt(vblank));
  CHECK_EQ(hainan.gpu.bar.write_count(), 0);
}

void test_posting() {
  for (Chip chip : {Chip::Tahiti, Chip::Bonaire, Chip::Kabini}) {
    Board board(chip);
    AmdSiDisplay display(board.access, board.info);
    CHECK(!display.any_crtc_enabled());
    const uint32_t last = board.info.crtcs - 1;
    board.gpu.bar.poke(crtc_control(last), 0x00010001);   // CRTC_MASTER_EN and its current state
    CHECK(display.crtc_enabled(last));
    CHECK(display.any_crtc_enabled());
    CHECK(!display.crtc_enabled(last + 1));
    board.gpu.bar.poke(crtc_control(last), 0x00010000);   // only the state bit: not enabled
    CHECK(!display.any_crtc_enabled());
    CHECK_EQ(board.gpu.bar.write_count(), 0);
  }
}

void test_stop_resume() {
  for (Chip chip : {Chip::Tahiti, Chip::Hawaii}) {
    Board board(chip);
    FakeAmdSiGpu& g = board.gpu;
    AmdSiDisplay display(board.access, board.info);
    // CRTC 0 on and showing; CRTC 1 off; CRTC 2 on and already blanked; the rest off.
    g.bar.poke(crtc_control(0), 0x00010001);
    g.bar.poke(crtc_control(2), 0x00010001);
    g.bar.poke(crtc_blank(2), 0x100);
    g.bar.poke(crtc_blank(0), 0x00010000);   // CRTC_BLANK_DE_MODE: kept
    g.bar.poke(kVgaRender, 0x00030105);
    g.bar.poke(kVgaHdp, 0x00000000);
    g.bar.poke(master_mode(0), 0x00030003);
    g.bar.poke(grph_update(0), 0x01000000);   // GRPH_MODE_DISABLE_MULTIPLE_UPDATE: kept
    CHECK(display.stop());
    CHECK(display.stopped());
    CHECK_EQ(display.stopped_crtcs(), 0b101);
    CHECK_EQ(display.blanked_crtcs(), 0b001);
    CHECK_EQ(display.wait_timeouts(), 0);
    CHECK_EQ(g.bar.peek(kVgaRender), 0);
    CHECK_EQ(g.bar.peek(crtc_blank(0)), 0x00010100);
    CHECK_EQ(g.bar.peek(crtc_blank(2)), 0x100);
    // CRTC 0 blanked under its update lock, after a look at its vertical blank.
    CHECK(g.bar.wrote_in_order({{kVgaRender, 0}, {crtc_update_lock(0), 1}, {crtc_blank(0), 0x00010100}, {crtc_update_lock(0), 0}}));
    CHECK(g.bar.writes_to(crtc_update_lock(2)).empty());
    CHECK(g.bar.writes_to(crtc_blank(1)).empty());
    CHECK(g.bar.read_count(crtc_status(0)) >= 1);
    CHECK(g.bar.read_count(crtc_frames(0)) >= 2);   // a frame waited
    // The update locks of the CRTCs that were on.
    CHECK_EQ(g.bar.peek(grph_update(0)), 0x01010000);
    CHECK_EQ(g.bar.peek(grph_update(2)), 0x00010000);
    CHECK_EQ(g.bar.peek(master_lock(0)), 1);
    CHECK_EQ(g.bar.peek(master_lock(2)), 1);
    CHECK(g.bar.writes_to(master_lock(1)).empty());
    // A second stop (a reset inside the stop) keeps the state saved first.
    const uint64_t writes = g.bar.write_count();
    CHECK(display.stop());
    CHECK_EQ(g.bar.write_count(), writes);
    // 7.4 step 5 runs between the two halves.
    g.bar.poke(kVgaHdp, 0x10);
    display.resume();
    CHECK(!display.stopped());
    CHECK_EQ(display.wait_timeouts(), 0);
    CHECK_EQ(g.bar.peek(master_mode(0)), 0x00030000);
    CHECK_EQ(g.bar.peek(master_mode(2)), 0);
    CHECK_EQ(g.bar.peek(grph_update(0)), 0x01000000);
    CHECK_EQ(g.bar.peek(master_lock(0)), 0);
    CHECK_EQ(g.bar.peek(master_lock(2)), 0);
    CHECK_EQ(g.bar.peek(crtc_blank(0)), 0x00010000);
    CHECK_EQ(g.bar.peek(crtc_blank(2)), 0x100);   // blanked before the stop: left so
    CHECK_EQ(g.bar.peek(kVgaHdp), 0);
    CHECK_EQ(g.bar.peek(kVgaRender), 0x00030105);
    CHECK(g.bar.wrote_in_order({{crtc_update_lock(0), 1}, {crtc_blank(0), 0x00010000}, {crtc_update_lock(0), 0}, {kVgaHdp, 0},
                                {kVgaRender, 0x00030105}}));
    // A resume without a stop writes nothing.
    const uint64_t after = g.bar.write_count();
    display.resume();
    CHECK_EQ(g.bar.write_count(), after);
  }
}

void test_timeouts() {
  Board board(Chip::Pitcairn);
  FakeAmdSiGpu& g = board.gpu;
  AmdSiDisplay display(board.access, board.info);
  g.bar.poke(crtc_control(1), 1);
  board.never_vblank = true;
  board.frozen = true;
  const uint64_t start = board.time.now_us();
  CHECK(display.stop());                      // not fatal
  CHECK_EQ(display.wait_timeouts(), 2);       // the vertical blank and the frame
  CHECK(board.time.now_us() - start >= 2 * kRegisterTimeoutPolls);
  CHECK_EQ(g.bar.peek(crtc_blank(1)), 0x100);
  g.bar.poke(grph_update(1), 0x4 | 0x10000);   // a surface update that stays pending
  g.bar.define(grph_update(1)).on_read([](uint64_t v) { return v | 0x4; });
  display.resume();
  CHECK_EQ(display.wait_timeouts(), 4);       // the pending update and the frame after the unblank
  CHECK_EQ(g.bar.peek(crtc_blank(1)), 0);
}

void test_vga_and_masks() {
  for (Chip chip : {Chip::Oland, Chip::Bonaire}) {
    Board board(chip);
    FakeAmdSiGpu& g = board.gpu;
    AmdSiDisplay display(board.access, board.info);
    g.bar.poke(kVgaRender, 0xFFFFFFFF);
    display.disable_vga_renderer();
    CHECK_EQ(g.bar.peek(kVgaRender), 0xFFFCFFFF);
    for (uint32_t n = 0; n < 6; ++n) {
      g.bar.poke(int_mask(board.gfx7, n), 0x11);
      g.bar.poke(grph_int_control(n), 0x101);
    }
    display.mask_interrupts();
    for (uint32_t n = 0; n < 6; ++n) {
      const bool has = n < board.info.crtcs;
      CHECK_EQ(g.bar.peek(int_mask(board.gfx7, n)), has ? 0 : 0x11);
      CHECK_EQ(g.bar.peek(grph_int_control(n)), has ? 0 : 0x101);
    }
  }
}

void test_interrupts() {
  for (Chip chip : {Chip::CapeVerde, Chip::Kaveri}) {
    Board board(chip);
    FakeAmdSiGpu& g = board.gpu;
    const bool gfx7 = board.gfx7;
    AmdSiDisplay display(board.access, board.info);
    const uint32_t last = board.info.crtcs - 1;
    CHECK(display.set_vblank_interrupt(last, true));
    CHECK(display.set_vline_interrupt(last, true));
    CHECK_EQ(g.bar.peek(int_mask(gfx7, last)), 0x11);
    CHECK(display.set_vblank_interrupt(last, false));
    CHECK_EQ(g.bar.peek(int_mask(gfx7, last)), 0x10);
    CHECK(display.set_pageflip_interrupt(0, true));
    CHECK_EQ(g.bar.peek(grph_int_control(0)), 1);
    // Refused, nothing written.
    const uint64_t writes = g.bar.write_count();
    CHECK(!display.set_vblank_interrupt(last + 1, true));
    CHECK(!display.set_pageflip_interrupt(6, true));
    CHECK(!display.set_hotplug_interrupt(6, true, true));
    CHECK_EQ(g.bar.write_count(), writes);
    // HPD: a connected pad interrupts on the next disconnect (polarity 0), a disconnected one on the next connect (polarity 1).
    g.bar.poke(hpd_int_status(0), 0x2);
    g.bar.poke(hpd_int_control(0), 0x100);
    CHECK(display.hotplug_sense(0));
    CHECK(display.set_hotplug_interrupt(0, true, true));
    CHECK_EQ(g.bar.peek(hpd_int_control(0)), 0x01010000);
    CHECK(display.set_hotplug_interrupt(3, true, false));
    CHECK_EQ(g.bar.peek(hpd_int_control(3)), 0x00010100);
    CHECK(display.set_hotplug_interrupt(3, false, false));
    CHECK_EQ(g.bar.peek(hpd_int_control(3)), 0x00000100);   // the polarity stays
    // Acknowledgements.
    IhEvent e;
    e.source = IhSource::VerticalBlank;
    e.crtc = static_cast<uint8_t>(last);
    CHECK(display.handle_interrupt(e));
    CHECK_EQ(g.bar.writes_to(vblank_status(gfx7, last)).back(), 0x10);
    e.source = IhSource::VerticalLine;
    CHECK(display.handle_interrupt(e));
    CHECK_EQ(g.bar.writes_to(vline_status(gfx7, last)).back(), 0x10);
    e.source = IhSource::PageFlip;
    e.crtc = 0;
    CHECK(display.handle_interrupt(e));
    CHECK_EQ(g.bar.writes_to(grph_int_status(0)).back(), 0x100);
    // The pad was unplugged: acknowledged, then armed for the next connect.
    g.bar.poke(hpd_int_status(0), 0x0);
    e.source = IhSource::Hotplug;
    e.pad = 0;
    CHECK(display.handle_interrupt(e));
    CHECK(g.bar.wrote_in_order({{hpd_int_control(0), 0x01010001}}));
    CHECK_EQ(g.bar.peek(hpd_int_control(0)) & 0x100, 0x100);
    e.source = IhSource::HotplugRx;
    CHECK(display.handle_interrupt(e));
    CHECK((g.bar.writes_to(hpd_int_control(0)).back() & (1u << 20)) != 0);
    // Not a display source, or a CRTC the chip does not have.
    const uint64_t before = g.bar.write_count();
    e.source = IhSource::VmFault;
    CHECK(!display.handle_interrupt(e));
    e.source = IhSource::VerticalBlank;
    e.crtc = static_cast<uint8_t>(last + 1);
    CHECK(!display.handle_interrupt(e));
    e.source = IhSource::Hotplug;
    e.pad = 6;
    CHECK(!display.handle_interrupt(e));
    CHECK_EQ(g.bar.write_count(), before);
    const DisplayInterruptCounts counts = display.counts();
    CHECK_EQ(counts.vblank[last], 1);
    CHECK_EQ(counts.vline[last], 1);
    CHECK_EQ(counts.pageflip[0], 1);
    CHECK_EQ(counts.hotplug[0], 1);
    CHECK_EQ(counts.hotplug_rx[0], 1);
  }
}

// Four threads: two toggle the enables, two acknowledge, while the host thread stops and resumes. Counters must add up.
void test_threads() {
  Board board(Chip::Tahiti);
  AmdSiDisplay display(board.access, board.info);
  board.gpu.bar.poke(crtc_control(0), 1);
  constexpr int kRounds = 2000;
  std::vector<std::thread> threads;
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      for (int i = 0; i < kRounds; ++i) {
        (void)display.set_vblank_interrupt(static_cast<uint32_t>(t + i) % 6, (i & 1) != 0);
        (void)display.set_hotplug_interrupt(static_cast<uint32_t>(i) % 6, (i & 2) != 0, true);
      }
    });
  }
  for (int t = 0; t < 2; ++t) {
    threads.emplace_back([&, t] {
      IhEvent e;
      for (int i = 0; i < kRounds; ++i) {
        e.source = t == 0 ? IhSource::VerticalBlank : IhSource::Hotplug;
        e.crtc = static_cast<uint8_t>(i % 6);
        e.pad = static_cast<uint8_t>(i % 6);
        CHECK(display.handle_interrupt(e));
      }
    });
  }
  for (int i = 0; i < 20; ++i) {
    CHECK(display.stop());
    display.resume();
  }
  for (std::thread& t : threads) t.join();
  const DisplayInterruptCounts counts = display.counts();
  uint64_t vblanks = 0, hotplugs = 0;
  for (uint32_t i = 0; i < 6; ++i) vblanks += counts.vblank[i], hotplugs += counts.hotplug[i];
  CHECK_EQ(vblanks, kRounds);
  CHECK_EQ(hotplugs, kRounds);
  CHECK(!display.stopped());
}

// ---------------------------------------------------------------------------------------------------------------------------------------
// 12.1

void test_line_buffer_plan() {
  const ChipInfo& tahiti = chip_info(Chip::Tahiti);
  DisplayMode on;
  on.active = true;
  on.hactive = 1920;
  on.htotal = 2200;
  on.pixel_clock_khz = 148500;
  DisplayMode off;
  LineBufferPlan p = line_buffer_plan(tahiti, on, true);
  CHECK(p.config == 0 && p.size_pixels == 8192 && p.dmif_buffers == 1);
  p = line_buffer_plan(tahiti, on, false);
  CHECK(p.config == 2 && p.size_pixels == 16384 && p.dmif_buffers == 2);
  p = line_buffer_plan(tahiti, off, true);
  CHECK(p.config == 0 && p.size_pixels == 0 && p.dmif_buffers == 0);
  const ChipInfo& bonaire = chip_info(Chip::Bonaire);
  const ChipInfo& kaveri = chip_info(Chip::Kaveri);
  const uint32_t widths[] = {640, 1919, 1920, 2559, 2560, 4096};
  const uint32_t configs[] = {1, 1, 2, 2, 0, 0};
  const uint32_t sizes[] = {3840, 3840, 5120, 5120, 8192, 8192};
  for (uint32_t i = 0; i < 6; ++i) {
    on.hactive = widths[i];
    on.htotal = widths[i] + 200;
    p = line_buffer_plan(bonaire, on, true);
    CHECK_EQ(p.config, configs[i]);
    CHECK_EQ(p.size_pixels, sizes[i]);
    CHECK_EQ(p.dmif_buffers, widths[i] >= 2560 ? 4 : 2);
    CHECK_EQ(line_buffer_plan(kaveri, on, false).dmif_buffers, 2);
  }
  p = line_buffer_plan(bonaire, off, false);
  CHECK(p.config == 1 && p.size_pixels == 0 && p.dmif_buffers == 0);
}

// The formulas of 12.1 / EvergreenNorthernIslands.md 12.5 as written, in MHz, MB/s and ns with doubles.
struct Model {
  double latency, mark;
  bool always_on;
};
Model model(bool gfx6, const DisplayMode& m, uint32_t heads, uint32_t lb, double disp_mhz, uint32_t channels, double sclk_mhz, double mclk_mhz) {
  const double dram = mclk_mhz * channels * 4 * 0.7, dram_disp = mclk_mhz * channels * 4 * 0.3;
  const double ret = 32 * sclk_mhz * 0.8;
  const double dmif = gfx6 ? fmin(16 * disp_mhz, 32 * sclk_mhz) * 0.8 : 32 * disp_mhz * 0.8;
  const double available = fmin(dram, fmin(ret, dmif));
  const double pclk_mhz = m.pixel_clock_khz / 1000.0;
  const double line_time_us = m.htotal / pclk_mhz;
  const double vsc = m.vertical_scale_milli / 1000.0, hsc = m.horizontal_scale_milli / 1000.0;
  const double average = m.hactive * 4 * vsc / line_time_us;
  double latency = 2000 + (heads + 1) * (512.0 * 8 * 1000 / available) + heads * (128.0 * 4 * 1000 / available) + 40000000.0 / (disp_mhz * 1000);
  const bool four = vsc > 2 || (vsc > 1 && m.vertical_taps >= 3) || m.vertical_taps >= 5 || (vsc >= 2 && m.interlaced);
  const double fill = fmin(available / heads, fmin(12288 * disp_mhz / (2000 + 512), disp_mhz * 1000 * 4 / 1000));
  const double fill_time = (four ? 4 : 2) * m.hactive * 4 / (fill / 1000);
  const double active_ns = line_time_us * 1000 * m.hactive / m.htotal;
  if (fill_time > active_ns) latency += fill_time - active_ns;
  const double partitions = floor(double(lb) / m.hactive);
  const double lines = (vsc > 1 || partitions <= m.vertical_taps + 1) ? 1 : 2;
  const double hiding = lines * line_time_us * 1000 + (line_time_us * 1000 - active_ns);
  Model out;
  out.always_on = average > dram_disp / heads || average > available / heads || latency > hiding;
  out.latency = latency;
  out.mark = latency * pclk_mhz * hsc / 1000 / 16;
  return out;
}

void check_against_model(bool gfx6, const DisplayMode& m, uint32_t heads, uint32_t lb, uint32_t disp, uint32_t channels, BandwidthClocks clocks,
                         int line) {
  BandwidthTerms terms;
  const Watermark w = compute_watermark(gfx6 ? Generation::Gfx6 : Generation::Gfx7, m, heads, lb, disp, channels, clocks, &terms);
  const Model expected = model(gfx6, m, heads, lb, disp / 1000.0, channels, clocks.sclk_khz / 1000.0, clocks.mclk_khz / 1000.0);
  // Integer truncation at each step: within a few ns of the model, and the same decision unless it is on the edge.
  const double latency = expected.latency > 65535 ? 65535 : expected.latency;
  if (fabs(w.latency_ns - latency) > 8 + latency * 0.002) {
    printf("FAILED line %d (from %d): latency %u, model %.1f\n", __LINE__, line, w.latency_ns, latency);
    ++g_failed;
  }
  const double mark = fmod(floor(expected.mark), 32768.0);
  if (expected.mark < 32768 && fabs(w.priority_mark - mark) > 1 + mark * 0.002) {
    printf("FAILED line %d (from %d): mark %u, model %.1f\n", __LINE__, line, w.priority_mark, expected.mark);
    ++g_failed;
  }
  if (w.always_on != expected.always_on && fabs(double(terms.latency_ns) - double(terms.hiding_ns)) > 16) {
    printf("FAILED line %d (from %d): always_on %d, model %d\n", __LINE__, line, w.always_on, expected.always_on);
    ++g_failed;
  }
}

void test_watermark_arithmetic() {
  DisplayMode m;
  m.active = true;
  m.pixel_clock_khz = 148500;
  m.htotal = 2200;
  m.hactive = 1920;
  BandwidthClocks high{925000, 1375000}, low{300000, 150000};
  // Hand values for one case: Tahiti-like, 12 channels, 600 MHz display clock, one head, 1080p60 on a whole line buffer.
  BandwidthTerms t;
  const Watermark w = compute_watermark(Generation::Gfx6, m, 1, 16384, 600000, 12, high, &t);
  CHECK_EQ(t.dram, 1375000ull * 12 * 4 * 7 / 10);
  CHECK_EQ(t.dram_for_display, 1375000ull * 12 * 4 * 3 / 10);
  CHECK_EQ(t.data_return, 925000ull * 32 * 8 / 10);
  CHECK_EQ(t.dmif_request, 16ull * 600000 * 8 / 10);   // min(16 * 600, 32 * 925) MHz
  CHECK_EQ(t.available, t.dmif_request);
  CHECK_EQ(t.line_time_ns, 2200ull * 1000000 / 148500);
  CHECK_EQ(t.active_time_ns, t.line_time_ns * 1920 / 2200);
  CHECK_EQ(t.source_lines, 2);
  CHECK_EQ(t.latency_ns, 2000 + 2 * (4096ull * 1000000 / t.available) + 1 * (512ull * 1000000 / t.available) + 40000000 / 600000);
  CHECK_EQ(w.latency_ns, t.latency_ns);
  CHECK_EQ(w.priority_mark, t.latency_ns * 148500 * 1000 / 1000000000ull / 16);
  CHECK(!w.always_on);
  // DCE 8 takes the DMIF request bandwidth from the display clock alone.
  const Watermark w8 = compute_watermark(Generation::Gfx7, m, 1, 5120, 600000, 4, low, &t);
  CHECK_EQ(t.dmif_request, 32ull * 600000 * 8 / 10);
  CHECK_EQ(t.available, 150000ull * 4 * 4 * 7 / 10);   // the DRAM bandwidth is the least at 150 MHz
  CHECK(w8.latency_ns > 0);
  // A bandwidth-starved case forces high priority; the latency cap holds.
  m.pixel_clock_khz = 594000;
  m.htotal = 4400;
  m.hactive = 3840;
  const Watermark starved = compute_watermark(Generation::Gfx6, m, 6, 8192, 100000, 1, BandwidthClocks{100000, 10000});
  CHECK(starved.always_on);
  CHECK(starved.latency_ns <= 65535);
  CHECK(starved.priority_mark <= kPriorityMarkMask);
  // Scaling: four source lines (vertical scale above 2), one line of hiding.
  m.pixel_clock_khz = 148500;
  m.htotal = 2200;
  m.hactive = 1920;
  m.vertical_scale_milli = 2500;
  m.vertical_taps = 2;
  compute_watermark(Generation::Gfx6, m, 1, 16384, 600000, 12, high, &t);
  CHECK_EQ(t.source_lines, 4);
  CHECK_EQ(t.hiding_ns, t.line_time_ns + (t.line_time_ns - t.active_time_ns));
  // Against the model over a grid.
  const uint32_t clocks[] = {148500, 25175, 297000, 74250, 533250};
  const uint32_t widths[] = {1920, 640, 3840, 1280, 2560};
  for (uint32_t i = 0; i < 5; ++i) {
    for (uint32_t heads = 1; heads <= 6; ++heads) {
      DisplayMode g;
      g.active = true;
      g.pixel_clock_khz = clocks[i];
      g.hactive = widths[i];
      g.htotal = widths[i] + widths[i] / 7 + 40;
      check_against_model(true, g, heads, 8192, 600000, 12, high, __LINE__);
      check_against_model(false, g, heads, 5120, 625000, 4, low, __LINE__);
    }
  }
  // The inputs that make it meaningless give the zero watermark.
  DisplayMode off;
  CHECK_EQ(compute_watermark(Generation::Gfx6, off, 1, 8192, 600000, 12, high).latency_ns, 0);
  CHECK_EQ(compute_watermark(Generation::Gfx6, m, 0, 8192, 600000, 12, high).latency_ns, 0);
  CHECK_EQ(compute_watermark(Generation::Gfx6, m, 1, 8192, 0, 12, high).latency_ns, 0);
  CHECK_EQ(compute_watermark(Generation::Gfx6, m, 1, 8192, 600000, 12, BandwidthClocks{0, 1}).latency_ns, 0);
  // The line time and its cap.
  DisplayMode slow = m;
  slow.pixel_clock_khz = 1000;
  CHECK_EQ(display_line_time_ns(slow), 65535);
  CHECK_EQ(display_line_time_ns(m), 2200ull * 1000000 / 148500);
}

void test_validate() {
  DisplayMode m;
  CHECK(validate_display_mode(m));   // off
  m.active = true;
  CHECK(!validate_display_mode(m));
  m.pixel_clock_khz = 148500;
  m.htotal = 2200;
  m.hactive = 1920;
  CHECK(validate_display_mode(m));
  DisplayMode bad = m;
  bad.hactive = 2201;
  CHECK(!validate_display_mode(bad));
  bad = m;
  bad.htotal = 0x10000;
  bad.hactive = 0x10000;
  CHECK(!validate_display_mode(bad));
  bad = m;
  bad.vertical_scale_milli = 0;
  CHECK(!validate_display_mode(bad));
  bad = m;
  bad.horizontal_scale_milli = 16001;
  CHECK(!validate_display_mode(bad));
  bad = m;
  bad.vertical_taps = 0;
  CHECK(!validate_display_mode(bad));
  bad.vertical_taps = 9;
  CHECK(!validate_display_mode(bad));
}

BandwidthInputs inputs_for(uint32_t chmap_code) {
  BandwidthInputs in;
  in.dispclk_khz = 600000;
  in.mc_shared_chmap = chmap_code << 12;
  in.high = {925000, 1375000};
  in.low = {300000, 150000};
  return in;
}

void test_program_dce6() {
  Board board(Chip::Tahiti);
  FakeAmdSiGpu& g = board.gpu;
  // DMIF completion: set when buffers are asked for.
  for (uint32_t n = 0; n < 6; ++n) {
    const uint64_t dmif = 0x0CA0 + 0x20 * n;
    g.bar.define(dmif).on_read([](uint64_t v) { return (v & 7) != 0 ? v | 0x10 : v; });
    g.bar.poke(0x6B0C + kBlock[n], 0x00000005);         // other bits of DC_LB_MEMORY_SPLIT: kept
    g.bar.poke(0x6CC8 + kBlock[n], 0x00000044);         // other bits of the select register: kept and restored
  }
  DisplayMode modes[3];
  modes[0].active = true;
  modes[0].pixel_clock_khz = 148500;
  modes[0].htotal = 2200;
  modes[0].hactive = 1920;
  modes[2] = modes[0];
  modes[2].hactive = 1280;
  modes[2].htotal = 1650;
  modes[2].pixel_clock_khz = 74250;
  DisplayBandwidthReport report;
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(modes, 3), inputs_for(7), &report) == BandwidthStatus::Ok);
  CHECK_EQ(report.heads, 2);
  CHECK_EQ(report.channels, 12);
  // CRTC 0: partner 1 is off, whole buffer; CRTC 2: partner 3 off, whole; CRTC 1 off.
  CHECK_EQ(g.bar.peek(0x6B0C), 0x00200005);
  CHECK_EQ(g.bar.peek(0x6B0C + kBlock[1]), 0x00000005);
  CHECK_EQ(g.bar.peek(0x6B0C + kBlock[2]), 0x00200005);
  CHECK_EQ(g.bar.peek(0x0CA0) & 7, 2);
  CHECK_EQ(g.bar.peek(0x0CA0 + 0x20) & 7, 0);
  CHECK_EQ(g.bar.peek(0x0CA0 + 0x40) & 7, 2);
  CHECK(!report.crtc[0].dmif_timed_out);
  const CrtcBandwidth& c0 = report.crtc[0];
  CHECK_EQ(c0.line_buffer.size_pixels, 16384);
  CHECK_EQ(c0.lines_ahead, (16384 + 1919) / 1920);
  CHECK_EQ(c0.line_time_ns, 2200ull * 1000000 / 148500);
  const Watermark a = compute_watermark(Generation::Gfx6, modes[0], 2, 16384, 600000, 12, inputs_for(7).high);
  const Watermark b = compute_watermark(Generation::Gfx6, modes[0], 2, 16384, 600000, 12, inputs_for(7).low);
  CHECK_EQ(c0.a.latency_ns, a.latency_ns);
  CHECK_EQ(c0.b.latency_ns, b.latency_ns);
  // Select A, write A with the line time, select B, write B, restore.
  CHECK(g.bar.wrote_in_order({{0x6CC8, 0x00010044}, {0x6CCC, a.latency_ns | (c0.line_time_ns << 16)}, {0x6CC8, 0x00020044},
                              {0x6CCC, b.latency_ns | (c0.line_time_ns << 16)}, {0x6CC8, 0x00000044}}));
  CHECK_EQ(g.bar.peek(0x6CC8), 0x44);
  CHECK_EQ(g.bar.peek(0x6B18), (a.priority_mark & 0x7FFF) | (a.always_on ? 1u << 20 : 0));
  CHECK_EQ(g.bar.peek(0x6B1C), (b.priority_mark & 0x7FFF) | (b.always_on ? 1u << 20 : 0));
  // The CRTC that is off: priority off, watermarks 0.
  CHECK_EQ(g.bar.peek(0x6B18 + kBlock[1]), 1u << 16);
  CHECK_EQ(g.bar.peek(0x6B1C + kBlock[1]), 1u << 16);
  CHECK_EQ(g.bar.writes_to(0x6CCC + kBlock[1]).size(), 2);
  CHECK_EQ(g.bar.peek(0x6CCC + kBlock[1]), 0);
  // Paired: CRTC 0 and 1 both on gives both the half buffer and one DMIF buffer.
  modes[1] = modes[0];
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(modes, 3), inputs_for(7), &report) == BandwidthStatus::Ok);
  CHECK_EQ(g.bar.peek(0x6B0C) >> 20 & 3, 0);
  CHECK_EQ(g.bar.peek(0x6B0C + kBlock[1]) >> 20 & 3, 0);
  CHECK_EQ(g.bar.peek(0x0CA0) & 7, 1);
  CHECK_EQ(report.heads, 3);
  CHECK_EQ(report.crtc[1].line_buffer.size_pixels, 8192);
}

void test_program_dce8() {
  for (Chip chip : {Chip::Bonaire, Chip::Kaveri}) {
    Board board(chip);
    FakeAmdSiGpu& g = board.gpu;
    for (uint32_t n = 0; n < 6; ++n) g.bar.define(0x0CA0 + 0x20 * n).on_read([](uint64_t v) { return (v & 7) != 0 ? v | 0x10 : v; });
    DisplayMode mode;
    mode.active = true;
    mode.pixel_clock_khz = 241500;
    mode.htotal = 2720;
    mode.hactive = 2560;
    DisplayBandwidthReport report;
    CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(&mode, 1), inputs_for(2), &report) == BandwidthStatus::Ok);
    CHECK_EQ(report.channels, 4);
    CHECK_EQ(g.bar.peek(0x6B04), 0x000006B0);                       // config 0, size 0x6B0
    CHECK_EQ(g.bar.peek(0x6B04 + kBlock[1]), 0x001006B0);           // off: config 1
    CHECK_EQ(g.bar.peek(0x0CA0) & 7, board.info.apu ? 2 : 4);
    CHECK_EQ(g.bar.peek(0x0CA0 + 0x20) & 7, 0);
    // DCE 8 selects with bits 9:8 and writes no priority marks.
    const Watermark a = compute_watermark(Generation::Gfx7, mode, 1, 8192, 600000, 4, inputs_for(2).high);
    CHECK(g.bar.wrote_in_order({{0x6CC8, 0x100}, {0x6CCC, a.latency_ns | (report.crtc[0].line_time_ns << 16)}, {0x6CC8, 0x200}}));
    CHECK(g.bar.writes_to(0x6B18).empty());
    CHECK(g.bar.writes_to(0x6B1C).empty());
    // Only the CRTCs the chip has.
    if (board.info.crtcs < 6) CHECK(g.bar.writes_to(0x6B04 + kBlock[board.info.crtcs]).empty());
  }
}

void test_program_refusals() {
  Board board(Chip::Pitcairn);
  FakeAmdSiGpu& g = board.gpu;
  DisplayMode modes[7];
  modes[0].active = true;
  modes[0].pixel_clock_khz = 148500;
  modes[0].htotal = 2200;
  modes[0].hactive = 1920;
  DisplayBandwidthReport report;
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(modes, 7), inputs_for(7), &report) == BandwidthStatus::NoDisplay);
  DisplayMode bad = modes[0];
  bad.hactive = 3000;
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(&bad, 1), inputs_for(7), &report) == BandwidthStatus::BadMode);
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(modes, 1), inputs_for(9), &report) == BandwidthStatus::BadChannels);
  BandwidthInputs zero = inputs_for(7);
  zero.low.mclk_khz = 0;
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(modes, 1), zero, &report) == BandwidthStatus::BadClocks);
  zero = inputs_for(7);
  zero.dispclk_khz = 0;
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(modes, 1), zero, &report) == BandwidthStatus::BadClocks);
  CHECK_EQ(g.bar.write_count(), 0);
  // No active CRTC needs no clocks: every CRTC is set to off.
  DisplayMode off;
  BandwidthInputs none;
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(&off, 1), none, &report) == BandwidthStatus::Ok);
  CHECK_EQ(report.heads, 0);
  CHECK_EQ(g.bar.peek(0x6B18), 1u << 16);
  Board hainan(Chip::Hainan);
  CHECK(program_display_bandwidth(hainan.access, hainan.info, ArrayView<const DisplayMode>(), inputs_for(7), &report) == BandwidthStatus::NoDisplay);
  CHECK_EQ(hainan.gpu.bar.write_count(), 0);
  CHECK(bandwidth_status_name(BandwidthStatus::BadChannels)[0] != '?');
}

void test_dmif_timeout() {
  Board board(Chip::CapeVerde);
  DisplayMode mode;
  mode.active = true;
  mode.pixel_clock_khz = 148500;
  mode.htotal = 2200;
  mode.hactive = 1920;
  DisplayBandwidthReport report;
  const uint64_t start = board.time.now_us();
  CHECK(program_display_bandwidth(board.access, board.info, ArrayView<const DisplayMode>(&mode, 1), inputs_for(3), &report) == BandwidthStatus::Ok);
  CHECK(report.crtc[0].dmif_timed_out);
  CHECK(!report.crtc[1].dmif_timed_out);   // no buffers asked for: no poll
  CHECK(board.time.now_us() - start >= kRegisterTimeoutPolls);
  CHECK(board.gpu.bar.peek(0x6B18) != 0);   // the watermarks are written all the same
}

void test_random() {
  std::mt19937 rng(1234);
  for (int i = 0; i < 4000; ++i) {
    DisplayMode m;
    m.active = true;
    m.hactive = 64 + rng() % 4096;
    m.htotal = m.hactive + rng() % 1200;
    m.pixel_clock_khz = 10000 + rng() % 700000;
    m.interlaced = (rng() & 1) != 0;
    m.vertical_scale_milli = 500 + rng() % 4000;
    m.horizontal_scale_milli = 500 + rng() % 4000;
    m.vertical_taps = 1 + rng() % 8;
    const uint32_t heads = 1 + rng() % 6, lb = (rng() & 1) ? 8192 : 16384;
    const BandwidthClocks clocks{30000 + static_cast<uint32_t>(rng() % 1000000), 30000 + static_cast<uint32_t>(rng() % 1500000)};
    const uint32_t disp = 100000 + rng() % 600000, channels = 1 + rng() % 16;
    const Watermark w = compute_watermark((rng() & 1) ? Generation::Gfx6 : Generation::Gfx7, m, heads, lb, disp, channels, clocks);
    CHECK(w.latency_ns <= 65535);
    CHECK(w.priority_mark <= kPriorityMarkMask);
    CHECK(w.latency_ns >= 2000);
    if (i % 50 == 0) check_against_model(true, m, heads, lb, disp, channels, clocks, __LINE__);
  }
}

}  // namespace

int main() {
  test_versions();
  test_posting();
  test_stop_resume();
  test_timeouts();
  test_vga_and_masks();
  test_interrupts();
  test_threads();
  test_line_buffer_plan();
  test_watermark_arithmetic();
  test_validate();
  test_program_dce6();
  test_program_dce8();
  test_program_refusals();
  test_dmif_timeout();
  test_random();
  if (g_failed) {
    printf("AmdSiDisplayTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiDisplayTest: all passed\n");
  return 0;
}
