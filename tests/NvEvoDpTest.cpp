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

// The SOR side of DisplayPort in the NvEvo unit (DisplayEvo.md 12.7.1 to 12.7.3, 12.7.4.2, 12.7.5, 12.7.7, 12.7.8, DP audio) against
// register models: drive clamping (every request), bpc choice, the GF119+ SST watermark and blanking symbols (golden values worked out
// from 12.7.7), link rate and lane setup of every generation (G94, GF119, TU102 with its delay, GA102 rate codes), lane power with the
// lane maps and the trigger wait, training patterns per generation and sublink, drive levels with the TX pull-up rule, SST, audio and
// VCPI registers, and the failure cases (bad rates and lanes, patterns a SOR cannot send, GSP-RM, timeouts, a dead device).
// The training side (12.7.4, 12.7.5, 12.4.3) against FakeNvEvoDpSink (a DPCD-level sink with LTTPRs) and FakeNvEvoBios: capability
// reading and LTTPR modes, capability masking per chipset, the script order and the rate lists, clock recovery (abort at maximum swing,
// five tries at one swing), channel equalisation (pattern choice, post-cursor2, six tries, lost clock recovery), the repeater walk with
// the SOR driven only for the hop next to it, indexed rates, the enable fall-back over link configurations, link off and first start.
#include <stdio.h>
#include <string>
#include <vector>
#include "FakeDriverTime.hpp"
#include "FakeNvEvoBios.hpp"
#include "FakeNvEvoDpSink.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoDp.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoGpio.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoOutput.hpp"
#include "RegisterModel.hpp"

using namespace hardware::nv_evo;
using drivertest::FakeDriverTime;
using drivertest::RegisterModel;
using W = RegisterModel::Write;

static int g_failed;
#define CHECK(cond)                                                    \
  do {                                                                 \
    if (!(cond)) {                                                     \
      printf("FAILED line %d: %s\n", __LINE__, #cond);                 \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

NvEvoChip chip(uint32_t chipset) { return *nv_evo_identify_chipset(chipset); }

void clamp() {
  // Below the limits: unchanged, no flags.
  NvEvoDpLaneDrive d = nv_evo_dp_clamp(1, 1, 0);
  CHECK(d.lane_set == (1u << 3 | 1u) && d.swing == 1 && d.pre_emphasis == 1 && d.pc2_set == 0);
  // vs >= 3 - pe: vs = 3 - pe with the max-swing flag.
  d = nv_evo_dp_clamp(3, 0, 0);
  CHECK(d.lane_set == 0x07 && d.swing == 3);
  d = nv_evo_dp_clamp(2, 1, 0);
  CHECK(d.lane_set == (1u << 3 | 0x4u | 2u) && d.swing == 2 && d.pre_emphasis == 1);
  d = nv_evo_dp_clamp(3, 2, 0);
  CHECK(d.lane_set == (2u << 3 | 0x4u | 1u) && d.swing == 1);
  // pe >= 3: pe = 3 with its max flag (bit 5), vs = 0 without the max-swing flag.
  d = nv_evo_dp_clamp(2, 3, 0);
  CHECK(d.lane_set == 0x38 && d.swing == 0 && d.pre_emphasis == 3);
  // Post-cursor2: 3 is the maximum, with bit 2.
  d = nv_evo_dp_clamp(0, 0, 3);
  CHECK(d.pc2_set == 0x7 && d.post_cursor2 == 3);
  d = nv_evo_dp_clamp(0, 0, 2);
  CHECK(d.pc2_set == 0x2 && d.post_cursor2 == 2);
  // Every request gives a legal (vs, pe) pair for the VBIOS lookup.
  for (uint8_t vs = 0; vs < 4; ++vs) {
    for (uint8_t pe = 0; pe < 4; ++pe) {
      d = nv_evo_dp_clamp(vs, pe, 0);
      CHECK(d.swing + d.pre_emphasis <= 3);
    }
  }
}

void bpc() {
  uint32_t b = 0;
  // 1080p60 on HBR x4: 10 bpc fits.
  CHECK(nv_evo_dp_choose_bpc(148500, 10, 4, dp_bw::kHbr, b) == NvEvoStatus::Ok && b == 10);
  // 4K60 (533.25 MHz) on HBR2 x4 (2,160,000 kB/s): 10 bpc needs 1,999,687 kB/s, fits; on HBR x4 (1,080,000) only 6 bpc does not fit.
  CHECK(nv_evo_dp_choose_bpc(533250, 12, 4, dp_bw::kHbr2, b) == NvEvoStatus::Ok && b == 10);
  CHECK(nv_evo_dp_choose_bpc(533250, 10, 4, dp_bw::kHbr, b) == NvEvoStatus::NoSpace && b == 0);
  // 1080p60 on RBR x2 (324,000 kB/s): 10 -> 8 -> 6 (6 needs 334,125: still too much): NoSpace; on RBR x4 8 bpc (445,500 of 648,000).
  CHECK(nv_evo_dp_choose_bpc(148500, 10, 2, dp_bw::kRbr, b) == NvEvoStatus::NoSpace);
  CHECK(nv_evo_dp_choose_bpc(148500, 10, 4, dp_bw::kRbr, b) == NvEvoStatus::Ok && b == 10);
  // 270 MHz on RBR x4: 8 bpc needs 810,000, 6 bpc 607,500 of 648,000; 297 MHz needs 668,250 even at 6 bpc.
  CHECK(nv_evo_dp_choose_bpc(270000, 10, 4, dp_bw::kRbr, b) == NvEvoStatus::Ok && b == 6);
  CHECK(nv_evo_dp_choose_bpc(297000, 10, 4, dp_bw::kRbr, b) == NvEvoStatus::NoSpace);
  // An odd maximum is taken down to the even one below.
  CHECK(nv_evo_dp_choose_bpc(148500, 9, 4, dp_bw::kHbr, b) == NvEvoStatus::Ok && b == 8);
  CHECK(nv_evo_dp_choose_bpc(148500, 5, 4, dp_bw::kHbr, b) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dp_choose_bpc(148500, 8, 3, dp_bw::kHbr, b) == NvEvoStatus::BadArgument);
  CHECK(nv_evo_dp_choose_bpc(148500, 8, 4, 0x07, b) == NvEvoStatus::BadArgument);
}

void sst_math() {
  NvEvoDpSst s;
  NvEvoDpSstInput in;
  // 1080p60, 24 bpp, HBR x4, enhanced framing: ratio_f = 41250, wm = 2 + (150000 + 1551000) / 100000 = 19, raised to the limit 20;
  // blank_bits = 192 + 96 = 288, link clocks 900000 / 100000 -> MinHBlank = 16; h = (280 - 16) * 270e6 / 148.5e6 - 1 - 3 - 3 = 473;
  // v = 1880 * 270e6 / 148.5e6 - 1 - 12 = 3405.
  in.pixel_hz = 148'500'000, in.bw = dp_bw::kHbr, in.lanes = 4, in.depth_bits = 24, in.enhanced_framing = true, in.h_active = 1920,
  in.h_total = 2200;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::Ok && s.watermark == 20 && s.h_symbols == 473 && s.v_symbols == 3405);
  // The increased setting (adjust 8, limit 22): HBR2 x2.
  in.bw = dp_bw::kHbr2, in.lanes = 2, in.increased = true;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::Ok && s.watermark == 26 && s.h_symbols == 953 && s.v_symbols == 6814);
  in.increased = false;
  // 4K60 at 30 bpp on HBR2 x4: wm 20, h 134, v 3835.
  in.pixel_hz = 533'250'000, in.bw = dp_bw::kHbr2, in.lanes = 4, in.depth_bits = 30, in.h_active = 3840, in.h_total = 4000;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::Ok && s.watermark == 20 && s.h_symbols == 134 && s.v_symbols == 3835);
  // 640x480 at 18 bpp on RBR x1, no enhanced framing: wm 21 (above the limit, kept), h 926, v 3820.
  in.pixel_hz = 25'175'000, in.bw = dp_bw::kRbr, in.lanes = 1, in.depth_bits = 18, in.enhanced_framing = false, in.h_active = 640,
  in.h_total = 800;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::Ok && s.watermark == 21 && s.h_symbols == 926 && s.v_symbols == 3820);
  // Pixel steering: an active width that is not a multiple of the lanes (641 on 1 lane is: none; on 2 lanes 18 bits more).
  in.h_active = 641;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::Ok && s.h_symbols == 920 && s.v_symbols == 3827);
  // Rejected modes: no bandwidth (1080p at 24 bpp on RBR x1), a horizontal blank shorter than the minimum, a narrow mode, bad input.
  in.pixel_hz = 148'500'000, in.bw = dp_bw::kRbr, in.lanes = 1, in.depth_bits = 24, in.h_active = 1920, in.h_total = 2200;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::BadArgument && s.watermark == 0);
  in.bw = dp_bw::kHbr, in.lanes = 4, in.h_total = 1930;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::BadArgument);
  in.h_active = 60, in.h_total = 200, in.pixel_hz = 5'000'000;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::BadArgument);
  in.h_active = 1920, in.h_total = 1900;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::BadArgument);
  in.h_total = 2200, in.lanes = 3;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::BadArgument);
  in.lanes = 4, in.pixel_hz = 0;
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::BadArgument);
  in.pixel_hz = ~uint64_t{0};
  CHECK(nv_evo_dp_sst(in, s) == NvEvoStatus::BadArgument);
}

