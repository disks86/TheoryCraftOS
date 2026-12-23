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

// Watermarks and plane DBUF allocation (document 12.9.1, 12.9.3, 12.9.5, 12.9.6) with values worked through by hand from the formulas:
// the plane parameters per tiling and version (block size, minimum scan lines, the k rule of blocks per line, rotation), the levels
// (method 1 / method 2 selection, the version 9 workarounds #1125 and #1126, version 30's dropped +1, version 35's method 2, the
// minimum allocation, the line limits of 12 and 13), the transition watermark (IPC, versions 9 and 10), the SAGV watermark, the pipe
// allocation (cursor at the end, the highest level that fits, the proportional shares, disabled levels with copied values, a range
// too small, the version 9/10 planar ranges, asynchronous flips on 13, the version 30 minimums), the vblank check with its prefill,
// SAGV tolerance per version, the register writes per version, WM_LINETIME, the package C-state latency, IPC, and the DBUF update
// order.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklWatermark.hpp"
#include "RegisterModel.hpp"

using namespace hardware::intel_display_skl;
using drivertest::RegisterModel;

static int g_failed = 0;
#define CHECK(...)                                                        \
  do {                                                                    \
    if (!(__VA_ARGS__)) {                                                 \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);             \
      __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED);                 \
    }                                                                     \
  } while (0)

