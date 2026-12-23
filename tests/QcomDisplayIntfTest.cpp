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

// The INTF timing engine and the tear check (DisplayMdpDpu.md 5.9, 5.10, 10.2, 15.3) against a register model: the timing formulas
// for DSI, DP, DP widebus, DSI DSC and bonded DSI, worked by hand from the document; the register write order; programmable fetch;
// the PINGPONG mux; the tear-check values and sequence (PINGPONG and INTF copies), the scan-line read, autorefresh and its disable
// sequence with the 84 ms timeout on the fake clock; the INTF watchdog of DPU >= 8; the INTF MISR.
#include <stdio.h>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIntf.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayPingpong.hpp"
#include "RegisterModel.hpp"

using namespace hardware::qcom_display;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static constexpr uint64_t kMdpLength = 0x200000;

// 1080x1920 command/video panel: hfp 100, hpw 20, hbp 60; vfp 10, vpw 2, vbp 8.
static constexpr DisplayMode kPanel = {1080, 1180, 1200, 1260, 1920, 1930, 1932, 1940, 60, true, true};
// CEA 1080p60: hfp 88, hpw 44, hbp 148; vfp 4, vpw 5, vbp 36; negative syncs for the test.
static constexpr DisplayMode k1080p = {1920, 2008, 2052, 2200, 1080, 1084, 1089, 1125, 60, true, true};

static const IntfConfig* first_intf(const Catalog& c, IntfType type) {
  for (const IntfConfig& intf : c.intf)
    if (intf.type == type) return &intf;
  return nullptr;
}

static void test_dsi_timing() {
  IntfTiming t;
  CHECK(compute_intf_timing(kPanel, IntfType::Dsi, {}, &t) == BlockError::None);
  CHECK(t.width == 1080 && t.xres == 1080 && t.h_back_porch == 60 && t.h_front_porch == 100 && t.hsync_pulse_width == 20);
  CHECK(t.v_back_porch == 8 && t.v_front_porch == 10 && t.vsync_pulse_width == 2);
  CHECK(!t.hsync_negative && !t.vsync_negative);   // DSI never drives active-low syncs
  IntfTimingRegisters v;
  CHECK(compute_intf_registers(t, IntfType::Dsi, 4, &v) == BlockError::None);
  CHECK(v.hsync_ctl == (1260u << 16 | 20u) && v.vsync_period_f0 == 1940u * 1260u && v.vsync_pulse_width_f0 == 2u * 1260u);
  CHECK(v.display_v_start == 12600 && v.display_v_end == 1930u * 1260u - 1u);
  CHECK(v.display_hctl == (1159u << 16 | 80u) && v.active_hctl == 0 && v.active_v_start == 0 && v.active_v_end == 0);
  CHECK(v.display_data_hctl == (1159u << 16 | 80u) && v.config_set == 0 && v.polarity_ctl == 0 && v.config2 == 0);
  CHECK(compute_intf_registers(t, IntfType::Dsi, 6, &v) == BlockError::None && v.config2 == 0x10);

  // The register sequence on SDM845 INTF1 (DPU 4: no CONFIG2 / data HCTL); CONFIG keeps PROG_FETCH_EN.
  const Catalog& c = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  const uint32_t b = c.intf[1].base;
  mdp.define(b + 0x004).reset_value(1u << 31);
  Intf intf(mdp, c, c.intf[1]);
  CHECK(intf.program_timing(t, {3, 3, 3, false}) == BlockError::None);
  CHECK(mdp.wrote_exactly({{b + 0x008, 1260u << 16 | 20u}, {b + 0x00c, 1940u * 1260u}, {b + 0x014, 2520}, {b + 0x03c, 1159u << 16 | 80u},
                           {b + 0x01c, 12600}, {b + 0x024, 1930u * 1260u - 1u}, {b + 0x040, 0}, {b + 0x02c, 0}, {b + 0x034, 0}, {b + 0x044, 0},
                           {b + 0x048, 0xff}, {b + 0x04c, 0}, {b + 0x050, 0}, {b + 0x0a8, 3}, {b + 0x004, 1u << 31}, {b + 0x090, 0x213f}}));
  // DPU 6: the three extra registers.
  const Catalog& c6 = *find_catalog(6, 0);
  const IntfConfig* dsi6 = first_intf(c6, IntfType::Dsi);
  CHECK(dsi6 != nullptr);
  RegisterModel mdp6("mdp", kMdpLength);
  Intf intf6(mdp6, c6, *dsi6);
  CHECK(intf6.program_timing(t, {2, 2, 2, false}) == BlockError::None);
  CHECK(mdp6.wrote_in_order({{dsi6->base + 0x090, 0x212a}, {dsi6->base + 0x060, 0x10}, {dsi6->base + 0x064, 1159u << 16 | 80u}, {dsi6->base + 0x068, 0}}));
  CHECK(encode_panel_format({0, 1, 2, true}) == 0x213f);

  // Programmable fetch: vbp + vpw = 10 < 24 -> min(vfp 10, 14) = 10 lines early.
  const ProgFetch fetch = compute_prog_fetch(t, c.intf[1].prog_fetch_lines_worst_case);
  CHECK(c.intf[1].prog_fetch_lines_worst_case == 24 && fetch.enable && fetch.start == (1940u - 10u) * 1260u + 1u);
  CHECK(!compute_prog_fetch(t, 10).enable);
  const ProgFetch narrow = compute_prog_fetch(t, 15);   // 15 - 10 = 5 < vfp
  CHECK(narrow.enable && narrow.start == (1940u - 5u) * 1260u + 1u);
  mdp.clear_log();
  mdp.poke(b + 0x004, 0);
  intf.set_prog_fetch(fetch);
  CHECK(mdp.wrote_exactly({{b + 0x170, fetch.start}, {b + 0x004, 1u << 31}}));
  intf.set_prog_fetch({false, 0});
  CHECK(mdp.peek(b + 0x004) == 0);
}

