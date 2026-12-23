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

// The display watermarks of docs/Hardware/AMD/EvergreenNorthernIslands.md 12.5: a hand-worked 1080p case, a reference model written
// in double precision from the document's formulas (the unit's integer model must agree within rounding over a sweep of modes and
// clocks), the high-priority rules, the register sequence on DCE4/DCE5 (PIPEn pair) and Aruba (DPG pair at the CRTC offset), and the
// whole bandwidth update with its line-buffer split and refusals.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeAmdEvergreenGpu.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenWatermark.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenGpu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint16_t kCypress = 0x6898, kBarts = 0x6738, kSumo = 0x9640, kAruba = 0x9900;
constexpr uint32_t kOff = 1u << 16, kAlwaysOn = 1u << 20;
constexpr uint32_t kCrtcOffset[6] = {0, 0xC00, 0x9800, 0xA400, 0xB000, 0xBC00};

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

// --- The reference: 12.5 in doubles, MB/s and MHz as the document writes them.
struct Reference {
  double latency, hiding, average, dram_display, available;
};
Reference reference(const WatermarkInput& in) {
  const double yclk = in.yclk_khz / 1000.0, sclk = in.sclk_khz / 1000.0, disp = in.disp_clk_khz / 1000.0;
  const double vsc = in.vsc / 4096.0;
  const double dram = in.dram_channels * 4 * yclk * 0.7;
  const double display = in.dram_channels * 4 * yclk * 0.3;
  const double ret = 32 * sclk * 0.8;
  const double dmif = in.dce6 ? fmin(16 * disp, 32 * sclk) * 0.8 : 32 * disp * 0.8;
  const double available = fmin(fmin(dram, ret), dmif);
  const double line_us = (in.active_time_ns + in.blank_time_ns) / 1000.0;
  Reference r;
  r.average = in.src_width * in.bytes_per_pixel * vsc / line_us;
  r.dram_display = display;
  r.available = available;
  double latency = 2000 + (in.heads + 1) * (512.0 * 8 * 1000 / available) + in.heads * (128.0 * 4 * 1000 / available) +
                   40000000.0 / in.disp_clk_khz;
  const int lines = (vsc > 2 || (vsc > 1 && in.vtaps >= 3) || in.vtaps >= 5 || (vsc >= 2 && in.interlaced)) ? 4 : 2;
  double fill = fmin(available / in.heads, in.disp_clk_khz * in.bytes_per_pixel / 1000.0);
  if (in.dce6) fill = fmin(fill, 12288.0 * in.disp_clk_khz / 2512.0);
  const double fill_time = lines * in.src_width * in.bytes_per_pixel / (fill / 1000);
  if (fill_time >= in.active_time_ns) latency += fill_time - in.active_time_ns;
  r.latency = latency;
  const uint32_t partitions = in.lb_size / in.src_width;
  const int tolerant = (vsc > 1 || partitions <= in.vtaps + 1) ? 1 : 2;
  r.hiding = tolerant * double(in.active_time_ns + in.blank_time_ns) + in.blank_time_ns;
  return r;
}

void hand_worked() {
  // 1920x1080 at 148.5 MHz, htotal 2200, one head, four channels, 1200 MHz memory, 850 MHz engine, whole line buffer of DCE4.
  WatermarkInput in;
  in.yclk_khz = 1200000, in.sclk_khz = 850000, in.disp_clk_khz = 148500;
  in.src_width = 1920, in.active_time_ns = 12929, in.blank_time_ns = 14814 - 12929;
  in.lb_size = 15360, in.dram_channels = 4, in.heads = 1;
  CHECK(wm_dram_bandwidth(in) == 13440000);             // 13440 MB/s
  CHECK(wm_dram_bandwidth_for_display(in) == 5760000);
  CHECK(wm_data_return_bandwidth(in) == 21760000);
  CHECK(wm_dmif_request_bandwidth(in) == 3801600);
  CHECK(wm_available_bandwidth(in) == 3801600);
  CHECK(wm_max_source_lines(in) == 2);
  // 2000 + 2 x 1077 + 134 + 269 = 4557; the two-line fill (25858 ns) exceeds the active time by 12929.
  CHECK(wm_latency_ns(in) == 4557 + (25858 - 12929));
  CHECK(wm_latency_hiding_ns(in) == 2 * 14814 + 1885);  // 8 partitions > taps + 1: two lines
  CHECK(!wm_needs_high_priority(in));

  WatermarkMode mode;
  mode.enabled = true, mode.pixel_clock_khz = 148500, mode.htotal = 2200, mode.hdisplay = 1920;
  WatermarkSettings settings;
  settings.high = {1200000, 850000};
  settings.low = {300000, 157000};
  settings.dram_channels = 4, settings.heads = 1;
  CrtcWatermarks out;
  CHECK(compute_crtc_watermarks(chip(kCypress), mode, 15360, settings, &out));
  CHECK(out.line_time_ns == 14814 && out.latency_a == 17486);
  CHECK(out.priority_a_cnt == 162);                     // 17486 x 148.5 / 1000 / 16
  CHECK(out.lb_vblank_lead_lines == 8);
  // Low clocks: available = min(4 x 4 x 300 x 0.7 = 3360, 32 x 157 x 0.8 = 4019.2, 3801.6) MB/s.
  in.yclk_khz = 300000, in.sclk_khz = 157000;
  CHECK(wm_available_bandwidth(in) == 3360000);
  CHECK(out.latency_b == wm_latency_ns(in) && out.priority_b_cnt == uint32_t(uint64_t{out.latency_b} * 148500 / 16000000));
  // The user's display priority 2 forces both.
  settings.force_high_priority = true;
  CHECK(compute_crtc_watermarks(chip(kCypress), mode, 15360, settings, &out));
  CHECK((out.priority_a_cnt & kAlwaysOn) && (out.priority_b_cnt & kAlwaysOn) && (out.priority_a_cnt & 0x7FFF) == 162);
}