namespace {

DisplayInfo info_for(uint16_t id, uint8_t version, uint8_t release = 0) {
  DisplayInfo info;
  const bool ok = base_capabilities(identify_pci(id), version, release, Stepping{}, &info);
  CHECK(ok);
  return info;
}

WmContext ctx_for(uint16_t id, uint8_t version, uint8_t release = 0) {
  WmContext c;
  c.info = info_for(id, version, release);
  c.latency = WmLatency{{3, 10, 20, 30, 40, 50, 60, 70}, wm_levels(c.info)};
  c.sagv_block_us = 20;
  return c;
}

constexpr uint32_t kHtotal = 2200, kRate = 148500;

WmPlaneDesc linear(uint32_t width = 1920, uint8_t cpp = 4) {
  WmPlaneDesc d;
  d.width = width;
  d.cpp = cpp;
  d.pixel_rate_khz = kRate;
  return d;
}
WmPlaneDesc tiled(WmTiling tiling, uint32_t width = 1920, uint8_t cpp = 4) {
  WmPlaneDesc d = linear(width, cpp);
  d.tiling = tiling;
  return d;
}

void test_params() {
  const WmContext tgl = ctx_for(0x9A49, 12), skl = ctx_for(0x1916, 9), icl = ctx_for(0x8A52, 11), ptl = ctx_for(0xB080, 30);
  WmParams p;
  CHECK(wm_plane_params(tgl, kHtotal, linear(), &p) == WmStatus::Ok);
  CHECK(p.block_bytes == 512 && p.bytes_per_line == 7680 && p.blocks_per_line == (16u << 16) && p.y_min_scanlines == 4 && p.linetime_us == 15);
  CHECK(!p.y_tiled && !p.x_tiled);
  // Version 9 X-tiled: no +1. Linear still has it.
  CHECK(wm_plane_params(skl, kHtotal, tiled(WmTiling::X), &p) == WmStatus::Ok && p.blocks_per_line == (15u << 16) && p.x_tiled);
  CHECK(wm_plane_params(skl, kHtotal, linear(), &p) == WmStatus::Ok && p.blocks_per_line == (16u << 16) && p.y_min_scanlines == 8);
  // Y-tiled: (ceil(bytes x lines / block) + k) / lines.
  CHECK(wm_plane_params(tgl, kHtotal, tiled(WmTiling::Y), &p) == WmStatus::Ok && p.blocks_per_line == 999424 && p.y_tile_minimum == (61u << 16));
  CHECK(wm_plane_params(skl, kHtotal, tiled(WmTiling::Y), &p) == WmStatus::Ok && p.blocks_per_line == (15u << 16) && p.y_tile_minimum == (120u << 16));
  CHECK(wm_plane_params(ptl, kHtotal, tiled(WmTiling::Tile4), &p) == WmStatus::Ok && p.blocks_per_line == (15u << 16));
  WmPlaneDesc pan = tiled(WmTiling::Tile4);
  pan.x_pan = true;
  CHECK(wm_plane_params(ptl, kHtotal, pan, &p) == WmStatus::Ok && p.blocks_per_line == 999424);
  // Yf with 1 byte per pixel on 11+: 256-byte blocks.
  CHECK(wm_plane_params(icl, kHtotal, tiled(WmTiling::Yf, 1920, 1), &p) == WmStatus::Ok && p.block_bytes == 256 &&
        p.blocks_per_line == (31u << 16) / 4u);
  CHECK(wm_plane_params(skl, kHtotal, tiled(WmTiling::Yf, 1920, 1), &p) == WmStatus::Ok && p.block_bytes == 512);
  // Rotation by 90: 16/8/4 lines for 1/2/4 bytes, doubled on 9; 8 bytes cannot be rotated.
  WmPlaneDesc rot = tiled(WmTiling::Y, 1080, 2);
  rot.rotated_90 = true;
  CHECK(wm_plane_params(tgl, kHtotal, rot, &p) == WmStatus::Ok && p.y_min_scanlines == 8);
  CHECK(wm_plane_params(skl, kHtotal, rot, &p) == WmStatus::Ok && p.y_min_scanlines == 16);
  rot.cpp = 1;
  CHECK(wm_plane_params(tgl, kHtotal, rot, &p) == WmStatus::Ok && p.y_min_scanlines == 16);
  rot.cpp = 8;
  CHECK(wm_plane_params(tgl, kHtotal, rot, &p) == WmStatus::InvalidPlane);
  // Invalid inputs.
  WmPlaneDesc bad = linear();
  bad.width = 0;
  CHECK(wm_plane_params(tgl, kHtotal, bad, &p) == WmStatus::InvalidPlane);
  bad = linear();
  bad.pixel_rate_khz = 0;
  CHECK(wm_plane_params(tgl, kHtotal, bad, &p) == WmStatus::InvalidPlane);
  CHECK(wm_plane_params(tgl, 0, linear(), &p) == WmStatus::InvalidPlane);
  bad = linear(1920, 16);
  CHECK(wm_plane_params(tgl, kHtotal, bad, &p) == WmStatus::InvalidPlane);
  // Asynchronous flips limit 13-20 only.
  WmPlaneDesc async = linear();
  async.async_flip = true;
  CHECK(wm_plane_params(ctx_for(0x46A6, 13), kHtotal, async, &p) == WmStatus::Ok && p.async_minimal);
  CHECK(wm_plane_params(tgl, kHtotal, async, &p) == WmStatus::Ok && !p.async_minimal);
  CHECK(wm_plane_params(ptl, kHtotal, async, &p) == WmStatus::Ok && !p.async_minimal);

  // Latency at use.
  WmContext kbl = ctx_for(0x5916, 9);
  kbl.ipc = true;
  CHECK(wm_plane_params(kbl, kHtotal, tiled(WmTiling::X), &p) == WmStatus::Ok && wm_level_latency(kbl, 1, p) == 10u + 4u + 15u);
  kbl.ipc = false;
  CHECK(wm_level_latency(kbl, 1, p) == 25);
  CHECK(wm_plane_params(tgl, kHtotal, tiled(WmTiling::X), &p) == WmStatus::Ok && wm_level_latency(tgl, 1, p) == 10);
  WmContext zero = tgl;
  zero.latency.us[2] = 0;
  CHECK(wm_level_latency(zero, 2, p) == 0 && wm_level_latency(tgl, 9, p) == 0);
  CHECK(wm_adjusted_rate(1000, 3840, 2160, 1920, 1080) == 4000 && wm_adjusted_rate(1000, 960, 540, 1920, 1080) == 1000);
  CHECK(wm_adjusted_rate(1000, 1921, 1080, 1920, 0) == 1001);
}

WmLevel level_for(const WmContext& c, const WmPlaneDesc& d, uint8_t level, uint32_t latency, uint32_t htotal = kHtotal) {
  WmParams p;
  const WmStatus s = wm_plane_params(c, htotal, d, &p);
  CHECK(s == WmStatus::Ok);
  return wm_compute_level(c, htotal, p, level, latency, WmLevel{});
}

void test_levels() {
  const WmContext tgl = ctx_for(0x9A49, 12), skl = ctx_for(0x1916, 9), adlp = ctx_for(0x46A6, 13);
  const WmContext ptl = ctx_for(0xB080, 30), nvl = ctx_for(0xD750, 35);
  // Method 1 below the line time.
  WmLevel l = level_for(tgl, linear(), 0, 2);
  CHECK(l.enable && l.blocks == 16 && l.lines == 1 && l.min_ddb == 19 && l.latency_us == 2);
  // Method 2 at or above it.
  l = level_for(tgl, linear(), 1, 20);
  CHECK(l.enable && l.blocks == 33 && l.lines == 2 && l.min_ddb == 38);
  // Y-tiled: at least the Y tile minimum, and the Y minimum allocation.
  l = level_for(tgl, tiled(WmTiling::Y), 1, 20);
  CHECK(l.blocks == 62 && l.lines == 4 && l.min_ddb == 123);
  // Latency 0: unusable.
  l = level_for(tgl, linear(), 1, 0);
  CHECK(!l.enable && l.min_ddb == kWmUnusable);
  // 55 lines: too many below 13, allowed on 13.
  WmPlaneDesc fast = linear();
  fast.pixel_rate_khz = 600000;
  l = level_for(tgl, fast, 3, 200);
  CHECK(!l.enable && l.min_ddb == kWmUnusable);
  l = level_for(adlp, fast, 3, 200);
  CHECK(l.enable && l.lines == 55 && l.blocks == 881 && l.min_ddb == 971);
  // Version 9: the smaller method above the line time, no +1 on method 1, no lines on level 0, WA #1126 on level 1.
  l = level_for(skl, linear(), 0, 20);
  CHECK(l.blocks == 25 && l.lines == 0 && l.min_ddb == 26);
  l = level_for(skl, linear(), 1, 20);
  CHECK(l.blocks == 26 && l.lines == 2 && l.min_ddb == 27);
  // WA #1126 monotonic rule: never below the level under it.
  {
    WmParams p;
    CHECK(wm_plane_params(skl, kHtotal, linear(), &p) == WmStatus::Ok);
    const WmLevel big{500, 9, 501, 70, true, false, false};
    l = wm_compute_level(skl, kHtotal, p, 2, 20, big);
    CHECK(l.blocks == 500 && l.lines == 9);
  }
  // WA #1125: a render-compressed Y surface's level 0 adds the Y tile minimum.
  WmPlaneDesc ccs = tiled(WmTiling::Y);
  l = level_for(skl, ccs, 0, 2);
  CHECK(l.blocks == 121 && l.min_ddb == 122);
  ccs.render_compressed = true;
  l = level_for(skl, ccs, 0, 2);
  CHECK(l.blocks == 241 && l.min_ddb == 242);
  // WA #1126 on Y: the tile minimum and the scan lines.
  l = level_for(skl, tiled(WmTiling::Y), 1, 2);
  CHECK(l.blocks == 241 && l.lines == 16 && l.min_ddb == 242);
  // Version 30: no +1; version 35: method 2 always.
  l = level_for(ptl, linear(), 1, 14);
  CHECK(l.blocks == 18 && l.lines == 2 && l.min_ddb == 21);
  l = level_for(nvl, linear(), 1, 14);
  CHECK(l.blocks == 16 && l.lines == 1 && l.min_ddb == 19);
  // A narrow plane on a short line: method 2.
  WmPlaneDesc tiny = linear(64, 1);
  l = level_for(tgl, tiny, 1, 2, 100);
  CHECK(l.enable && l.blocks == 7 && l.lines == 3);
}

void test_transition() {
  WmContext tgl = ctx_for(0x9A49, 12), glk = ctx_for(0x3184, 10), skl = ctx_for(0x1916, 9);
  WmParams p;
  CHECK(wm_plane_params(tgl, kHtotal, linear(), &p) == WmStatus::Ok);
  const WmLevel l0 = wm_compute_level(tgl, kHtotal, p, 0, 2, WmLevel{});
  CHECK(!wm_compute_transition(tgl, p, l0).enable);   // IPC off
  tgl.ipc = true;
  WmLevel t = wm_compute_transition(tgl, p, l0);
  CHECK(t.enable && t.blocks == 30 && t.lines == 0 && t.min_ddb == 31);
  CHECK(wm_plane_params(tgl, kHtotal, tiled(WmTiling::Y), &p) == WmStatus::Ok);
  const WmLevel y0 = wm_compute_level(tgl, kHtotal, p, 0, 2, WmLevel{});
  CHECK(y0.blocks == 62 && y0.min_ddb == 123);
  t = wm_compute_transition(tgl, p, y0);
  CHECK(t.blocks == 137 && t.min_ddb == 138);
  // Version 10: trans_min 14, amount 0.
  glk.ipc = true;
  CHECK(wm_plane_params(glk, kHtotal, linear(), &p) == WmStatus::Ok);
  const WmLevel g0 = wm_compute_level(glk, kHtotal, p, 0, 2, WmLevel{});
  CHECK(g0.blocks == 16 && g0.min_ddb == 17);
  t = wm_compute_transition(glk, p, g0);
  CHECK(t.enable && t.blocks == 30 && t.min_ddb == 31);
  // Never on version 9; not from an unusable level 0.
  skl.ipc = true;
  CHECK(!wm_compute_transition(skl, p, g0).enable);
  CHECK(!wm_compute_transition(tgl, p, WmLevel{}).enable);
}

WmPipeInput two_planes(uint16_t start, uint16_t end) {
  WmPipeInput in;
  in.htotal = kHtotal;
  in.pixel_rate_khz = kRate;
  in.mode_clock_khz = kRate;
  in.range = DdbRange{start, end};
  in.planes = 4;
  for (uint32_t i = 0; i < 2; ++i) {
    in.plane[i].enabled = true;
    in.plane[i].desc = linear();
    in.plane[i].data_rate = 1920u * 1080u * 4u;
  }
  return in;
}

void test_pipe_allocation() {
  const WmContext tgl = ctx_for(0x9A49, 12);
  CHECK(wm_cursor_allocation(tgl, kHtotal, kRate, 256, 1) == 32 && wm_cursor_allocation(tgl, kHtotal, kRate, 256, 3) == 19);
  // Everything fits at level 7; the rest is shared in proportion.
  WmPipeResult r;
  WmPipeInput in = two_planes(0, 2048);
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok);
  CHECK(r.level == 7 && r.plane[0].wm[7].enable && r.plane[0].wm[7].min_ddb == 91);
  CHECK(r.cursor_ddb.start == 2016 && r.cursor_ddb.end == 2048);
  CHECK(r.ddb[0].start == 0 && r.ddb[0].end == 1008 && r.ddb[1].start == 1008 && r.ddb[1].end == 2016);
  CHECK(r.ddb[2].size() == 0 && r.ddb[3].size() == 0 && !r.plane[2].enabled);
  CHECK(r.plane[0].sagv0.enable && r.plane[0].sagv0.blocks == 33 && r.sagv_ok);
  CHECK(!r.plane[0].trans.enable);   // IPC off
  // Unequal rates: shares rounded up, clamped to what is left.
  in.plane[1].data_rate = in.plane[0].data_rate * 3;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok);
  CHECK(r.ddb[0].size() == 91 + 459 && r.ddb[1].start == r.ddb[0].end && r.ddb[1].end == 2016);

  // A small range: level 1 is the highest whose minimums fit; levels above that do not fit are disabled with level 1's values.
  in = two_planes(0, 100);
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok);
  CHECK(r.level == 1 && r.ddb[0].start == 0 && r.ddb[0].end == 34 && r.ddb[1].start == 34 && r.ddb[1].end == 68);
  CHECK(r.cursor_ddb.start == 68 && r.cursor_ddb.end == 100);
  CHECK(r.plane[0].wm[1].enable && !r.plane[0].wm[2].enable && r.plane[0].wm[2].blocks == 16 && r.plane[0].wm[2].lines == 1 &&
        !r.plane[0].wm[7].enable && r.plane[0].wm[7].blocks == 16);
  CHECK(!r.plane[0].sagv0.enable && !r.sagv_ok);   // the SAGV level 0 needs 38 blocks
  // Too small for the cursor, too small for level 0.
  CHECK(wm_compute_pipe(tgl, two_planes(0, 20), &r) == WmStatus::DdbTooSmall);
  CHECK(wm_compute_pipe(tgl, two_planes(0, 60), &r) == WmStatus::DdbTooSmall);
  // A range not starting at 0 (pipe B of a split).
  CHECK(wm_compute_pipe(tgl, two_planes(1024, 2048), &r) == WmStatus::Ok && r.ddb[0].start == 1024 && r.cursor_ddb.end == 2048);
  // An invalid plane.
  in = two_planes(0, 2048);
  in.plane[1].desc.width = 0;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::InvalidPlane);
  // The cursor: its own levels, checked against its fixed range.
  in = two_planes(0, 2048);
  in.cursor_enabled = true;
  in.cursor_width = 256;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok && r.cursor.enabled && r.cursor.wm[7].enable && r.cursor.wm[7].min_ddb == 19);
  // No planes at all: nothing but the cursor range.
  WmPipeInput empty;
  empty.htotal = kHtotal, empty.pixel_rate_khz = kRate, empty.mode_clock_khz = kRate, empty.range = DdbRange{0, 512};
  CHECK(wm_compute_pipe(tgl, empty, &r) == WmStatus::Ok && r.cursor_ddb.size() == 32 && r.sagv_ok);
}

