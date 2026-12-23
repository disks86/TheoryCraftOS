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

// Host test of the legacy display controller (Tegra.md 5.4, 6.1, 7.2, 9.2, 9.3, 12.1-12.3, 12.5-12.7, 14.2, 16) and of the display arithmetic: the
// generated register and table headers against literal values of the documents; formats, timings, DDA, legacy and new blending, the scaler, cursor and
// clock arithmetic, the HDA format decode, worked out by hand; the DC power sequences (partition, coupled Tegra20 DCs) with every failure undone; CRTC
// enable and disable as exact register values against tests/FakeNvTegraDisplay.hpp; window programming (formats, scaling and filters with their chip
// quirks, YUV with CSC, tiling, reflections, addresses), legacy blending of three windows, the cursor, interrupts and vblank, suspend and resume, the
// RGB output pins; every refused plane.
//
// Run: tests/run_host_tests.sh NvTegraDcTest
#include <stdint.h>
#include <stdio.h>
#include "FakeNvTegraDisplayBoard.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDcMath.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDisplayRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraRgb.hpp"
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

NvTegraDcClock clock_div(uint32_t div) {
  NvTegraDcClock c;
  c.dc_hz = 148500000;
  c.shift_divider = div;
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

void test_generated_headers() {
  using namespace dc_reg;
  CHECK(DC_CMD_STATE_CONTROL == 0x041);
  CHECK(DC_CMD_INT_STATUS == 0x037 && DC_CMD_INT_POLARITY == 0x03b);
  CHECK(DC_WIN_H_FILTER_P(3) == 0x604 && DC_WIN_V_FILTER_P(15) == 0x628);
  CHECK(DC_COM_PIN_OUTPUT_SELECT(6) == 0x31a && DC_COM_PIN_OUTPUT_POLARITY(1) == 0x307);
  CHECK(DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(0) == 1u << 25 && DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(1) == 1u << 26);
  CHECK(DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(2) == 1u << 28 && DC_DISP_DISP_WIN_OPTIONS_::SOR_ENABLE(3) == 1u << 29);
  CHECK(DC_WIN_PLANAR_STORAGE_::PITCH(7680) == 120);
  CHECK(DC_WIN_POSITION_::V_POSITION(0x1fff) == 0x1fff0000 && DC_WIN_POSITION_::V_POSITION_FIELD == 0x1fff0000);
  CHECK(DC_CMD_INT_POLARITY_::HEAD_UF_INT == 0x800000 && DC_CMD_INT_POLARITY_::DSC_TO_UF_INT == 0x20000000);
  CHECK(DC_WIN_WINDOWGROUP_SET_INPUT_SCALER_COEFF_::COEFF_INDEX(191) == 191u << 15);
  CHECK(sor_reg::SOR_PLL0 == 0x017 && sor_reg::SOR_PLL0_::SOR_PLL0_VCOCAP_RST == 3u << 8);
  CHECK(dsi_reg::DSI_BTA_TIMING == 0x03f);
  // Tegra.Tables.md
  CHECK(tables::kScalerCoefficients[0] == 0 && tables::kScalerCoefficients[1] == 0x3c70e400 && tables::kScalerCoefficients[3] == 0x0c51cc9c);
  CHECK(tables::kScalerCoefficients[64] == 0x3f203800 && tables::kScalerCoefficients[191] == 0x0220a025);
  CHECK(tables::kDefaultOutputLut[0] == 0x6000 && tables::kDefaultOutputLut[17] == 0x68b8 && tables::kDefaultOutputLut[1024] == 0x9fff);
  CHECK(tables::kWindowGroupHead[0] == 0 && tables::kWindowGroupHead[2] == 1 && tables::kWindowGroupHead[5] == 2);
  CHECK(fc::kXrgb8888 == 0x34325258 && fc::kNv12 == 0x3231564e);
  const tables::DcFeatures* t30 = dc_features(Soc::Tegra30);
  CHECK(t30 && t30->plane_tiled_memory_bandwidth_x2 && t30->has_win_b_vfilter_mem_client && !t30->has_win_a_without_filters && t30->pitch_align == 8);
  const tables::DcFeatures* t124 = dc_features(Soc::Tegra124);
  CHECK(t124 && t124->supports_cursor && !t124->has_legacy_blending && t124->has_powergate && t124->modifier_count == 7);
  CHECK(dc_features(Soc::Tegra132) == t124);
  CHECK(dc_features(Soc::Tegra234) == nullptr && dc_features(Soc::Tegra264) == nullptr);
  for (uint32_t i = 0; i < 6; ++i) CHECK(t124->modifiers[i + 1] == modifier_16bx2_block(i));
  CHECK(dc_modifiers(*dc_features(Soc::Tegra186)).size() == 7 && dc_modifiers(*dc_features(Soc::Tegra194)).size() == 13);
  CHECK(dc_modifiers(*dc_features(Soc::Tegra194))[7] == (modifier_16bx2_block(0) | kModifierSectorLayoutBit));
  CHECK(dc_primary_formats(*dc_features(Soc::Tegra20)).size() == 10 && dc_overlay_formats(*t124).size() == 33);
}

void test_formats() {
  const tables::DcFeatures& t20 = *dc_features(Soc::Tegra20);
  const tables::DcFeatures& t114 = *dc_features(Soc::Tegra114);
  const tables::DcFeatures& t124 = *dc_features(Soc::Tegra124);
  Optional<NvTegraWindowFormat> f = window_format(fc::kXrgb8888, t124);
  CHECK(f.has_value() && f.value().color_depth == 37 && !f.value().alpha && f.value().bpp == 4);
  f = window_format(fc::kXrgb8888, t20);   // alpha twin on legacy blending chips
  CHECK(f.has_value() && f.value().color_depth == 12 && !f.value().alpha);
  f = window_format(fc::kXbgr8888, t20);
  CHECK(f.has_value() && f.value().color_depth == 13);
  f = window_format(fc::kXrgb1555, t20);
  CHECK(f.has_value() && f.value().color_depth == 5);
  f = window_format(fc::kRgbx5551, t20);
  CHECK(f.has_value() && f.value().color_depth == 7);
  f = window_format(fc::kRgb565, t20);
  CHECK(f.has_value() && f.value().color_depth == 6 && f.value().bpp == 2);
  f = window_format(fc::kXbgr1555, t114);   // no twin: stays, and the window is opaque
  CHECK(f.has_value() && f.value().color_depth == 32 && !f.value().alpha);
  f = window_format(fc::kArgb8888, t124);
  CHECK(f.has_value() && f.value().color_depth == 12 && f.value().alpha);
  f = window_format(fc::kRgbx8888, t124);
  CHECK(f.has_value() && f.value().color_depth == 0x41);
  f = window_format(fc::kBgrx8888, t124);
  CHECK(f.has_value() && f.value().color_depth == 0x42);
  f = window_format(fc::kYuyv, t124);
  CHECK(f.has_value() && f.value().color_depth == 16 && f.value().byte_swap == 1 && f.value().yuv && f.value().bpp == 2);
  f = window_format(fc::kVyuy, t124);
  CHECK(f.has_value() && f.value().byte_swap == 3);
  f = window_format(fc::kYuv420, t124);
  CHECK(f.has_value() && f.value().color_depth == 18 && f.value().planes == 3 && f.value().bpp == 1 && f.value().dda_bpp == 2);
  f = window_format(fc::kNv21, t124);
  CHECK(f.has_value() && f.value().color_depth == 42 && f.value().planes == 2);
  f = window_format(fc::kNv42, t124);
  CHECK(f.has_value() && f.value().color_depth == 48);
  CHECK(!window_format(0x20203852, t124).has_value());   // "R8  ": not a window format
  CHECK(dc_window_takes(t124, fc::kYuv444) && !dc_window_takes(t114, fc::kYuv444) && !dc_window_takes(t20, fc::kNv12));
}

void test_arithmetic() {
  // Timings (7.2 step 7), CEA 1080p.
  Optional<NvTegraTimings> t = mode_timings(mode_1080p());
  CHECK(t.has_value());
  CHECK(t.value().sync_width == 0x5002c && t.value().back_porch == 0x240094 && t.value().front_porch == 0x40058 && t.value().active == 0x4380780);
  NvTegraMode bad = mode_1080p();
  bad.hsync_end = bad.hsync_start;   // no sync pulse
  CHECK(!mode_timings(bad).has_value());
  bad = mode_1080p();
  bad.vtotal = 1000;
  CHECK(!mode_timings(bad).has_value());
  bad = mode_1080p();
  bad.htotal = 0x10000;
  CHECK(!mode_timings(bad).has_value());
  // DDA (12.2 step 5).
  CHECK(dda_increment(1920, 1920, 4, false) == 4096);
  CHECK(dda_increment(100, 50, 4, false) == 8275);
  CHECK(dda_increment(1000, 100, 4, false) == 4 * 4096);   // clamped to 4.0
  CHECK(dda_increment(1000, 100, 2, false) == 8 * 4096);   // 8.0 for bpp 2
  CHECK(dda_increment(1000, 10, 2, true) == 15 * 4096);    // 15.0 vertically
  CHECK(dda_increment(10, 1, 4, true) == 9 * 4096);
  CHECK(dda_increment(50, 100, 4, false) == 49 * 4096 / 99);
  // Legacy blending: A opaque at the bottom, B and C with alpha above (12.3, worked out from the rules).
  NvTegraLegacyBlendInput in[3] = {{0, false}, {1, true}, {2, true}};
  NvTegraLegacyBlend a = legacy_blend(0, in), b = legacy_blend(1, in), c = legacy_blend(2, in);
  CHECK(a.nokey == 0xffff00 && a.one_window == 0xffff00 && a.two_window_x == 8 && a.two_window_y == 8 && a.three_window == 8);
  CHECK(b.one_window == 0xffff04 && b.two_window_x == 8 && b.two_window_y == 0xffff04 && b.three_window == 4);
  CHECK(c.one_window == 0xffff04 && c.two_window_x == 0xffff04 && c.two_window_y == 0xffff04 && c.three_window == 0xffff04);
  // Three opaque windows: the middle one gets DEPENDENT in 3WIN_XY, the bottom one not (the others have no alpha).
  NvTegraLegacyBlendInput opaque[3] = {{1, false}, {0, false}, {2, false}};
  a = legacy_blend(0, opaque);
  b = legacy_blend(1, opaque);
  CHECK(a.two_window_x == 0xffff00 && a.two_window_y == 8 && a.three_window == 8);   // A over B, below C
  CHECK(b.two_window_x == 8 && b.two_window_y == 8 && b.three_window == 0);
  uint32_t ranks[3];
  const uint32_t requested[3] = {5, 5, 0};
  normalize_legacy_zpos(requested, ranks);
  CHECK(ranks[0] == 1 && ranks[1] == 2 && ranks[2] == 0);
  // New blending.
  NvTegraBlend nb = new_blend(0);
  CHECK(nb.match_select == 0x265 && nb.nomatch_select == 0x265 && nb.layer_control == 0xffffff);
  CHECK(new_blend(2).layer_control == 0xfffffd && new_blend(300).layer_control == 0xffff00);
  // The nvdisplay scaler.
  CHECK(scaler_taps(1000, 4096, 8192).value_or(NvTegraScalerTaps::Two) == NvTegraScalerTaps::Five);
  CHECK(scaler_taps(5000, 4096, 8192).value_or(NvTegraScalerTaps::Five) == NvTegraScalerTaps::Two);
  CHECK(!scaler_taps(9000, 4096, 8192).has_value());
  CHECK(scaler_taps(100, 0xffff0000u | 4096, 0).has_value());   // only bits 15:0 count
  CHECK(scaler_taps_value(NvTegraScalerTaps::Five) == 0x24 && scaler_taps_value(NvTegraScalerTaps::Two) == 0x9);
  CHECK(scaler_phase_increment(1920, 960) == 0x2000000 && scaler_start_phase(0x2000000) == 0x1800000);
  CHECK(scaler_phase_increment(3, 2) == ((uint32_t(((3ull << 24) + 1) / 2)) & ~1u));
  CHECK(scaler_phase_increment(5, 0) == 0);
  // Cursor.
  CHECK(cursor_size_code(64, 64).value_or(9) == 1u << 24 && cursor_size_code(256, 256).value_or(9) == 3u << 24);
  CHECK(!cursor_size_code(48, 48).has_value() && !cursor_size_code(64, 32).has_value());
  CHECK(cursor_position(-5, 10, false) == (10u << 16 | 4091) && cursor_position(-1, -1, true) == (16383u << 16 | 16383));
  // Clock.
  CHECK(shift_divider_for(216000000, 54000000).value_or(999) == 6 && shift_divider_for(54000000, 54000000).value_or(999) == 0);
  CHECK(!shift_divider_for(10000000, 54000000).has_value() && !shift_divider_for(1000000000, 1000000).has_value());
  Optional<NvTegraDcClock> rc = rgb_clock(54000000, true, 0);
  CHECK(rc.has_value() && rc.value().dc_hz == 108000000 && rc.value().shift_divider == 2);
  rc = rgb_clock(54000000, false, 216000000);
  CHECK(rc.has_value() && rc.value().dc_hz == 0 && rc.value().shift_divider == 6);
  CHECK(!rgb_clock(54000000, false, 27000000).has_value() && !rgb_clock(0, true, 0).has_value());
  // HDA format words (14.2), the corrected rate formula.
  NvTegraHdaFormat h = decode_hda_format(0x0A11);   // 48 kHz x 2 / 3
  CHECK(h.rate_hz == 32000 && h.bits == 16 && h.channels == 2 && !h.non_pcm && h.bits_known);
  h = decode_hda_format(0x4111);
  CHECK(h.rate_hz == 22050);
  h = decode_hda_format(0x8037);
  CHECK(h.non_pcm && h.rate_hz == 48000 && h.bits == 24 && h.channels == 8);
  h = decode_hda_format(0x0051);
  CHECK(h.bits == 8 && !h.bits_known);
}

void test_power() {
  // Tegra124: the partition sequence, and its reverse.
  {
    FakeNvTegraDisplayBoard b(Soc::Tegra124);
    CHECK(b.build());
    CHECK(b.dc[0].power_get() == 0 && b.dc[0].powered() && b.dc[0].reset_done());
    CHECK(b.log.in_order({"clock_enable dc@54200000 dc", "reset_assert dc@54200000 dc", "power_on dc@54200000 dis", "reset_release dc@54200000 dc"}));
    CHECK(b.dc[0].power_get() == 0);
    b.dc[0].power_put();
    CHECK(b.dc[0].powered());
    b.log.clear();
    b.dc[0].power_put();
    CHECK(!b.dc[0].powered() && b.resources.all_off());
    CHECK(b.log.in_order({"reset_assert dc@54200000 dc", "power_off dc@54200000 dis", "clock_disable dc@54200000 dc"}));
  }
  // Every step's failure undoes the steps before it.
  for (const char* call : {"clock_enable", "reset_assert", "power_on", "reset_release"}) {
    FakeNvTegraDisplayBoard b(Soc::Tegra210);
    CHECK(b.build());
    b.resources.fail(call, "", driver::ResourceStatus::Failed);
    CHECK(b.dc[1].power_get() == E::kEio);
    CHECK(!b.dc[1].powered() && b.resources.all_off() && b.resources.unbalanced == 0);
    CHECK(b.dc[1].power_get() == 0);   // the next try works
    b.dc[1].power_put();
    CHECK(b.resources.all_off());
  }
  {
    FakeNvTegraDisplayBoard b(Soc::Tegra210);
    CHECK(b.build());
    b.resources.fail("power_on", "", driver::ResourceStatus::Timeout);
    CHECK(b.dc[0].power_get() == E::kEtimedout);
  }
  // Tegra114 whose nodes name no domain: the partition is the platform's (NotFound taken as left to the firmware).
  {
    FakeNvTegraDisplayBoard b(Soc::Tegra114, false);
    CHECK(b.build());
    CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Hdmi) == 0);
    CHECK(b.log.contains("power_on dc@54200000 ") && !StringView(b.dc[0].status()).equals(StringView("running")));
    CHECK(b.dc[0].disable() == 0 && b.resources.all_off());
  }
  // Tegra20: no partition; DC1 is powered with DC0 (coupled).
  {
    FakeNvTegraDisplayBoard b(Soc::Tegra20);
    CHECK(b.build());
    CHECK(b.dc[1].power_get() == 0);
    CHECK(b.dc[0].powered() && b.dc[1].powered() && !b.log.contains("power_on dc@54200000 dis"));
    CHECK(b.log.in_order({"clock_enable dc@54200000 dc", "reset_release dc@54200000 dc", "clock_enable dc@54240000 dc", "reset_release dc@54240000 dc"}));
    b.dc[1].power_put();
    CHECK(!b.dc[0].powered() && b.resources.all_off());
    b.resources.fail("reset_release", "dc", driver::ResourceStatus::Failed);   // DC0's: DC1 does not come up either
    CHECK(b.dc[1].power_get() == E::kEio && !b.dc[1].powered() && b.resources.all_off());
  }
  // Without resource control: the firmware's power.
  {
    FakeNvTegraDisplayBoard b(Soc::Tegra124);
    b.configs[0].resources = nullptr;
    b.display.allow_unpowered = true;
    CHECK(b.build());
    CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
    CHECK(StringView(b.dc[0].status()).equals(StringView("running, power left to the firmware")));
    CHECK(b.dc[0].disable() == 0);
  }
  // initialize() refusals.
  {
    FakeNvTegraDisplayBoard b(Soc::Tegra124);
    NvTegraDc dc;
    NvTegraDc::Config c = b.configs[0];
    c.pipe = 2;
    CHECK(!dc.initialize(c));
    c = b.configs[0];
    c.soc = soc_info(Soc::Tegra234);
    CHECK(!dc.initialize(c));
    c = b.configs[0];
    c.syncpoint = 300u;
    CHECK(!dc.initialize(c));
    c = b.configs[0];
    c.registers = nullptr;
    CHECK(!dc.initialize(c));
    CHECK(dc.power_get() == E::kEnodev);
  }
}

