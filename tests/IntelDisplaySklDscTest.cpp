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

// Display Stream Compression (docs/Hardware/Intel/DisplaySkylakeAndLater.md 12.10): the source limits, the joiner bandwidth bounds,
// slice counts and engines, the parameter computation for the table path (below 13) and the computed path (13+, 4:4:4 and native
// 4:2:0) against values worked by hand from the formulas of 12.10.3, the register packing, the VESA PPS bytes and the PPS SDP, the
// engine register placement (DSC A/C with PPS 16+ after the RC block, per pipe, DSC2 on Battlemage), enable/disable, and every
// failure.
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplaySkylakeAndLater/IntelDisplaySklDsc.hpp"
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
DisplayInfo skylake() { return info_for(0x1916, 9); }
DisplayInfo ice_lake() { return info_for(0x8A52, 11); }
DisplayInfo tiger_lake() { return info_for(0x9A49, 12); }
DisplayInfo alder_lake_p() { return info_for(0x46A6, 13); }
DisplayInfo meteor_lake() { return info_for(0x7D41, 14); }
DisplayInfo battlemage() { return info_for(0xE20B, 14, 1); }

DscInput rgb_1080p(uint32_t bpp) {
  DscInput in;
  in.width = 1920;
  in.height = 1080;
  in.bpc = 8;
  in.bpp_x16 = bpp * 16;
  in.slices = 1;
  in.engines_per_pipe = 1;
  in.joined_pipes = 1;
  in.sink_minor = 2;
  in.line_buf_depth = 13;
  return in;
}

void test_source_limits() {
  CHECK(!dsc_supported(skylake()));
  CHECK(dsc_supported(ice_lake()) && dsc_supported(tiger_lake()) && dsc_supported(meteor_lake()));
  DisplayInfo fused = tiger_lake();
  fused.has_dsc = false;
  CHECK(!dsc_supported(fused) && !dsc_bpc_supported(fused, 8) && !dsc_bpp_supported(fused, 128, 16));
  CHECK(dsc_bpc_supported(ice_lake(), 8) && dsc_bpc_supported(ice_lake(), 10) && !dsc_bpc_supported(ice_lake(), 12));
  CHECK(dsc_bpc_supported(tiger_lake(), 12) && !dsc_bpc_supported(tiger_lake(), 7) && !dsc_bpc_supported(tiger_lake(), 14));
  CHECK(dsc_source_minor(alder_lake_p()) == 1 && dsc_source_minor(meteor_lake()) == 2);
  // Below 13: the VESA values 8, 10, 12, 15 only.
  const DisplayInfo tgl = tiger_lake();
  CHECK(dsc_bpp_supported(tgl, 8 * 16, 16) && dsc_bpp_supported(tgl, 10 * 16, 16) && dsc_bpp_supported(tgl, 12 * 16, 16) &&
        dsc_bpp_supported(tgl, 15 * 16, 16));
  CHECK(!dsc_bpp_supported(tgl, 9 * 16, 16) && !dsc_bpp_supported(tgl, 6 * 16, 16) && !dsc_bpp_supported(tgl, 8 * 16 + 8, 1));
  // 13: any whole bpp from 8 to 27.
  CHECK(dsc_bpp_supported(alder_lake_p(), 9 * 16, 16) && dsc_bpp_supported(alder_lake_p(), 27 * 16, 16));
  CHECK(!dsc_bpp_supported(alder_lake_p(), 28 * 16, 16) && !dsc_bpp_supported(alder_lake_p(), 9 * 16 + 8, 1));
  CHECK(!dsc_bpp_supported(ice_lake(), 24 * 16, 16) && dsc_bpp_supported(ice_lake(), 15 * 16, 16));
  // 14+: fractional in the sink's step.
  CHECK(dsc_bpp_supported(meteor_lake(), 9 * 16 + 8, 8) && !dsc_bpp_supported(meteor_lake(), 9 * 16 + 4, 8));
  CHECK(dsc_bpp_supported(meteor_lake(), 9 * 16 + 1, 1) && !dsc_bpp_supported(meteor_lake(), 9 * 16 + 1, 0));
  CHECK(!dsc_bpp_supported(meteor_lake(), 7 * 16 + 15, 1));
}

void test_joiner_bounds() {
  // Small joiner RAM: 7680 x 8 bits on 11-12, 17280 x 8 on 13+.
  CHECK(dsc_max_bpp_x16(tiger_lake(), 3840, 1, 0, 0) == 256);
  CHECK(dsc_max_bpp_x16(alder_lake_p(), 3840, 1, 0, 0) == 576);
  // Big joiner interface: 652800 x 2 x 24 x 16 / 1000000 = 501.35.
  CHECK(dsc_max_bpp_x16(alder_lake_p(), 3840, 2, 1000000, 652800) == 501);
  // 14+: 36-bit interface.
  CHECK(dsc_max_bpp_x16(meteor_lake(), 7680, 2, 2000000, 652800) == 376);
  // Ultra joiner: 4 x 72 x 512 x 16 / 7680 = 307.2.
  CHECK(dsc_max_bpp_x16(battlemage(), 7680, 4, 1000000, 652800) == 307);
  CHECK(dsc_max_bpp_x16(tiger_lake(), 0, 1, 0, 0) == 0 && dsc_max_bpp_x16(tiger_lake(), 3840, 3, 1, 1) == 0);
  CHECK(dsc_max_bpp_x16(tiger_lake(), 3840, 2, 0, 652800) == 0);
}

