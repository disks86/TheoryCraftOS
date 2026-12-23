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

// The resource manager (DisplayMdpDpu.md 12.8, 5.12) and the core clock and bandwidth computation (15.1) against the generated
// catalogs: mixer pairs and their PINGPONGs/DSPPs, DSC pairs and parity, MERGE_3D of the PINGPONG pair, CWB parity, the single CDM,
// split-display CTLs, pipe choice, wide-plane splitting, all-or-nothing reservations; and the 15.1 formulas worked out by hand.
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayPerf.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayResources.hpp"

using namespace hardware::qcom_display;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

static void test_mixers() {
  const Catalog& c = *find_catalog(5, 0);   // SM8150: LM0..5 in pairs 0/1, 2/3, 4/5; LM4/5 without DSPP
  ResourceManager rm(c);
  DisplayResources a, b, d;
  ResourceRequest single;
  CHECK(rm.reserve(0, single, &a) == RmError::None);
  CHECK(a.ctl == 0 && a.mixers == 1 && a.lm[0] == 0 && a.pingpong[0] == 0 && a.dspp[0] == kNoBlock && a.merge_3d == kNoBlock && !a.cdm);
  CHECK(rm.lm_owner(0) == 0 && rm.holds_anything(0));
  // A display holding blocks must release first.
  CHECK(rm.reserve(0, single, &d) == RmError::BadArgument);
  // Dual mixer with MERGE_3D and DSPP: the next free pair whose peer has a higher index (LM0 is taken, LM1's pair LM0 is lower).
  ResourceRequest dual;
  dual.mixers = 2, dual.merge_3d = true, dual.dspp = true;
  CHECK(rm.reserve(1, dual, &b) == RmError::None);
  CHECK(b.ctl == 1 && b.lm[0] == 2 && b.lm[1] == 3 && b.pingpong[0] == 2 && b.pingpong[1] == 3 && b.dspp[0] == 2 && b.dspp[1] == 3 && b.merge_3d == 1);
  // LM4/5 have no DSPP: a third display asking for colour management finds no usable pair.
  CHECK(rm.reserve(2, dual, &d) == RmError::Busy && !rm.holds_anything(2));
  dual.dspp = false;
  CHECK(rm.reserve(2, dual, &d) == RmError::None && d.lm[0] == 4 && d.lm[1] == 5 && d.merge_3d == 2);
  // LM1 is still free for a single-mixer display; then nothing is left.
  CHECK(rm.reserve(3, single, &d) == RmError::None && d.lm[0] == 1 && d.pingpong[0] == 1 && d.ctl == 3);
  CHECK(rm.reserve(5, single, &d) == RmError::Busy && !rm.holds_anything(5));
  // Release and reuse.
  rm.release(1);
  CHECK(!rm.holds_anything(1) && rm.lm_owner(2) == ResourceManager::kNoOwner);
  CHECK(rm.reserve(5, single, &d) == RmError::None && d.lm[0] == 2 && d.ctl == 1);   // the first free LM and CTL
  // Bad shapes.
  ResourceRequest bad;
  bad.mixers = 3;
  CHECK(rm.reserve(4, bad, &d) == RmError::BadArgument);
  bad = ResourceRequest{}, bad.merge_3d = true;
  CHECK(rm.reserve(4, bad, &d) == RmError::BadArgument);
  bad = ResourceRequest{}, bad.dsc = 2;
  CHECK(rm.reserve(4, bad, &d) == RmError::BadArgument);
  CHECK(rm.reserve(ResourceManager::kNoOwner, single, &d) == RmError::BadArgument);
  CHECK(!rm.holds_anything(4));

  // SDM845: LM2 pairs with LM5 (PINGPONG 3, DSPP 3); no MERGE_3D blocks at all.
  const Catalog& s = *find_catalog(4, 0);
  ResourceManager rm4(s);
  ResourceRequest pair;
  pair.mixers = 2, pair.dspp = true;
  CHECK(rm4.reserve(0, pair, &a) == RmError::None && a.lm[0] == 0 && a.lm[1] == 1);
  CHECK(rm4.reserve(1, pair, &b) == RmError::None && b.lm[0] == 2 && b.lm[1] == 5 && b.pingpong[1] == 3 && b.dspp[1] == 3);
  ResourceManager rm4b(s);
  pair.merge_3d = true;
  CHECK(rm4b.reserve(0, pair, &a) == RmError::NoSuchBlock && !rm4b.holds_anything(0));
}