void test_pipe_variants() {
  // Asynchronous flip on 13: level 0 only for the whole pipe, no share of the rest for that plane.
  {
    const WmContext adlp = ctx_for(0x46A6, 13);
    WmPipeInput in = two_planes(0, 2048);
    in.plane[1].enabled = false;
    in.plane[0].desc.async_flip = true;
    WmPipeResult r;
    CHECK(wm_compute_pipe(adlp, in, &r) == WmStatus::Ok);
    CHECK(r.level == 0 && r.ddb[0].size() == r.plane[0].wm[0].min_ddb && !r.plane[0].wm[1].enable);
  }
  // Version 9 planar: the Y range first (PLANE_NV12_BUF_CFG), then the UV range (PLANE_BUF_CFG).
  {
    const WmContext skl = ctx_for(0x1916, 9);
    WmPipeInput in = two_planes(0, 892);
    in.plane[1].enabled = false;
    in.plane[0].planar = true;
    in.plane[0].desc = tiled(WmTiling::Y, 1920, 1);
    in.plane[0].uv = tiled(WmTiling::Y, 960, 2);
    in.plane[0].data_rate = 1920u * 1080u;
    in.plane[0].uv_data_rate = 960u * 540u * 2u;
    WmPipeResult r;
    CHECK(wm_compute_pipe(skl, in, &r) == WmStatus::Ok);
    CHECK(r.plane[0].planar && r.ddb_y[0].start == 0 && r.ddb_y[0].size() >= r.plane[0].wm[r.level].min_ddb);
    CHECK(r.ddb[0].start == r.ddb_y[0].end && r.ddb[0].size() >= r.plane[0].uv_min_ddb[r.level] && r.ddb[0].end == 892 - 32);
    RegisterModel regs("display", 0x200000);
    wm_write_plane(regs, skl, kPipeA, 0, r, false);
    CHECK(regs.peek(reg::PlaneNv12BufCfg(0, 0)) == wm_ddb_value(r.ddb_y[0]) && regs.peek(reg::PlaneBufCfg(0, 0)) == wm_ddb_value(r.ddb[0]));
    CHECK(regs.write_count() == 8 + 1 + 1 + 1);   // eight levels, transition, both buffer registers
    // A planar plane on 11+ is two hardware planes: `uv` is ignored.
    const WmContext icl = ctx_for(0x8A52, 11);
    CHECK(wm_compute_pipe(icl, in, &r) == WmStatus::Ok && !r.plane[0].planar && r.ddb_y[0].size() == 0);
  }
  // Version 30: automatic minimum allocation on level 0 and PLANE_MIN_BUF_CFG.
  {
    const WmContext ptl = ctx_for(0xB080, 30);
    WmPipeInput in = two_planes(0, 2048);
    in.cursor_enabled = true;
    in.cursor_width = 64;
    WmPipeResult r;
    CHECK(wm_compute_pipe(ptl, in, &r) == WmStatus::Ok);
    CHECK(r.plane[0].wm[0].auto_min_alloc && !r.plane[0].wm[1].auto_min_alloc && !r.cursor.wm[0].auto_min_alloc);
    CHECK(r.min_ddb[0] == r.plane[0].wm[0].min_ddb && r.min_ddb[0] != 0 && r.min_ddb[2] == 0);
    RegisterModel regs("display", 0x200000);
    wm_write_plane(regs, ptl, kPipeB, 1, r, true);
    CHECK(regs.peek(reg::PlaneMinBufCfg(1, 1)) == (0x80000000u | (uint32_t(r.min_ddb[1]) << 16)));
    CHECK((regs.peek(reg::PlaneWm(1, 1, 0)) & (1u << 29)) != 0);
    CHECK(regs.writes_to(reg::PlaneNv12BufCfg(1, 1)).empty());
  }
}