void test_slices() {
  DscSliceRequest q;
  q.clock_khz = 1188000;
  q.hdisplay = 3840;
  q.max_cdclk_khz = 652800;
  q.sink_slice_throughput_khz = 400000;
  q.sink_max_slice_width = 2560;
  q.sink_slice_mask = 1u << 1 | 1u << 2 | 1u << 4 | 1u << 8;
  uint32_t n = 0;
  CHECK(dsc_min_slices(q, &n) == DscStatus::Ok && n == 3);
  // Below 85 % of the CD clock, narrow: one slice.
  DscSliceRequest small = q;
  small.clock_khz = 148500;
  small.hdisplay = 1920;
  CHECK(dsc_min_slices(small, &n) == DscStatus::Ok && n == 1);
  small.clock_khz = 560000;   // 85.8 % of 652800
  small.sink_slice_throughput_khz = 1000000;
  CHECK(dsc_min_slices(small, &n) == DscStatus::Ok && n == 2);
  // eDP: the panel's maximum.
  DscSliceRequest edp = q;
  edp.edp = true;
  edp.edp_max_slices = 4;
  CHECK(dsc_min_slices(edp, &n) == DscStatus::Ok && n == 4);
  edp.edp_max_slices = 0;
  CHECK(dsc_min_slices(edp, &n) == DscStatus::BadSliceCount);
  // Branch limits and missing sink data.
  DscSliceRequest branch = q;
  branch.branch_throughput_khz = 1000000;
  CHECK(dsc_min_slices(branch, &n) == DscStatus::BranchLimit);
  branch.branch_throughput_khz = 0;
  branch.branch_max_line_width = 3000;
  CHECK(dsc_min_slices(branch, &n) == DscStatus::BranchLimit);
  DscSliceRequest none = q;
  none.sink_slice_throughput_khz = 0;
  CHECK(dsc_min_slices(none, &n) == DscStatus::BadSliceCount);

  const DisplayInfo tgl = tiger_lake(), bmg = battlemage(), mtl = meteor_lake();
  CHECK(dsc_engines_per_pipe(tgl, 1, 1) == 1 && dsc_engines_per_pipe(tgl, 2, 1) == 2 && dsc_engines_per_pipe(tgl, 4, 1) == 2);
  CHECK(dsc_engines_per_pipe(tgl, 3, 1) == 0 && dsc_engines_per_pipe(tgl, 2, 2) == 0 && dsc_engines_per_pipe(tgl, 4, 2) == 2);
  CHECK(dsc_engines_per_pipe(tgl, 8, 2) == 2 && dsc_engines_per_pipe(tgl, 6, 2) == 0 && dsc_engines_per_pipe(tgl, 0, 1) == 0);
  CHECK(dsc_engines_per_pipe(bmg, 12, 4) == 3 && dsc_engines_per_pipe(mtl, 12, 4) == 0 && dsc_engines_per_pipe(bmg, 3, 1) == 0);
  CHECK(dsc_engines_per_pipe(tgl, 4, 3) == 0);

  uint8_t engines = 0;
  CHECK(dsc_choose_slices(tgl, q, &n, &engines) == DscStatus::Ok && n == 4 && engines == 2);
  DscSliceRequest odd = q;
  odd.sink_slice_mask = 1u << 1 | 1u << 2 | 1u << 3;
  CHECK(dsc_choose_slices(tgl, odd, &n, &engines) == DscStatus::BadSliceCount && n == 0 && engines == 0);
  // A count that does not divide the width is skipped.
  DscSliceRequest width = q;
  width.hdisplay = 3000;
  width.sink_max_slice_width = 3000;
  width.sink_slice_mask = 1u << 4 | 1u << 8 | 1u << 2;
  width.clock_khz = 300000;
  CHECK(dsc_choose_slices(tgl, width, &n, &engines) == DscStatus::Ok && n == 2);
  width.sink_slice_mask = 1u << 8;
  CHECK(dsc_choose_slices(tgl, width, &n, &engines) == DscStatus::BadSliceCount);
  // Joined pipes need two slices per pipe.
  DscSliceRequest joined = q;
  joined.joined_pipes = 2;
  joined.sink_slice_mask = 1u << 2 | 1u << 4;
  CHECK(dsc_choose_slices(tgl, joined, &n, &engines) == DscStatus::Ok && n == 4 && engines == 2);

  CHECK(dsc_dp_slice_height(1080) == 108 && dsc_dp_slice_height(2160) == 108 && dsc_dp_slice_height(1200) == 120);
  CHECK(dsc_dp_slice_height(1081) == 2 && dsc_dp_slice_height(100) == 2 && dsc_dp_slice_height(108) == 108);
}