static void test_ctl_dsc_cwb_cdm() {
  // SDM845 (DPU 4): split display needs CTL0 or CTL1.
  const Catalog& s = *find_catalog(4, 0);
  ResourceManager rm(s);
  ResourceRequest split;
  split.split_ctl = true;
  DisplayResources a, b, d;
  CHECK(rm.reserve(0, ResourceRequest{}, &a) == RmError::None && a.ctl == 0);
  CHECK(rm.reserve(1, split, &b) == RmError::None && b.ctl == 1);
  CHECK(rm.reserve(2, split, &d) == RmError::Busy && !rm.holds_anything(2));
  // DPU >= 5 has no split-display CTL feature and needs none.
  const Catalog& c5 = *find_catalog(5, 0);
  ResourceManager rm5(c5);
  CHECK(rm5.reserve(0, split, &a) == RmError::None && a.ctl == 0);

  // DSC: two encoders in an even pair, fed by an even and an odd PINGPONG.
  ResourceRequest dsc;
  dsc.mixers = 2, dsc.dsc = 2, dsc.merge_3d = false;
  CHECK(rm5.reserve(1, dsc, &b) == RmError::None);
  CHECK(b.pingpong[0] == 2 && b.pingpong[1] == 3 && b.dsc[0] == 0 && b.dsc[1] == 1 && b.dsc_mask() == 0x3);
  // One encoder: the parity of the mixer's PINGPONG (LM1 / PINGPONG 1 -> DSC 3, DSC 1 being taken; PINGPONG 4 -> DSC 2).
  ResourceRequest one;
  one.dsc = 1;
  CHECK(rm5.reserve(2, one, &d) == RmError::None && d.pingpong[0] == 1 && d.dsc[0] == 3 && d.dsc_mask() == 0x8);
  CHECK(rm5.reserve(3, one, &d) == RmError::None && d.pingpong[0] == 4 && d.dsc[0] == 2);
  CHECK(rm5.reserve(4, one, &d) == RmError::Busy && !rm5.holds_anything(4));   // PINGPONG 5 is odd, both odd encoders taken
  // A pair with one encoder taken is skipped for the next even pair.
  ResourceManager rm5c(c5);
  CHECK(rm5c.reserve(0, one, &a) == RmError::None && a.pingpong[0] == 0 && a.dsc[0] == 0);
  CHECK(rm5c.reserve(1, dsc, &b) == RmError::None && b.pingpong[0] == 2 && b.dsc[0] == 2 && b.dsc[1] == 3);
  ResourceRequest dsc_single = one;
  CHECK(rm5c.reserve(2, dsc_single, &d) == RmError::None && d.pingpong[0] == 1 && d.dsc[0] == 1);
  // Every encoder taken: a further DSC display is Busy and holds nothing.
  CHECK(rm5c.reserve(3, one, &d) == RmError::Busy && !rm5c.holds_anything(3));
  // No DSC blocks on SM6150.
  const Catalog& c53 = *find_catalog(5, 3);
  ResourceManager rm53(c53);
  CHECK(c53.dsc.size() == 0 && rm53.reserve(0, one, &d) == RmError::NoSuchBlock && !rm53.holds_anything(0));

  // CDM: a single block.
  ResourceRequest cdm;
  cdm.cdm = true;
  ResourceManager rm5b(c5);
  CHECK(rm5b.reserve(0, cdm, &a) == RmError::None && a.cdm);
  CHECK(rm5b.reserve(1, cdm, &b) == RmError::Busy && !rm5b.holds_anything(1));
  rm5b.release(0);
  CHECK(rm5b.reserve(1, cdm, &b) == RmError::None);

  // CWB: odd mixers use odd muxes, even mixers even ones (DPU 10 has CWB 0..3).
  const Catalog& c10 = *find_catalog(10, 0);
  CHECK(c10.cwb.size() == 4);
  ResourceManager rm10(c10);
  ResourceRequest cwb;
  cwb.mixers = 2, cwb.cwb = true;
  CHECK(rm10.reserve(0, cwb, &a) == RmError::None && (a.cwb[0] & 1u) == (a.lm[0] & 1u) && (a.cwb[1] & 1u) == (a.lm[1] & 1u));
  CHECK(a.cwb[0] != a.cwb[1] && a.cwb_mask() == (1u << a.cwb[0] | 1u << a.cwb[1]));
  CHECK(rm10.reserve(1, cwb, &b) == RmError::None && b.cwb[0] != a.cwb[0] && b.cwb[1] != a.cwb[1]);
  CHECK(rm10.reserve(2, cwb, &d) == RmError::Busy && !rm10.holds_anything(2));
  // No CWB on SM8150.
  CHECK(rm5b.reserve(2, cwb, &d) == RmError::NoSuchBlock && !rm5b.holds_anything(2));
}