static void test_dp_timing() {
  IntfTiming t;
  CHECK(compute_intf_timing(k1080p, IntfType::Dp, {}, &t) == BlockError::None && t.hsync_negative && t.vsync_negative);
  IntfTimingRegisters v;
  CHECK(compute_intf_registers(t, IntfType::Dp, 4, &v) == BlockError::None);
  CHECK(v.display_v_start == 41u * 2200u + 44u + 148u && v.display_v_end == 1121u * 2200u - 1u - 88u);
  CHECK(v.active_hctl == (2111u << 16 | 192u) && v.display_hctl == v.active_hctl);
  CHECK(v.active_v_start == v.display_v_start && v.active_v_end == v.display_v_start + 1080u * 2200u - 1u);
  CHECK(v.config_set == ((1u << 29) | (1u << 30)) && v.polarity_ctl == 3);
  CHECK(compute_prog_fetch(t, 24).enable == false);   // sof 41 >= 24

  // Widebus DP: porches moved, horizontal values halved.
  IntfTimingOptions wide;
  wide.wide_bus = true;
  CHECK(compute_intf_timing(k1080p, IntfType::Dp, wide, &t) == BlockError::None);
  CHECK(t.width == 960 && t.xres == 960 && t.h_back_porch == 118 && t.h_front_porch == 0 && t.hsync_pulse_width == 22);
  CHECK(t.v_back_porch == 40 && t.v_front_porch == 0 && t.vsync_pulse_width == 5);
  CHECK(compute_intf_registers(t, IntfType::Dp, 7, &v) == BlockError::None);
  CHECK(v.hsync_ctl == (1100u << 16 | 22u) && v.vsync_period_f0 == 1125u * 1100u && v.display_v_start == 45u * 1100u + 140u);
  CHECK(v.display_v_end == 1125u * 1100u - 1u && v.active_hctl == (1099u << 16 | 140u));
  CHECK(v.config2 == 0x11 && v.display_data_hctl == (1099u << 16 | 140u));
}

