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

// The legacy CRTCs (RadeonKmsCore/AmdRadeonLegacyCrtc) against docs/Hardware/AMD/RadeonKmsCore.md 12.3 and the LegacyDisplay companion
// sections 1 to 4: timing packing worked out by hand for VESA 1024x768, the mode-set control words of both CRTCs, on and off, the
// scan-out surface untiled and tiled on R300-class and older chips, the palette, both pixel PLL sequences with their exact PLL register
// writes, the mobile "unchanged" shortcut, the bounded atomic-update waits, and the panel scaler in full-screen and centre modes.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdRadeonCombios.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonLegacyCrtc.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_radeon;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

using PllWrite = FakeAmdRadeonPll::Write;
using W = RegisterModel::Write;

struct Board {
  explicit Board(Family family, uint32_t flags = flag::kPci)
      : mmio("mmio", 0x10000), pll(mmio), access(mmio, AmdRadeonChip(family, flags, 0x5144), time), crtc(access) {}
  FakeDriverTime time;
  RegisterModel mmio;
  FakeAmdRadeonPll pll;
  AmdRadeonRegisterAccess access;
  AmdRadeonLegacyCrtc crtc;
};

bool same(const std::vector<W>& a, const std::vector<W>& b) {
  if (a.size() != b.size()) {
    for (const W& w : a) printf("  w 0x%llx 0x%llx\n", (unsigned long long)w.offset, (unsigned long long)w.value);
    return false;
  }
  for (size_t i = 0; i < a.size(); ++i) if (a[i].offset != b[i].offset || a[i].value != b[i].value) return false;
  return true;
}

LegacyMode vesa_1024x768() {
  LegacyMode m;
  m.hdisplay = 1024, m.hsync_start = 1048, m.hsync_end = 1184, m.htotal = 1344;
  m.vdisplay = 768, m.vsync_start = 771, m.vsync_end = 777, m.vtotal = 806;
  m.hblank_start = 1024, m.hblank_end = 1344, m.vblank_start = 768, m.vblank_end = 806;
  m.hsync_negative = m.vsync_negative = true;
  return m;
}

void timing() {
  LegacyTiming t;
  CHECK(AmdRadeonLegacyCrtc::pack_timing(vesa_1024x768(), &t));
  CHECK(t.h_total_disp == 0x007f00a7 && t.h_sync_strt_wid == 0x00910410);
  CHECK(t.v_total_disp == 0x02ff0325 && t.v_sync_strt_wid == 0x00860302);
  LegacyMode m = vesa_1024x768();
  m.hsync_end = m.hsync_start + 4;   // narrower than 8 pixels: width 1
  m.vsync_end = m.vsync_start;       // zero lines: width 1
  m.hsync_negative = m.vsync_negative = false;
  CHECK(AmdRadeonLegacyCrtc::pack_timing(m, &t) && t.h_sync_strt_wid == 0x00010410 && t.v_sync_strt_wid == 0x00010302);
  const auto refuses = [](void (*change)(LegacyMode&)) {
    LegacyMode bad = vesa_1024x768();
    change(bad);
    LegacyTiming x;
    return !AmdRadeonLegacyCrtc::pack_timing(bad, &x);
  };
  CHECK(refuses([](LegacyMode& b) { b.htotal = 0; }));
  CHECK(refuses([](LegacyMode& b) { b.hdisplay = 4; }));
  CHECK(refuses([](LegacyMode& b) { b.hsync_end = b.hsync_start - 1; }));
  CHECK(refuses([](LegacyMode& b) { b.vsync_end = b.vsync_start - 1; }));
  CHECK(refuses([](LegacyMode& b) { b.vtotal = 0; }));
  CHECK(refuses([](LegacyMode& b) { b.htotal = 8 * 0x401; }));
  CHECK(refuses([](LegacyMode& b) { b.hdisplay = 8 * 0x201; }));
  CHECK(refuses([](LegacyMode& b) { b.hsync_end = b.hsync_start + 8 * 0x40; }));
  CHECK(refuses([](LegacyMode& b) { b.vsync_start = 0x1002; b.vsync_end = 0x1003; }));
  CHECK(refuses([](LegacyMode& b) { b.vsync_end = b.vsync_start + 0x20; }));
  CHECK(refuses([](LegacyMode& b) { b.vtotal = 0x10001; }));
}