void against_reference() {
  const uint32_t clocks[] = {25175, 74250, 148500, 241500, 297000, 533250};
  const uint32_t widths[] = {640, 1280, 1920, 2560, 3840};
  const uint32_t mclks[] = {150000, 400000, 1000000, 1375000};
  const uint32_t sclks[] = {100000, 400000, 880000};
  const uint32_t vscs[] = {4096, 6144, 8192, 12288};
  uint32_t checked = 0, priority_checked = 0;
  for (const bool dce6 : {false, true})
    for (const uint32_t clock : clocks)
      for (const uint32_t width : widths)
        for (const uint32_t mclk : mclks)
          for (const uint32_t sclk : sclks)
            for (const uint32_t vsc : vscs)
              for (uint32_t heads = 1; heads <= 6; heads += 5) {
                WatermarkInput in;
                in.dce6 = dce6;
                in.yclk_khz = mclk, in.sclk_khz = sclk, in.disp_clk_khz = clock, in.src_width = width;
                const uint32_t htotal = width + width / 8 + 160;
                in.active_time_ns = uint32_t(uint64_t{width} * 1000000 / clock);
                const uint64_t line = uint64_t{htotal} * 1000000 / clock;
                const uint32_t capped = line < 65535 ? uint32_t(line) : 65535;
                in.blank_time_ns = capped > in.active_time_ns ? capped - in.active_time_ns : 0;
                in.vsc = vsc, in.vtaps = vsc != 4096 ? 2 : 1, in.interlaced = (width & 256) != 0;
                in.lb_size = 16384, in.dram_channels = 2, in.heads = heads;
                const Reference r = reference(in);
                const double latency = double(wm_latency_ns(in));
                // Integer truncation of each term (the chunk times are counted heads + 1 and heads times): the unit may be below the
                // exact value by a few ns per head; the head's share of the bandwidth, truncated to whole bytes per ms, lengthens the
                // fill time by its relative error (one part in the share, below 2e-5 here).
                const double slack = 2.0 * heads + 4, relative = 2e-5 * r.latency;
                if (!(latency <= r.latency + 4 + relative && latency >= r.latency - slack - relative)) {
                  printf("  latency %.1f vs reference %.1f (clock %u width %u mclk %u sclk %u vsc %u heads %u dce6 %d)\n", latency, r.latency,
                         clock, width, mclk, sclk, vsc, heads, dce6);
                  CHECK(false);
                }
                CHECK(fabs(double(wm_latency_hiding_ns(in)) - r.hiding) < 1);
                CHECK(fabs(double(wm_available_bandwidth(in)) / 1000 - r.available) < 0.01);
                CHECK(fabs(double(wm_average_bandwidth(in)) / 1000 - r.average) < 0.01);
                // The high-priority decision, where the case is not within rounding of a threshold.
                const double margin = 0.001;
                const bool clear_average = fabs(r.average - r.dram_display / heads) > margin * r.average &&
                                           fabs(r.average - r.available / heads) > margin * r.average;
                const bool clear_latency = fabs(r.latency - r.hiding) > 10;
                if (clear_average && clear_latency) {
                  const bool expected = r.average > r.dram_display / heads || r.average > r.available / heads || r.latency > r.hiding;
                  CHECK(wm_needs_high_priority(in) == expected);
                  ++priority_checked;
                }
                ++checked;
              }
  CHECK(checked == 2 * 6 * 5 * 4 * 3 * 4 * 2);
  CHECK(priority_checked > checked / 2);
}