void test_crtc() {
  FakeNvTegraDisplayBoard b(Soc::Tegra124);
  b.configs[0].syncpoint = 26u;
  CHECK(b.build());
  NvTegraDcClock clock;
  clock.parent_hz = 297000000;
  clock.dc_hz = 148500000;
  clock.shift_divider = 0;
  CHECK(b.dc[0].enable(mode_1080p(), clock, NvTegraDcOutput::Rgb) == 0);
  CHECK(b.dc[0].enabled() && b.display.clean());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.log.in_order({"clock_set_rate dc@54200000 parent 297000000", "clock_set_rate dc@54200000 dc 148500000", "clock_enable dc@54200000 dc"}));
  CHECK(d.reg(0, 0x001) == 0x100 && d.reg(0, 0x028) == (0x100u | 26));
  CHECK(d.reg(0, 0x03a) == 0x1c700 && d.reg(0, 0x03b) == 0x1c700);
  CHECK(d.reg(0, 0x403) == 0x202020 && d.reg(0, 0x404) == 0x010101);
  CHECK(d.reg(0, 0x039) == 0x1c704 && d.reg(0, 0x038) == 0x1c700);
  CHECK(d.writes(0, 0x4e4) == 1 && d.reg(0, 0x4e4) == 0 && d.writes(0, 0x435) == 0);
  CHECK(d.reg(0, 0x42e) == 0 && d.reg(0, 0x405) == 0 && d.reg(0, 0x406) == 0x10001);
  CHECK(d.reg(0, 0x407) == 0x5002c && d.reg(0, 0x408) == 0x240094 && d.reg(0, 0x40a) == 0x40058 && d.reg(0, 0x409) == 0x4380780);
  CHECK(d.writes(0, 0x4e5) == 1 && (d.reg(0, 0x4e5) & 1) == 0);
  CHECK(d.reg(0, 0x032) == 0x20 && d.active(0, 0x032) == 0x20);
  CHECK(d.reg(0, 0x036) == 0x50155);
  CHECK(d.reg(0, 0x431) == 0x10001);
  CHECK(d.writes(0, 0x365) == 0);   // no RG_UNDERFLOW on the legacy controller
  CHECK(b.lines.attached(FakeNvTegraDisplayBoard::kLine) == 1 && b.dc[0].interrupt_driven());
  // A second enable is refused; a bad mode or divider too.
  CHECK(b.dc[0].enable(mode_1080p(), clock, NvTegraDcOutput::Rgb) == E::kEbusy);
  NvTegraMode interlaced = mode_1080p();
  interlaced.interlaced = true;
  CHECK(b.dc[1].enable(interlaced, clock, NvTegraDcOutput::Rgb) == E::kEinval);
  CHECK(b.dc[1].enable(mode_1080p(), clock_div(256), NvTegraDcOutput::Rgb) == E::kEinval);
  CHECK(!b.dc[1].powered());
  // Disable: stopped through the active copy, pins off, then power down.
  b.log.clear();
  CHECK(b.dc[0].disable() == 0);
  CHECK(d.active(0, 0x032) == 0 && (d.reg(0, 0x036) & 0x50155) == 0 && !b.dc[0].powered() && b.resources.all_off());
  CHECK(b.lines.attached(FakeNvTegraDisplayBoard::kLine) == 0);
  CHECK(b.log.in_order({"reset_assert dc@54200000 dc", "power_off dc@54200000 dis", "clock_disable dc@54200000 dc"}));
  CHECK(d.reg(0, 0x040) == 0);   // the state access is back to the assembly copy
  CHECK(d.clean());
  // Tegra20: the border colour, a divider.
  FakeNvTegraDisplayBoard t20(Soc::Tegra20);
  CHECK(t20.build());
  CHECK(t20.dc[0].enable(mode_1080p(), clock_div(6), NvTegraDcOutput::Rgb) == 0);
  CHECK(t20.display.writes(0, 0x435) == 1 && t20.display.writes(0, 0x4e4) == 0 && t20.display.writes(0, 0x4e5) == 0);
  CHECK(t20.display.reg(0, 0x42e) == 6 && t20.display.writes(0, 0x028) == 0);
  CHECK(t20.dc[0].disable() == 0 && t20.display.clean());
}