static void test_pipes() {
  const Catalog& c = *find_catalog(5, 0);   // SM8150: VIG0..3, DMA0..3 (DMA2/3 cursor-capable)
  ResourceManager rm(c);
  SsppId pipe;
  CHECK(rm.reserve_pipe(0, PipeNeeds{}, &pipe) == RmError::None && pipe == SsppId::Dma0);
  CHECK(rm.reserve_pipe(0, PipeNeeds{}, &pipe) == RmError::None && pipe == SsppId::Dma1);
  // Cursor pipes are not handed out: after DMA0/1 a plain plane gets a VIG pipe (no RGB pipes here).
  CHECK(rm.reserve_pipe(1, PipeNeeds{}, &pipe) == RmError::None && pipe == SsppId::Vig0);
  CHECK(rm.reserve_pipe(1, PipeNeeds{true, false}, &pipe) == RmError::None && pipe == SsppId::Vig1);
  CHECK(rm.reserve_pipe(1, PipeNeeds{false, true}, &pipe) == RmError::None && pipe == SsppId::Vig2);
  CHECK(rm.reserve_pipe(2, PipeNeeds{true, true}, &pipe) == RmError::None && pipe == SsppId::Vig3);
  CHECK(rm.reserve_pipe(2, PipeNeeds{true, false}, &pipe) == RmError::Busy);
  CHECK(rm.pipe_owner(SsppId::Vig3) == 2);
  // Rectangle 1 of a multirect pipe the display holds.
  CHECK(rm.reserve_second_rect(0, SsppId::Dma0) == RmError::None && rm.second_rect_taken(SsppId::Dma0));
  CHECK(rm.reserve_second_rect(0, SsppId::Dma0) == RmError::Busy);
  CHECK(rm.reserve_second_rect(1, SsppId::Dma1) == RmError::BadArgument);   // display 1 does not hold DMA1
  CHECK(rm.reserve_second_rect(1, SsppId::Vig0) == RmError::None);         // VIG pipes of SM8150 have SmartDMA too
  CHECK(rm.reserve_second_rect(0, SsppId::Rgb0) == RmError::NoSuchBlock);  // no such pipe
  rm.release_pipe(0, SsppId::Dma0);
  CHECK(rm.pipe_owner(SsppId::Dma0) == ResourceManager::kNoOwner && !rm.second_rect_taken(SsppId::Dma0));
  rm.release_pipe(1, SsppId::Dma1);   // not display 1's: ignored
  CHECK(rm.pipe_owner(SsppId::Dma1) == 0);
  rm.release(1);
  CHECK(rm.pipe_owner(SsppId::Vig0) == ResourceManager::kNoOwner && rm.pipe_owner(SsppId::Vig3) == 2);
  // MSM8998 pipes have no SmartDMA: no rectangle 1.
  const Catalog& c3 = *find_catalog(3, 0);
  ResourceManager rm3(c3);
  CHECK(rm3.reserve_pipe(0, PipeNeeds{}, &pipe) == RmError::None && pipe == SsppId::Dma0);
  CHECK(rm3.reserve_second_rect(0, SsppId::Dma0) == RmError::NoSuchBlock);
  // The first catalog (DPU 1.7) has RGB pipes with their own scaler: a scaled RGB plane prefers RGB over VIG, an unscaled one
  // takes DMA, then RGB.
  const Catalog& c17 = catalogs()[0];
  ResourceManager rm17(c17);
  CHECK(rm17.reserve_pipe(0, PipeNeeds{false, true}, &pipe) == RmError::None && pipe == SsppId::Rgb0);
  CHECK(rm17.reserve_pipe(0, PipeNeeds{true, false}, &pipe) == RmError::None && pipe == SsppId::Vig0);
}