// Version 12, 8 bpp at 8 bpc: the DSC 1.1 pre-SCR set and the derived values worked by hand.
void test_table_path() {
  DscConfig c;
  CHECK(dsc_compute(tiger_lake(), rgb_1080p(8), &c) == DscStatus::Ok);
  CHECK(c.version_minor == 1 && c.bpc == 8 && c.line_buf_depth == 13 && c.convert_rgb && !c.native_420);
  CHECK(c.bits_per_pixel == 128 && c.slice_width == 1920 && c.slice_height == 108 && c.mux_word_size == 48);
  CHECK(c.initial_xmit_delay == 512 && c.first_line_bpg_offset == 12 && c.initial_offset == 6144);
  CHECK(c.flatness_min_qp == 3 && c.flatness_max_qp == 12 && c.rc_quant_incr_limit0 == 11 && c.rc_quant_incr_limit1 == 11);
  CHECK(c.rc_range[0].min_qp == 0 && c.rc_range[0].max_qp == 4 && c.rc_range[0].bpg_offset == 2);
  CHECK(c.rc_range[14].min_qp == 13 && c.rc_range[14].max_qp == 15 && c.rc_range[14].bpg_offset == -12);
  // groups 640, chunk 1920, extra mux bits 246 -> 240, initial scale 32, decrement 640 / 24.
  CHECK(c.slice_chunk_size == 1920 && c.initial_scale_value == 32 && c.scale_decrement_interval == 26);
  CHECK(c.final_offset == 4336 && c.nfl_bpg_offset == 230 && c.slice_bpg_offset == 68);
  CHECK(c.scale_increment_interval == 4257 && c.initial_dec_delay == 1216);
  CHECK(c.rc_model_size == 8192 && c.rc_edge_factor == 6 && c.rc_tgt_offset_high == 3 && c.rc_tgt_offset_low == 3);
  CHECK(c.rc_buf_thresh[0] == 14 && c.rc_buf_thresh[12] == 125 && c.rc_buf_thresh[13] == 126);
  // 10 bpp is not a pre-SCR row: the DSC 1.2 table (first-line BPG 15).
  CHECK(dsc_compute(tiger_lake(), rgb_1080p(10), &c) == DscStatus::Ok);
  CHECK(c.initial_xmit_delay == 410 && c.first_line_bpg_offset == 15 && c.initial_offset == 5632);
  CHECK(c.rc_range[11].max_qp == 10 && c.rc_range[11].bpg_offset == -10);
  // 12 bpc at 15 bpp: DSC 1.2 table.
  DscInput deep = rgb_1080p(15);
  deep.bpc = 12;
  CHECK(dsc_compute(tiger_lake(), deep, &c) == DscStatus::Ok);
  CHECK(c.mux_word_size == 64 && c.flatness_min_qp == 11 && c.rc_range[0].max_qp == 4 && c.rc_range[0].bpg_offset == 10);
  // The sink limits the line buffer and the version.
  DscInput sink = rgb_1080p(8);
  sink.line_buf_depth = 9;
  sink.sink_minor = 1;
  CHECK(dsc_compute(meteor_lake(), sink, &c) == DscStatus::Ok && c.line_buf_depth == 9 && c.version_minor == 1);
  sink.line_buf_depth = 16;
  CHECK(dsc_compute(tiger_lake(), sink, &c) == DscStatus::Ok && c.line_buf_depth == 13);
}

// Version 13 computes the rate control.
void test_computed_path() {
  DscConfig c;
  CHECK(dsc_compute(alder_lake_p(), rgb_1080p(8), &c) == DscStatus::Ok);
  CHECK(c.first_line_bpg_offset == 15 && c.initial_offset == 6144 && c.initial_xmit_delay == 512);
  CHECK(c.flatness_min_qp == 3 && c.flatness_max_qp == 12 && c.rc_quant_incr_limit0 == 11);
  // QP column 4 (8.0 bpp) of the 8 bpc tables.
  CHECK(c.rc_range[0].min_qp == 0 && c.rc_range[0].max_qp == 4 && c.rc_range[2].min_qp == 1 && c.rc_range[14].min_qp == 12);
  CHECK(c.rc_range[0].bpg_offset == 2 && c.rc_range[11].bpg_offset == -10 && c.rc_range[14].bpg_offset == -12);
  CHECK(c.nfl_bpg_offset == 288 && c.slice_bpg_offset == 68 && c.scale_increment_interval == 3563 && c.initial_dec_delay == 1456);
  // 13 bpp interpolates between the 12 and 15 bpp anchors: range 0 = 2 + ceil(8 x 1 / 3) = 5; 14 bpp: 2 + ceil(16 / 3) = 8.
  CHECK(dsc_compute(alder_lake_p(), rgb_1080p(13), &c) == DscStatus::Ok && c.rc_range[0].bpg_offset == 5);
  CHECK(c.initial_offset == 2048 && c.initial_xmit_delay == 316);
  CHECK(dsc_compute(alder_lake_p(), rgb_1080p(14), &c) == DscStatus::Ok && c.rc_range[0].bpg_offset == 8);
  CHECK(dsc_compute(alder_lake_p(), rgb_1080p(9), &c) == DscStatus::Ok && c.initial_offset == 5888);
  // Fractional bpp on 14: 9.5 bpp takes the next column.
  DscInput frac = rgb_1080p(9);
  frac.bpp_x16 = 9 * 16 + 8;
  CHECK(dsc_compute(meteor_lake(), frac, &c) == DscStatus::Ok && c.bits_per_pixel == 152);
  CHECK(c.rc_range[13].min_qp == 7 && c.rc_range[14].min_qp == 12);
  // YCbCr 4:4:4 output: no colour-space conversion, a wider clamp.
  DscInput yuv = rgb_1080p(8);
  yuv.output = DscOutput::Ycbcr444;
  CHECK(dsc_compute(alder_lake_p(), yuv, &c) == DscStatus::Ok && !c.convert_rgb && c.first_line_bpg_offset == 15);
  // A short slice: 2 x (height - 1), clamped by 3 x (3 x bpc) - 3 x bpp.
  DscInput tiny = rgb_1080p(8);
  tiny.width = 7680;
  tiny.height = 1080;
  tiny.vbt_slice_height = 4;
  tiny.slices = 2;
  tiny.engines_per_pipe = 2;
  CHECK(dsc_compute(alder_lake_p(), tiny, &c) == DscStatus::Ok && c.first_line_bpg_offset == 6 && c.slice_width == 3840);
  // A DSI DSC 1.1 panel on 13 takes the DSC 1.2 table.
  DscInput dsi = rgb_1080p(8);
  dsi.dsi = true;
  dsi.sink_minor = 1;
  dsi.line_buf_depth = 9;
  CHECK(dsc_compute(alder_lake_p(), dsi, &c) == DscStatus::Ok && c.first_line_bpg_offset == 12 && c.line_buf_depth == 9);
  CHECK(c.rc_range[10].max_qp == 10);
  dsi.bpp_x16 = 9 * 16;
  CHECK(dsc_compute(alder_lake_p(), dsi, &c) == DscStatus::NoRcParameters);
}