void links() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  // G94, SOR 1 sublink B: 0x614b00 bit 18 for bw > 6, bit 19 cleared; DP_CTRL (+ 0x80) lanes 2, EF.
  NvEvoDpSor g94(bar, time, chip(0x94));
  bar.poke(0x614300 + 0x800, 0x00080000u);
  bar.poke(0x61c80c + 0x80 + 0x100, 0x80000000u);
  CHECK(g94.links(1, 2, dp_bw::kHbr, 2, true, false) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x614b00) == 0x00040000u && bar.peek(0x61c90c + 0x80) == (0x80000000u | 0x3u << 16 | 0x4000u));
  CHECK(g94.links(1, 2, dp_bw::kRbr, 1, false, false) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x614b00) == 0 && bar.peek(0x61c90c + 0x80) == (0x80000000u | 0x1u << 16));
  CHECK(g94.links(1, 2, dp_bw::kRbr, 1, false, true) == NvEvoStatus::BadArgument);   // no MST before GF119
  CHECK(g94.links(4, 1, dp_bw::kRbr, 1, false, false) == NvEvoStatus::BadArgument);
  CHECK(g94.links(0, 1, 0x07, 1, false, false) == NvEvoStatus::BadArgument);
  CHECK(g94.links(0, 1, dp_bw::kHbr, 3, false, false) == NvEvoStatus::BadArgument);
  CHECK(g94.links(0, 0, dp_bw::kHbr, 2, false, false) == NvEvoStatus::BadArgument);
  // GF119: 0x612300 bits 22:18 = bw, DP_CTRL with MST.
  NvEvoDpSor gf(bar, time, chip(0xd9));
  bar.poke(0x612300, 0x0000f707u);
  CHECK(gf.links(0, 1, dp_bw::kHbr2, 4, true, true) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x612300) == (0x0000f707u | 0x14u << 18) && bar.peek(0x61c10c) == (0x40000000u | 0xfu << 16 | 0x4000u));
  CHECK(time.total_delay_us() == 0);
  // TU102: the same, then 40 ms, MODE_BYPASS = 1 and DP_CTRL bits 1:0 = 1, then DP_CTRL.
  bar.clear_log();
  NvEvoDpSor tu(bar, time, chip(0x162));
  bar.poke(0x612300 + 0x1000, 0x00020000u);
  bar.poke(0x61d10c, 0x00000002u);
  CHECK(tu.links(2, 1, dp_bw::kHbr3, 4, true, false) == NvEvoStatus::Ok);
  CHECK(time.total_delay_us() == 40000);
  CHECK(bar.wrote_in_order({{0x613300, 0x00020000u | 0x1eu << 18}, {0x613300, 0x00010000u | 0x1eu << 18}, {0x61d10c, 0x1u},
                            {0x61d10c, 0x1u | 0xfu << 16 | 0x4000u}}));
  // GA102: rate codes; an eDP rate.
  NvEvoDpSor ga(bar, time, chip(0x172));
  CHECK(ga.links(0, 1, dp_bw::kEdp324, 2, false, false) == NvEvoStatus::Ok && (bar.peek(0x612300) & 0x007c0000u) == 0x180000u);
  CHECK(ga.links(0, 1, dp_bw::kHbr, 2, false, false) == NvEvoStatus::Ok && (bar.peek(0x612300) & 0x007c0000u) == 0x040000u);
  CHECK(ga.links(0, 1, dp_bw::kHbr3, 2, false, false) == NvEvoStatus::Ok && (bar.peek(0x612300) & 0x007c0000u) == 0x0c0000u);
  CHECK(ga.links(0, 1, dp_bw::kEdp432, 2, false, false) == NvEvoStatus::Ok && (bar.peek(0x612300) & 0x007c0000u) == 0x1c0000u);
  // No DP (NV50) and GSP-RM.
  NvEvoDpSor nv50(bar, time, chip(0x50));
  CHECK(nv50.links(0, 1, dp_bw::kHbr, 1, false, false) == NvEvoStatus::Unsupported);
  NvEvoDpSor gsp(bar, time, chip(0x172), true);
  bar.clear_log();
  CHECK(gsp.links(0, 1, dp_bw::kHbr, 1, false, false) == NvEvoStatus::GspOwned && bar.writes().empty());
}