void mode_set() {
  Board r300(Family::R300);
  r300.mmio.poke(0x0050, 0xffffffff);
  r300.mmio.poke(0x0054, 0x00000001);
  r300.mmio.poke(0x0d60, 0xffffffff);
  LegacyMode m = vesa_1024x768();
  m.double_scan = m.composite_sync = m.interlace = true;
  CHECK(r300.crtc.mode_set(0, m, LegacyFormat::Xrgb8888));
  CHECK(same(r300.mmio.writes(), {{0x0050, 0x00718000 | 0x01000000 | 0x600 | 0x04000000 | 0x1 | 0x10 | 0x2},
                                   {0x0054, 0x00000001 | 0x40 | 0x200 | 0x100 | 0x400},
                                   {0x0d60, 0xfffffeff},
                                   {0x0200, 0x007f00a7}, {0x0204, 0x00910410}, {0x0208, 0x02ff0325}, {0x020c, 0x00860302},
                                   {0x0230, 0}, {0x0234, 0}, {0x0238, 0}}));
  Board rs480(Family::RS480, flag::kIgp);
  rs480.mmio.poke(0x03f8, 0xffffffff);
  CHECK(rs480.crtc.mode_set(1, vesa_1024x768(), LegacyFormat::Rgb565));
  CHECK(same(rs480.mmio.writes(), {{0x03f8, 0x00718080 | 0x400 | 0x20000000 | 0x10000000 | 0x00800000 | 0x04000000 | 0x02000000},
                                    {0x0d68, 0},
                                    {0x0300, 0x007f00a7}, {0x0304, 0x00910410}, {0x0308, 0x02ff0325}, {0x030c, 0x00860302},
                                    {0x03c4, 0x00910410}, {0x03c8, 0x00860302},
                                    {0x0330, 0}, {0x0334, 0}, {0x0338, 0}}));
  Board rs400(Family::RS400, flag::kIgp);
  CHECK(rs400.crtc.mode_set(0, vesa_1024x768(), LegacyFormat::C8));
  CHECK(rs400.mmio.peek(0x0050) == (0x01000000u | 0x200 | 0x04000000 | 0x02000000));
  // Refused: nothing written.
  Board bad(Family::R300);
  CHECK(!bad.crtc.mode_set(2, vesa_1024x768(), LegacyFormat::C8));
  CHECK(!bad.crtc.mode_set(0, vesa_1024x768(), static_cast<LegacyFormat>(7)));
  LegacyMode broken = vesa_1024x768();
  broken.htotal = 0;
  CHECK(!bad.crtc.mode_set(0, broken, LegacyFormat::C8) && bad.mmio.writes().empty());
}

void on_off() {
  Board single(Family::RV100, flag::kSingleCrtc);
  single.mmio.poke(0x0050, 0x04000000);
  single.mmio.poke(0x0054, 0x700);
  single.crtc.crtc_on(0);
  CHECK(single.mmio.peek(0x0050) == 0x02000000 && single.mmio.peek(0x0054) == 0x8000);
  single.crtc.crtc_off(0);
  CHECK(single.mmio.peek(0x0050) == 0x04000000 && single.mmio.peek(0x0054) == (0x8000u | 0x700));
  Board dual(Family::RV200);
  dual.mmio.poke(0x0054, 0x700);
  dual.crtc.crtc_on(0);
  CHECK(dual.mmio.peek(0x0054) == 0);   // no CRTC_CRT_ON on a two-CRTC chip
  dual.mmio.poke(0x03f8, 0x34800000 | 0x100);
  dual.crtc.crtc_on(1);
  CHECK(dual.mmio.peek(0x03f8) == (0x02000000u | 0x100));
  dual.crtc.crtc_off(1);
  CHECK(dual.mmio.peek(0x03f8) == (0x34800000u | 0x100));
  dual.mmio.clear_log();
  dual.crtc.crtc_on(2);
  dual.crtc.crtc_off(2);
  CHECK(dual.mmio.accesses().empty());
}