void test_stop_timeout() {
  FakeNvTegraDisplayBoard b(Soc::Tegra210);
  CHECK(b.build());
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  b.display.stop_stuck = true;
  const uint64_t before = b.time.now_us();
  CHECK(b.dc[0].disable() == E::kEtimedout);
  CHECK(b.time.now_us() - before >= 100000);
  CHECK(!b.dc[0].powered() && b.resources.all_off() && !b.dc[0].enabled());   // powered down all the same
  // A clock rate the platform refuses.
  b.display.stop_stuck = false;
  NvTegraDcClock clock = clock_div(0);
  b.resources.fail("clock_set_rate", "dc", driver::ResourceStatus::Failed);
  CHECK(b.dc[0].enable(mode_1080p(), clock, NvTegraDcOutput::Sor) == E::kEio && !b.dc[0].powered());
}

void test_window_basic() {
  FakeNvTegraDisplayBoard b(Soc::Tegra124);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].set_window(0, plane_xrgb()) == E::kEinval);   // the head is off
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  CHECK(b.dc[0].set_window(0, plane_xrgb()) == 0);
  CHECK(d.win(0, 0x703) == 37 && d.win(0, 0x701) == 0 && d.win(0, 0x704) == 0 && d.win(0, 0x705) == (1080u << 16 | 1920));
  CHECK(d.win(0, 0x706) == (1080u << 16 | 7680) && d.win(0, 0x709) == 0x10001000 && d.win(0, 0x707) == 0 && d.win(0, 0x708) == 0);
  CHECK(d.win_written(0, 0x70c) && d.win_written(0, 0x70b) && d.win(0, 0x70c) == 0);
  CHECK(d.win(0, 0x800) == 0x80000000 && d.win_written(0, 0x80d) && d.win(0, 0x80d) == 0 && d.win(0, 0x70a) == 7680);
  CHECK(d.win(0, 0x806) == 0 && d.win(0, 0x808) == 0 && d.win(0, 0x80b) == 0);
  CHECK(d.win(0, 0x700) == 0x40000000);
  CHECK(d.win(0, 0x717) == 0x265 && d.win(0, 0x718) == 0x265 && d.win(0, 0x716) == 0xffffff);
  CHECK(d.win_active(0, 0x700) == 0x40000000);   // committed
  CHECK(!d.win_written(0, 0x601) && !d.win_written(0, 0x619));   // no filters without scaling
  CHECK(b.dc[0].window_enabled(0));
  // A 34-bit address on Tegra124, block linear 16 GOBs high.
  NvTegraPlane p = plane_xrgb(1280, 720);
  p.address[0] = 0x3'2000'0000ull;
  p.modifier = modifier_16bx2_block(4);
  p.zpos = 2;
  CHECK(b.dc[0].set_window(1, p) == 0);
  CHECK(d.win(1, 0x800) == 0x20000000 && d.win(1, 0x80d) == 3 && d.win(1, 0x80b) == 0x42 && d.win(1, 0x716) == 0xfffffd);
  // Disable: WIN_ENABLE off and committed.
  CHECK(b.dc[0].disable_window(1) == 0);
  CHECK((d.win_active(1, 0x700) & 0x40000000) == 0 && !b.dc[0].window_enabled(1));
  CHECK(b.dc[0].disable_window(1) == 0);   // twice is fine
  CHECK(b.dc[0].disable() == 0 && (d.win_active(0, 0x700) & 0x40000000) == 0);
  CHECK(d.clean());
}