void power() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  // G94 lane map 2, 1, 0, 3: two lanes are physical 2 and 1. The mask is the sublink's register, the trigger the SOR's.
  NvEvoDpSor g94(bar, time, chip(0x94));
  CHECK(g94.physical_lanes(1) == 0x4 && g94.physical_lanes(2) == 0x6 && g94.physical_lanes(4) == 0xf);
  bar.define(0x61c834).self_clearing(0x80000000u, 2);
  bar.poke(0x61c9b0, 0x0000ff0fu);   // SOR 1 + sublink B (0x80) + 0x130
  CHECK(g94.power(1, 2, 2) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x61c9b0) == 0x0000ff06u && bar.writes_to(0x61c834) == std::vector<uint64_t>{0x80000000u});
  CHECK(g94.power(1, 2, 0) == NvEvoStatus::Ok && (bar.peek(0x61c9b0) & 0xf) == 0);
  CHECK(g94.power(1, 2, 5) == NvEvoStatus::BadArgument);
  // MCP89: 3, 2, 1, 0.
  NvEvoDpSor mcp89(bar, time, chip(0xaf));
  CHECK(mcp89.physical_lanes(1) == 0x8 && mcp89.physical_lanes(2) == 0xc);
  // GM107+: identity.
  NvEvoDpSor gm(bar, time, chip(0x117));
  CHECK(gm.physical_lanes(2) == 0x3);
  // The trigger never clears: Timeout after 2 s; all-ones: DeviceLost.
  RegisterModel stuck("bar0", 0x1000000);
  stuck.define(0x61c034).read_only(0x80000000u).reset_value(0x80000000u);
  NvEvoDpSor s(stuck, time, chip(0x117));
  const uint64_t before = time.now_us();
  CHECK(s.power(0, 1, 4) == NvEvoStatus::Timeout && time.now_us() - before >= 2'000'000);
  stuck.set_dead(true);
  CHECK(s.power(0, 1, 4) == NvEvoStatus::DeviceLost);
}

void patterns() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  // G94: DP_CTRL bits of the sublink; TPS3 and TPS4 cannot be sent.
  NvEvoDpSor g94(bar, time, chip(0x94));
  bar.poke(0x61c18c, 0x0f0f1fffu);
  CHECK(g94.pattern(0, 2, dp_pattern::kTps1) == NvEvoStatus::Ok && bar.peek(0x61c18c) == 0x010f0fffu);
  CHECK(g94.pattern(0, 2, dp_pattern::kTps2) == NvEvoStatus::Ok && bar.peek(0x61c18c) == 0x020f0fffu);
  CHECK(g94.pattern(0, 2, dp_pattern::kOff) == NvEvoStatus::Ok && bar.peek(0x61c18c) == 0x000f1fffu);
  CHECK(g94.pattern(0, 2, dp_pattern::kTps3) == NvEvoStatus::Unsupported);
  CHECK(g94.pattern(0, 2, dp_pattern::kTps4) == NvEvoStatus::Unsupported);
  CHECK(g94.pattern(0, 2, 5) == NvEvoStatus::BadArgument);
  // GF119: one byte per lane in 0x61c110 of the SOR, whatever the sublink; TPS3 yes, TPS4 no.
  NvEvoDpSor gf(bar, time, chip(0xd9));
  bar.poke(0x61c910, 0xe0e0e0e0u);
  CHECK(gf.pattern(1, 2, dp_pattern::kOff) == NvEvoStatus::Ok && bar.peek(0x61c910) == 0xf0f0f0f0u);
  CHECK(gf.pattern(1, 2, dp_pattern::kTps3) == NvEvoStatus::Ok && bar.peek(0x61c910) == 0xe3e3e3e3u);
  CHECK(gf.pattern(1, 2, dp_pattern::kTps4) == NvEvoStatus::Unsupported);
  // GM107+: sublink B uses 0x61c12c; TPS4 is 0x1b.
  NvEvoDpSor gm(bar, time, chip(0x117));
  CHECK(gm.pattern(0, 2, dp_pattern::kTps4) == NvEvoStatus::Ok && bar.peek(0x61c12c) == 0x1b1b1b1bu && bar.peek(0x61c110) == 0);
  CHECK(gm.pattern(0, 1, dp_pattern::kTps2) == NvEvoStatus::Ok && bar.peek(0x61c110) == 0x02020202u);
}