// Native 4:2:0 on 14: doubled bpp, halved slice width for the groups, the second-line values.
void test_native_420() {
  DscInput in = rgb_1080p(8);
  in.output = DscOutput::Ycbcr420;
  DscConfig c;
  CHECK(dsc_compute(meteor_lake(), in, &c) == DscStatus::Ok);
  CHECK(c.native_420 && !c.convert_rgb && c.bits_per_pixel == 256 && c.version_minor == 2);
  CHECK(c.initial_offset == 2048 && c.initial_xmit_delay == 256 && c.initial_scale_value == 10);
  CHECK(c.second_line_bpg_offset == 12 && c.second_line_offset_adj == 512 && c.nsl_bpg_offset == 230);
  CHECK(c.slice_chunk_size == 1920 && c.scale_decrement_interval == 160 && c.final_offset == 4336);
  CHECK(c.first_line_bpg_offset == 15 && c.nfl_bpg_offset == 288 && c.slice_bpg_offset == 379);
  CHECK(c.scale_increment_interval == 1901 && c.initial_dec_delay == 684);
  CHECK(c.rc_range[0].bpg_offset == 10 && c.rc_range[14].bpg_offset == -12);
  // 4:2:0 slices: even, at least 30000 pixels, at most 4094 lines.
  DscInput odd = in;
  odd.width = 1922;
  odd.slices = 2;
  odd.engines_per_pipe = 2;
  CHECK(dsc_compute(meteor_lake(), odd, &c) == DscStatus::SliceTooSmall);
  DscInput narrow = in;
  narrow.width = 256;
  CHECK(dsc_compute(meteor_lake(), narrow, &c) == DscStatus::SliceTooSmall);
  DscInput tall = in;
  tall.height = 4096;
  tall.vbt_slice_height = 4096;
  CHECK(dsc_compute(meteor_lake(), tall, &c) == DscStatus::SliceTooTall);
  CHECK(dsc_compute(alder_lake_p(), in, &c) == DscStatus::BadFormat);
}

void test_failures() {
  DscConfig c;
  c.bpc = 99;
  CHECK(dsc_compute(skylake(), rgb_1080p(8), &c) == DscStatus::NotSupported && c.bpc == 8);
  DscInput in = rgb_1080p(8);
  in.bpc = 12;
  CHECK(dsc_compute(ice_lake(), in, &c) == DscStatus::BadBpc);
  CHECK(dsc_compute(tiger_lake(), rgb_1080p(9), &c) == DscStatus::BadBpp);
  CHECK(dsc_compute(alder_lake_p(), rgb_1080p(28), &c) == DscStatus::BadBpp);
  // 27 bpp at 8 bpc is past the QP table.
  CHECK(dsc_compute(alder_lake_p(), rgb_1080p(27), &c) == DscStatus::NoRcParameters);
  DscInput small = rgb_1080p(8);
  small.width = 100;
  CHECK(dsc_compute(tiger_lake(), small, &c) == DscStatus::SliceTooSmall);
  DscInput tall = rgb_1080p(8);
  tall.height = 8192;
  tall.vbt_slice_height = 4096;
  CHECK(dsc_compute(tiger_lake(), tall, &c) == DscStatus::SliceTooTall);
  DscInput uneven = rgb_1080p(8);
  uneven.vbt_slice_height = 100;
  CHECK(dsc_compute(tiger_lake(), uneven, &c) == DscStatus::BadSliceCount);
  DscInput slices = rgb_1080p(8);
  slices.slices = 7;
  CHECK(dsc_compute(tiger_lake(), slices, &c) == DscStatus::BadSliceCount);
  slices.slices = 2;   // engines_per_pipe still 1
  CHECK(dsc_compute(tiger_lake(), slices, &c) == DscStatus::BadSliceCount);
  DscInput zero = rgb_1080p(8);
  zero.width = 0;
  CHECK(dsc_compute(tiger_lake(), zero, &c) == DscStatus::BadSliceCount);
  DscInput depth = rgb_1080p(8);
  depth.line_buf_depth = 7;
  CHECK(dsc_compute(tiger_lake(), depth, &c) == DscStatus::RcOutOfRange);
  // Every input combination either computes or fails cleanly (UBSan watches the arithmetic).
  const DisplayInfo parts[] = {ice_lake(), tiger_lake(), alder_lake_p(), meteor_lake(), battlemage()};
  uint32_t ok = 0;
  for (const DisplayInfo& info : parts) {
    for (uint32_t bpp_x16 = 120; bpp_x16 <= 440; bpp_x16 += 4) {
      for (uint8_t bpc : {8, 10, 12}) {
        for (uint32_t h : {2u, 8u, 64u, 108u}) {
          for (DscOutput out : {DscOutput::Rgb, DscOutput::Ycbcr444, DscOutput::Ycbcr420}) {
            DscInput x = rgb_1080p(8);
            x.bpp_x16 = bpp_x16;
            x.bpc = bpc;
            x.output = out;
            x.height = 1080 * 2;
            x.width = 3840;
            x.slices = 2;
            x.engines_per_pipe = 2;
            x.vbt_slice_height = h;
            if (dsc_compute(info, x, &c) == DscStatus::Ok) {
              ++ok;
              CHECK(c.final_offset < c.rc_model_size && c.initial_xmit_delay <= 0x3FF && c.slice_chunk_size > 0);
            }
          }
        }
      }
    }
  }
  CHECK(ok > 1000);
}