void test_vblank_and_sagv() {
  const WmContext tgl = ctx_for(0x9A49, 12);
  WmPipeInput in = two_planes(0, 2048);
  in.prefill.vblank_lines = 6;
  WmPipeResult r;
  CHECK(wm_prefill_lines(in.prefill, kRate, kHtotal, 1, 0) == 219546);
  CHECK(wm_prefill_lines(in.prefill, kRate, kHtotal, 1, 40) == 219546 + 176948);
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok);
  CHECK(r.level == 3 && r.level_limited_by_vblank && r.plane[0].wm[3].enable && !r.plane[0].wm[4].enable);
  CHECK(r.plane[0].wm[4].blocks == r.plane[0].wm[3].blocks);   // the copied values
  CHECK(r.plane[0].sagv0.enable && r.sagv_ok);
  in.prefill.vblank_lines = 4;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok && r.level == 0 && !r.plane[0].sagv0.enable && !r.sagv_ok);
  in.prefill.vblank_lines = 3;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::VblankTooShort);
  // Scalers and DSC lengthen the prefill.
  WmPrefill pf;
  pf.scalers = 2;
  pf.panel_fitter = true;
  pf.dsc = true;
  const Fixed16 base = wm_prefill_lines(WmPrefill{}, kRate, kHtotal, 1, 0);
  CHECK(wm_prefill_lines(pf, kRate, kHtotal, 1, 0) == base + 0x18000u + (8u << 16));
  pf.scaler1_adjust = 2u << 16;
  CHECK(wm_prefill_lines(pf, kRate, kHtotal, 1, 0) == base + 2u * (0x18000u + (4u << 16)) + (4u << 16));
  pf = WmPrefill{};
  pf.cdclk_adjust = 3u << 15;
  CHECK(wm_prefill_lines(pf, kRate, kHtotal, 1, 0) == base + (1u << 15));
  // Interlaced or inherited pipes and parts without SAGV never tolerate it.
  in.prefill.vblank_lines = 0;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok && r.sagv_ok);
  in.interlaced = true;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok && !r.sagv_ok);
  in.interlaced = false, in.inherited = true;
  CHECK(wm_compute_pipe(tgl, in, &r) == WmStatus::Ok && !r.sagv_ok);
  in.inherited = false;
  WmContext no_sagv = tgl;
  no_sagv.sagv_block_us = 0;
  CHECK(wm_compute_pipe(no_sagv, in, &r) == WmStatus::Ok && !r.sagv_ok && !r.plane[0].sagv0.enable);
  // Version 11: the highest level common to all planes must have a latency of at least the block time.
  WmContext icl = ctx_for(0x8A52, 11);
  icl.sagv_block_us = 10;
  CHECK(wm_compute_pipe(icl, two_planes(0, 100), &r) == WmStatus::Ok && r.level == 1 && r.sagv_ok);
  icl.sagv_block_us = 30;
  CHECK(wm_compute_pipe(icl, two_planes(0, 100), &r) == WmStatus::Ok && !r.sagv_ok);
  CHECK(wm_compute_pipe(icl, two_planes(0, 1024), &r) == WmStatus::Ok && r.sagv_ok && !r.plane[0].sagv0.enable);
  // Rocket Lake has no SAGV watermark and uses the version 11 rule.
  const WmContext rkl = ctx_for(0x4C8A, 12);
  CHECK(!wm_has_sagv_wm(rkl.info) && wm_has_sagv_wm(tgl.info));
  CHECK(wm_compute_pipe(rkl, two_planes(0, 2048), &r) == WmStatus::Ok && !r.plane[0].sagv0.enable && r.sagv_ok);
}