void surface() {
  LegacySurface s;
  s.vram_start = 0xe0000000;
  s.address = 0xe0100000;
  s.pitch_pixels = 1024;
  s.format = LegacyFormat::Xrgb8888;
  s.x = 8, s.y = 2;
  Board rv(Family::RV250);
  rv.mmio.poke(0x0050, 0x00060f00 | 0x01000000);
  CHECK(rv.crtc.set_surface(0, s) == LegacySurfaceStatus::Ok);
  CHECK(same(rv.mmio.writes(), {{0x0050, 0x01000600}, {0x023c, 0xe0000000}, {0x0228, 0x10000000},
                                 {0x0224, 0x100000 + (2 * 1024 + 8) * 4}, {0x022c, 0x00800080}}));
  CHECK(AmdRadeonLegacyCrtc::pitch_register(1000, 16) == ((1000 * 2 + 15) / 16 | (1000 * 2 + 15) / 16 << 16));
  CHECK(AmdRadeonLegacyCrtc::pitch_register(0x10000, 32) == 0 && AmdRadeonLegacyCrtc::pitch_register(100, 0) == 0);
  // R300 class, macro-tiled: tile register, base aligned to 2 KiB; CRTC 2 registers.
  Board r300(Family::R350);
  s.macro_tiled = true;
  s.x = 100, s.y = 50;
  s.address = 0xe0100a00;
  CHECK(r300.crtc.set_surface(1, s) == LegacySurfaceStatus::Ok);
  CHECK(same(r300.mmio.writes(), {{0x03f8, 0x600}, {0x033c, 0xe0000000}, {0x0358, 100u | 50u << 16},
                                   {0x0328, 0x10000000 | 0x200 | 0x0c00 | 0x8000}, {0x0324, 0x100800}, {0x032c, 0x00800080}}));
  // Older chips, macro-tiled 16 bpp: s = 1; tile = (((y >> 3) * pitch + x) >> 7) << 11; + ((x << 1) % 256) + ((y % 8) << 8).
  Board old(Family::RV200);
  s.format = LegacyFormat::Rgb565;
  s.address = 0xe0000000;
  s.x = 300, s.y = 21;
  const uint32_t tile = (((21u >> 3) * 1024 + 300) >> 7) << 11;
  const uint32_t base = (tile + ((300u << 1) % 256) + ((21u % 8) << 8)) & ~7u;
  CHECK(old.crtc.set_surface(0, s) == LegacySurfaceStatus::Ok);
  CHECK(old.mmio.peek(0x0224) == base && old.mmio.peek(0x0228) == (0x10000000u | 0x8000 | 21 % 16));
  CHECK(old.mmio.peek(0x022c) == 0x00800080 && old.mmio.read_count(0x0350) == 0 && old.mmio.writes_to(0x0350).empty());
  // Refusals write nothing.
  Board none(Family::RV200);
  LegacySurface r = s;
  r.address = 0xe0000000 + (128u << 20);
  CHECK(none.crtc.set_surface(0, r) == LegacySurfaceStatus::OutsideScanoutWindow);
  r.address = 0xdfff0000;
  CHECK(none.crtc.set_surface(0, r) == LegacySurfaceStatus::OutsideScanoutWindow);
  r = s;
  r.macro_tiled = false;
  r.address = 0xe0000000 + (128u << 20) - 0x1000;
  r.y = 100;   // the first visible pixel lies past the window
  CHECK(none.crtc.set_surface(0, r) == LegacySurfaceStatus::OutsideScanoutWindow);
  r = s;
  r.micro_tiled = true;
  CHECK(none.crtc.set_surface(0, r) == LegacySurfaceStatus::MicroTiled);
  r = s;
  r.pitch_pixels = 0;
  CHECK(none.crtc.set_surface(0, r) == LegacySurfaceStatus::BadPitch);
  r.pitch_pixels = 0x10000;
  CHECK(none.crtc.set_surface(0, r) == LegacySurfaceStatus::BadPitch);
  CHECK(none.crtc.set_surface(2, s) == LegacySurfaceStatus::BadCrtc);
  r = s;
  r.format = static_cast<LegacyFormat>(9);
  CHECK(none.crtc.set_surface(0, r) == LegacySurfaceStatus::BadFormat);
  CHECK(none.mmio.writes().empty());
}