void test_registers_and_pps() {
  DscConfig c;
  CHECK(dsc_compute(tiger_lake(), rgb_1080p(8), &c) == DscStatus::Ok);
  const DscRegisters r = dsc_registers(tiger_lake(), c);
  CHECK(r.pps[0] == (1u | 1u << 4 | 8u << 8 | 13u << 12 | 1u << 17));
  CHECK(r.pps[1] == 128 && r.pps[2] == (1080u | 1920u << 16) && r.pps[3] == (108u | 1920u << 16));
  CHECK(r.pps[4] == (512u | 1216u << 16) && r.pps[5] == (4257u | 26u << 16));
  CHECK(r.pps[6] == (32u | 12u << 8 | 3u << 16 | 12u << 24) && r.pps[7] == (68u | 230u << 16));
  CHECK(r.pps[8] == (4336u | 6144u << 16) && r.pps[9] == (8192u | 6u << 16) && r.pps[10] == (11u | 11u << 8 | 3u << 16 | 3u << 20));
  CHECK(r.pps[16] == (1920u | 1u << 16 | 10u << 20) && r.pps[17] == 0 && r.pps[18] == 0);
  CHECK(r.rc_buf_thresh[0] == 0x382A1C0Eu && r.rc_buf_thresh[3] == (125u | 126u << 8));
  CHECK(r.rc_range[0] == (0x880u | 0x80u << 16));
  CHECK((r.rc_range[7] & 0xFFFFu) == (13u | 15u << 5 | 52u << 10) && (r.rc_range[7] >> 16) == 0);
  // Two engines: picture width and slices per engine.
  DscInput two = rgb_1080p(8);
  two.slices = 2;
  two.engines_per_pipe = 2;
  CHECK(dsc_compute(alder_lake_p(), two, &c) == DscStatus::Ok);
  const DscRegisters r2 = dsc_registers(alder_lake_p(), c);
  CHECK((r2.pps[2] >> 16) == 960 && ((r2.pps[16] >> 16) & 7u) == 1 && (r2.pps[3] >> 16) == 960);
  // 14+ with native 4:2:0: PPS0 bits and PPS17/18.
  DscInput yuv = rgb_1080p(8);
  yuv.output = DscOutput::Ycbcr420;
  yuv.block_prediction = true;
  CHECK(dsc_compute(meteor_lake(), yuv, &c) == DscStatus::Ok);
  const DscRegisters r3 = dsc_registers(meteor_lake(), c);
  CHECK(r3.pps[0] == (1u | 2u << 4 | 8u << 8 | 13u << 12 | 1u << 16 | 1u << 20 | 1u << 22));
  CHECK(r3.pps[1] == 256 && r3.pps[17] == 12u << 27 && r3.pps[18] == (512u | 230u << 16));

  // The VESA payload of the version 12 configuration.
  CHECK(dsc_compute(tiger_lake(), rgb_1080p(8), &c) == DscStatus::Ok);
  uint8_t pps[kDscPpsBytes];
  for (uint8_t& b : pps) b = 0xEE;
  CHECK(dsc_pps_payload(c, pps));
  CHECK(pps[0] == 0x11 && pps[1] == 0 && pps[2] == 0 && pps[3] == 0x8D && pps[4] == 0x10 && pps[5] == 0x80);
  CHECK(pps[6] == 0x04 && pps[7] == 0x38 && pps[8] == 0x07 && pps[9] == 0x80 && pps[10] == 0 && pps[11] == 108);
  CHECK(pps[14] == 0x07 && pps[15] == 0x80 && pps[16] == 0x02 && pps[17] == 0x00 && pps[18] == 0x04 && pps[19] == 0xC0);
  CHECK(pps[21] == 32 && pps[22] == 0x10 && pps[23] == 0xA1 && pps[24] == 0 && pps[25] == 26 && pps[27] == 12);
  CHECK(pps[28] == 0 && pps[29] == 230 && pps[30] == 0 && pps[31] == 68 && pps[32] == 0x18 && pps[33] == 0x00);
  CHECK(pps[34] == 0x10 && pps[35] == 0xF0 && pps[36] == 3 && pps[37] == 12 && pps[38] == 0x20 && pps[39] == 0);
  CHECK(pps[40] == 6 && pps[41] == 11 && pps[42] == 11 && pps[43] == 0x33 && pps[44] == 14 && pps[57] == 126);
  CHECK(pps[58] == 0x01 && pps[59] == 0x02 && pps[86] == 0x6B && pps[87] == 0xF4);
  bool tail_clear = true;
  for (uint32_t i = 88; i < kDscPpsBytes; ++i) tail_clear = tail_clear && pps[i] == 0;
  CHECK(tail_clear);
  uint8_t sdp[kDscPpsSdpBytes];
  CHECK(dsc_pps_sdp(c, sdp));
  CHECK(sdp[0] == 0x00 && sdp[1] == 0x10 && sdp[2] == 0x7F && sdp[3] == 0x00 && sdp[4] == 0x11 && sdp[4 + 87] == 0xF4);
  uint8_t short_buffer[kDscPpsBytes - 1];
  CHECK(!dsc_pps_payload(c, short_buffer));
  uint8_t short_sdp[kDscPpsSdpBytes - 1];
  CHECK(!dsc_pps_sdp(c, short_sdp));
  // 4:2:0 fields at bytes 88-93.
  CHECK(dsc_compute(meteor_lake(), yuv, &c) == DscStatus::Ok);
  CHECK(dsc_pps_payload(c, pps));
  CHECK(pps[0] == 0x12 && pps[4] == 0x21 && pps[5] == 0x00 && pps[88] == 0x02 && pps[89] == 12 && pps[90] == 0 && pps[91] == 230);
  CHECK(pps[92] == 0x02 && pps[93] == 0x00);
}

