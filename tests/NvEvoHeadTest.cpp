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

// The head arithmetic of the NvEvo unit (DisplayEvo.md 12.2.1, 12.2.3, 12.2.4) with values worked out by hand from the document: the CEA
// 1080p and 1080i rasters (interlaced halving, VERT_BLANK2, VERT_BLANK_DMI), the pixel clock words per layout, the viewport with underscan
// (with and without borders) and every scaling mode, frame packing, the dither auto rule and both field layouts, the procamp saturation
// words, and the rejected inputs.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoHead.hpp"

using namespace hardware::nv_evo;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoMode mode_1080p() {
  NvEvoMode m;
  m.clock_khz = 148500;
  m.hdisplay = 1920, m.hsync_start = 2008, m.hsync_end = 2052, m.htotal = 2200;
  m.vdisplay = 1080, m.vsync_start = 1084, m.vsync_end = 1089, m.vtotal = 1125;
  return m;
}

void raster() {
  NvEvoRaster r;
  CHECK(nv_evo_raster(mode_1080p(), r) == NvEvoStatus::Ok);
  CHECK(r.h_active == 2200 && r.h_synce == 43 && r.h_blanke == 191 && r.h_blanks == 2111);
  CHECK(r.v_active == 1125 && r.v_synce == 4 && r.v_blanke == 40 && r.v_blanks == 1120);
  CHECK(r.v_blank2s == 1 && r.v_blank2e == 0 && !r.interlaced);
  CHECK(r.blank_dmi_us == 637);   // (1125 - 1080 - 2) * 2200 * 1000 / 148500
  // 1080i: halved vertically, then VERT_BLANK2 and the doubled active count.
  NvEvoMode i;
  i.clock_khz = 74250;
  i.hdisplay = 1920, i.hsync_start = 2448, i.hsync_end = 2492, i.htotal = 2640;
  i.vdisplay = 1080, i.vsync_start = 1084, i.vsync_end = 1094, i.vtotal = 1125;
  i.interlaced = true;
  CHECK(nv_evo_raster(i, r) == NvEvoStatus::Ok && r.interlaced);
  CHECK(r.v_synce == 4 && r.v_blanke == 19 && r.v_blanks == 559 && r.v_blank2e == 581 && r.v_blank2s == 1121 && r.v_active == 1125);
  CHECK(r.blank_dmi_us == 711);
  // An explicit horizontal blank end.
  NvEvoMode b = mode_1080p();
  b.hblank_end = 2190;
  CHECK(nv_evo_raster(b, r) == NvEvoStatus::Ok && r.h_blanke == 181 && r.h_blanks == 2101);
  // Fewer than two blank lines: DMI 0.
  b = mode_1080p();
  b.vsync_start = 1080, b.vsync_end = 1081, b.vtotal = 1081;
  CHECK(nv_evo_raster(b, r) == NvEvoStatus::Ok && r.blank_dmi_us == 0);
  // Rejected.
  const auto bad = [](void (*edit)(NvEvoMode&)) {
    NvEvoMode m = mode_1080p();
    edit(m);
    NvEvoRaster x;
    return nv_evo_raster(m, x) == NvEvoStatus::BadArgument;
  };
  CHECK(bad([](NvEvoMode& m) { m.clock_khz = 0; }));
  CHECK(bad([](NvEvoMode& m) { m.hdisplay = 0; }));
  CHECK(bad([](NvEvoMode& m) { m.hsync_start = 1900; }));
  CHECK(bad([](NvEvoMode& m) { m.hsync_end = m.hsync_start; }));
  CHECK(bad([](NvEvoMode& m) { m.htotal = 2000; }));
  CHECK(bad([](NvEvoMode& m) { m.vsync_end = 1084; }));
  CHECK(bad([](NvEvoMode& m) { m.vtotal = 1088; }));
  CHECK(bad([](NvEvoMode& m) { m.htotal = 0x10000; }));
  CHECK(bad([](NvEvoMode& m) { m.hblank_end = 2000; }));
}

void pixel_clock() {
  NvEvoPixelClock p;
  CHECK(nv_evo_pixel_clock(NvEvoHeadLayout::L507d, 148500, p) == NvEvoStatus::Ok && p.value == 148500 && !p.hertz);
  CHECK(nv_evo_pixel_clock(NvEvoHeadLayout::L827d, 0x3fffff, p) == NvEvoStatus::Ok);
  CHECK(nv_evo_pixel_clock(NvEvoHeadLayout::L827d, 0x400000, p) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_pixel_clock(NvEvoHeadLayout::L907d, 148500, p) == NvEvoStatus::Ok && p.value == 148500000u && p.hertz);
  CHECK(nv_evo_pixel_clock(NvEvoHeadLayout::Lca7d, 4294968, p) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_pixel_clock(NvEvoHeadLayout::None, 1, p) == NvEvoStatus::BadArgument && nv_evo_pixel_clock(NvEvoHeadLayout::Lc37d, 0, p) == NvEvoStatus::BadArgument);
}