static void test_split_plane() {
  const Catalog& c = *find_catalog(5, 0);   // max_linewidth 4096
  CHECK(c.caps->max_linewidth == 4096);
  PlaneSplit split;
  CHECK(split_plane(c, 4096, 0, 4096, 0, &split) && split.pipes == 1 && split.left_src_w == 4096);
  // Wider than a pipe: halves (an upscale 2:1 keeps the ratio on both sides).
  CHECK(split_plane(c, 5000, 0, 10000, 0, &split) && split.pipes == 2 && split.left_src_w == 2500 && split.right_src_w == 2500 &&
        split.left_dst_w == 5000 && split.right_dst_w == 5000);
  CHECK(split_plane(c, 4097, 0, 4097, 0, &split) && split.left_src_w == 2048 && split.right_src_w == 2049);
  // Crossing the mixer boundary at 1920: split there, source in proportion (downscaled 2:1).
  CHECK(split_plane(c, 2000, 1420, 1000, 1920, &split) && split.pipes == 2 && split.left_dst_w == 500 && split.right_dst_w == 500 &&
        split.left_src_w == 1000 && split.right_src_w == 1000);
  // Entirely on one side of the boundary: one pipe.
  CHECK(split_plane(c, 800, 1920, 800, 1920, &split) && split.pipes == 1);
  CHECK(split_plane(c, 800, 1120, 800, 1920, &split) && split.pipes == 1);
  // Too wide even for two pipes, empty planes.
  CHECK(!split_plane(c, 8193, 0, 8193, 0, &split) && split.pipes == 1);
  CHECK(split_plane(c, 8192, 0, 8192, 0, &split) && split.pipes == 2);
  CHECK(!split_plane(c, 0, 0, 10, 0, &split) && !split_plane(c, 10, 0, 0, 0, &split));
  // A crossing that leaves an empty source half.
  CHECK(!split_plane(c, 1, 1919, 2, 1920, &split));
}