void test_min_cdclk() {
  DscConfig c;
  DscInput in = rgb_1080p(8);
  in.width = 3840;
  in.height = 2160;
  in.slices = 4;
  in.engines_per_pipe = 2;
  CHECK(dsc_compute(alder_lake_p(), in, &c) == DscStatus::Ok);
  // 594000 x (4400 + 56) / 4400 = 601560, over two engines.
  CHECK(dsc_min_cdclk_khz(alder_lake_p(), c, 594000, 4400, 594000) == 300780);
  CHECK(dsc_min_cdclk_khz(alder_lake_p(), c, 594000, 0, 594000) == 0);
  // Joined: also ceil(bpp) x bubbled clock / (2 x 24).
  in.width = 7680;
  in.joined_pipes = 2;
  CHECK(dsc_compute(alder_lake_p(), in, &c) == DscStatus::Ok);
  const uint32_t joined = dsc_min_cdclk_khz(alder_lake_p(), c, 2376000, 8800, 2376000);
  // bubbled 2376000 x 8856 / 8800 = 2391120: engines 4 -> 597780; interface 8 x 2391120 / 48 = 398520.
  CHECK(joined == 597780);
}

void test_engines() {
  {
    // Tiger Lake pipe B, two engines.
    RegisterModel r("dsc", 0x200000);
    IntelDisplaySklDsc dsc(r, tiger_lake());
    DscInput in = rgb_1080p(8);
    in.slices = 2;
    in.engines_per_pipe = 2;
    in.bpp_x16 = 8 * 16;
    DscConfig c;
    CHECK(dsc_compute(tiger_lake(), in, &c) == DscStatus::Ok);
    const DscRegisters v = dsc_registers(tiger_lake(), c);
    r.poke(0x78204, 0x123u);   // DSS_CTL2 right buffer depth kept
    CHECK(dsc.enable(kPipeB, kTranscoderB, c) == DscStatus::Ok);
    CHECK(r.peek(0x78270) == v.pps[0] && r.peek(0x78370) == v.pps[0] && r.peek(0x78270 + 4 * 16) == v.pps[16]);
    CHECK(r.writes_to(0x78270 + 4 * 17).empty() && r.writes_to(0x78270 + 4 * 11).empty());
    CHECK(r.peek(0x78254) == v.rc_buf_thresh[0] && r.peek(0x78260) == v.rc_buf_thresh[3] && r.peek(0x78354) == v.rc_buf_thresh[0]);
    CHECK(r.peek(0x78208) == v.rc_range[0] && r.peek(0x78224) == v.rc_range[7] && r.peek(0x78324) == v.rc_range[7]);
    CHECK(r.peek(0x78204) == (1u << 31 | 1u << 15 | 0x123u) && r.peek(0x78200) == 1u << 30);
    CHECK(dsc.enabled(kPipeB, kTranscoderB) && !dsc.enabled(kPipeC, kTranscoderC));
    // The control registers are written last.
    const auto writes = r.writes();
    CHECK(writes.size() >= 2 && writes[writes.size() - 2].offset == 0x78204 && writes.back().offset == 0x78200);
    dsc.disable(kPipeB, kTranscoderB);
    CHECK(r.peek(0x78200) == 0 && r.peek(0x78204) == 0 && !dsc.enabled(kPipeB, kTranscoderB));
    // One engine: DSC1 untouched, the small joiner bit cleared.
    r.poke(0x78400, 1u << 30 | 1u << 29);
    CHECK(dsc_compute(tiger_lake(), rgb_1080p(8), &c) == DscStatus::Ok);
    r.clear_log();
    CHECK(dsc.enable(kPipeC, kTranscoderC, c) == DscStatus::Ok);
    CHECK(r.writes_to(0x78570).empty() && r.peek(0x78400) == 1u << 29 && r.peek(0x78404) == 1u << 31);
    // Pipe A on version 12 has engines.
    CHECK(dsc.enable(kPipeA, kTranscoderA, c) == DscStatus::Ok && r.peek(0x78070) == v.pps[0]);
    CHECK(dsc.enable(9, kTranscoderA, c) == DscStatus::NoSuchPipe);
  }
  {
    // Ice Lake: eDP uses DSC A / C (PPS 16 after the RC block), pipe A and transcoder A have none.
    RegisterModel r("dsc", 0x200000);
    const DisplayInfo icl = ice_lake();
    IntelDisplaySklDsc dsc(r, icl);
    CHECK(dsc.transcoder_engines(kTranscoderEdp) && dsc.transcoder_engines(kTranscoderDsi1) && !dsc.transcoder_engines(kTranscoderB));
    CHECK(dsc.pps_offset(kPipeA, kTranscoderEdp, 0, 10) == 0x6B228 && dsc.pps_offset(kPipeA, kTranscoderEdp, 0, 16) == 0x6B270);
    CHECK(dsc.pps_offset(kPipeA, kTranscoderEdp, 1, 18) == 0x6BA78 && dsc.pps_offset(kPipeA, kTranscoderEdp, 2, 0) == IntelDisplaySklDsc::kNone);
    CHECK(dsc.pps_offset(kPipeA, kTranscoderEdp, 0, 12) == IntelDisplaySklDsc::kNone);
    CHECK(dsc.rc_buf_thresh_offset(kPipeA, kTranscoderEdp, 1, 3) == 0x6BA3C && dsc.rc_range_offset(kPipeA, kTranscoderEdp, 0, 7) == 0x6B25C);
    CHECK(dsc.rc_range_offset(kPipeA, kTranscoderEdp, 0, 8) == IntelDisplaySklDsc::kNone);
    CHECK(dsc.dss_ctl1(kPipeA, kTranscoderEdp) == 0x67400 && dsc.dss_ctl2(kPipeB, kTranscoderDsi0) == 0x67404);
    DscInput in = rgb_1080p(8);
    in.slices = 2;
    in.engines_per_pipe = 2;
    DscConfig c;
    CHECK(dsc_compute(icl, in, &c) == DscStatus::Ok);
    CHECK(dsc.enable(kPipeA, kTranscoderEdp, c) == DscStatus::Ok);
    const DscRegisters v = dsc_registers(icl, c);
    CHECK(r.peek(0x6B200) == v.pps[0] && r.peek(0x6BA00) == v.pps[0] && r.peek(0x6B270) == v.pps[16] && r.peek(0x6BA70) == v.pps[16]);
    CHECK(r.peek(0x6B230) == v.rc_buf_thresh[0] && r.peek(0x6BA5C) == v.rc_range[7]);
    CHECK(r.peek(0x67404) == (1u << 31 | 1u << 15) && r.peek(0x67400) == 1u << 30);
    dsc.disable(kPipeA, kTranscoderEdp);
    CHECK(r.peek(0x67400) == 0 && r.peek(0x67404) == 0);
    CHECK(dsc.enable(kPipeA, kTranscoderA, c) == DscStatus::NoEngine);
    CHECK(dsc.enable(kPipeB, kTranscoderA, c) == DscStatus::NoEngine);
    CHECK(dsc.enable(kPipeB, kTranscoderB, c) == DscStatus::Ok && r.peek(0x78270) == v.pps[0]);
  }
  {
    // Battlemage: three engines with the ultra joiner; DSC2 gets its PPS (it has no RC registers).
    RegisterModel r("dsc", 0x200000);
    const DisplayInfo bmg = battlemage();
    IntelDisplaySklDsc dsc(r, bmg);
    DscInput in = rgb_1080p(8);
    in.width = 7680;
    in.height = 4320;
    in.slices = 12;
    in.engines_per_pipe = 3;
    in.joined_pipes = 4;
    DscConfig c;
    CHECK(dsc_compute(bmg, in, &c) == DscStatus::Ok && c.engines() == 12);
    CHECK(dsc.enable(kPipeA, kTranscoderA, c) == DscStatus::Ok);
    const DscRegisters v = dsc_registers(bmg, c);
    CHECK((v.pps[2] >> 16) == 640 && ((v.pps[16] >> 16) & 7u) == 1);
    CHECK(r.peek(0x78870) == v.pps[0] && r.peek(0x78870 + 4 * 18) == v.pps[18] && r.peek(0x78070 + 4 * 17) == v.pps[17]);
    CHECK(r.peek(0x78004) == (1u << 31 | 1u << 30 | 1u << 23 | 1u << 15) && r.peek(0x78000) == 1u << 30);
    CHECK(dsc.pps_offset(kPipeB, kTranscoderB, 2, 0) == 0x78970 && dsc.rc_range_offset(kPipeB, kTranscoderB, 2, 0) == IntelDisplaySklDsc::kNone);
    // Not Battlemage: no third engine.
    RegisterModel r2("dsc", 0x200000);
    IntelDisplaySklDsc mtl(r2, meteor_lake());
    CHECK(mtl.enable(kPipeA, kTranscoderA, c) == DscStatus::NoEngine && r2.write_count() == 0);
  }
  {
    // A dead device and a part without DSC.
    RegisterModel r("dsc", 0x200000);
    r.set_dead(true);
    IntelDisplaySklDsc dsc(r, tiger_lake());
    DscConfig c;
    CHECK(dsc_compute(tiger_lake(), rgb_1080p(8), &c) == DscStatus::Ok);
    CHECK(dsc.enable(kPipeA, kTranscoderA, c) == DscStatus::DeviceNotAnswering && !dsc.enabled(kPipeA, kTranscoderA));
    RegisterModel r2("dsc", 0x200000);
    IntelDisplaySklDsc skl(r2, skylake());
    CHECK(skl.enable(kPipeA, kTranscoderA, c) == DscStatus::NotSupported && r2.write_count() == 0);
    DscConfig zero = c;
    zero.engines_per_pipe = 0;
    RegisterModel r3("dsc", 0x200000);
    IntelDisplaySklDsc tgl(r3, tiger_lake());
    CHECK(tgl.enable(kPipeA, kTranscoderA, zero) == DscStatus::NoEngine && r3.write_count() == 0);
  }
  for (int s = 0; s <= int(DscStatus::DeviceNotAnswering); ++s) CHECK(dsc_status_name(DscStatus(s))[0] != '?');
}