static void test_dsc_and_bonded() {
  IntfTimingOptions dsc;
  dsc.dsc = true, dsc.dsc_bpp = 8, dsc.dsc_bpc = 8, dsc.dce_bytes_per_line = 1080;
  IntfTiming t;
  CHECK(compute_intf_timing(kPanel, IntfType::Dsi, dsc, &t) == BlockError::None && t.width == 360 && t.xres == 360 && t.dce_bytes_per_line == 1080);
  IntfTimingRegisters v;
  CHECK(compute_intf_registers(t, IntfType::Dsi, 7, &v) == BlockError::None && v.config2 == 0x1000);
  CHECK(v.display_data_hctl == ((80u + 360u - 1u) << 16 | 80u));
  CHECK(compute_intf_registers(t, IntfType::Dsi, 6, &v) == BlockError::None && v.config2 == 0);   // no DCE_DATA_COMPRESS before 7
  dsc.wide_bus = true;
  CHECK(compute_intf_timing(kPanel, IntfType::Dsi, dsc, &t) == BlockError::None);
  CHECK(compute_intf_registers(t, IntfType::Dsi, 7, &v) == BlockError::None && v.config2 == 0x1011);
  CHECK(v.display_data_hctl == ((80u + 180u - 1u) << 16 | 80u));
  // Widebus without DSC on DSI: data width halved.
  IntfTimingOptions wide;
  wide.wide_bus = true;
  CHECK(compute_intf_timing(kPanel, IntfType::Dsi, wide, &t) == BlockError::None);
  CHECK(compute_intf_registers(t, IntfType::Dsi, 7, &v) == BlockError::None && v.display_data_hctl == ((80u + 540u - 1u) << 16 | 80u) && v.config2 == 0x11);
  // DSC 10 bpp from 10 bpc rounds up: ceil(1080 * 10 / 30) = 360; 1081 pixels: ceil(10810 / 30) = 361.
  IntfTimingOptions round = dsc;
  round.wide_bus = false, round.dsc_bpp = 10, round.dsc_bpc = 10;
  DisplayMode odd = kPanel;
  odd.hdisplay = 1081, odd.hsync_start = 1181, odd.hsync_end = 1201, odd.htotal = 1261;
  CHECK(compute_intf_timing(odd, IntfType::Dsi, round, &t) == BlockError::None && t.width == 361);
  // Bonded DSI: each INTF gets half.
  IntfTimingOptions bonded;
  bonded.bonded_dsi = true;
  DisplayMode wide_panel = {2160, 2360, 2400, 2520, 1920, 1930, 1932, 1940, 60, false, false};
  CHECK(compute_intf_timing(wide_panel, IntfType::Dsi, bonded, &t) == BlockError::None);
  CHECK(t.width == 1080 && t.h_front_porch == 100 && t.hsync_pulse_width == 20 && t.h_back_porch == 60);

  // Failures.
  IntfTimingOptions bad_dsc;
  bad_dsc.dsc = true;
  CHECK(compute_intf_timing(kPanel, IntfType::Dsi, bad_dsc, &t) == BlockError::BadArgument);
  CHECK(compute_intf_timing(kPanel, IntfType::Dp, bonded, &t) == BlockError::BadArgument);
  DisplayMode broken = kPanel;
  broken.hsync_start = 1000;   // before hdisplay
  CHECK(compute_intf_timing(broken, IntfType::Dsi, {}, &t) == BlockError::BadArgument);
  broken = kPanel;
  broken.vtotal = 1931;   // before vsync_end
  CHECK(compute_intf_timing(broken, IntfType::Dsi, {}, &t) == BlockError::BadArgument);
  DisplayMode odd_bonded = wide_panel;
  odd_bonded.hdisplay = 2161;
  CHECK(compute_intf_timing(odd_bonded, IntfType::Dsi, bonded, &t) == BlockError::BadArgument);
  IntfTiming huge{};
  huge.width = huge.xres = 70000, huge.height = huge.yres = 10;
  CHECK(compute_intf_registers(huge, IntfType::Dsi, 7, &v) == BlockError::BadArgument);
  const Catalog& c = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  Intf intf(mdp, c, c.intf[1]);
  CHECK(intf.program_timing(huge, {3, 3, 3, false}) == BlockError::BadArgument && mdp.write_count() == 0);
}

