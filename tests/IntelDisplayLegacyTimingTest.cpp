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

// Pipe timings, mode limits, M/N and FDI lanes (DisplayLegacy.md sections 5.1, 7.5, 12.7, 12.10): every mode check with the value
// on each side of its limit, the register encoding of progressive and interlaced modes (both TRANS_VSYNCSHIFT rules) and its
// readback, the double-wide rule, M/N reduction, and the Ivy Bridge and Lynx Point FDI lane rules.
#include <stdint.h>
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"

using namespace hardware;
using namespace hardware::intel_display_legacy;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);              \
    }                                                                  \
  } while (0)

static DisplayMode mode(uint32_t clock, uint16_t hd, uint16_t hss, uint16_t hse, uint16_t ht, uint16_t vd, uint16_t vss, uint16_t vse, uint16_t vt,
                        bool interlace = false) {
  DisplayMode m;
  m.clock_khz = clock;
  m.hdisplay = hd, m.hsync_start = hss, m.hsync_end = hse, m.htotal = ht;
  m.vdisplay = vd, m.vsync_start = vss, m.vsync_end = vse, m.vtotal = vt;
  m.interlace = interlace;
  return m;
}

static void test_limits() {
  CHECK(mode_limits(Platform::I865G, false).hdisplay == 2048 && mode_limits(Platform::I830, false).htotal == 4096);
  CHECK(mode_limits(Platform::G33, false).hdisplay == 4096 && mode_limits(Platform::Cherryview, false).vtotal == 8192);
  CHECK(mode_limits(Platform::Haswell, false).hdisplay == 8192 && mode_limits(Platform::Broadwell, true).hdisplay == 4096);
  CHECK(mode_limits(Platform::Haswell, false).vdisplay == 4096);

  const DisplayMode hd = mode(148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125);
  for (Platform p : {Platform::I830, Platform::I945G, Platform::I965G, Platform::G45, Platform::Ironlake, Platform::IvyBridge, Platform::Valleyview,
                     Platform::Haswell, Platform::Cherryview})
    CHECK(validate_mode(p, hd, false) == ModeStatus::Ok);

  DisplayMode m = hd;
  m.hsync_start = 1900;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::Malformed);
  m = hd;
  m.vsync_end = 1130;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::Malformed);
  m = hd;
  m.hblank_end = 2300;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::Malformed);
  CHECK(validate_mode(Platform::G45, DisplayMode{}, false) == ModeStatus::Malformed);
  m = hd;
  m.clock_khz = 0;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::ClockZero);

  // Size limits at the edge.
  const DisplayMode gen2_edge = mode(300000, 2048, 2100, 2200, 4096, 1536, 1540, 1545, 1600);
  CHECK(validate_mode(Platform::I85x, gen2_edge, false) == ModeStatus::Ok);
  m = gen2_edge;
  m.hdisplay = 2049;
  CHECK(validate_mode(Platform::I85x, m, false) == ModeStatus::HorizontalTooBig);
  m = gen2_edge;
  m.htotal = 4097;
  CHECK(validate_mode(Platform::I85x, m, false) == ModeStatus::HorizontalTooBig);
  m = gen2_edge;
  m.vdisplay = 2049, m.vsync_start = 2050, m.vsync_end = 2051, m.vtotal = 2100;
  CHECK(validate_mode(Platform::I85x, m, false) == ModeStatus::VerticalTooBig);
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::Ok);
  m.vtotal = 8193;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::VerticalTooBig);
  const DisplayMode wide = mode(600000, 5120, 5168, 5200, 5280, 1440, 1443, 1448, 1481);
  CHECK(validate_mode(Platform::Haswell, wide, false) == ModeStatus::Ok);
  CHECK(validate_mode(Platform::Haswell, wide, true) == ModeStatus::HorizontalTooBig);
  CHECK(validate_mode(Platform::IvyBridge, wide, false) == ModeStatus::HorizontalTooBig);

  // Line time: 2200 / 34375 kHz = 64 us exactly is allowed, one kHz less is not.
  m = hd;
  m.clock_khz = 34375;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::Ok);
  m.clock_khz = 34374;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::LineTimeTooLong);

  // Horizontal blank 32.
  m = mode(100000, 1920, 1928, 1940, 1952, 1080, 1084, 1089, 1125);
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::Ok);
  m.htotal = 1951, m.hsync_end = 1940;
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::HBlankTooSmall);
  // Vertical blank: 5 lines from Ironlake on, 3 before.
  m = mode(148500, 1920, 2008, 2052, 2200, 1080, 1081, 1082, 1084);
  CHECK(validate_mode(Platform::I965G, m, false) == ModeStatus::Ok);
  CHECK(validate_mode(Platform::Ironlake, m, false) == ModeStatus::VBlankTooSmall);
  CHECK(validate_mode(Platform::Valleyview, m, false) == ModeStatus::VBlankTooSmall);
  m.vtotal = 1082, m.vsync_start = 1080, m.vsync_end = 1081;
  CHECK(validate_mode(Platform::I965G, m, false) == ModeStatus::VBlankTooSmall);
  m = mode(148500, 1920, 2008, 2052, 2200, 1080, 1081, 1082, 1085);
  CHECK(validate_mode(Platform::SandyBridge, m, false) == ModeStatus::Ok);
  // hdisplay 64 from Ironlake on.
  m = mode(25000, 63, 70, 80, 200, 480, 490, 492, 525);
  CHECK(validate_mode(Platform::Ironlake, m, false) == ModeStatus::HDisplayTooSmall);
  CHECK(validate_mode(Platform::I965G, m, false) == ModeStatus::Ok);
  // No front porch on G4x and from Ironlake on.
  m = mode(148500, 1920, 1920, 2052, 2200, 1080, 1084, 1089, 1125);
  CHECK(validate_mode(Platform::G45, m, false) == ModeStatus::NoFrontPorch);
  CHECK(validate_mode(Platform::Broadwell, m, false) == ModeStatus::NoFrontPorch);
  CHECK(validate_mode(Platform::I965GM, m, false) == ModeStatus::Ok);

  // Pipe clock and double wide.
  PipeClock c = pipe_clock_limit(Platform::I945G, 0, 400000, 300000);
  CHECK(c.max_khz == 720000 && !c.double_wide);
  c = pipe_clock_limit(Platform::I945G, 0, 400000, 360001);
  CHECK(c.double_wide);
  c = pipe_clock_limit(Platform::I945G, 1, 400000, 360001);
  CHECK(c.max_khz == 360000 && !c.double_wide);
  c = pipe_clock_limit(Platform::I915G, 1, 333333, 310000);
  CHECK(c.double_wide && c.max_khz == 599998);
  c = pipe_clock_limit(Platform::I830, 0, 133333, 100000);
  CHECK(c.max_khz == 239998 && !c.double_wide);
  CHECK(pipe_clock_limit(Platform::G45, 0, 320000, 100000).max_khz == 288000);
  CHECK(pipe_clock_limit(Platform::Haswell, 2, 540000, 100000).max_khz == 540000);
  CHECK(pipe_clock_limit(Platform::Cherryview, 2, 320000, 100000).max_khz == 304000);
}