struct FakeAux final : hardware::IDpcdAux {
  uint8_t dpcd[0x200] = {};
  bool fail = false;
  uint32_t writes = 0;
  bool dpcd_read(uint32_t address, ByteView out) override {
    if (fail || address + out.size() > sizeof(dpcd)) return false;
    for (uint64_t i = 0; i < out.size(); ++i) out[i] = dpcd[address + i];
    return true;
  }
  bool dpcd_write(uint32_t address, ConstByteView data) override {
    if (fail || address + data.size() > sizeof(dpcd)) return false;
    for (uint64_t i = 0; i < data.size(); ++i) dpcd[address + i] = data[i];
    ++writes;
    return true;
  }
};

void test_sink_caps() {
  // A DSC 1.2 sink: 1, 2, 4, 8 and 16 slices, 11-bit line buffer, block prediction, 24 bpp maximum, RGB and 4:2:0, 8/10 bpc,
  // 1000 / 400 MP/s, 2560 pixel slices, 1/16 bpp steps.
  const uint8_t caps[16] = {0x01, 0x21, 0x00, 0x00, 0x2B, 0x02, 0x01, 0x80, 0x01, 0x11, 0x06, 0x2E, 0x08, 0x01, 0x00, 0x00};
  DscSinkCaps c;
  CHECK(dsc_parse_sink_caps(ConstByteView(caps), &c));
  CHECK(c.supported && c.major == 1 && c.minor == 2);
  CHECK(c.slice_mask == (1u << 1 | 1u << 2 | 1u << 4 | 1u << 8 | 1u << 16));
  CHECK(c.line_buf_depth == 11 && c.block_prediction && c.max_bpp_x16 == 384);
  CHECK(c.rgb && !c.ycbcr444 && c.native_420 && !c.native_422 && c.bpc_mask == 3);
  CHECK(c.throughput_444_khz == 1000000 && c.throughput_422_420_khz == 400000 && c.max_slice_width == 2560 && c.bpp_step_x16 == 1);
  // Line buffer code 8 means 8 bits; code 9 is reserved; increment code 4 is whole bits, 5 reserved.
  uint8_t edit[16];
  for (int i = 0; i < 16; ++i) edit[i] = caps[i];
  edit[5] = 8;
  CHECK(dsc_parse_sink_caps(ConstByteView(edit), &c) && c.line_buf_depth == 8);
  edit[5] = 9;
  CHECK(!dsc_parse_sink_caps(ConstByteView(edit), &c) && !c.supported);
  edit[5] = 2;
  edit[15] = 4;
  CHECK(dsc_parse_sink_caps(ConstByteView(edit), &c) && c.bpp_step_x16 == 16);
  edit[15] = 5;
  CHECK(!dsc_parse_sink_caps(ConstByteView(edit), &c));
  // Every truncation fails; every bit flip either parses or fails cleanly.
  for (uint64_t n = 0; n < 16; ++n) CHECK(!dsc_parse_sink_caps(ConstByteView(caps, n), &c));
  for (uint32_t byte = 0; byte < 16; ++byte) {
    for (uint32_t bit = 0; bit < 8; ++bit) {
      for (int i = 0; i < 16; ++i) edit[i] = caps[i];
      edit[byte] ^= uint8_t(1u << bit);
      if (dsc_parse_sink_caps(ConstByteView(edit), &c)) CHECK(c.line_buf_depth >= 8 && c.line_buf_depth <= 16 && c.bpp_step_x16 <= 16);
    }
  }
  FakeAux aux;
  for (int i = 0; i < 16; ++i) aux.dpcd[0x60 + i] = caps[i];
  CHECK(dsc_read_sink_caps(aux, &c) && c.max_slice_width == 2560);
  CHECK(dsc_sink_enable(aux, true) && aux.dpcd[0x160] == 1);
  CHECK(dsc_sink_enable(aux, false) && aux.dpcd[0x160] == 0 && aux.writes == 2);
  aux.fail = true;
  CHECK(!dsc_read_sink_caps(aux, &c) && !c.supported);
  CHECK(!dsc_sink_enable(aux, true));
}

}  // namespace

int main() {
  test_sink_caps();
  test_source_limits();
  test_joiner_bounds();
  test_slices();
  test_table_path();
  test_computed_path();
  test_native_420();
  test_failures();
  test_registers_and_pps();
  test_min_cdclk();
  test_engines();
  if (g_failed) {
    printf("IntelDisplaySklDscTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelDisplaySklDscTest: all passed\n");
  return 0;
}