static void test_mux_vsync_watchdog() {
  const Catalog& c = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  const uint32_t b = c.intf[1].base;
  mdp.define(b + 0x25c).reset_value(0xf0);
  Intf intf(mdp, c, c.intf[1]);
  CHECK(intf.bind_pingpong(2) == BlockError::None && mdp.peek(b + 0x25c) == 0xf2);
  CHECK(intf.bind_pingpong(kNoBlock) == BlockError::None && mdp.peek(b + 0x25c) == 0xff);
  CHECK(intf.bind_pingpong(4) == BlockError::NoSuchBlock && intf.bind_pingpong(8) == BlockError::NoSuchBlock);
  TearCheck* tear = nullptr;
  CHECK(intf.tear_check(&tear) == BlockError::Unsupported && tear == nullptr);   // DPU 4: in the PINGPONG
  CHECK(intf.set_vsync_source(15) == BlockError::Unsupported && intf.start_watchdog(60) == BlockError::Unsupported);
  mdp.define(b + 0x26c).reset_value(1);
  CHECK(intf.timing_engine_running());
  intf.enable_timing_engine(true);
  CHECK(mdp.peek(b) == 1);

  const Catalog& c8 = *find_catalog(8, 0);
  const IntfConfig* dsi = first_intf(c8, IntfType::Dsi);
  const IntfConfig* dp = first_intf(c8, IntfType::Dp);
  CHECK(dsi != nullptr && dp != nullptr);
  RegisterModel mdp8("mdp", kMdpLength);
  Intf intf8(mdp8, c8, *dsi);
  CHECK(intf8.start_watchdog(60) == BlockError::None);
  CHECK(mdp8.wrote_exactly({{dsi->base + 0x238, 20000}, {dsi->base + 0x230, 1}, {dsi->base + 0x234, 0x103}, {dsi->base + 0x280, 15}}));
  CHECK(intf8.stop_watchdog() == BlockError::None && mdp8.peek(dsi->base + 0x234) == 0x102);
  CHECK(intf8.start_watchdog(0) == BlockError::BadArgument);
  CHECK(intf8.set_vsync_source(4) == BlockError::None && mdp8.peek(dsi->base + 0x280) == 4);
  CHECK(intf8.set_vsync_source(16) == BlockError::BadArgument);
  CHECK(intf8.tear_check(&tear) == BlockError::None && tear != nullptr);
  Intf dp8(mdp8, c8, *dp);
  CHECK(dp8.tear_check(&tear) == BlockError::NoSuchBlock && tear == nullptr);
  // DPU 5..7: the INTF selects the vsync source but the watchdog is in the TOP.
  const Catalog& c5 = *find_catalog(5, 0);
  Intf intf5(mdp8, c5, *first_intf(c5, IntfType::Dsi));
  CHECK(intf5.set_vsync_source(15) == BlockError::None && intf5.start_watchdog(60) == BlockError::Unsupported);

  // MISR with input select 1.
  mdp8.clear_log();
  intf8.start_misr();
  CHECK(mdp8.wrote_exactly({{dsi->base + 0x180, 1u << 10}, {dsi->base + 0x180, (1u << 31) | (1u << 24) | (1u << 8) | 1u}}));
  uint32_t value;
  mdp8.poke_bits(dsi->base + 0x180, 1u << 9);
  mdp8.define(dsi->base + 0x184).reset_value(0x1234);
  CHECK(intf8.read_misr(&value) == MisrRead::Signature && value == 0x1234);
  mdp8.define(dsi->base + 0x0ac).reset_value(77);
  mdp8.define(dsi->base + 0x0b0).reset_value(88);
  CHECK(intf8.frame_count() == 77 && intf8.line_count() == 88);
}

static void test_tear_check() {
  TearCheckConfig cfg;
  CHECK(compute_tear_check(1920, 1940, 60, kVsyncClockHz, &cfg) == BlockError::None);
  CHECK(cfg.vsync_count == 19'200'000u / (1940u * 60u) && cfg.sync_cfg_height == 3880 && cfg.vsync_init_val == 1920 && cfg.start_pos == 1920);
  CHECK(cfg.rd_ptr_irq == 1921 && cfg.thresh_start == 4 && cfg.thresh_continue == 4 && cfg.hw_vsync);
  CHECK(compute_tear_check(1920, 1920, 60, kVsyncClockHz, &cfg) == BlockError::BadArgument);
  CHECK(compute_tear_check(1920, 1940, 0, kVsyncClockHz, &cfg) == BlockError::BadArgument);
  CHECK(compute_tear_check(1920, 1940, 60, 1000, &cfg) == BlockError::BadArgument);   // count 0
  CHECK(compute_tear_check(10, 20, 1, 1u << 30, &cfg) == BlockError::BadArgument);    // count above 19 bits
  CHECK(compute_tear_check(1920, 40000, 1, kVsyncClockHz, &cfg) == BlockError::BadArgument);   // height does not fit
  CHECK(compute_tear_check(1920, 1940, 60, kVsyncClockHz, &cfg) == BlockError::None);

  // PINGPONG_0 of SDM845 (DPU 4) holds the tear check at its base.
  const Catalog& c = *find_catalog(4, 0);
  RegisterModel mdp("mdp", kMdpLength);
  Pingpong pp(mdp, c, c.pingpong[0]);
  TearCheck* tear = nullptr;
  CHECK(pp.tear_check(&tear) == BlockError::None && tear != nullptr);
  const uint32_t b = c.pingpong[0].base;
  tear->program(cfg);
  CHECK(mdp.wrote_exactly({{b + 0x04, (1u << 19) | (1u << 20) | cfg.vsync_count}, {b + 0x08, 3880}, {b + 0x10, 1920}, {b + 0x1c, 1920},
                           {b + 0x20, 1921}, {b + 0x18, 4u << 16 | 4u}, {b + 0x0c, 1925}, {b + 0x00, 1}}));
  // Scan line: 1950 - 1920 = 30; a wrapped count; an invalid configuration.
  mdp.poke(b + 0x14, (5u << 16) | 1950u);
  CHECK(tear->scan_line() == 30);
  mdp.poke(b + 0x14, 100);
  CHECK(tear->scan_line() == 100u + 0xffffu - 1920u);
  mdp.poke(b + 0x08, 100);
  CHECK(tear->scan_line() == 0xffff);
  tear->connect_external_te(false);
  CHECK((mdp.peek(b + 0x04) & (1u << 20)) == 0 && (mdp.peek(b + 0x04) & (1u << 19)) != 0);
  tear->set_enabled(false);
  CHECK(mdp.peek(b) == 0);

  // On DPU 5 the INTF copy at 0x284 is used and the PINGPONG refuses.
  const Catalog& c5 = *find_catalog(5, 0);
  Pingpong pp5(mdp, c5, c5.pingpong[0]);
  CHECK(pp5.tear_check(&tear) == BlockError::Unsupported && tear == nullptr);
  const IntfConfig* dsi5 = first_intf(c5, IntfType::Dsi);
  RegisterModel mdp5("mdp", kMdpLength);
  Intf intf5(mdp5, c5, *dsi5);
  CHECK(intf5.tear_check(&tear) == BlockError::None);
  tear->program(cfg);
  CHECK(mdp5.writes().front().offset == dsi5->base + 0x288 && mdp5.writes().back().offset == dsi5->base + 0x284);
}