void test_registers() {
  CHECK(wm_level_value(WmLevel{33, 2, 38, 20, true, false, false}) == (0x80000000u | (2u << 14) | 33u));
  CHECK(wm_level_value(WmLevel{0x1FFF, 0x1FFF, 0, 0, false, true, true}) == (0x60000000u | (0x1FFFu << 14) | 0x1FFFu));
  CHECK(wm_ddb_value(DdbRange{10, 20}) == ((19u << 16) | 10u) && wm_ddb_value(DdbRange{5, 5}) == 0);
  CHECK(wm_min_buf_value(0) == 0 && wm_min_buf_value(40) == (0x80000000u | (40u << 16)));

  const WmContext tgl = ctx_for(0x9A49, 12);
  WmPipeResult r;
  CHECK(wm_compute_pipe(tgl, two_planes(0, 2048), &r) == WmStatus::Ok);
  RegisterModel regs("display", 0x200000);
  wm_write_plane(regs, tgl, kPipeB, 1, r, true);
  // Version 12 has no SAGV registers (0x70258/0x7025C are levels 6 and 7): with SAGV allowed level 0 and the transition register
  // carry the SAGV values.
  std::vector<RegisterModel::Write> want;
  for (uint32_t l = 0; l < 8; ++l) want.push_back({reg::PlaneWm(1, 1, l), wm_level_value(l == 0 ? r.plane[1].sagv0 : r.plane[1].wm[l])});
  want.push_back({reg::PlaneWmTrans(1, 1), wm_level_value(r.plane[1].sagv_trans)});
  want.push_back({reg::PlaneBufCfg(1, 1), wm_ddb_value(r.ddb[1])});
  CHECK(regs.wrote_exactly(want));
  CHECK(reg::PlaneWmSagv(1, 1) == reg::PlaneWm(1, 1, 6) && reg::PlaneWmSagvTrans(1, 1) == reg::PlaneWm(1, 1, 7));
  CHECK(regs.peek(reg::PlaneWm(1, 1, 7)) == (0x80000000u | (5u << 14) | 81u));
  CHECK(regs.peek(reg::PlaneWm(1, 1, 0)) == (0x80000000u | (2u << 14) | 33u));   // the SAGV level 0 (23 µs)
  CHECK(regs.peek(reg::PlaneBufCfg(1, 1)) == ((2015u << 16) | 1008u));
  // SAGV not allowed: the normal level 0.
  regs.clear_log();
  wm_write_plane(regs, tgl, kPipeB, 1, r, false);
  CHECK(regs.peek(reg::PlaneWm(1, 1, 0)) == wm_level_value(r.plane[1].wm[0]) && regs.write_count() == 10);
  // The cursor's set.
  regs.clear_log();
  wm_write_cursor(regs, tgl, kPipeC, r, false);
  CHECK(regs.write_count() == 10 && regs.peek(reg::CurBufCfg(2)) == ((2047u << 16) | 2016u) && regs.writes_to(reg::CurWm(2, 7)).size() == 1);
  // Meteor Lake: six levels and the hardware SAGV pair.
  const WmContext mtl = ctx_for(0x7D41, 14);
  CHECK(mtl.latency.levels == 6 && wm_has_hw_sagv_wm(mtl.info));
  CHECK(wm_compute_pipe(mtl, two_planes(0, 2048), &r) == WmStatus::Ok);
  regs.clear_log();
  wm_write_plane(regs, mtl, kPipeA, 0, r, true);
  CHECK(regs.write_count() == 6 + 1 + 2 + 1 && regs.peek(reg::PlaneWmSagv(0, 0)) == wm_level_value(r.plane[0].sagv0) &&
        regs.peek(reg::PlaneWm(0, 0, 0)) == wm_level_value(r.plane[0].wm[0]) && r.plane[0].sagv0.enable);
  wm_write_plane(regs, mtl, kPipeA, 0, r, false);
  CHECK(regs.peek(reg::PlaneWmSagv(0, 0)) == wm_level_value(r.plane[0].wm[0]));
  regs.clear_log();
  wm_write_cursor(regs, mtl, kPipeA, r, true);
  CHECK(regs.write_count() == 10 && regs.peek(reg::CurWmSagv(0)) == wm_level_value(r.cursor.sagv0));
  // DG2 (discrete 13) and Battlemage keep eight levels and the software SAGV level 0.
  CHECK(wm_levels(info_for(0x56A0, 13)) == 8 && wm_levels(info_for(0xE20B, 14, 1)) == 8 && wm_levels(info_for(0x46A6, 13)) == 6);
  // Rocket Lake has no SAGV watermark: level 0 stays even with SAGV on.
  const WmContext rkl = ctx_for(0x4C8A, 12);
  CHECK(wm_compute_pipe(rkl, two_planes(0, 2048), &r) == WmStatus::Ok);
  regs.clear_log();
  wm_write_plane(regs, rkl, kPipeA, 0, r, true);
  CHECK(regs.peek(reg::PlaneWm(0, 0, 0)) == wm_level_value(r.plane[0].wm[0]) && regs.write_count() == 10);
  // Skylake: no SAGV registers, the NV12 buffer register (0 for a packed plane).
  const WmContext skl = ctx_for(0x1916, 9);
  CHECK(wm_compute_pipe(skl, two_planes(0, 892), &r) == WmStatus::Ok);
  regs.clear_log();
  wm_write_plane(regs, skl, kPipeA, 0, r, false);
  CHECK(regs.write_count() == 8 + 1 + 1 + 1 && regs.peek(reg::PlaneNv12BufCfg(0, 0)) == 0);
  wm_write_plane(regs, skl, kPipeA, 9, r, false);   // out of range: nothing
  CHECK(regs.write_count() == 11);
}