void test_window_scaling() {
  FakeNvTegraDisplayBoard b(Soc::Tegra124);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  NvTegraPlane p;
  p.fourcc = fc::kArgb8888;
  p.address[0] = 0x90000000;
  p.pitch[0] = 4096;
  p.src_x = 10u << 16 | 0x8000;   // 10.5
  p.src_y = 4u << 16;
  p.src_w = 800;
  p.src_h = 600;
  p.dst_x = 100;
  p.dst_y = 50;
  p.dst_w = 1200;
  p.dst_h = 900;
  p.reflect_x = true;
  CHECK(b.dc[0].set_window(1, p) == 0);
  CHECK(d.win(1, 0x704) == (50u << 16 | 100) && d.win(1, 0x705) == (900u << 16 | 1200) && d.win(1, 0x706) == (600u << 16 | 3200));
  CHECK(d.win(1, 0x709) == (2729u << 16 | 2729) && d.win(1, 0x707) == 0x800 && d.win(1, 0x708) == 0);
  CHECK(d.win(1, 0x806) == 40 + 799 * 4 && d.win(1, 0x808) == 4);
  CHECK(d.win(1, 0x700) == (0x40000000u | 0x100 | 0x400 | 0x1));
  CHECK(d.win(1, 0x601) == 0x00008000 && d.win(1, 0x610) == 0x3c7c08f1 && d.win(1, 0x619) == 128 && d.win(1, 0x628) == 8);
  CHECK(b.dc[0].disable() == 0);

  // Tegra20: window A has no filters, window C no vertical filter (16); RGB565 expands; the tiled layout.
  FakeNvTegraDisplayBoard t(Soc::Tegra20);
  CHECK(t.build());
  CHECK(t.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Rgb) == 0);
  NvTegraPlane q;
  q.fourcc = fc::kRgb565;
  q.address[0] = 0x10000000;
  q.pitch[0] = 1608;   // 8-byte pitch alignment on Tegra20
  q.src_w = 800;
  q.src_h = 600;
  q.dst_w = 1024;
  q.dst_h = 768;
  q.modifier = kModifierTegraTiled;
  CHECK(t.dc[0].set_window(0, q) == 0);
  CHECK(t.display.win(0, 0x700) == (0x40000000u | 0x40) && !t.display.win_written(0, 0x601) && !t.display.win_written(0, 0x619));
  CHECK(t.display.win(0, 0x70d) == 0x10001 && !t.display.win_written(0, 0x80b) && !t.display.win_written(0, 0x80d));
  CHECK(t.dc[0].set_window(2, q) == 0);
  CHECK(t.display.win(2, 0x700) == (0x40000000u | 0x40 | 0x100) && t.display.win_written(2, 0x601) && !t.display.win_written(2, 0x619));
  q.modifier = kModifierLinear;
  CHECK(t.dc[0].set_window(1, q) == 0);
  CHECK(t.display.win(1, 0x700) == (0x40000000u | 0x40 | 0x100 | 0x400) && t.display.win(1, 0x70d) == 0);
  q.address[0] = 0x1'0000'0000ull;   // 32-bit addresses only
  CHECK(t.dc[0].set_window(1, q) == E::kEinval);
  CHECK(t.dc[0].disable() == 0 && t.display.clean());
}