void lut() {
  std::vector<uint16_t> red(256), green(256), blue(256);
  for (uint32_t i = 0; i < 256; ++i) red[i] = static_cast<uint16_t>(i << 8), green[i] = 0xffff, blue[i] = static_cast<uint16_t>(i * 64);
  Board b(Family::RV200);
  b.mmio.poke(0x007c, 0x1);
  CHECK(b.crtc.load_lut(1, ArrayView<const uint16_t>(red.data(), 256), ArrayView<const uint16_t>(green.data(), 256),
                        ArrayView<const uint16_t>(blue.data(), 256)));
  CHECK(b.mmio.peek(0x007c) == 0x21);
  const std::vector<uint64_t> data = b.mmio.writes_to(0x00b8);
  CHECK(data.size() == 256 && b.mmio.writes_to(0x00b0) == std::vector<uint64_t>({0}));
  CHECK(data[0] == (0x3ffu << 10) && data[255] == ((0xff00u >> 6) << 20 | 0x3ffu << 10 | (255u * 64 >> 6)));
  b.crtc.load_lut(0, ArrayView<const uint16_t>(red.data(), 256), ArrayView<const uint16_t>(green.data(), 256),
                  ArrayView<const uint16_t>(blue.data(), 256)) ? void() : void(++g_failed);
  CHECK(b.mmio.peek(0x007c) == 0x1);
  b.mmio.clear_log();
  CHECK(!b.crtc.load_lut(0, ArrayView<const uint16_t>(red.data(), 255), ArrayView<const uint16_t>(green.data(), 256),
                         ArrayView<const uint16_t>(blue.data(), 256)));
  CHECK(!b.crtc.load_lut(2, ArrayView<const uint16_t>(red.data(), 256), ArrayView<const uint16_t>(green.data(), 256),
                         ArrayView<const uint16_t>(blue.data(), 256)));
  CHECK(b.mmio.accesses().empty());
}

bool selected_set_3(const RegisterModel& mmio) {
  for (const RegisterModel::Access& a : mmio.accesses()) {
    if (a.write && a.offset == 0x0008 && a.bytes == 4 && (a.value & 0x300) == 0x300) return true;
  }
  return false;
}