void test_misc() {
  WmContext tgl = ctx_for(0x9A49, 12), glk = ctx_for(0x3184, 10);
  CHECK(wm_linetime_value(tgl, kHtotal, kRate) == 119 && wm_linetime_value(glk, kHtotal, kRate) == 119);
  glk.ipc = true;
  CHECK(wm_linetime_value(glk, kHtotal, kRate) == 59);
  CHECK(wm_linetime_value(tgl, 8000, 1000) == 0x1FF && wm_linetime_value(tgl, kHtotal, 0) == 0);

  WmContext lnl = ctx_for(0x64A0, 20);
  lnl.latency = WmLatency{{2, 10, 20, 30, 0, 0, 0, 0}, 6};
  CHECK(wm_pkgc_latency_value(lnl, 14, false, 0) == 42);
  CHECK(wm_pkgc_latency_value(lnl, 14, false, 15) == 56);   // the wake time folded in on 20-30
  CHECK(wm_pkgc_latency_value(lnl, 14, true, 15) == 0x1FFF);
  CHECK(wm_pkgc_latency_value(lnl, 0, false, 0) == 0x1FFF);
  WmContext nvl = ctx_for(0xD750, 35);
  nvl.latency = lnl.latency;
  CHECK(wm_pkgc_latency_value(nvl, 14, false, 15) == ((15u << 16) | 42u));
  nvl.latency = WmLatency{{6, 0, 0, 0, 0, 0, 0, 0}, 6};
  CHECK(wm_pkgc_latency_value(nvl, 14, false, 15) == 0x1FFF);
  nvl.latency = WmLatency{{6, 9000, 9000, 0, 0, 0, 0, 0}, 6};
  CHECK(wm_pkgc_latency_value(nvl, 7, false, 0) == 0x1FFF);   // capped at the field

  DramInfo sym;
  sym.symmetric = true;
  CHECK(!wm_ipc_allowed(info_for(0x1916, 9), sym) && wm_ipc_allowed(info_for(0x5916, 9), sym) && !wm_ipc_allowed(info_for(0x5916, 9), DramInfo{}));
  CHECK(wm_ipc_allowed(info_for(0x9A49, 12), DramInfo{}) && wm_ipc_allowed(info_for(0x5A84, 9), DramInfo{}));
  RegisterModel regs("display", 0x200000);
  regs.poke(reg::kDispArbCtl2, 0x40);
  wm_set_ipc(regs, true);
  CHECK(regs.peek(reg::kDispArbCtl2) == 0x48);
  wm_set_ipc(regs, false);
  CHECK(regs.peek(reg::kDispArbCtl2) == 0x40);
}