void drives() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoDpDriveLevel lv{0x22, 0x11, 0x30, 4};
  // G94: lane 0 is physical lane 2 (bits 23:16); no post-cursor2 register; TX pull-up bits 15:8, set by lane 0.
  NvEvoDpSor g94(bar, time, chip(0x94));
  bar.poke(0x61c130, 0x00000a0fu);
  CHECK(g94.drive(0, 1, 0, lv) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x61c118) == 0x00220000u && bar.peek(0x61c120) == 0x00110000u && bar.peek(0x61c13c) == 0);
  CHECK(bar.peek(0x61c130) == 0x0000040fu);   // lane 0 sets it, even lower
  // Another lane only raises it.
  lv.tx_pu = 2;
  CHECK(g94.drive(0, 1, 1, lv) == NvEvoStatus::Ok && bar.peek(0x61c130) == 0x0000040fu && bar.peek(0x61c118) == 0x00222200u);
  lv.tx_pu = 6;
  CHECK(g94.drive(0, 1, 3, lv) == NvEvoStatus::Ok && bar.peek(0x61c130) == 0x0000060fu && bar.peek(0x61c118) == 0x22222200u);
  CHECK(g94.drive(0, 1, 4, lv) == NvEvoStatus::BadArgument);
  // GF119: post-cursor2 at 0x61c13c; sublink B.
  NvEvoDpSor gf(bar, time, chip(0xd9));
  lv.tx_pu = 0x14;
  CHECK(gf.drive(0, 2, 2, lv) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x61c198) == 0x22u && bar.peek(0x61c1a0) == 0x11u && bar.peek(0x61c1bc) == 0x30u && bar.peek(0x61c1b0) == 0x1400u);
  // GM200: identity map, TX pull-up only bits 11:8 (other bits of 15:8 kept).
  NvEvoDpSor gm(bar, time, chip(0x120));
  bar.poke(0x61c930, 0x0000f30fu);
  lv.tx_pu = 0x15;
  CHECK(gm.drive(1, 1, 0, lv) == NvEvoStatus::Ok && bar.peek(0x61c930) == 0x0000f50fu && bar.peek(0x61c918) == 0x22u);
}

void per_head() {
  RegisterModel bar("bar0", 0x1000000);
  FakeDriverTime time;
  NvEvoDpSst v{19, 0x12345, 0x1234567};
  NvEvoDpSor gf(bar, time, chip(0xd9));
  CHECK(gf.sst(1, v) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x616e10) == 0x08000013u && bar.peek(0x616e20) == 0x2345 && bar.peek(0x616e24) == 0x234567);
  NvEvoDpSor gv(bar, time, chip(0x140));
  bar.poke(0x617550, 0x0400ff3fu);
  CHECK(gv.sst(2, v) == NvEvoStatus::Ok);
  CHECK(bar.peek(0x617550) == 0x0800ff13u && bar.peek(0x617568) == 0x12345 && bar.peek(0x61756c) == 0x34567);
  NvEvoDpSor g94(bar, time, chip(0x94));
  CHECK(g94.sst(0, v) == NvEvoStatus::Unsupported);
  CHECK(gf.sst(4, v) == NvEvoStatus::BadArgument);

  // Audio: GT215 per SOR (0x61c1e0), G94 none, GF119 per head (0x616618), GV100 (0x616560); bit 31 waited for.
  NvEvoDpSor gt(bar, time, chip(0xa3));
  bar.define(0x61c9e0).self_clearing(0x80000000u, 1);
  bar.poke(0x61c9e0, 0x000000f2u);
  CHECK(gt.audio(1, 0, true) == NvEvoStatus::Ok && bar.writes_to(0x61c9e0).back() == 0x800000f3u && bar.peek(0x61c9e0) == 0xf3u);
  CHECK(gt.audio(1, 0, false) == NvEvoStatus::Ok && bar.peek(0x61c9e0) == 0xf2u);
  CHECK(g94.audio(0, 0, true) == NvEvoStatus::Unsupported);
  bar.define(0x616e18).self_clearing(0x80000000u);
  CHECK(gf.audio(0, 1, true) == NvEvoStatus::Ok && bar.peek(0x616e18) == 1u);
  bar.define(0x617d60).self_clearing(0x80000000u);
  CHECK(gv.audio(0, 3, true) == NvEvoStatus::Ok && bar.peek(0x617d60) == 1u);
  bar.define(0x616560).read_only(0x80000000u).reset_value(0x80000000u);
  CHECK(gv.audio(0, 0, true) == NvEvoStatus::Timeout);

  // VCPI: GF119 to GV100 at 0x616588, TU102+ at 0x616578.
  CHECK(gf.vcpi(1, 5, 12, 0x1234, 0x1300) == NvEvoStatus::Ok && bar.peek(0x616d88) == (12u << 8 | 5u) &&
        bar.peek(0x616d8c) == 0x13001234u);
  CHECK(gv.vcpi(0, 63, 63, 1, 2) == NvEvoStatus::Ok && bar.peek(0x616588) == 0x3f3fu);
  NvEvoDpSor tu(bar, time, chip(0x162));
  CHECK(tu.vcpi(7, 1, 2, 3, 4) == NvEvoStatus::Ok && bar.peek(0x616578 + 7 * 0x800) == 0x0201u && bar.peek(0x61657c + 7 * 0x800) == 0x40003u);
  CHECK(tu.vcpi(0, 64, 1, 0, 0) == NvEvoStatus::BadArgument && tu.vcpi(0, 0, 64, 0, 0) == NvEvoStatus::BadArgument);
  CHECK(tu.vcpi(8, 0, 1, 0, 0) == NvEvoStatus::BadArgument);
  CHECK(g94.vcpi(0, 0, 1, 0, 0) == NvEvoStatus::Unsupported);
  NvEvoDpSor gsp(bar, time, chip(0x162), true);
  CHECK(gsp.vcpi(0, 0, 1, 0, 0) == NvEvoStatus::GspOwned && gsp.sst(0, v) == NvEvoStatus::GspOwned &&
        gsp.audio(0, 0, true) == NvEvoStatus::GspOwned);
}

using Bytes = std::vector<std::vector<uint8_t>>;
using Calls = std::vector<std::string>;

// A SOR, a sink and a VBIOS for one chip. The power triggers of every SOR clear when read.
struct Rig {
  explicit Rig(uint32_t chipset, bool gsp = false)
      : bar("bar0", 0x1000000), sor(bar, time, chip(chipset), gsp), trainer(sor, sink, bios, time) {
    for (uint32_t i = 0; i < 8; ++i) bar.define(0x61c034 + i * 0x800).self_clearing(0x80000000u);
    key.or_index = 0;
    key.link = 1;
  }
  NvEvoDpTrainRequest request(uint32_t bw, uint32_t lanes) const {
    NvEvoDpTrainRequest r;
    r.key = key;
    r.bw = bw;
    r.lanes = lanes;
    return r;
  }
  NvEvoDpSinkCaps caps(bool lttpr_training = true) {
    NvEvoDpSinkCaps c;
    CHECK(nv_evo_dp_read_caps(sink, lttpr_training, c) == NvEvoStatus::Ok);
    return c;
  }
  RegisterModel bar;
  FakeDriverTime time;
  nvevotest::FakeNvEvoBios bios;
  nvevotest::FakeNvEvoDpSink sink;
  NvEvoDpSor sor;
  NvEvoDpTrainer trainer;
  NvEvoDpOutputKey key;
};

