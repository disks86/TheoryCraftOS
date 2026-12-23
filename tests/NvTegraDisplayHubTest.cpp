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

// Host test of the Tegra186/194 display (Tegra.md 6.2, 7.2, 7.3, 12.3-12.5, 16): the display hub's power order and its failures undone, the nvdisplay
// CRTC values, window ownership (busy, the group's head and reset, setup words and the 192 scaler coefficients), nvdisplay window programming (scaler
// taps from the capabilities, phases, the corrected CROPPED_POINT order, planar YUV, the Tegra194 sector-layout bit), the update timeout, the output LUT,
// the cursor, the SOR protocol, suspend and resume, against tests/FakeNvTegraDisplay.hpp.
//
// Run: tests/run_host_tests.sh NvTegraDisplayHubTest
#include <stdint.h>
#include <stdio.h>
#include "FakeNvTegraDisplayBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraUapi.hpp"

using namespace hardware;
using namespace hardware::nv_tegra;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

namespace E = uapi_err;
namespace fc = tables::fourcc;
using Soc = NvTegraSoc;

NvTegraDcClock sor_clock() {
  NvTegraDcClock c;
  c.dc_hz = 148500000;
  return c;
}

NvTegraPlane plane_xrgb(uint32_t w = 1920, uint32_t h = 1080) {
  NvTegraPlane p;
  p.fourcc = fc::kXrgb8888;
  p.address[0] = 0x80000000;
  p.pitch[0] = w * 4;
  p.src_w = p.dst_w = w;
  p.src_h = p.dst_h = h;
  return p;
}

void test_hub_power() {
  for (Soc soc : {Soc::Tegra186, Soc::Tegra194}) {
    FakeNvTegraDisplayBoard b(soc);
    CHECK(b.build());
    CHECK(b.dc[0].power_get() == 0 && b.hub.powered());
    std::vector<std::string> up = {"clock_enable display-hub@15200000 disp"};
    if (soc == Soc::Tegra186) up.push_back("clock_enable display-hub@15200000 dsc");
    for (const char* e : {"clock_enable display-hub@15200000 hub", "clock_enable dc@54200000 dc", "clock_enable dc@54240000 dc", "clock_enable dc@15220000 dc",
                          "reset_release display-hub@15200000 misc", "clock_enable dc@54200000 dc", "reset_release dc@54200000 dc"})
      up.push_back(e);
    CHECK(b.log.in_order(up));
    CHECK(soc == Soc::Tegra186 || !b.log.contains("clock_enable display-hub@15200000 dsc"));
    CHECK(b.dc[1].power_get() == 0);   // the hub is counted
    b.log.clear();
    b.dc[0].power_put();
    CHECK(b.hub.powered() && !b.log.contains("reset_assert display-hub@15200000 misc"));
    b.dc[1].power_put();
    CHECK(!b.hub.powered() && b.resources.all_off());
    std::vector<std::string> down = {"reset_assert display-hub@15200000 misc", "clock_disable dc@15220000 dc", "clock_disable dc@54240000 dc",
                                     "clock_disable dc@54200000 dc", "clock_disable display-hub@15200000 hub"};
    if (soc == Soc::Tegra186) down.push_back("clock_disable display-hub@15200000 dsc");
    down.push_back("clock_disable display-hub@15200000 disp");
    CHECK(b.log.in_order(down));
  }
  // A failure in the hub's sequence is undone and the head does not come up.
  for (const char* resource : {"disp", "hub", "misc"}) {
    FakeNvTegraDisplayBoard b(Soc::Tegra186);
    CHECK(b.build());
    b.resources.fail(resource == std::string("misc") ? "reset_release" : "clock_enable", resource, driver::ResourceStatus::Failed);
    CHECK(b.dc[2].power_get() != 0 && !b.dc[2].powered() && !b.hub.powered() && b.resources.all_off());
    CHECK(b.dc[2].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);   // the next try works
    CHECK(b.dc[2].disable() == 0 && b.resources.all_off());
  }
  // Refusals.
  FakeNvTegraDisplayBoard b(Soc::Tegra186);
  NvTegraDisplayHub hub;
  NvTegraDisplayHub::Config c;
  c.device = &b.hub_node;
  c.soc = soc_info(Soc::Tegra210);
  c.time = &b.time;
  CHECK(!hub.initialize(c));
  CHECK(b.build());
  CHECK(!b.hub.add_head(&b.dc[0]));   // pipe taken
  NvTegraDc::Config dc = b.configs[0];
  dc.hub = nullptr;
  NvTegraDc head;
  CHECK(!head.initialize(dc));   // nvdisplay needs its hub
}