void test_update_order() {
  uint8_t order[4] = {}, count = 0;
  bool wait[4] = {};
  // A grows into B's old range: B (shrunk and moved) goes first, then a vblank, then A.
  DdbRange o1[4] = {{0, 1000}, {1000, 2000}, {}, {}};
  DdbRange n1[4] = {{0, 1500}, {1500, 2000}, {}, {}};
  CHECK(ddb_update_order(o1, n1, 3, order, wait, &count) == WmStatus::Ok && count == 2 && order[0] == 1 && order[1] == 0 && wait[0] && !wait[1]);
  // A pipe that only grows at its end is not waited for.
  DdbRange n2[4] = {{0, 1000}, {1000, 2048}, {}, {}};
  CHECK(ddb_update_order(o1, n2, 3, order, wait, &count) == WmStatus::Ok && count == 2 && order[0] == 0 && !wait[0] && !wait[1]);
  // A pipe that is not updated keeps its range and blocks overlaps with it.
  DdbRange n3[4] = {{0, 1200}, {1000, 2000}, {}, {}};
  CHECK(ddb_update_order(o1, n3, 1, order, wait, &count) == WmStatus::OrderImpossible && count == 0);
  // Swapping two ranges cannot be ordered.
  DdbRange n4[4] = {{1000, 2000}, {0, 1000}, {}, {}};
  CHECK(ddb_update_order(o1, n4, 3, order, wait, &count) == WmStatus::OrderImpossible);
  // A new pipe C enabled into freed space, after A and B shrink.
  DdbRange o5[4] = {{0, 1024}, {1024, 2048}, {}, {}};
  DdbRange n5[4] = {{0, 683}, {683, 1365}, {1365, 2048}, {}};
  CHECK(ddb_update_order(o5, n5, 7, order, wait, &count) == WmStatus::Ok && count == 3);
  CHECK(order[0] == 0 && wait[0] && order[1] == 1 && wait[1] && order[2] == 2 && !wait[2]);
  CHECK(wm_status_name(WmStatus::OrderImpossible)[0] != '?');
}

}  // namespace

int main() {
  test_params();
  test_levels();
  test_transition();
  test_pipe_allocation();
  test_pipe_variants();
  test_vblank_and_sagv();
  test_registers();
  test_misc();
  test_update_order();
  if (g_failed) {
    printf("IntelDisplaySklWatermarkTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklWatermarkTest: all passed\n");
  return 0;
}