void source_lines_and_hiding() {
  WatermarkInput in;
  in.src_width = 1000, in.lb_size = 3000, in.active_time_ns = 10000, in.blank_time_ns = 2000;
  in.vsc = 4096 * 2 + 1;
  CHECK(wm_max_source_lines(in) == 4);                            // vsc > 2
  in.vsc = 4096 + 1, in.vtaps = 3;
  CHECK(wm_max_source_lines(in) == 4);                            // vsc > 1 with 3 taps
  in.vsc = 4096, in.vtaps = 5;
  CHECK(wm_max_source_lines(in) == 4);                            // 5 taps
  in.vtaps = 2, in.vsc = 8192, in.interlaced = true;
  CHECK(wm_max_source_lines(in) == 4);                            // vsc 2 interlaced
  in.interlaced = false;
  CHECK(wm_max_source_lines(in) == 2);
  // Hiding: 3 partitions <= taps + 1 (2 taps): one line.
  in.vsc = 4096;
  CHECK(wm_latency_hiding_ns(in) == 12000 + 2000);
  in.vtaps = 1;                                                   // 3 > 2: two lines
  CHECK(wm_latency_hiding_ns(in) == 2 * 12000 + 2000);
  in.vsc = 4097;                                                  // any up-scale: one line
  CHECK(wm_latency_hiding_ns(in) == 12000 + 2000);
  // No heads: no latency, no forced priority.
  in.heads = 0;
  CHECK(wm_latency_ns(in) == 0 && !wm_needs_high_priority(in));
}

void caps_and_refusals() {
  WatermarkSettings settings;
  settings.high = {1000000, 600000};
  settings.low = {1000000, 600000};
  settings.dram_channels = 1, settings.heads = 6;
  WatermarkMode mode;
  mode.enabled = true, mode.pixel_clock_khz = 5000, mode.htotal = 4000, mode.hdisplay = 3840;   // line time far above 65535 ns
  CrtcWatermarks out;
  CHECK(compute_crtc_watermarks(chip(kBarts), mode, 8192, settings, &out));
  CHECK(out.line_time_ns == 65535 && out.latency_a == 65535 && out.latency_b == 65535);
  // Disabled: zero watermarks, PRIORITY_OFF.
  WatermarkMode off;
  CHECK(compute_crtc_watermarks(chip(kBarts), off, 0, settings, &out));
  CHECK(out.latency_a == 0 && out.line_time_ns == 0 && out.priority_a_cnt == kOff && out.priority_b_cnt == kOff);
  // Refused: zero clock, zero width, htotal below hdisplay, no channel, a zero engine clock.
  WatermarkMode bad = mode;
  bad.pixel_clock_khz = 0;
  CHECK(!compute_crtc_watermarks(chip(kBarts), bad, 8192, settings, &out));
  bad = mode, bad.hdisplay = 0;
  CHECK(!compute_crtc_watermarks(chip(kBarts), bad, 8192, settings, &out));
  bad = mode, bad.htotal = 100;
  CHECK(!compute_crtc_watermarks(chip(kBarts), bad, 8192, settings, &out));
  WatermarkSettings none = settings;
  none.dram_channels = 0;
  CHECK(!compute_crtc_watermarks(chip(kBarts), mode, 8192, none, &out));
  none = settings, none.low.sclk_khz = 0;
  CHECK(!compute_crtc_watermarks(chip(kBarts), mode, 8192, none, &out));
}

void program_sequence() {
  {
    // DCE5: PIPEn pair at 0x20 per pipe, the select field set to 1 then 2, the original restored, then the priority counts.
    FakeAmdEvergreenGpu gpu(chip(kBarts));
    const uint32_t arb = 0xBF0 + 0x20 * 3, lat = 0xBF4 + 0x20 * 3;
    gpu.mmio.poke(arb, 0x00030005);
    CrtcWatermarks w;
    w.line_time_ns = 14814, w.latency_a = 17486, w.latency_b = 30000, w.priority_a_cnt = 162 | kAlwaysOn, w.priority_b_cnt = 300;
    CHECK(program_crtc_watermarks(gpu.hw, 3, w));
    CHECK(gpu.mmio.wrote_exactly({{arb, 0x00010005},
                                  {lat, 17486u | (14814u << 16)},
                                  {arb, 0x00020005},
                                  {lat, 30000u | (14814u << 16)},
                                  {arb, 0x00030005},
                                  {0x6B18 + kCrtcOffset[3], 162 | kAlwaysOn},
                                  {0x6B1C + kCrtcOffset[3], 300}}));
    CHECK(!program_crtc_watermarks(gpu.hw, 6, w));
  }
  {
    // Aruba: the DPG pair at the CRTC offset.
    FakeAmdEvergreenGpu gpu(chip(kAruba));
    CrtcWatermarks w;
    w.line_time_ns = 1000, w.latency_a = 2000, w.latency_b = 3000, w.priority_a_cnt = kOff, w.priority_b_cnt = kOff;
    CHECK(program_crtc_watermarks(gpu.hw, 1, w));
    const uint32_t arb = 0x6CC8 + 0xC00, lat = 0x6CCC + 0xC00;
    CHECK(gpu.mmio.wrote_exactly({{arb, 1u << 16}, {lat, 2000u | (1000u << 16)}, {arb, 2u << 16}, {lat, 3000u | (1000u << 16)}, {arb, 0},
                                  {0x6B18 + 0xC00, kOff}, {0x6B1C + 0xC00, kOff}}));
    CHECK(gpu.mmio.writes_to(0xBF0 + 0x20).empty());
  }
  {
    // Sumo has two CRTCs.
    FakeAmdEvergreenGpu gpu(chip(kSumo));
    CHECK(!program_crtc_watermarks(gpu.hw, 2, CrtcWatermarks()));
    CHECK(gpu.mmio.write_count() == 0);
  }
}