static void test_encoding() {
  const DisplayMode hd = mode(148500, 1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125);
  TimingRegisters r = encode_timings(Platform::G45, hd, false);
  CHECK(r.htotal == 0x0897077F && r.hblank == 0x0897077F && r.hsync == 0x080307D7);
  CHECK(r.vtotal == 0x04640437 && r.vblank == 0x04640437 && r.vsync == 0x0440043B);
  CHECK(r.pipesrc == 0x077F0437 && r.vsyncshift == 0 && r.has_vsyncshift);
  CHECK(!encode_timings(Platform::I945G, hd, false).has_vsyncshift);
  DisplayMode back = decode_timings(r, false);
  CHECK(back.hdisplay == 1920 && back.hsync_start == 2008 && back.hsync_end == 2052 && back.htotal == 2200);
  CHECK(back.vdisplay == 1080 && back.vsync_start == 1084 && back.vsync_end == 1089 && back.vtotal == 1125);
  CHECK(back.hblank_start == 1920 && back.hblank_end == 2200 && back.vblank_start == 1080 && back.vblank_end == 1125);

  // Scaled source.
  r = encode_timings(Platform::IvyBridge, hd, false, 1280, 720);
  CHECK(r.pipesrc == (1279u << 16 | 719u));

  // Interlaced 1080i: vtotal and vblank end one less again; vsync shift by the two rules.
  const DisplayMode i1080 = mode(74250, 1920, 2008, 2052, 2200, 1080, 1084, 1094, 1125, true);
  r = encode_timings(Platform::G45, i1080, false);
  CHECK(r.vtotal == (1079u | 1123u << 16) && r.vblank == (1079u | 1123u << 16) && r.vsync == (1083u | 1093u << 16));
  CHECK(r.vsyncshift == 908);
  CHECK(encode_timings(Platform::G45, i1080, true).vsyncshift == 1099);
  back = decode_timings(r, true);
  CHECK(back.vtotal == 1125 && back.vblank_end == 1125 && back.interlace);
  const DisplayMode early_sync = mode(74250, 64, 100, 120, 2200, 1080, 1084, 1094, 1125, true);
  CHECK(encode_timings(Platform::IvyBridge, early_sync, false).vsyncshift == 1200);

  // A border: blank inside the total.
  DisplayMode bordered = hd;
  bordered.hblank_start = 1928, bordered.hblank_end = 2192, bordered.vblank_start = 1082, bordered.vblank_end = 1123;
  CHECK(validate_mode(Platform::I945G, bordered, false) == ModeStatus::Ok);
  r = encode_timings(Platform::I945G, bordered, false);
  CHECK(r.hblank == (1927u | 2191u << 16) && r.vblank == (1081u | 1122u << 16));
}