void test_window_yuv() {
  FakeNvTegraDisplayBoard b(Soc::Tegra124);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  NvTegraPlane p;
  p.fourcc = fc::kYuv420;
  p.address[0] = 0xA0000000;
  p.address[1] = 0xA1000000;
  p.address[2] = 0x1'A2000000ull;
  p.pitch[0] = 1920;
  p.pitch[1] = p.pitch[2] = 960;
  p.src_w = p.dst_w = 1920;
  p.src_h = p.dst_h = 1080;
  CHECK(b.dc[0].set_window(1, p) == 0);
  CHECK(d.win(1, 0x703) == 18 && d.win(1, 0x706) == (1080u << 16 | 1920) && d.win(1, 0x709) == 0x10001000);
  CHECK(d.win(1, 0x70a) == (960u << 16 | 1920) && d.win(1, 0x802) == 0xA1000000 && d.win(1, 0x804) == 0xA2000000 && d.win(1, 0x811) == 1);
  CHECK(d.win(1, 0x700) == 0x40040000);
  CHECK(d.win(1, 0x611) == 0xf0 && d.win(1, 0x612) == 0x12a && d.win(1, 0x613) == 0 && d.win(1, 0x614) == 0x198);
  CHECK(d.win(1, 0x615) == 0x39b && d.win(1, 0x616) == 0x32f && d.win(1, 0x617) == 0x204 && d.win(1, 0x618) == 0);
  // Semi-planar: the U address and both strides, no V.
  p.fourcc = fc::kNv12;
  p.pitch[1] = 1920;
  CHECK(b.dc[0].set_window(2, p) == 0);
  CHECK(d.win(2, 0x703) == 43 && d.win(2, 0x70a) == (1920u << 16 | 1920) && d.win(2, 0x802) == 0xA1000000 && !d.win_written(2, 0x804));
  // Packed YUV.
  NvTegraPlane y = plane_xrgb(640, 480);
  y.fourcc = fc::kYvyu;
  y.pitch[0] = 1280;
  CHECK(b.dc[0].set_window(2, y) == 0);
  CHECK(d.win(2, 0x703) == 16 && d.win(2, 0x701) == 2 && d.win(2, 0x706) == (480u << 16 | 1280) && d.win(2, 0x70a) == 1280);
  CHECK(b.dc[0].disable() == 0 && d.clean());
}