void test_crtc() {
  FakeNvTegraDisplayBoard b(Soc::Tegra186);
  b.configs[1].syncpoint = 9u;
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[1].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Rgb) == E::kEinval);   // no RGB on nvdisplay
  CHECK(b.dc[1].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  CHECK(d.reg(1, 0x001) == 0x100 && d.reg(1, 0x028) == (0x80000000u | 9));
  CHECK(d.reg(1, 0x03a) == 0x3c000000 && d.reg(1, 0x03b) == 0x3d8010f6);
  CHECK(d.reg(1, 0x039) == 0x1800006 && d.reg(1, 0x038) == 0x800082 && d.reg(1, 0x040) == 1);
  CHECK(d.writes(1, 0x4e4) == 1 && d.writes(1, 0x42e) == 0 && d.writes(1, 0x405) == 0 && d.writes(1, 0x406) == 0 && d.writes(1, 0x403) == 0);
  CHECK(d.reg(1, 0x407) == 0x5002c && d.reg(1, 0x409) == 0x4380780);
  CHECK(d.reg(1, 0x032) == 0x20 && d.active(1, 0x032) == 0x20 && d.writes(1, 0x036) == 0 && d.reg(1, 0x365) == 0x101 && d.writes(1, 0x431) == 0);
  // vblank events go through MASK as on the legacy controller.
  b.dc[1].set_vblank_events(true);
  CHECK(d.reg(1, 0x038) == 0x800086);
  CHECK(d.raise(1, 0x800000 | 0x4));
  CHECK(b.lines.raise(FakeNvTegraDisplayBoard::kLine + 1) && b.dc[1].counters().head_underflows == 1 && b.dc[1].vblanks() == 1);
  // The SOR protocol and the output LUT.
  CHECK(b.dc[1].set_sor_protocol(0, 1) == 0 && d.reg(1, 0x403) == 0x100);
  CHECK(b.dc[1].set_sor_protocol(4, 1) == E::kEinval && b.dc[1].set_sor_protocol(0, 16) == E::kEinval);
  CHECK(b.dc[1].set_output_lut(0x8'0000'1000ull) == 0);
  CHECK(d.reg(1, 0x432) == 0x1000 && d.reg(1, 0x433) == 8 && d.reg(1, 0x431) == 0x24 && (d.reg(1, 0x430) & 0x100000) != 0);
  CHECK(b.dc[1].set_output_lut(1ull << 40) == E::kEinval && b.dc[1].set_output_lut(0) == E::kEinval);
  CHECK(b.dc[1].disable() == 0 && b.resources.all_off() && d.clean());
}