void read_caps() {
  nvevotest::FakeNvEvoDpSink sink;
  NvEvoDpSinkCaps c;
  sink.caps(0x14, dp_bw::kHbr2, 0xc4, 0x81, 0x02);
  // No LTTPR field revision 1.4: nothing written, no repeaters.
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::Ok && c.lttprs == 0 && sink.writes_to(0xf0003).empty());
  CHECK(c.revision() == 0x14 && c.max_bw() == 0x14 && c.max_lanes() == 4 && c.enhanced_framing() && c.tps3() && c.tps4() &&
        c.downspread() && c.aux_rd_interval() == 2);
  // Two repeaters (one-hot 0x40): transparent, then non-transparent.
  sink.lttprs(2);
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::Ok && c.lttprs == 2 && c.lttpr[0] == 0x14);
  CHECK(sink.writes_to(0xf0003) == (Bytes{{0x55}, {0xaa}}));
  // Eight repeaters (0x01).
  sink.clear_log();
  sink.lttprs(8);
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::Ok && c.lttprs == 8);
  // A source that cannot send TPS4 leaves them transparent.
  sink.clear_log();
  CHECK(nv_evo_dp_read_caps(sink, false, c) == NvEvoStatus::Ok && c.lttprs == 0 && sink.writes_to(0xf0003) == (Bytes{{0x55}}));
  // A count with several bits set is no repeater.
  sink.clear_log();
  sink.at(0xf0002) = 0xc0;
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::Ok && c.lttprs == 0 && sink.writes_to(0xf0003) == (Bytes{{0x55}}));
  // Field revision below 1.4: left alone.
  sink.clear_log();
  sink.lttprs(1, 0x13);
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::Ok && c.lttprs == 0 && sink.writes_to(0xf0003).empty());
  // The non-transparent write fails: back to transparent, trained as one link.
  sink.lttprs(1);
  sink.clear_log();
  {
    struct FailSecond final : hardware::IDpcdAux {
      nvevotest::FakeNvEvoDpSink& s;
      uint32_t writes = 0;
      explicit FailSecond(nvevotest::FakeNvEvoDpSink& sink) : s(sink) {}
      bool dpcd_read(uint32_t a, ByteView o) override { return s.dpcd_read(a, o); }
      bool dpcd_write(uint32_t a, ConstByteView d) override { return ++writes == 2 ? false : s.dpcd_write(a, d); }
    } aux(sink);
    CHECK(nv_evo_dp_read_caps(aux, true, c) == NvEvoStatus::Ok && c.lttprs == 0);
    CHECK(sink.writes_to(0xf0003) == (Bytes{{0x55}, {0x55}}));
  }
  // An unreadable LTTPR field: no repeaters; unreadable receiver capabilities or a failed mode write: BusError.
  sink.fail_read_at_ = 0xf0000;
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::Ok && c.lttprs == 0 && c.lttpr[0] == 0 && c.max_bw() == 0x14);
  sink.fail_read_at_ = 0x000;
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::BusError && c.max_bw() == 0);
  sink.fail_read_at_ = 0xffffffffu;
  sink.fail_write_at_ = 0xf0003;
  CHECK(nv_evo_dp_read_caps(sink, true, c) == NvEvoStatus::BusError);
}

void train_basic() {
  // GM107, DPCD 1.2 sink with TPS3, HBR2 x4: clock recovery wants swing 1, equalisation pre-emphasis 1 and post-cursor2 level 2.
  Rig rig(0x117);
  rig.sink.caps(0x12, dp_bw::kHbr2, 0xc4);
  rig.sink.hop(0).need_swing = 1;
  rig.sink.hop(0).need_pre = 1;
  rig.sink.hop(0).want_pc2 = 2;
  const NvEvoDpSinkCaps caps = rig.caps();
  NvEvoDpTrainResult r;
  CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::Ok);
  CHECK(r.cr_done && r.eq_done && r.failed_hop == 0 && r.cr_loops == 2 && r.eq_loops == 2 && r.eq_pattern == dp_pattern::kTps3);
  CHECK(r.lane_set[0] == 0x09 && r.lane_set[3] == 0x09);
  CHECK(rig.trainer.lanes() == 4 && rig.trainer.bw() == dp_bw::kHbr2);
  // Scripts: disable spread (no down-spread), before training, after training.
  CHECK(rig.bios.calls_ == (Calls{"dp script3 out0 or0 link1", "dp script0 out0 or0 link1", "dp script1 out0 or0 link1"}));
  // Sink: rate and lanes with enhanced framing; patterns 1, 3, off with scrambling disabled while training; lane bytes; post-cursor2.
  CHECK(rig.sink.writes_to(0x100) == (Bytes{{0x14, 0x84}}));
  CHECK(rig.sink.writes_to(0x102) == (Bytes{{0x21}, {0x23}, {0x00}}));
  CHECK(rig.sink.writes_to(0x103) == (Bytes{{0, 0, 0, 0}, {1, 1, 1, 1}, {9, 9, 9, 9}}));
  CHECK(rig.sink.writes_to(0x10f) == (Bytes{{0x22, 0x22}}));
  CHECK(rig.sink.reads_of(0x20c) == 2);
  // Source: the last drive level (swing 1, pre-emphasis 1, post-cursor2 2 of the 4.1 table), the pattern off, lanes powered, TX pull-up.
  CHECK(rig.bar.peek(0x61c118) == 0x20202020u && rig.bar.peek(0x61c120) == 0x06060606u && rig.bar.peek(0x61c13c) == 0x20202020u);
  CHECK(rig.bar.peek(0x61c110) == 0x10101010u && rig.bar.peek(0x61c130) == 0x0000040fu);
  CHECK((rig.bar.peek(0x61c10c) & 0x401f4000u) == 0x000f4000u && (rig.bar.peek(0x612300) & 0x007c0000u) == 0x14u << 18);
  // Delays: AUX_RD_INTERVAL 0, so 100 us per clock-recovery round and 400 us per equalisation round.
  CHECK(rig.time.total_delay_us() == 2 * 100 + 2 * 400);
}