void test_window_refusals() {
  FakeNvTegraDisplayBoard b(Soc::Tegra124);
  CHECK(b.build());
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  const uint32_t before = b.display.commits(0);
  NvTegraPlane p = plane_xrgb();
  p.pitch[0] = 7680 + 32;   // 64-byte pitch alignment
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  p.fourcc = fc::kNv12;   // not a primary format
  p.pitch[1] = 1920;
  CHECK(b.dc[0].set_window(0, p) == E::kEinval);
  p = plane_xrgb();
  p.modifier = kModifierTegraTiled;   // not on Tegra124
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  p.modifier = modifier_16bx2_block(4) | kModifierSectorLayoutBit;   // Tegra194 only
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  CHECK(b.dc[0].set_window(3, p) == E::kEinval);
  p.dst_x = 1;   // past the right edge
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  p.dst_y = 1080;
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  p.src_w = 0;
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  p.src_w = 8192;   // the prescaled width is 15 bits of bytes
  p.pitch[0] = 32768;
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  p.address[0] = 1ull << 34;
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p = plane_xrgb();
  p.fourcc = fc::kYuv420;
  p.pitch[1] = 0;   // a plane without a pitch
  p.pitch[2] = 960;
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  p.pitch[1] = 0x10000 + 64 * 0;   // a planar pitch past 16 bits
  p.pitch[1] = 65536;
  CHECK(b.dc[0].set_window(1, p) == E::kEinval);
  CHECK(b.display.commits(0) == before);   // nothing was written for a refused plane
  CHECK(!b.dc[0].window_enabled(1));
  CHECK(b.dc[0].disable_window(7) == E::kEinval);
  CHECK(b.dc[0].disable() == 0);
}