void test_assignment() {
  FakeNvTegraDisplayBoard b(Soc::Tegra186);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[1].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  CHECK(!b.dc[0].powered());
  // Window 0 is in group 0, which DC0 powers (7.3 step 2): assigning it to head 1 powers head 0 and releases wgrp0.
  CHECK(b.dc[1].set_window(0, plane_xrgb()) == 0);
  CHECK(b.dc[0].powered() && !d.group_in_reset[0] && b.hub.group_users(0) == 1 && b.hub.owner(0) == 1 && d.owner(0) == 1);
  CHECK(d.win(0, 0x563) == 0x4000 && d.win(0, 0x562) == 1 && (d.win(0, 0x543) & 4) == 0 && d.win(0, 0x544) == 0x1fffffff);
  CHECK(d.win_written(0, 0x560) && d.win(0, 0x560) == 0 && d.win(0, 0x561) == 0x331 && d.win(0, 0x568) == 1);
  CHECK(d.coefficient_writes == 192);
  bool coefficients = true;
  for (uint32_t i = 0; i < 192; ++i) coefficients &= d.coefficients[i] == (tables::kScalerCoefficients[i] & 0x3ff);
  CHECK(coefficients);
  CHECK(d.writes(1, 0x068) == 1 && d.reg(1, 0x451) == 0x101);   // the hub update
  // Window 3 (group 3, DC2) with its thread number.
  NvTegraPlane p = plane_xrgb(640, 480);
  CHECK(b.dc[1].set_window(3, p) == 0);
  CHECK(b.dc[2].powered() && d.win(3, 0x568) == 7 && d.owner(3) == 1);
  // Head 0 cannot take a window head 1 owns.
  CHECK(b.dc[0].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  CHECK(b.dc[0].set_window(3, p) == E::kEbusy && d.owner(3) == 1 && !b.dc[0].window_enabled(3));
  // Released: owner 0xf, the group back in reset, its head's power returned.
  CHECK(b.dc[1].disable_window(3) == 0);
  CHECK(d.owner(3) == 0xf && b.hub.owner(3) == kWindowUnowned && d.group_in_reset[3] && !b.dc[2].powered());
  CHECK((d.win_active(3, 0x700) & 0x40000000) == 0);
  CHECK(b.dc[0].set_window(3, p) == 0 && d.owner(3) == 0);   // now it is free
  CHECK(b.dc[0].disable() == 0 && b.dc[1].disable() == 0);
  CHECK(d.owner(0) == 0xf && d.owner(3) == 0xf && b.resources.all_off() && !b.hub.powered());
  CHECK(d.clean());
}

void test_window_programming() {
  FakeNvTegraDisplayBoard b(Soc::Tegra194);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  CHECK(b.dc[0].set_window(0, plane_xrgb()) == 0);
  CHECK(d.win_written(0, 0x50e) && d.win(0, 0x50e) == 0 && d.win(0, 0x717) == 0x265 && d.win(0, 0x716) == 0xffffff);
  CHECK(!d.win_written(0, 0x70e) && d.win(0, 0x711) == 3);
  CHECK(d.win_written(0, 0x82f) && d.win(0, 0x82f) == 0 && d.win(0, 0x703) == 37 && d.win_written(0, 0x724) && d.win(0, 0x724) == 0);
  CHECK(d.win(0, 0x704) == 0 && d.win(0, 0x705) == (1080u << 16 | 1920) && d.win(0, 0x700) == 0x40000040 && d.win(0, 0x706) == (1080u << 16 | 1920));
  CHECK(d.win(0, 0x80d) == 0 && d.win(0, 0x800) == 0x80000000 && d.win(0, 0x709) == 120 && d.win(0, 0x70a) == 0 && d.win(0, 0x80f) == 0);
  CHECK(d.win(0, 0x70d) == 0xa800 && d.win(0, 0x806) == 0 && d.win(0, 0x80b) == 0 && d.win_written(0, 0x730));
  CHECK((d.win_active(0, 0x700) & 0x40000000) != 0);
  // Scaling: 5 taps, the phases; a source offset in the downstream order (x in 15:0).
  NvTegraPlane p = plane_xrgb();
  p.dst_w = 960;
  p.dst_h = 540;
  p.src_x = 16u << 16;
  p.src_y = 8u << 16;
  p.src_w = 1900;
  p.src_h = 1070;
  CHECK(b.dc[0].set_window(1, p) == 0);
  CHECK(d.win(1, 0x70e) == 0x24 && d.win(1, 0x711) == 0);
  CHECK(d.win(1, 0x70b) == scaler_phase_increment(1900, 960) && d.win(1, 0x707) == scaler_start_phase(scaler_phase_increment(1900, 960)));
  CHECK(d.win(1, 0x70c) == scaler_phase_increment(1070, 540) && d.win(1, 0x706) == (1070u << 16 | 1900) && d.win(1, 0x806) == 0x80010);
  // 2 taps when the 5-tap line buffer is too short; refused above both limits (16).
  d.capc = 500;
  d.cape = 1000;
  CHECK(b.dc[0].set_window(2, p) == 0 && d.win(2, 0x70e) == 0x9);
  d.cape = 900;
  const uint32_t owner = d.owner(4);
  CHECK(b.dc[0].set_window(4, p) == E::kEinval && !b.dc[0].window_enabled(4));
  CHECK(d.owner(4) == owner && owner == 0xf && d.group_in_reset[4]);   // the assignment was given back
  d.capc = 4096;
  d.cape = 8192;
  // Block linear with the Tegra194 sector layout: address bit 39.
  NvTegraPlane s = plane_xrgb(1280, 720);
  s.address[0] = 0x12'3456'7000ull;
  s.modifier = modifier_16bx2_block(2) | kModifierSectorLayoutBit;
  CHECK(b.dc[0].set_window(5, s) == 0);
  CHECK(d.win(5, 0x80d) == 0x92 && d.win(5, 0x800) == 0x34567000 && d.win(5, 0x80b) == 0x22);
  s.address[0] = 1ull << 39;   // a buffer address on bit 39 itself
  CHECK(b.dc[0].set_window(5, s) == E::kEinval);
  // Planar YUV: the U and V addresses and pitches, the YUV input parameters.
  NvTegraPlane y;
  y.fourcc = fc::kYuv420;
  y.address[0] = 0xA0000000;
  y.address[1] = 0xA1000000;
  y.address[2] = 0xA2000000;
  y.pitch[0] = 1920;
  y.pitch[1] = y.pitch[2] = 960;
  y.src_w = y.dst_w = 1920;
  y.src_h = y.dst_h = 1080;
  CHECK(b.dc[0].set_window(3, y) == 0);
  CHECK(d.win(3, 0x70d) == 0xcb00 && d.win(3, 0x709) == 30 && d.win(3, 0x70a) == (15u | 15u << 16));
  CHECK(d.win(3, 0x802) == 0xA1000000 && d.win(3, 0x804) == 0xA2000000 && d.win_written(3, 0x80f) && d.win_written(3, 0x811));
  // Refusals specific to nvdisplay.
  NvTegraPlane bad = plane_xrgb();
  bad.fourcc = fc::kNv12;   // not in the shared list
  CHECK(b.dc[0].set_window(4, bad) == E::kEinval);
  bad = plane_xrgb();
  bad.pitch[0] = 1u << 19;   // PLANAR_STORAGE takes 13 bits of pitch >> 6
  CHECK(b.dc[0].set_window(4, bad) == E::kEinval);
  bad = plane_xrgb();
  bad.src_w = 256 * 4;
  bad.pitch[0] = 4096;
  bad.dst_w = 4;   // a 256:1 downscale does not fit the phase increment
  CHECK(b.dc[0].set_window(4, bad) == E::kEinval);
  CHECK(b.dc[0].disable() == 0 && b.resources.all_off() && d.clean());
  // Tegra186 takes no sector layout.
  FakeNvTegraDisplayBoard t(Soc::Tegra186);
  CHECK(t.build());
  CHECK(t.dc[0].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  s.address[0] = 0x8000'0000;
  CHECK(t.dc[0].set_window(0, s) == E::kEinval);
  CHECK(t.dc[0].disable() == 0);
}

void test_update_timeout() {
  FakeNvTegraDisplayBoard b(Soc::Tegra186);
  CHECK(b.build());
  CHECK(b.dc[0].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  b.display.auto_latch = false;
  const uint64_t before = b.time.now_us();
  CHECK(b.dc[0].set_window(0, plane_xrgb()) == E::kEtimedout);
  CHECK(b.time.now_us() - before >= 1000000 && b.time.now_us() - before < 1100000);
  CHECK(b.display.owner(0) == 0xf && b.display.group_in_reset[0] && b.hub.group_users(0) == 0 && !b.dc[0].window_enabled(0));
  b.display.auto_latch = true;
  b.display.frame();
  CHECK(b.dc[0].set_window(0, plane_xrgb()) == 0 && b.display.owner(0) == 0);
  CHECK(b.dc[0].disable() == 0 && b.resources.all_off());
}

void test_cursor() {
  FakeNvTegraDisplayBoard b(Soc::Tegra194);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[2].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  d.poke(2, 0x4f1, 0x2000000 | 0x30300);   // XOR and both blend fields set before
  NvTegraCursor c;
  c.address = 0x40'0000'0400ull;
  c.size = 128;
  c.fourcc = fc::kArgb8888;
  c.x = -2;
  c.y = 20;
  CHECK(b.dc[2].set_cursor(c) == 0);
  CHECK(d.reg(2, 0x43e) == (0x2000000u | ((0x4000000400ull >> 10) & 0x3fffff)) && d.reg(2, 0x4ec) == 0x40);
  CHECK(d.reg(2, 0x4f1) == 0x201ff && d.reg(2, 0x442) == 0 && d.reg(2, 0x446) == (128u << 16 | 128));
  CHECK(d.reg(2, 0x440) == (20u << 16 | 16382) && (d.active(2, 0x402) & 0x10000) != 0);
  CHECK(b.dc[2].disable() == 0 && d.clean());
}

void test_suspend_resume() {
  FakeNvTegraDisplayBoard b(Soc::Tegra186);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].enable(mode_1080p(), sor_clock(), NvTegraDcOutput::Sor) == 0);
  CHECK(b.dc[0].set_window(1, plane_xrgb(800, 600)) == 0);
  CHECK(b.dc[0].set_output_lut(0x9000'0000) == 0);
  b.dc[0].suspend();
  CHECK(d.owner(1) == 0xf && !b.hub.powered() && b.resources.all_off());
  CHECK(b.dc[0].resume() == 0);
  CHECK(b.dc[0].enabled() && b.hub.powered() && d.owner(1) == 0 && (d.win_active(1, 0x700) & 0x40000000) != 0 && b.dc[0].window_enabled(1));
  CHECK(d.reg(0, 0x432) == 0x90000000 && (d.reg(0, 0x430) & 0x100000) != 0);
  CHECK(b.dc[0].disable() == 0 && b.resources.all_off() && d.clean());
}

}  // namespace

int main() {
  test_hub_power();
  test_crtc();
  test_assignment();
  test_window_programming();
  test_update_timeout();
  test_cursor();
  test_suspend_resume();
  if (g_failed) {
    printf("NvTegraDisplayHubTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDisplayHubTest: all passed\n");
  return 0;
}