static void test_mn_and_fdi() {
  const Optional<LinkMN> mn = compute_link_mn(24, 4, 148500, 270000);
  CHECK(mn.has_value() && mn->tu == 64);
  CHECK(mn->data_m == 3460300 && mn->data_n == 8388608 && mn->link_m == 288358 && mn->link_n == 524288);
  CHECK(data_m_register(*mn) == (63u << 25 | 3460300u));
  // M and N stay within 24 bits and keep their ratio.
  for (uint32_t clock : {25175u, 148500u, 533250u}) {
    for (uint32_t lanes : {1u, 2u, 4u}) {
      const Optional<LinkMN> v = compute_link_mn(30, lanes, clock, 540000);
      CHECK(v.has_value() && v->data_m <= 0xFFFFFF && v->data_n <= 0xFFFFFF && v->link_m <= 0xFFFFFF && v->link_n <= 0xFFFFFF);
      const double want = double((uint64_t{clock} * 30 + 7) / 8) / (540000.0 * lanes);   // ceil(pixel clock * bpp / 8), 12.7
      const double got = double(v->data_m) / double(v->data_n);
      CHECK(got <= want && want - got < 1e-5);
    }
  }
  CHECK(!compute_link_mn(0, 4, 148500, 270000).has_value() && !compute_link_mn(24, 0, 148500, 270000).has_value());
  CHECK(!compute_link_mn(24, 4, 0, 270000).has_value() && !compute_link_mn(24, 4, 148500, 0).has_value());

  CHECK(fdi_link_khz(Platform::Ironlake, 0xFFFFFF19) == 270000 && fdi_link_khz(Platform::Ironlake, 0x10) == 180000);
  CHECK(fdi_link_khz(Platform::SandyBridge, 0) == 270000 && fdi_link_khz(Platform::Haswell, 0x10) == 270000);
  CHECK(*fdi_lanes(148500, 24, 270000) == 2);
  CHECK(*fdi_lanes(85000, 24, 270000) == 1 && *fdi_lanes(85714, 24, 270000) == 1 && *fdi_lanes(85715, 24, 270000) == 2);
  CHECK(*fdi_lanes(250000, 30, 270000) == 4 && !fdi_lanes(300000, 30, 270000).has_value());
  CHECK(!fdi_lanes(533250, 24, 270000).has_value() && !fdi_lanes(148500, 24, 0).has_value() && !fdi_lanes(0, 24, 270000).has_value());

  CHECK(fdi_lanes_fit(Platform::IvyBridge, 0, 4, 24, 4, 2));
  CHECK(fdi_lanes_fit(Platform::IvyBridge, 1, 4, 24, 0, 0));
  CHECK(!fdi_lanes_fit(Platform::IvyBridge, 1, 3, 24, 0, 2));
  CHECK(fdi_lanes_fit(Platform::IvyBridge, 1, 2, 24, 0, 2));
  CHECK(fdi_lanes_fit(Platform::IvyBridge, 2, 2, 24, 2, 0));
  CHECK(!fdi_lanes_fit(Platform::IvyBridge, 2, 3, 24, 0, 0));
  CHECK(!fdi_lanes_fit(Platform::IvyBridge, 2, 2, 24, 4, 0));
  CHECK(fdi_lanes_fit(Platform::Haswell, 0, 2, 24, 0, 0) && !fdi_lanes_fit(Platform::Haswell, 0, 3, 24, 0, 0));
  CHECK(!fdi_lanes_fit(Platform::Broadwell, 0, 2, 30, 0, 0));
  CHECK(fdi_lanes_fit(Platform::SandyBridge, 1, 4, 30, 0, 0));
  CHECK(!fdi_lanes_fit(Platform::SandyBridge, 1, 0, 24, 0, 0) && !fdi_lanes_fit(Platform::SandyBridge, 1, 5, 24, 0, 0));
  CHECK(!ivb_fdi_bifurcation(4, 0) && ivb_fdi_bifurcation(2, 0) && ivb_fdi_bifurcation(0, 2) && !ivb_fdi_bifurcation(0, 0));
}

int main() {
  test_limits();
  test_encoding();
  test_mn_and_fdi();
  if (g_failed) {
    printf("IntelDisplayLegacyTimingTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelDisplayLegacyTimingTest: all passed\n");
  return 0;
}