void test_legacy_blending() {
  FakeNvTegraDisplayBoard b(Soc::Tegra30);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Rgb) == 0);
  NvTegraPlane a = plane_xrgb(640, 480), w = plane_xrgb(640, 480);
  a.zpos = 0;
  w.fourcc = fc::kArgb8888;
  CHECK(b.dc[0].set_window(0, a) == 0);
  CHECK(d.win(0, 0x703) == 12);   // XRGB8888 programmed as its alpha twin
  w.zpos = 1;
  CHECK(b.dc[0].set_window(1, w) == 0);
  w.zpos = 2;
  CHECK(b.dc[0].set_window(2, w) == 0);
  CHECK(d.win(0, 0x70f) == 0xffff00 && d.win(0, 0x710) == 0xffff00 && d.win(0, 0x711) == 8 && d.win(0, 0x712) == 8 && d.win(0, 0x713) == 8);
  CHECK(d.win(1, 0x710) == 0xffff04 && d.win(1, 0x711) == 8 && d.win(1, 0x712) == 0xffff04 && d.win(1, 0x713) == 4);
  CHECK(d.win(2, 0x710) == 0xffff04 && d.win(2, 0x711) == 0xffff04 && d.win(2, 0x712) == 0xffff04 && d.win(2, 0x713) == 0xffff04);
  CHECK(d.win_active(0, 0x713) == 8 && d.win_active(1, 0x713) == 4);   // every window's words were committed
  CHECK(!d.win_written(0, 0x716));   // no new blender on Tegra30
  // C goes away: B's words follow.
  CHECK(b.dc[0].disable_window(2) == 0);
  CHECK(d.win(1, 0x711) == 0 && d.win(1, 0x712) == 0xffff04 && d.win(1, 0x713) == 0 && d.win_active(1, 0x711) == 0);
  CHECK(b.dc[0].disable() == 0 && d.clean());
}

void test_cursor() {
  FakeNvTegraDisplayBoard b(Soc::Tegra124);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  NvTegraCursor c;
  c.address = 0x1'2345'6400ull;
  c.size = 64;
  c.fourcc = fc::kArgb8888;
  c.x = 100;
  c.y = -3;
  CHECK(b.dc[0].set_cursor(c) == E::kEinval);   // head off
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  CHECK(b.dc[0].set_cursor(c) == 0);
  CHECK(d.reg(0, 0x43e) == (0x1000000u | 0x8d159) && d.reg(0, 0x4ec) == 1);
  CHECK((d.reg(0, 0x402) & 0x10000) != 0 && d.reg(0, 0x4f1) == 0x10201ff && d.reg(0, 0x440) == (4093u << 16 | 100));
  CHECK(d.active(0, 0x43e) == d.reg(0, 0x43e) && d.active(0, 0x440) == d.reg(0, 0x440) && (d.active(0, 0x402) & 0x10000) != 0);
  CHECK(b.dc[0].move_cursor(5, 6) == 0 && d.active(0, 0x440) == (6u << 16 | 5));
  NvTegraCursor bad = c;
  bad.address += 0x200;
  CHECK(b.dc[0].set_cursor(bad) == E::kEinval);
  bad = c;
  bad.size = 48;
  CHECK(b.dc[0].set_cursor(bad) == E::kEinval);
  bad = c;
  bad.fourcc = fc::kRgba8888;
  CHECK(b.dc[0].set_cursor(bad) == E::kEinval);
  bad = c;
  bad.address = 1ull << 34;
  CHECK(b.dc[0].set_cursor(bad) == E::kEinval);
  CHECK(b.dc[0].disable_cursor() == 0 && (d.active(0, 0x402) & 0x10000) == 0);
  CHECK(b.dc[0].move_cursor(1, 1) == E::kEinval);
  CHECK(b.dc[0].disable() == 0 && d.clean());
  // Tegra30 has no hardware cursor.
  FakeNvTegraDisplayBoard t(Soc::Tegra30);
  CHECK(t.build());
  CHECK(t.dc[0].set_cursor(c) == E::kEopnotsupp);
}

void test_interrupts() {
  FakeNvTegraDisplayBoard b(Soc::Tegra124);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  // VBLANK is enabled but not routed until vblank events are wanted.
  CHECK(!d.raise(0, 0x4));
  b.dc[0].set_vblank_events(true);
  CHECK((d.reg(0, 0x038) & 0x4) != 0);
  CHECK(d.raise(0, 0x4 | 0x2 | 0x200 | 0x8000));
  CHECK(b.lines.raise(FakeNvTegraDisplayBoard::kLine));
  CHECK(b.dc[0].vblanks() == 1 && b.dc[0].frames() == 1 && b.dc[0].counters().window_underflows[1] == 1);
  CHECK(b.dc[0].counters().window_overflows[1] == 1 && d.int_status(0) == 0);
  CHECK(!b.lines.raise(FakeNvTegraDisplayBoard::kLine));   // nothing pending: not ours
  b.time.at(500, [&] { d.raise(0, 0x4); (void)b.lines.raise(FakeNvTegraDisplayBoard::kLine); });
  CHECK(b.dc[0].wait_vblank(100000) && b.dc[0].vblanks() == 2);
  CHECK(!b.dc[0].wait_vblank(5000));
  b.dc[0].set_vblank_events(false);
  CHECK((d.reg(0, 0x038) & 0x4) == 0 && d.reg(0, 0x038) == 0x1c700);
  CHECK(b.dc[0].disable() == 0);
  // Without a line the head polls.
  FakeNvTegraDisplayBoard p(Soc::Tegra210, true, false);
  CHECK(p.build());
  CHECK(p.dc[1].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0 && !p.dc[1].interrupt_driven());
  p.dc[1].set_vblank_events(true);
  p.time.at(2000, [&] { (void)p.display.raise(1, 0x4 | 0x400); });
  CHECK(p.dc[1].wait_vblank(100000) && p.dc[1].counters().window_underflows[2] == 1 && p.display.int_status(1) == 0);
  CHECK(p.dc[1].disable() == 0 && p.display.clean());
}