void whole_update() {
  {
    // Cypress (DCE4): CRTC 0 and 1 share a buffer (half each), CRTC 2 alone (whole), the rest off.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    gpu.mmio.poke(0x2004, 2u << 12);   // four channels
    WatermarkMode modes[6];
    for (uint32_t i : {0u, 1u, 2u}) {
      modes[i].enabled = true, modes[i].pixel_clock_khz = 148500, modes[i].htotal = 2200, modes[i].hdisplay = 1920;
    }
    BandwidthReport report;
    CHECK(bandwidth_update(gpu.hw, ArrayView<const WatermarkMode>(modes), {1200000, 850000}, {1200000, 850000}, false, &report));
    CHECK(report.heads == 3 && report.dmif_done);
    CHECK(report.lb_size[0] == 7680 && report.lb_size[1] == 7680 && report.lb_size[2] == 15360 && report.lb_size[3] == 0);
    CHECK(gpu.mmio.peek(0x6B0C) == 0 && gpu.mmio.peek(0x6B0C + 0xC00) == 4 && gpu.mmio.peek(0x6B0C + 0x9800) == 2);
    for (uint32_t i = 3; i < 6; ++i) {
      CHECK(gpu.mmio.peek(0x6B18 + kCrtcOffset[i]) == kOff && gpu.mmio.peek(0x6B1C + kCrtcOffset[i]) == kOff);
      CHECK(gpu.mmio.peek(0xBF4 + 0x20 * i) == 0);
    }
    // The heads' expectation from the model itself.
    WatermarkSettings settings;
    settings.high = settings.low = {1200000, 850000};
    settings.dram_channels = 4, settings.heads = 3;
    CrtcWatermarks expected;
    CHECK(compute_crtc_watermarks(gpu.chip, modes[0], 7680, settings, &expected));
    CHECK(report.crtc[0].latency_a == expected.latency_a && gpu.mmio.peek(0x6B18) == expected.priority_a_cnt);
    CHECK(gpu.mmio.peek(0xBF4) == (expected.latency_b | (expected.line_time_ns << 16)));
  }
  {
    // Refusals write nothing: too few modes, an enabled mode with a zero clock.
    FakeAmdEvergreenGpu gpu(chip(kCypress));
    gpu.mmio.poke(0x2004, 0);
    WatermarkMode modes[6];
    CHECK(!bandwidth_update(gpu.hw, ArrayView<const WatermarkMode>(modes, 4), {1, 1}, {1, 1}, false, nullptr));
    modes[2].enabled = true;
    CHECK(!bandwidth_update(gpu.hw, ArrayView<const WatermarkMode>(modes), {1, 1}, {1, 1}, false, nullptr));
    CHECK(gpu.mmio.write_count() == 0);
  }
  {
    // Barts (DCE5): a DMIF allocation that never completes is reported; the watermarks are still programmed.
    FakeAmdEvergreenGpu gpu(chip(kBarts));
    gpu.mmio.poke(0x2004, 1u << 12);
    WatermarkMode modes[6];
    modes[4].enabled = true, modes[4].pixel_clock_khz = 74250, modes[4].htotal = 1650, modes[4].hdisplay = 1280;
    BandwidthReport report;
    CHECK(bandwidth_update(gpu.hw, ArrayView<const WatermarkMode>(modes), {1000000, 725000}, {150000, 100000}, false, &report));
    CHECK(!report.dmif_done && report.lb_size[4] == 16384 && report.heads == 1);
    CHECK(gpu.mmio.peek(0xBF4 + 0x20 * 4) != 0 && (gpu.mmio.peek(0x6B18 + kCrtcOffset[4]) & kOff) == 0);
  }
}

}  // namespace

int main() {
  hand_worked();
  against_reference();
  source_lines_and_hiding();
  caps_and_refusals();
  program_sequence();
  whole_update();
  if (g_failed) {
    printf("AmdEvergreenWatermarkTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenWatermarkTest: all passed\n");
  return 0;
}