static void test_perf() {
  const Catalog& c = *find_catalog(5, 0);   // min_prefill 24, clk 105 %, bw 120 %, max_bw_high 12800000, min_dram_ib 800000
  const PixelFormat* argb = find_format(FormatId::Argb8888, false);
  PerfMode mode{1920, 1125, 4, 5, 36, 60};
  CHECK(prefill_lines_divisor(mode, 24) == 41);
  CHECK(prefill_lines_divisor(PerfMode{1920, 1125, 20, 5, 5, 60}, 24) == 24);   // 10 not above 24, 30 not below: the minimum
  CHECK(prefill_lines_divisor(PerfMode{1920, 1125, 20, 5, 5, 60}, 31) == 30);   // the whole blanking is below the minimum
  CHECK(prefill_lines_divisor(PerfMode{1920, 1125, 10, 5, 5, 60}, 24) == 20);
  CHECK(prefill_lines_divisor(PerfMode{1920, 1080, 0, 0, 0, 60}, 24) == 0);

  const PerfFetch full{argb, 1920, 1080, 1920, 1080};
  CrtcPerf crtc;
  CHECK(compute_crtc_perf(c, mode, ArrayView<const PerfFetch>(&full, 1), true, &crtc) == PerfError::None);
  // plane_clk = 1920 * 1125 * 60 = 129.6 MHz; core = 129.6 MHz * 1.05. plane_bw = 518.4 MB/s > prefill (518.4 * 24 / 41): * 1.2.
  CHECK(crtc.core_clk_hz == 136080000ull && crtc.bw_bytes_per_s == 622080000ull && crtc.real_time);
  // Vertical downscale 2:1 doubles the clock and the bandwidth.
  const PerfFetch tall{argb, 1920, 2160, 1920, 1080};
  CHECK(compute_crtc_perf(c, mode, ArrayView<const PerfFetch>(&tall, 1), true, &crtc) == PerfError::None);
  CHECK(crtc.core_clk_hz == 259200000ull * 105 / 100 && crtc.bw_bytes_per_s == 1036800000ull * 120 / 100);
  // Prefill dominates when the blanking is short: L = 2 + 1 + 1 = 4 below 24 -> prefill = bw * 24 / 4.
  const PerfMode short_blank{1920, 1084, 1, 1, 2, 60};
  CHECK(compute_crtc_perf(c, short_blank, ArrayView<const PerfFetch>(&full, 1), true, &crtc) == PerfError::None);
  const uint64_t bw = 1920ull * 1084 * 60 * 4;
  CHECK(crtc.bw_bytes_per_s == bw * 24 / 4 * 120 / 100);
  // Two fetches add; the mode clock wins over a narrow plane.
  const PerfFetch halves[2] = {{argb, 960, 1080, 960, 1080}, {argb, 960, 1080, 960, 1080}};
  CHECK(compute_crtc_perf(c, mode, ArrayView<const PerfFetch>(halves, 2), true, &crtc) == PerfError::None);
  CHECK(crtc.core_clk_hz == 136080000ull && crtc.bw_bytes_per_s == 622080000ull);
  // No planes: the mode's pixel rate only.
  CHECK(compute_crtc_perf(c, mode, ArrayView<const PerfFetch>(), true, &crtc) == PerfError::None && crtc.core_clk_hz == 136080000ull &&
        crtc.bw_bytes_per_s == 0);
  // Bad inputs and overflow.
  const PerfFetch no_format{nullptr, 10, 10, 10, 10};
  CHECK(compute_crtc_perf(c, mode, ArrayView<const PerfFetch>(&no_format, 1), true, &crtc) == PerfError::BadArgument);
  CHECK(compute_crtc_perf(c, PerfMode{0, 1125, 0, 0, 0, 60}, ArrayView<const PerfFetch>(), true, &crtc) == PerfError::BadArgument);
  CHECK(compute_crtc_perf(c, PerfMode{1920, 1125, 0, 0, 0, 0}, ArrayView<const PerfFetch>(), true, &crtc) == PerfError::BadArgument);
  const PerfFetch huge{argb, 0xffffffffu, 0xffffffffu, 0xffffffffu, 1};
  CHECK(compute_crtc_perf(c, PerfMode{0xffffffffu, 0xffffffffu, 0, 0, 0, 0xffffffffu}, ArrayView<const PerfFetch>(&huge, 1), true, &crtc) ==
        PerfError::Overflow);

  // The vote: two real-time displays and a writeback.
  const CrtcPerf crtcs[3] = {{136080000ull, 622080000ull, true}, {300000000ull, 1000000000ull, true}, {50000000ull, 2000000000ull, false}};
  PerfVote vote;
  CHECK(compute_vote(c, ArrayView<const CrtcPerf>(crtcs, 3), 460000000ull, 2, &vote) == PerfError::None);
  CHECK(vote.core_clk_hz == 300000000ull && !vote.clock_capped && vote.peak_kbps == 800000ull);
  CHECK(vote.avg_kbps_per_path == (622080000ull + 1000000000ull + 2000000000ull) / 1000 / 2);
  CHECK(compute_vote(c, ArrayView<const CrtcPerf>(crtcs, 3), 200000000ull, 1, &vote) == PerfError::None && vote.clock_capped &&
        vote.core_clk_hz == 200000000ull);
  // Real-time bandwidth above max_bw_high (12.8 GB/s): the mode is rejected; the writeback does not count.
  const CrtcPerf heavy[2] = {{1, 12800001000ull, true}, {1, 50000000000ull, false}};
  CHECK(compute_vote(c, ArrayView<const CrtcPerf>(heavy, 1), 460000000ull, 2, &vote) == PerfError::BandwidthExceeded);
  const CrtcPerf limit[2] = {{1, 12800000999ull, true}, {1, 50000000000ull, false}};
  CHECK(compute_vote(c, ArrayView<const CrtcPerf>(limit, 2), 460000000ull, 2, &vote) == PerfError::None);
  CHECK(compute_vote(c, ArrayView<const CrtcPerf>(crtcs, 3), 460000000ull, 0, &vote) == PerfError::BadArgument);
  CHECK(compute_vote(c, ArrayView<const CrtcPerf>(crtcs, 3), 0, 2, &vote) == PerfError::BadArgument);
}

int main() {
  test_mixers();
  test_ctl_dsc_cwb_cdm();
  test_pipes();
  test_split_plane();
  test_perf();
  if (g_failed != 0) {
    printf("QcomDisplayResourcesTest: %d failed\n", g_failed);
    return 1;
  }
  printf("QcomDisplayResourcesTest: all passed\n");
  return 0;
}