void train_patterns() {
  // DPCD 1.4 sink with TPS4 and down-spread on GM107: TPS4 (written 7), no post-cursor2 without TPS3, the enable-spread script.
  {
    Rig rig(0x117);
    rig.sink.caps(0x14, dp_bw::kHbr2, 0x84, 0x81, 0x03);
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr, 2), r) == NvEvoStatus::Ok && r.eq_pattern == dp_pattern::kTps4);
    CHECK(rig.sink.writes_to(0x102) == (Bytes{{0x21}, {0x27}, {0x00}}) && rig.sink.writes_to(0x10f).empty());
    CHECK(rig.bios.called("dp script2 out0 or0 link1") && !rig.bios.called("dp script3 out0 or0 link1"));
    CHECK(rig.bar.writes_to(0x61c110) == (std::vector<uint64_t>{0x01010101u, 0x1b1b1b1bu, 0x10101010u}));
    // DPCD 1.4: clock recovery waits 100 us whatever AUX_RD_INTERVAL says; equalisation 3 * 4 ms.
    CHECK(rig.time.total_delay_us() == 100 + 12000);
  }
  // DPCD 1.2 sink: clock recovery waits AUX_RD_INTERVAL * 4 ms too.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr, 0x82, 0, 0x01);
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr, 2), r) == NvEvoStatus::Ok && r.eq_pattern == dp_pattern::kTps2);
    CHECK(rig.time.total_delay_us() == 4000 + 4000);
  }
  // GK104: TPS4 masked (below 0x110); TPS3 is used.
  {
    Rig rig(0xe4);
    rig.sink.caps(0x14, dp_bw::kHbr2, 0xc4, 0x80);
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(false), rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::Ok && r.eq_pattern == dp_pattern::kTps3);
    CHECK(rig.sink.writes_to(0x102) == (Bytes{{0x21}, {0x23}, {0x00}}));
    // GK104 lane map 2, 1, 0, 3: physical lanes all four; the pattern register is the SOR's.
    CHECK(rig.bar.peek(0x61c110) == 0x10101010u && (rig.bar.peek(0x61c130) & 0xf) == 0xf);
  }
  // G94: TPS3 masked (below 0xd0); TPS2 through DP_CTRL; no post-cursor2.
  {
    Rig rig(0x94);
    rig.sink.caps(0x12, dp_bw::kHbr, 0xc2);
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(false), rig.request(dp_bw::kHbr, 2), r) == NvEvoStatus::Ok && r.eq_pattern == dp_pattern::kTps2);
    CHECK(rig.sink.writes_to(0x10f).empty());
    CHECK((rig.bar.peek(0x61c10c) & 0x0f001000u) == 0x00001000u && (rig.bar.peek(0x61c10c) & 0x001f4000u) == 0x00034000u);
    CHECK((rig.bar.peek(0x614300) & 0x000c0000u) == 0x00040000u);
  }
}

void train_failures() {
  // Clock recovery never done: swing rises 0, 1, 2, 3 (maximum reached), then abort.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    rig.sink.hop(0).cr_never = true;
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::TrainingFailed);
    CHECK(!r.cr_done && !r.eq_done && r.failed_hop == 0 && r.cr_loops == 4 && r.eq_loops == 0 && r.lane_set[0] == 0x07);
    // The pattern is turned off and the post-training script runs after a failed attempt too.
    CHECK(rig.sink.writes_to(0x102).back() == std::vector<uint8_t>{0x00} && rig.bios.called("dp script1 out0 or0 link1"));
  }
  // The sink keeps asking for the same swing: five tries at one voltage.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    rig.sink.hop(0).cr_never = true;
    rig.sink.hop(0).hold_swing = true;
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr2, 1), r) == NvEvoStatus::TrainingFailed && r.cr_loops == 5);
  }
  // Equalisation never done: six rounds.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    rig.sink.hop(0).eq_never = true;
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::TrainingFailed);
    CHECK(r.cr_done && !r.eq_done && r.cr_loops == 1 && r.eq_loops == 6);
  }
  // Clock recovery lost during equalisation: give up after that round.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    rig.sink.hop(0).lose_cr = true;
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::TrainingFailed && r.eq_loops == 1);
  }
  // AUX failures, a failing script, a stuck power trigger, GSP-RM, bad requests.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    const NvEvoDpSinkCaps caps = rig.caps();
    NvEvoDpTrainResult r;
    rig.sink.fail_write_at_ = 0x100;
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::BusError);
    rig.sink.fail_write_at_ = 0xffffffffu;
    rig.sink.fail_read_at_ = 0x202;
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::BusError);
    // A status read failing mid clock recovery leaves no training pattern on the SOR or in the sink's TRAINING_PATTERN_SET.
    CHECK(rig.bar.peek(0x61c110) == 0x10101010u && !rig.sink.writes_to(0x102).empty() && rig.sink.writes_to(0x102).back() == Bytes::value_type{0x00});
    rig.sink.fail_read_at_ = 0xffffffffu;
    rig.bios.fail_script_ = NvEvoDpScript::AfterTraining;
    rig.bios.dp_script_status_ = NvEvoStatus::Timeout;
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::Timeout);
    rig.bios.fail_script_ = NvEvoDpScript::BeforeTraining;
    rig.sink.clear_log();
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::Timeout && rig.sink.log().empty());
    rig.bios.fail_script_ = static_cast<NvEvoDpScript>(0xff);
    rig.bios.has_dp_ = false;
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::NotFound);
    rig.bios.has_dp_ = true;
    CHECK(rig.trainer.train(caps, rig.request(0x07, 4), r) == NvEvoStatus::BadArgument);
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr, 3), r) == NvEvoStatus::BadArgument);
    NvEvoDpTrainRequest q = rig.request(dp_bw::kHbr, 4);
    q.rate_index = 8;
    CHECK(rig.trainer.train(caps, q, r) == NvEvoStatus::BadArgument);
    NvEvoDpSinkCaps many = caps;
    many.lttprs = 9;
    CHECK(rig.trainer.train(many, rig.request(dp_bw::kHbr, 4), r) == NvEvoStatus::BadArgument);
    rig.bar.define(0x61c034).self_clearing(0).read_only(0x80000000u).reset_value(0x80000000u);   // the trigger never clears
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::Timeout);
  }
  {
    Rig rig(0x172, true);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    NvEvoDpTrainResult r;
    rig.bar.clear_log();
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr2, 4), r) == NvEvoStatus::GspOwned && rig.bar.writes().empty());
  }
}