static void test_autorefresh() {
  const Catalog& c = *find_catalog(4, 0);
  const uint32_t b = c.pingpong[1].base;
  // Enable: bit 31 | count.
  {
    RegisterModel mdp("mdp", kMdpLength);
    TearCheck tear(mdp, b);
    CHECK(tear.enable_autorefresh(1) == BlockError::None && mdp.peek(b + 0x30) == 0x80000001u);
    CHECK(tear.enable_autorefresh(0) == BlockError::BadArgument && tear.enable_autorefresh(0x10000) == BlockError::BadArgument);
  }
  // Disable, the transfer ends after three polls.
  {
    RegisterModel mdp("mdp", kMdpLength);
    FakeDriverTime time;
    mdp.define(b + 0x30).reset_value(0x80000001u);
    mdp.define(b + 0x04).reset_value((1u << 19) | (1u << 20) | 164u);
    mdp.define(b + 0x2c).script({500, 1000, 1920});
    TearCheck tear(mdp, b);
    CHECK(tear.disable_autorefresh(1920, time) == BlockError::None);
    CHECK(mdp.wrote_exactly({{b + 0x04, (1u << 19) | 164u}, {b + 0x30, 0}, {b + 0x04, (1u << 19) | (1u << 20) | 164u}}));
    CHECK(time.total_delay_us() == 6000 && time.delay_count() == 3);
  }
  // Line 0 at the first poll: done after one wait.
  {
    RegisterModel mdp("mdp", kMdpLength);
    FakeDriverTime time;
    mdp.define(b + 0x30).reset_value(0x80000010u);
    TearCheck tear(mdp, b);
    CHECK(tear.disable_autorefresh(1920, time) == BlockError::None && time.total_delay_us() == 2000);
  }
  // Stuck mid-frame: Timeout after more than 84 ms, TE connected again.
  {
    RegisterModel mdp("mdp", kMdpLength);
    FakeDriverTime time;
    mdp.define(b + 0x30).reset_value(0x80000001u);
    mdp.define(b + 0x04).reset_value((1u << 19) | (1u << 20));
    mdp.define(b + 0x2c).reset_value(700);
    TearCheck tear(mdp, b);
    CHECK(tear.disable_autorefresh(1920, time) == BlockError::Timeout);
    CHECK(time.total_delay_us() > 84'000 && time.total_delay_us() <= 88'000);
    CHECK((mdp.peek(b + 0x04) & (1u << 20)) != 0 && mdp.peek(b + 0x30) == 0);
  }
  // Autorefresh off: nothing written, no wait.
  {
    RegisterModel mdp("mdp", kMdpLength);
    FakeDriverTime time;
    TearCheck tear(mdp, b);
    CHECK(tear.disable_autorefresh(1920, time) == BlockError::None && mdp.write_count() == 0 && time.total_delay_us() == 0);
  }
}

int main() {
  test_dsi_timing();
  test_dp_timing();
  test_dsc_and_bonded();
  test_mux_vsync_watchdog();
  test_tear_check();
  test_autorefresh();
  if (g_failed != 0) {
    printf("QcomDisplayIntfTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayIntfTest: all passed\n");
  return 0;
}