void viewport() {
  NvEvoViewportRequest q;
  q.input_width = 1920, q.input_height = 1080, q.mode_width = 1920, q.mode_height = 1080, q.mode_vtotal = 1125;
  NvEvoViewport v;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.in_width == 1920 && v.in_height == 1080 && v.out_width == 1920 && v.out_height == 1080);
  // Underscan without borders: oW -= oW / 16 + 32, oH from the ratio.
  q.underscan = NvEvoUnderscan::On;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1768 && v.out_height == 994);
  // "Auto" only on an HDMI sink.
  q.underscan = NvEvoUnderscan::Auto;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1920);
  q.hdmi_sink = true;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1768);
  // Borders: horizontal only (vertical from the ratio), and both.
  q.border_x = 40;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1840 && v.out_height == 1035);
  q.border_y = 30;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1840 && v.out_height == 1020);
  q.border_x = 960;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::BadArgument);
  q.border_x = 40, q.border_y = 540;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::BadArgument);
  q.underscan = NvEvoUnderscan::Off, q.border_x = q.border_y = 0;
  // Center, aspect both ways, none.
  q.input_width = 1280, q.input_height = 720, q.scaling = NvEvoScaling::Center;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1280 && v.out_height == 720);
  q.input_width = 1280, q.input_height = 1024, q.scaling = NvEvoScaling::Aspect;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1350 && v.out_height == 1080);
  q.input_width = 1920, q.input_height = 800;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1920 && v.out_height == 800);
  q.input_width = 1280, q.input_height = 720, q.scaling = NvEvoScaling::None;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1280 && v.out_height == 720 && v.in_width == 1280);
  q.panel_without_edid = true;   // always full screen
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.out_width == 1920 && v.out_height == 1080);
  q.panel_without_edid = false;
  // Frame packing doubles the input height by the mode's vtotal.
  q.scaling = NvEvoScaling::Full, q.input_width = 1920, q.input_height = 1080, q.frame_packed = true;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::Ok && v.in_height == 2205 && v.out_height == 1080);
  q.input_width = 0;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::BadArgument);
  q.input_width = 1920, q.mode_height = 0;
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::BadArgument);
  q.mode_height = 32, q.mode_width = 32, q.underscan = NvEvoUnderscan::On;   // the fixed cut leaves nothing
  CHECK(nv_evo_viewport(q, v) == NvEvoStatus::BadArgument);
}

void dither() {
  NvEvoDither d = nv_evo_dither_auto(24, 6);
  CHECK(d.enable && d.bits == dither_bits::k6 && d.mode == dither_mode::kDynamic2x2);
  d = nv_evo_dither_auto(24, 8);
  CHECK(!d.enable && d.bits == dither_bits::k8);
  d = nv_evo_dither_auto(30, 8);
  CHECK(d.enable && d.bits == dither_bits::k8);
  d = nv_evo_dither_auto(30, 10);
  CHECK(!d.enable && d.bits == dither_bits::k8);
  uint32_t w = 0;
  d = NvEvoDither{true, dither_bits::k8, dither_mode::kDynamic2x2, 0, false};
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::L507d, d, w) == NvEvoStatus::Ok && w == 0x13);
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::Lc37d, d, w) == NvEvoStatus::Ok && w == 0x211);
  d.phase = 3;
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::L917d, d, w) == NvEvoStatus::Ok && w == (0x13u | 3u << 7));
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::Lca7d, d, w) == NvEvoStatus::Ok && w == (0x211u | 3u << 12));
  d = NvEvoDither{true, dither_bits::k6, dither_mode::kTemporal, 0, false};
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::L827d, d, w) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::L907d, d, w) == NvEvoStatus::Ok && w == (1u | 4u << 3));
  d = NvEvoDither{true, dither_bits::k10, dither_mode::kStatic2x2, 0, true};
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::L917d, d, w) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::Lc57d, d, w) == NvEvoStatus::Ok && w == (1u | 4u | 2u << 4 | 3u << 8));
  d.bits = dither_bits::k8;
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::L907d, d, w) == NvEvoStatus::BadArgument);   // offset enable before c37d
  d.offset_enable = false, d.phase = 4;
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::Lc37d, d, w) == NvEvoStatus::BadArgument);
  d.phase = 0, d.mode = 5;
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::Lc37d, d, w) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dither_word(NvEvoHeadLayout::None, NvEvoDither{}, w) == NvEvoStatus::BadArgument);
}

void saturation() {
  NvEvoSaturation s;
  CHECK(nv_evo_saturation(100, 90, s) == NvEvoStatus::Ok && s.sat_cos == 0 && s.sat_sine == 0);
  CHECK(nv_evo_saturation(200, 180, s) == NvEvoStatus::Ok && s.sat_cos == 0x7ff && s.sat_sine == 0x732);
  CHECK(nv_evo_saturation(0, 0, s) == NvEvoStatus::Ok && s.sat_cos == 0x801 && s.sat_sine == 0x8ce);
  CHECK(nv_evo_saturation(150, 91, s) == NvEvoStatus::Ok && s.sat_cos == 0x400 && s.sat_sine == 20);
  CHECK(nv_evo_saturation(201, 90, s) == NvEvoStatus::BadArgument && nv_evo_saturation(100, 181, s) == NvEvoStatus::BadArgument);
}

}  // namespace

int main() {
  raster();
  pixel_clock();
  viewport();
  dither();
  saturation();
  if (g_failed) {
    printf("NvEvoHeadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvEvoHeadTest: all passed\n");
  return 0;
}