void train_rates() {
  // Indexed eDP rate and post-LT adjust: LINK_BW_SET 0, LANE_COUNT_SET | 0x20, LINK_RATE_SET bits 2:0.
  {
    Rig rig(0x117);
    rig.sink.caps(0x14, dp_bw::kHbr2, 0x84);
    rig.sink.at(0x115) = 0xf8;
    NvEvoDpTrainRequest q = rig.request(dp_bw::kHbr, 2);
    q.rate_index = 2;
    q.post_lt_adjust = true;
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), q, r) == NvEvoStatus::Ok);
    CHECK(rig.sink.writes_to(0x100) == (Bytes{{0x00, 0xa2}}) && rig.sink.writes_to(0x115) == (Bytes{{0xfa}}));
  }
  // GA102: script 0 is a rate list (run per rate, not before training), then the link-compare list (version 0x30+: bw codes).
  {
    Rig rig(0x172);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    rig.bios.script0_rates_ = {{0x1e, 0x100}, {0x14, 0x200}, {0x0a, 0x300}, {0x06, 0x400}};
    rig.bios.link_compare_ = {{0x14, 0x500}, {0x06, 0x600}};
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr, 4), r) == NvEvoStatus::Ok);
    CHECK(rig.bios.calls_ == (Calls{"dp script3 out0 or0 link1", "script 0x0300 or0 link1", "script 0x0600 or0 link1",
                                    "dp script1 out0 or0 link1"}));
    // GA102 LINK_SPEED code 1 for HBR, the TU102 40 ms and MODE_BYPASS.
    CHECK((rig.bar.peek(0x612300) & 0x007f0000u) == (0x040000u | 0x010000u) && rig.time.total_delay_us() >= 40000);
  }
  // DP table below 0x30: rates in 10 kHz units against bw * 2700; a rate below every entry runs nothing.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    rig.bios.dp_info_.version = 0x21;
    rig.bios.link_compare_ = {{54000, 0x700}, {27000, 0x800}, {16200, 0x900}};
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr, 4), r) == NvEvoStatus::Ok && rig.bios.called("script 0x0800 or0 link1"));
    CHECK(!rig.bios.called("script 0x0700 or0 link1") && !rig.bios.called("script 0x0900 or0 link1"));
    rig.bios.calls_.clear();
    rig.bios.link_compare_ = {{54000, 0x700}};
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kRbr, 4), r) == NvEvoStatus::Ok);
    CHECK(rig.bios.calls_ == (Calls{"dp script3 out0 or0 link1", "dp script0 out0 or0 link1", "dp script1 out0 or0 link1"}));
  }
}

void train_lttprs() {
  // Two repeaters on GM107: LTTPR 2, then 1, then the sink. Repeaters equalise with TPS4 at their own interval; only the hop next to
  // the source (LTTPR 2) programs the SOR's drive levels.
  {
    Rig rig(0x117);
    rig.sink.caps(0x14, dp_bw::kHbr2, 0x82);
    rig.sink.lttprs(2);
    rig.sink.at(0xf0070) = 0x01;   // LTTPR 2's AUX_RD_INTERVAL: 4 ms
    rig.sink.hop(2).need_swing = 1;
    const NvEvoDpSinkCaps caps = rig.caps();
    CHECK(caps.lttprs == 2);
    rig.sink.clear_log();
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 2), r) == NvEvoStatus::Ok && r.cr_loops == 4 && r.eq_loops == 3);
    CHECK(rig.sink.writes_to(0xf0060) == (Bytes{{0x21}, {0x27}, {0x00}}) && rig.sink.writes_to(0xf0010) == (Bytes{{0x21}, {0x27}, {0x00}}));
    CHECK(rig.sink.writes_to(0x102) == (Bytes{{0x21}, {0x22}, {0x00}}) && r.eq_pattern == dp_pattern::kTps2);
    CHECK(rig.sink.writes_to(0xf0061) == (Bytes{{0, 0, 0, 0}, {1, 1, 0, 0}}));
    // The order: every write to LTTPR 2 before LTTPR 1, every write to LTTPR 1 before the sink.
    uint32_t last2 = 0, first1 = ~0u, last1 = 0, first0 = ~0u;
    for (uint32_t i = 0; i < rig.sink.log().size(); ++i) {
      const auto& a = rig.sink.log()[i];
      if (!a.write) continue;
      if (a.address == 0xf0060) last2 = i;
      if (a.address == 0xf0010) first1 = first1 == ~0u ? i : first1, last1 = i;
      if (a.address == 0x102) first0 = first0 == ~0u ? i : first0;
    }
    CHECK(last2 < first1 && last1 < first0);
    // Two lanes, two clock-recovery rounds at LTTPR 2: four drive writes, none for LTTPR 1 or the sink.
    CHECK(rig.bar.writes_to(0x61c118).size() == 4);
    // 2 x 100 + 4000 (LTTPR 2), 100 + 400 (LTTPR 1), 100 + 400 (sink).
    CHECK(rig.time.total_delay_us() == 5200);
  }
  // LTTPR 1 fails: the sink is never trained.
  {
    Rig rig(0x117);
    rig.sink.caps(0x14, dp_bw::kHbr2, 0x82);
    rig.sink.lttprs(2);
    rig.sink.hop(1).cr_never = true;
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(rig.caps(), rig.request(dp_bw::kHbr2, 2), r) == NvEvoStatus::TrainingFailed && r.failed_hop == 1);
    CHECK(rig.sink.writes_to(0x102).empty() && rig.sink.writes_to(0xf0010).back() == std::vector<uint8_t>{0x00});
  }
  // A source without TPS4 cannot train a repeater.
  {
    Rig rig(0xe4);
    rig.sink.caps(0x14, dp_bw::kHbr2, 0x82);
    NvEvoDpSinkCaps caps = rig.caps(false);
    caps.lttprs = 1;
    NvEvoDpTrainResult r;
    CHECK(rig.trainer.train(caps, rig.request(dp_bw::kHbr2, 2), r) == NvEvoStatus::Unsupported);
  }
}