void test_suspend_resume() {
  FakeNvTegraDisplayBoard b(Soc::Tegra210);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == 0);
  CHECK(b.dc[0].set_window(1, plane_xrgb(800, 600)) == 0);
  NvTegraCursor c;
  c.address = 0x8000'0000;
  c.size = 32;
  c.fourcc = fc::kArgb8888;
  CHECK(b.dc[0].set_cursor(c) == 0);
  b.dc[0].suspend();
  CHECK(!b.dc[0].powered() && b.resources.all_off() && !b.dc[0].enabled());
  CHECK(b.dc[0].enable(mode_1080p(), clock_div(0), NvTegraDcOutput::Sor) == E::kEbusy);   // asleep
  const uint32_t writes = d.writes(0, 0x407);
  CHECK(b.dc[0].resume() == 0);
  CHECK(b.dc[0].enabled() && d.writes(0, 0x407) == writes + 1 && (d.win_active(1, 0x700) & 0x40000000) != 0 && (d.active(0, 0x402) & 0x10000) != 0);
  CHECK(b.dc[0].window_enabled(1));
  // A resume whose power fails leaves the head off.
  b.dc[0].suspend();
  b.resources.fail("clock_enable", "dc", driver::ResourceStatus::Failed);
  CHECK(b.dc[0].resume() == E::kEio && !b.dc[0].enabled() && b.resources.all_off());
  // An idle head: nothing to do.
  CHECK(b.dc[1].resume() == 0);
  b.dc[1].suspend();
  CHECK(b.dc[1].resume() == 0 && !b.dc[1].enabled());
  CHECK(d.clean());
}

void test_rgb_and_outputs() {
  FakeNvTegraDisplayBoard b(Soc::Tegra30);
  CHECK(b.build());
  FakeNvTegraDisplay& d = b.display;
  NvTegraMode m = mode_1080p();
  m.hsync_negative = true;
  CHECK(rgb_enable(b.dc[0], m) == E::kEinval);   // head off
  CHECK(b.dc[0].enable(m, clock_div(2), NvTegraDcOutput::Rgb) == 0);
  CHECK(rgb_enable(b.dc[0], m) == 0);
  CHECK(d.reg(0, 0x302) == 0 && d.writes(0, 0x305) == 1 && d.reg(0, 0x306) == 0 && d.reg(0, 0x307) == (0x01000000u | 0x40000000));
  CHECK(d.reg(0, 0x318) == 0x00210222 && d.reg(0, 0x319) == 0x00002200 && d.reg(0, 0x31a) == 0x00020000 && d.writes(0, 0x314) == 1);
  CHECK(d.reg(0, 0x432) == 0x5 && d.reg(0, 0x42f) == 0 && d.writes(0, 0x42f) == 1);
  CHECK(d.active(0, 0x318) == 0x00210222);
  CHECK(rgb_disable(b.dc[0]) == 0);
  CHECK(d.reg(0, 0x318) == 0 && d.reg(0, 0x30a) == 0xaaaaaaaa && d.reg(0, 0x307) == 0);
  CHECK(d.reg(0, 0x302) == 0x55555555 && d.reg(0, 0x303) == 0x55150005 && d.reg(0, 0x305) == 0x55555555);
  CHECK(b.log.in_order({"w0 0x31a 0x0", "w0 0x314 0x0", "w0 0x30d 0xaaaaaaaa", "w0 0x30a 0xaaaaaaaa", "w0 0x309 0x0", "w0 0x306 0x0", "w0 0x305 0x55555555",
                        "w0 0x302 0x55555555"}));
  // Output bits of DISP_WIN_OPTIONS.
  CHECK(b.dc[0].set_output_bits(dc_reg::DC_DISP_DISP_WIN_OPTIONS_::HDMI_ENABLE, dc_reg::DC_DISP_DISP_WIN_OPTIONS_::HDMI_ENABLE) == 0);
  CHECK(d.reg(0, 0x402) == 0x40000000);
  CHECK(b.dc[0].set_output_bits(NvTegraDc::sor_enable_bit(1), NvTegraDc::sor_enable_bit(1)) == 0 && d.reg(0, 0x402) == (0x40000000u | 1u << 26));
  CHECK(b.dc[0].set_output_bits(0x10000, 0x10000) == E::kEinval);   // the cursor bit is not an output's
  CHECK(b.dc[0].set_sor_protocol(0, 1) == E::kEinval && b.dc[0].set_output_lut(0x1000) == E::kEinval);   // nvdisplay only
  CHECK(b.dc[0].disable() == 0 && d.clean());
  CHECK(rgb_disable(b.dc[0]) == E::kEinval);
}

}  // namespace

int main() {
  test_generated_headers();
  test_formats();
  test_arithmetic();
  test_power();
  test_crtc();
  test_stop_timeout();
  test_window_basic();
  test_window_scaling();
  test_window_yuv();
  test_window_refusals();
  test_legacy_blending();
  test_cursor();
  test_interrupts();
  test_suspend_resume();
  test_rgb_and_outputs();
  if (g_failed) {
    printf("NvTegraDcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("NvTegraDcTest: all passed\n");
  return 0;
}