void pixel_plls() {
  CHECK(AmdRadeonLegacyCrtc::pll_gain(2700, 256, 12) == 7 && AmdRadeonLegacyCrtc::pll_gain(2700, 80, 12) == 4);
  CHECK(AmdRadeonLegacyCrtc::pll_gain(2700, 79, 12) == 1 && AmdRadeonLegacyCrtc::pll_gain(2700, 256, 0) == 1);
  CHECK(AmdRadeonLegacyCrtc::pll_gain(30000, 1, 1) == 7 && AmdRadeonLegacyCrtc::pll_gain(18000, 1, 1) == 4 &&
        AmdRadeonLegacyCrtc::pll_gain(17999, 1, 1) == 1);
  LegacyPllSettings p;
  p.reference_freq = 2700, p.ref_div = 12, p.fb_div = 0x100, p.post_div = 4, p.htotal_cntl = 5;

  // P1PLL on an R300: the reference divider in bits 27:18.
  Board r300(Family::R300);
  r300.pll.regs[0x08] = 0x3;
  r300.pll.regs[0x02] = 0x2;
  r300.pll.done_at_once[0x03] = 0x8000;
  LegacyPllResult result = r300.crtc.program_pll(0, p);
  CHECK(result.status == LegacyPllStatus::Ok && !result.first_wait_timed_out && !result.second_wait_timed_out);
  CHECK(r300.pll.writes == std::vector<PllWrite>({{0x08, 0x0}, {0x02, 0x2 | 0x1 | 0x10000 | 0x20000 | 7 << 11}, {0x03, 12u << 18},
                                                 {0x07, 0x100}, {0x07, 0x20100}, {0x03, 12u << 18 | 0x8000}, {0x09, 5},
                                                 {0x02, 7u << 11}, {0x08, 0x3}}));
  CHECK(selected_set_3(r300.mmio) && r300.time.total_delay_us() == 50'000 && r300.pll.violations == 0);

  // RV250: bits 9:0. Post divider 3 is code 4.
  Board rv(Family::RV250);
  rv.pll.done_at_once[0x03] = 0x8000;
  p.post_div = 3;
  result = rv.crtc.program_pll(0, p);
  CHECK(result.status == LegacyPllStatus::Ok);
  CHECK(rv.pll.writes[2] == PllWrite({0x03, 12}) && rv.pll.writes[4] == PllWrite({0x07, 0x40100}));

  // Mobile with the same dividers already in set 3: only the select, no PLL write.
  Board mobile(Family::RV250, flag::kMobility);
  mobile.pll.regs[0x03] = 12 | 0x12340000;
  mobile.pll.regs[0x07] = 0x40100 | 0x80000000;
  result = mobile.crtc.program_pll(0, p);
  CHECK(result.status == LegacyPllStatus::Unchanged && mobile.pll.writes.empty() && selected_set_3(mobile.mmio));
  mobile.pll.regs[0x07] = 0x40101;
  mobile.pll.done_at_once[0x03] = 0x8000;
  CHECK(mobile.crtc.program_pll(0, p).status == LegacyPllStatus::Ok && !mobile.pll.writes.empty());

  // The atomic-update bit never clears: the first wait is bounded at 10 ms, the second at 10000 reads; the sequence goes on.
  Board stuck(Family::RV250);
  stuck.pll.regs[0x03] = 0x8000;
  result = stuck.crtc.program_pll(0, p);
  CHECK(result.status == LegacyPllStatus::Ok && result.first_wait_timed_out && result.second_wait_timed_out);
  CHECK(stuck.time.total_delay_us() >= 50'000 + 10'000 && stuck.time.total_delay_us() <= 50'000 + 10'000 + 10);
  CHECK(stuck.pll.writes.back() == PllWrite({0x08, 0x3}));

  // P2PLL (LegacyDisplay 4).
  Board p2(Family::RV280);
  p2.pll.regs[0x2d] = 0x3;
  p2.pll.done_at_once[0x2b] = 0x8000;
  p.post_div = 16;
  result = p2.crtc.program_pll(1, p);
  CHECK(result.status == LegacyPllStatus::Ok && !result.first_wait_timed_out && !result.second_wait_timed_out);
  CHECK(p2.pll.writes == std::vector<PllWrite>({{0x2d, 0x0}, {0x2a, 0x1 | 0x10000 | 7 << 11}, {0x2b, 12}, {0x2c, 0x100}, {0x2c, 0x50100},
                                               {0x2b, 12 | 0x8000}, {0x2e, 5}, {0x2a, 7u << 11}, {0x2d, 0x3}}));
  CHECK(!selected_set_3(p2.mmio) && p2.time.total_delay_us() == 50'000);

  // Refusals: nothing touched.
  Board refuse(Family::RV250);
  p.post_div = 5;
  CHECK(refuse.crtc.program_pll(0, p).status == LegacyPllStatus::BadPostDivider);
  p.post_div = 2;
  CHECK(refuse.crtc.program_pll(2, p).status == LegacyPllStatus::BadCrtc);
  CHECK(refuse.mmio.accesses().empty());
}

void rmx() {
  // Full screen: 800x600 on a 1024x768 panel; the kept bits and AUTO_RATIO_INC come from the registers.
  LegacyMode m;
  m.hdisplay = 800, m.hsync_start = 840, m.hsync_end = 968, m.htotal = 1056;
  m.vdisplay = 600, m.vsync_start = 601, m.vsync_end = 605, m.vtotal = 628;
  m.hblank_start = 800, m.hblank_end = 1056, m.vblank_start = 600, m.vblank_end = 628;
  Board b(Family::RS200);
  b.mmio.poke(0x028c, 0xffffffff);
  b.mmio.poke(0x0290, 0xffffffff);
  b.mmio.poke(0x027c, 0xffffffff);
  LegacyTiming t;
  CHECK(AmdRadeonLegacyCrtc::pack_timing(m, &t));
  CHECK(b.crtc.rmx_mode_set(m, RmxMode::Full, 1024, 768));
  CHECK(same(b.mmio.writes(), {{0x028c, 0xf67f0c85}, {0x0290, 0xf72ffc86}, {0x027c, 0x10}, {0x0278, 0}, {0x02c4, t.h_sync_strt_wid},
                                {0x02c8, t.v_sync_strt_wid}, {0x0250, t.h_total_disp}, {0x0254, t.v_total_disp}}));
  // Aspect writes the same; without AUTO_RATIO_INC the ratios lose the +1 of the increment.
  Board a(Family::R300);
  CHECK(a.crtc.rmx_mode_set(m, RmxMode::Aspect, 1024, 768));
  CHECK(a.mmio.peek(0x028c) == ((800u * 4096 / 1024 + 1) | 0x04000000 | 0x02000000 | 127u << 16));
  CHECK(a.mmio.peek(0x0290) == ((600u * 4096 / 768 + 1) | 0x02000000 | 0x04000000 | 767u << 12) && a.mmio.peek(0x027c) == 0);
  // Centre.
  Board c(Family::R300);
  c.mmio.poke(0x028c, 0xffffffff);
  c.mmio.poke(0x0290, 0xffffffff);
  CHECK(c.crtc.rmx_mode_set(m, RmxMode::Center, 1024, 768));
  CHECK(same(c.mmio.writes(), {{0x028c, 0xf0630000}, {0x0290, 0xf1257000}, {0x027c, 0xc}, {0x0278, 0x800300}, {0x02c4, 0x100005},
                                {0x02c8, 0x40001}, {0x0250, 0x630020}, {0x0254, 0x257001c}}));
  // No scaling, a mode larger than the panel (clamped to it, not scaled), an unknown panel.
  Board n(Family::R300);
  CHECK(n.crtc.rmx_mode_set(m, RmxMode::None, 1024, 768));
  CHECK(n.mmio.peek(0x028c) == 99u << 16 && n.mmio.peek(0x0290) == 599u << 12);
  CHECK(n.crtc.rmx_mode_set(vesa_1024x768(), RmxMode::Full, 800, 600));
  CHECK(n.mmio.peek(0x028c) == 99u << 16 && n.mmio.peek(0x0290) == 599u << 12);
  CHECK(n.crtc.rmx_mode_set(m, RmxMode::Full, 0, 0));
  CHECK(n.mmio.peek(0x028c) == 99u << 16 && n.mmio.peek(0x0290) == 599u << 12);
  // Refusals.
  Board r(Family::R300);
  LegacyMode bad = m;
  bad.htotal = 0;
  CHECK(!r.crtc.rmx_mode_set(bad, RmxMode::Full, 1024, 768));
  CHECK(!r.crtc.rmx_mode_set(m, RmxMode::Full, 4, 768));
  bad = m;
  bad.hblank_end = 700;
  CHECK(!r.crtc.rmx_mode_set(bad, RmxMode::Center, 1024, 768));
  CHECK(r.mmio.accesses().empty());
}

}  // namespace

int main() {
  timing();
  mode_set();
  on_off();
  surface();
  lut();
  pixel_plls();
  rmx();
  if (g_failed != 0) {
    printf("AmdRadeonLegacyCrtcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdRadeonLegacyCrtcTest: all passed\n");
  return 0;
}