void enable_disable() {
  // 1080p60 with a 10 bpc sink on HBR2 x4, DCB limit HBR: HBR x4 first, 10 bpc, DP_A.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr2, 0x84);
    NvEvoDpEnableRequest q;
    q.key = rig.key;
    q.dcb_max_bw = dp_bw::kHbr;
    q.pixel_khz = 148500;
    q.sink_max_bpc = 10;
    NvEvoDpEnableResult e;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::Ok);
    CHECK(e.bw == dp_bw::kHbr && e.lanes == 4 && e.bpc == 10 && e.depth == 6 && e.protocol == sor_protocol::kDpA && e.attempts == 1);
    CHECK(rig.trainer.lanes() == 4 && e.caps.max_bw() == dp_bw::kHbr2);
    // Disable: script 4, link off. First start: only a routed output without an armed head.
    rig.bios.calls_.clear();
    CHECK(rig.trainer.link_off(rig.key) == NvEvoStatus::Ok && rig.trainer.lanes() == 0 && rig.trainer.bw() == 0);
    CHECK(rig.bios.calls_ == (Calls{"dp script4 out0 or0 link1"}));
    bool ran = false;
    CHECK(rig.trainer.first_start(rig.key, true, false, ran) == NvEvoStatus::Ok && ran && rig.bios.calls_.size() == 2);
    CHECK(rig.trainer.first_start(rig.key, true, true, ran) == NvEvoStatus::Ok && !ran && rig.bios.calls_.size() == 2);
    CHECK(rig.trainer.first_start(rig.key, false, false, ran) == NvEvoStatus::Ok && !ran && rig.bios.calls_.size() == 2);
    rig.bios.fail_script_ = NvEvoDpScript::DisableTraining;
    rig.bios.dp_script_status_ = NvEvoStatus::Timeout;
    CHECK(rig.trainer.link_off(rig.key) == NvEvoStatus::Timeout && rig.trainer.lanes() == 0);
  }
  // Nothing trains: every configuration that carries the mode is tried (HBR x4, then RBR x4; the x2 and x1 ones are too slow).
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kHbr, 0x84);
    rig.sink.hop(0).cr_never = true;
    NvEvoDpEnableRequest q;
    q.key = rig.key;
    q.pixel_khz = 148500;
    q.sink_max_bpc = 10;
    NvEvoDpEnableResult e;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::TrainingFailed && e.attempts == 2 && rig.trainer.lanes() == 0);
    CHECK(rig.sink.writes_to(0x100) == (Bytes{{0x0a, 0x84}, {0x06, 0x84}}) && e.bw == 0);
  }
  // Repeaters limit the link (HBR x2), sublink B gives DP_B and the B pattern register; 8 bpc.
  {
    Rig rig(0x117);
    rig.key.link = 2;
    rig.sink.caps(0x14, dp_bw::kHbr2, 0x84);
    rig.sink.lttprs(1, 0x14, dp_bw::kHbr, 2);
    NvEvoDpEnableRequest q;
    q.key = rig.key;
    q.pixel_khz = 100000;
    q.sink_max_bpc = 8;
    NvEvoDpEnableResult e;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::Ok);
    CHECK(e.bw == dp_bw::kHbr && e.lanes == 2 && e.bpc == 8 && e.depth == 5 && e.protocol == sor_protocol::kDpB && e.caps.lttprs == 1);
    CHECK(rig.bar.peek(0x61c12c) == 0x10101010u && rig.bar.writes_to(0x61c110).empty() && (rig.bar.peek(0x61c1b0) & 0xf) == 0x3);
  }
  // eDP: the panel is powered first (300 ms); a board without a PANEL_POWER line still trains.
  {
    Rig rig(0x117);
    rig.sink.caps(0x14, dp_bw::kHbr, 0x82);
    NvEvoGpio gpio(rig.bar, chip(0x117));
    NvEvoPanelPower panel(gpio, rig.bios, rig.time);
    NvEvoDpEnableRequest q;
    q.key = rig.key;
    q.pixel_khz = 70000;
    q.edp = true;
    NvEvoDpEnableResult e;
    CHECK(rig.trainer.enable(q, &panel, e) == NvEvoStatus::Ok && !panel.driver_turned_on() && rig.time.total_delay_us() < 300000);
    rig.bios.gpio(3, gpio_function::kPanelPower, 0, 1);
    CHECK(rig.trainer.enable(q, &panel, e) == NvEvoStatus::Ok && panel.driver_turned_on() && rig.time.total_delay_us() >= 300000);
  }
  // No configuration carries the mode, a bad request, unreadable capabilities, an AUX failure while training.
  {
    Rig rig(0x117);
    rig.sink.caps(0x12, dp_bw::kRbr, 0x81);
    NvEvoDpEnableRequest q;
    q.key = rig.key;
    q.pixel_khz = 2'000'000;
    NvEvoDpEnableResult e;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::NoSpace && e.attempts == 0);
    rig.sink.caps(0x12, 0x00, 0x81);
    q.pixel_khz = 25175;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::NoSpace);
    rig.sink.caps(0x12, dp_bw::kHbr, 0x84);
    q.pixel_khz = 0;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::BadArgument);
    q.pixel_khz = 148500;
    q.sink_max_bpc = 4;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::BadArgument);
    q.sink_max_bpc = 8;
    rig.sink.fail_read_at_ = 0x000;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::BusError);
    rig.sink.fail_read_at_ = 0xffffffffu;
    rig.sink.fail_write_at_ = 0x100;
    CHECK(rig.trainer.enable(q, nullptr, e) == NvEvoStatus::BusError && e.attempts == 1);
  }
}

}  // namespace

int main() {
  clamp();
  bpc();
  sst_math();
  links();
  power();
  patterns();
  drives();
  per_head();
  read_caps();
  train_basic();
  train_patterns();
  train_failures();
  train_rates();
  train_lttprs();
  enable_disable();
  if (g_failed) {
    printf("NvEvoDpTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("NvEvoDpTest: all passed\n");
  return 0;
}
