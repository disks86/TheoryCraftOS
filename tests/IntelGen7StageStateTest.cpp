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

// The per-stage state encoders of IntelGen7StageState, checked against bit positions written here from the tables of
// docs/Hardware/Intel/Gen7IvyBridgeHaswell.Commands.md (not from the generated header), on Ivy Bridge GT1 and GT2, Bay Trail and
// Haswell GT1 to GT3: the generation differences (thread-count widths, the moved HS exception bit, the GS control data format, the
// Haswell-only fields refused elsewhere), the value checks of every encoder, and a randomized sweep that every failed encode leaves an
// all-zero output and every successful one reads back what was asked.
#include <stdio.h>
#include <stdlib.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7StageState.hpp"

using namespace hardware::intel_gen7;
using hardware::intel_mem::MemStatus;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Gen7Variant variant(uint16_t device) {
  Gen7Variant v;
  if (!variant_of_device(device, &v)) printf("bad device %04x\n", device);
  return v;
}
// Ivy Bridge GT1, GT2, Bay Trail, Haswell GT1, GT2, GT3.
const uint16_t kChips[] = {0x0152, 0x0162, 0x0f31, 0x0402, 0x0412, 0x0422};
// Section 1's thread limits for those chips: VS, HS, DS, GS, PS.
const uint32_t kLimits[6][5] = {{36, 36, 36, 36, 48},     {128, 128, 128, 128, 172}, {36, 36, 36, 36, 48},
                                {70, 70, 70, 70, 102},    {280, 256, 280, 256, 204}, {280, 256, 280, 256, 408}};

uint32_t bits(uint32_t v, uint32_t hi, uint32_t lo) { return (v >> lo) & ((hi - lo == 31) ? 0xffffffffu : ((1u << (hi - lo + 1)) - 1)); }
template <uint32_t N>
bool all_zero(const uint32_t (&a)[N]) {
  for (uint32_t d : a)
    if (d != 0) return false;
  return true;
}

StageProgram program() {
  StageProgram p;
  p.kernel = 0x12340;            // 64-byte aligned
  p.binding_table_entries = 12;
  p.samplers = 5;                // 5-8 -> 2
  p.scratch_bytes = 4096;        // log2 - 10 = 2
  p.scratch_base = 0x40000;
  p.vector_mask = true;
  p.alternate_float = true;
  return p;
}

void test_helpers() {
  uint32_t f = 99;
  CHECK(stage_scratch_field(1024, &f) && f == 0);
  CHECK(stage_scratch_field(2u << 20, &f) && f == 11);
  CHECK(stage_scratch_field(64 * 1024, &f) && f == 6);
  CHECK(!stage_scratch_field(0, &f) && !stage_scratch_field(512, &f) && !stage_scratch_field(3072, &f) && !stage_scratch_field(4u << 20, &f));
  const uint32_t samplers[][2] = {{0, 0}, {1, 1}, {4, 1}, {5, 2}, {8, 2}, {9, 3}, {12, 3}, {13, 4}, {16, 4}};
  for (const auto& s : samplers) CHECK(sampler_count_field(s[0], &f) && f == s[1]);
  CHECK(!sampler_count_field(17, &f));
  for (uint32_t c = 0; c < 6; ++c) {
    const Gen7Variant v = variant(kChips[c]);
    const Stage stages[] = {Stage::Vs, Stage::Hs, Stage::Ds, Stage::Gs, Stage::Ps};
    for (uint32_t s = 0; s < 5; ++s) CHECK(max_stage_threads(v, stages[s]) == kLimits[c][s]);
  }
}

void test_vs() {
  for (uint32_t c = 0; c < 6; ++c) {
    const Gen7Variant v = variant(kChips[c]);
    const bool hsw = v.hsw();
    uint32_t out[kVsDwords];
    VsState s;
    // Disabled: the header and zeros.
    CHECK(encode_vs(v, s, out) == MemStatus::Ok && out[0] == 0x78100004u && out[1] == 0 && out[5] == 0);
    s.enable = true;
    s.program = program();
    s.program.single_program_flow = true;
    s.urb = {3, 1, 2};
    CHECK(encode_vs(v, s, out) == MemStatus::Ok);
    CHECK(out[0] == 0x78100004u && bits(out[1], 31, 6) == (0x12340u >> 6));
    CHECK(bits(out[2], 31, 31) == 1 && bits(out[2], 30, 30) == 1 && bits(out[2], 29, 27) == 2 && bits(out[2], 25, 18) == 12 &&
          bits(out[2], 16, 16) == 1 && bits(out[2], 12, 12) == 0);
    CHECK(bits(out[3], 3, 0) == 2 && bits(out[3], 31, 10) == (0x40000u >> 10));
    CHECK(bits(out[4], 24, 20) == 3 && bits(out[4], 9, 4) == 1 && bits(out[4], 16, 11) == 2);
    CHECK(bits(out[5], 0, 0) == 1 && bits(out[5], 10, 10) == 1);
    // Maximum threads: the chip's limit - 1, 31:25 on Gen7, 31:23 on Haswell.
    if (hsw) CHECK(bits(out[5], 31, 23) == kLimits[c][0] - 1);
    else CHECK(bits(out[5], 31, 25) == kLimits[c][0] - 1);
    s.program.max_threads = 10;
    CHECK(encode_vs(v, s, out) == MemStatus::Ok && (hsw ? bits(out[5], 31, 23) : bits(out[5], 31, 25)) == 9);
    s.program.max_threads = kLimits[c][0] + 1;
    CHECK(encode_vs(v, s, out) == MemStatus::BadArgument && all_zero(out));
    s.program.max_threads = 0;
    // Haswell's UAV and priority bits; refused on Gen7.
    s.program.accesses_uav = true;
    s.program.high_priority = true;
    if (hsw) CHECK(encode_vs(v, s, out) == MemStatus::Ok && bits(out[2], 12, 12) == 1 && bits(out[2], 17, 17) == 1);
    else CHECK(encode_vs(v, s, out) == MemStatus::Unsupported && all_zero(out));
    s.program.accesses_uav = s.program.high_priority = false;
    // Value checks.
    VsState bad = s;
    bad.program.kernel = 0x12348;
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument && all_zero(out));
    bad = s;
    bad.program.scratch_bytes = 3000;
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument);
    bad = s;
    bad.program.scratch_base = 0x40200;
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument);
    bad = s;
    bad.program.scratch_bytes = 0;   // a base without scratch
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument);
    bad.program.scratch_base = 0;
    CHECK(encode_vs(v, bad, out) == MemStatus::Ok && bits(out[3], 31, 0) == 0);
    bad = s;
    bad.program.samplers = 17;
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument);
    bad = s;
    bad.program.binding_table_entries = 256;
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument);
    bad = s;
    bad.urb.length = 64;   // 6 bits
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument);
    bad = s;
    bad.program.mask_stack_exception = true;   // the VS has none
    CHECK(encode_vs(v, bad, out) == MemStatus::BadArgument);
  }
}

void test_hs_te_ds() {
  for (uint32_t c = 0; c < 6; ++c) {
    const Gen7Variant v = variant(kChips[c]);
    const bool hsw = v.hsw();
    uint32_t hs[kHsDwords];
    HsState h;
    h.enable = true;
    h.program = program();
    h.program.software_exception = true;
    h.instances = 16;
    h.urb = {5, 2, 7};
    h.include_vertex_handles = true;
    h.semaphore_handle = 0x0ff;
    CHECK(encode_hs(v, h, hs) == MemStatus::Ok);
    CHECK(hs[0] == 0x781b0005u && bits(hs[2], 3, 0) == 15 && bits(hs[2], 31, 31) == 1 && bits(hs[2], 29, 29) == 1);
    CHECK(bits(hs[1], 25, 18) == 12 && bits(hs[1], 29, 27) == 2 && bits(hs[3], 31, 6) == (0x12340u >> 6));
    CHECK(bits(hs[5], 23, 19) == 5 && bits(hs[5], 9, 4) == 2 && bits(hs[5], 16, 11) == 7 && bits(hs[5], 24, 24) == 1 && bits(hs[5], 26, 26) == 1);
    CHECK(bits(hs[6], 11, 0) == 0x0ff);
    // The software exception bit moved: 7 on Gen7, 12 on Haswell; maximum threads 6:0 on Gen7, 7:0 on Haswell.
    if (hsw) CHECK(bits(hs[1], 12, 12) == 1 && bits(hs[1], 7, 0) == kLimits[c][1] - 1);   // 255 on GT2 / GT3 uses bit 7
    else CHECK(bits(hs[1], 7, 7) == 1 && bits(hs[1], 6, 0) == kLimits[c][1] - 1);
    // A 13-bit semaphore handle only on Haswell.
    h.semaphore_handle = 0x1000;
    CHECK(encode_hs(v, h, hs) == (hsw ? MemStatus::Ok : MemStatus::BadArgument));
    h.semaphore_handle = 0;
    h.instances = 0;
    CHECK(encode_hs(v, h, hs) == MemStatus::BadArgument && all_zero(hs));
    h.instances = 17;
    CHECK(encode_hs(v, h, hs) == MemStatus::BadArgument);

    uint32_t ds[kDsDwords];
    DsState d;
    d.enable = true;
    d.program = program();
    d.program.single_program_flow = true;
    d.urb = {4, 3, 9};
    d.compute_w = true;
    CHECK(encode_ds(v, d, ds) == MemStatus::Ok && ds[0] == 0x781d0004u);
    CHECK(bits(ds[2], 31, 31) == 1 && bits(ds[4], 24, 20) == 4 && bits(ds[4], 9, 4) == 3 && bits(ds[4], 17, 11) == 9);
    CHECK(bits(ds[5], 0, 0) == 1 && bits(ds[5], 2, 2) == 1 && bits(ds[5], 10, 10) == 1);
    if (hsw) CHECK(bits(ds[5], 29, 21) == kLimits[c][2] - 1);
    else CHECK(bits(ds[5], 31, 25) == kLimits[c][2] - 1);
    d.program.accesses_uav = true;
    if (hsw) CHECK(encode_ds(v, d, ds) == MemStatus::Ok && bits(ds[2], 14, 14) == 1);
    else CHECK(encode_ds(v, d, ds) == MemStatus::Unsupported);
  }
  uint32_t te[kTeDwords];
  TeState t;
  CHECK(encode_te(t, te) == MemStatus::Ok && te[0] == 0x781c0002u && te[1] == 0);
  t.enable = true;
  t.domain = TessDomain::Tri;
  t.topology = TessTopology::TriCcw;
  t.partitioning = TessPartitioning::EvenFractional;
  t.max_factor_odd = 0x41e80000u;      // 29.0
  t.max_factor_not_odd = 0x42000000u;  // 32.0
  CHECK(encode_te(t, te) == MemStatus::Ok);
  CHECK(bits(te[1], 0, 0) == 1 && bits(te[1], 2, 1) == 0 && bits(te[1], 5, 4) == 1 && bits(te[1], 9, 8) == 3 && bits(te[1], 13, 12) == 2);
  CHECK(te[2] == 0x41e80000u && te[3] == 0x42000000u);
  t.software_tessellation = true;
  CHECK(encode_te(t, te) == MemStatus::Ok && bits(te[1], 2, 1) == 1);
  t.partitioning = static_cast<TessPartitioning>(3);
  CHECK(encode_te(t, te) == MemStatus::BadArgument && all_zero(te));
}

void test_gs() {
  for (uint32_t c = 0; c < 6; ++c) {
    const Gen7Variant v = variant(kChips[c]);
    const bool hsw = v.hsw();
    uint32_t out[kGsDwords];
    GsState g;
    CHECK(encode_gs(v, g, out) == MemStatus::Ok && out[0] == 0x78110005u && out[5] == 0);
    g.enable = true;
    g.program = program();
    g.program.high_priority = true;   // on both generations
    g.program.mask_stack_exception = true;
    g.urb = {2, 1, 4};
    g.output_topology = 5;            // TRISTRIP
    g.output_vertex_size = 7;
    g.include_primitive_id = true;
    g.dispatch = GsDispatch::DualObject;
    g.default_stream = 2;
    g.instance_control = 3;
    g.control_data_header_size = 4;
    g.control_data_sid = true;
    g.invocations_increment = 1;
    CHECK(encode_gs(v, g, out) == MemStatus::Ok);
    CHECK(bits(out[2], 17, 17) == 1 && bits(out[2], 11, 11) == 1);
    CHECK(bits(out[4], 3, 0) == 2 && bits(out[4], 9, 4) == 1 && bits(out[4], 16, 11) == 4 && bits(out[4], 22, 17) == 5 && bits(out[4], 28, 23) == 7);
    CHECK(bits(out[5], 0, 0) == 1 && bits(out[5], 2, 2) == 1 && bits(out[5], 4, 4) == 1 && bits(out[5], 9, 5) == 1 && bits(out[5], 12, 11) == 2 &&
          bits(out[5], 14, 13) == 2 && bits(out[5], 19, 15) == 3 && bits(out[5], 23, 20) == 4);
    // Control data format: DW5 bit 24 on Gen7, DW6 bit 31 on Haswell; maximum threads 31:25 / 31:24.
    if (hsw) CHECK(bits(out[6], 31, 31) == 1 && bits(out[5], 31, 24) == kLimits[c][3] - 1);
    else CHECK(bits(out[5], 24, 24) == 1 && bits(out[5], 31, 25) == kLimits[c][3] - 1 && bits(out[6], 31, 31) == 0);
    g.urb.grf_start = 16;   // 4 bits in the GS
    CHECK(encode_gs(v, g, out) == MemStatus::BadArgument && all_zero(out));
    g.urb.grf_start = 2;
    g.dispatch = static_cast<GsDispatch>(3);
    CHECK(encode_gs(v, g, out) == MemStatus::BadArgument);
    g.dispatch = GsDispatch::Single;
    g.default_stream = 4;
    CHECK(encode_gs(v, g, out) == MemStatus::BadArgument);
  }
}

void test_ps() {
  for (uint32_t c = 0; c < 6; ++c) {
    const Gen7Variant v = variant(kChips[c]);
    const bool hsw = v.hsw();
    uint32_t out[kPsDwords];
    PsState p;
    p.program = program();
    p.kernel1 = 0x2000;
    p.kernel2 = 0x3040;
    p.dispatch8 = p.dispatch16 = true;
    p.grf_start[0] = 3;
    p.grf_start[1] = 4;
    p.grf_start[2] = 5;
    p.position_offset = PositionOffset::Centroid;
    p.rounding = PsRounding::TowardZero;
    p.denormals_retained = true;
    p.attributes = true;
    p.push_constants = true;
    p.dual_source_blend = true;
    CHECK(encode_ps(v, p, out) == MemStatus::Ok);
    CHECK(out[0] == 0x78200006u && bits(out[1], 31, 6) == (0x12340u >> 6) && bits(out[6], 31, 6) == (0x2000u >> 6) &&
          bits(out[7], 31, 6) == (0x3040u >> 6));
    CHECK(bits(out[2], 15, 14) == 3 && bits(out[2], 16, 16) == 1 && bits(out[2], 26, 26) == 1 && bits(out[2], 29, 27) == 2 &&
          bits(out[2], 25, 18) == 12 && bits(out[2], 30, 30) == 1);
    CHECK(bits(out[3], 3, 0) == 2);
    CHECK(bits(out[4], 0, 0) == 1 && bits(out[4], 1, 1) == 1 && bits(out[4], 2, 2) == 0 && bits(out[4], 4, 3) == 2 && bits(out[4], 7, 7) == 1 &&
          bits(out[4], 10, 10) == 1 && bits(out[4], 11, 11) == 1);
    CHECK(bits(out[5], 22, 16) == 3 && bits(out[5], 14, 8) == 4 && bits(out[5], 6, 0) == 5);
    // Maximum threads 31:24 on Gen7, 31:23 on Haswell; Haswell's sample mask 19:12.
    if (hsw) CHECK(bits(out[4], 31, 23) == kLimits[c][4] - 1 && bits(out[4], 19, 12) == 0xff);
    else CHECK(bits(out[4], 31, 24) == kLimits[c][4] - 1 && bits(out[4], 19, 12) == 0);
    PsState q = p;
    q.sample_mask = 0x0f;
    if (hsw) CHECK(encode_ps(v, q, out) == MemStatus::Ok && bits(out[4], 19, 12) == 0x0f);
    else CHECK(encode_ps(v, q, out) == MemStatus::Unsupported && all_zero(out));
    q = p;
    q.program.accesses_uav = true;
    if (hsw) CHECK(encode_ps(v, q, out) == MemStatus::Ok && bits(out[4], 5, 5) == 1);
    else CHECK(encode_ps(v, q, out) == MemStatus::Unsupported);
    q = p;
    q.dispatch8 = q.dispatch16 = q.dispatch32 = false;   // the hardware needs one dispatch mode
    CHECK(encode_ps(v, q, out) == MemStatus::BadArgument && all_zero(out));
    q = p;
    q.render_target_fast_clear = q.render_target_resolve = true;
    CHECK(encode_ps(v, q, out) == MemStatus::BadArgument);
    q.render_target_resolve = false;
    CHECK(encode_ps(v, q, out) == MemStatus::Ok && bits(out[4], 8, 8) == 1 && bits(out[4], 6, 6) == 0);
    q = p;
    q.position_offset = static_cast<PositionOffset>(1);
    CHECK(encode_ps(v, q, out) == MemStatus::BadArgument);
    q = p;
    q.kernel2 = 0x3044;
    CHECK(encode_ps(v, q, out) == MemStatus::BadArgument);
    q = p;
    q.grf_start[1] = 128;
    CHECK(encode_ps(v, q, out) == MemStatus::BadArgument);
    q = p;
    q.program.max_threads = kLimits[c][4] + 1;
    CHECK(encode_ps(v, q, out) == MemStatus::BadArgument);
  }
}

void test_stream_output() {
  uint32_t out[kStreamOutDwords];
  StreamOutState s;
  s.enable = true;
  s.render_stream = 1;
  s.reorder_trailing = true;
  s.statistics = true;
  s.buffer_mask = 0b1010;
  s.read_offset[0] = 1;
  s.read_length[0] = 3;
  s.read_offset[3] = 1;
  s.read_length[3] = 31;
  CHECK(encode_streamout(s, out) == MemStatus::Ok && out[0] == 0x781e0001u);
  CHECK(bits(out[1], 31, 31) == 1 && bits(out[1], 30, 30) == 0 && bits(out[1], 28, 27) == 1 && bits(out[1], 26, 26) == 1 &&
        bits(out[1], 25, 25) == 1 && bits(out[1], 11, 8) == 0b1010);
  CHECK(bits(out[2], 4, 0) == 3 && bits(out[2], 5, 5) == 1 && bits(out[2], 28, 24) == 31 && bits(out[2], 29, 29) == 1);
  s.read_length[1] = 32;
  CHECK(encode_streamout(s, out) == MemStatus::BadArgument && all_zero(out));
  s.read_length[1] = 0;
  s.buffer_mask = 0x10;
  CHECK(encode_streamout(s, out) == MemStatus::BadArgument);

  uint32_t sob[kSoBufferDwords];
  SoBuffer b;
  b.index = 3;
  b.address = 0x100000;
  b.bytes = 1001;       // the end rounds up to a dword: 0x100000 + 1004
  b.pitch = 48;
  b.mocs = 5;
  CHECK(encode_so_buffer(b, sob) == MemStatus::Ok && sob[0] == 0x79180002u);
  CHECK(bits(sob[1], 30, 29) == 3 && bits(sob[1], 28, 25) == 5 && bits(sob[1], 11, 0) == 48);
  CHECK(sob[2] == 0x100000u && sob[3] == 0x100000u + 1004);
  SoBuffer bad = b;
  bad.address = 0x100002;
  CHECK(encode_so_buffer(bad, sob) == MemStatus::BadArgument && all_zero(sob));
  bad = b;
  bad.bytes = 0;
  CHECK(encode_so_buffer(bad, sob) == MemStatus::BadArgument);
  bad = b;
  bad.address = 0xfffff000u;
  bad.bytes = 0x2000;   // wraps 4 GiB
  CHECK(encode_so_buffer(bad, sob) == MemStatus::BadArgument);
  bad = b;
  bad.pitch = 4096;
  CHECK(encode_so_buffer(bad, sob) == MemStatus::BadArgument);
  bad = b;
  bad.index = 4;
  CHECK(encode_so_buffer(bad, sob) == MemStatus::BadArgument);
}

void test_clip_sf() {
  uint32_t out[kClipDwords];
  ClipState c;
  c.enable = true;
  c.mode = ClipMode::RejectAll;
  c.api_d3d = true;
  c.user_clip_cull_mask = 0x81;
  c.user_clip_test_mask = 0x3c;
  c.cull = CullMode::Back;
  c.early_cull = true;
  c.front_ccw = true;
  c.provoking = {2, 1, 2};
  c.guardband_test = c.viewport_xy_test = c.viewport_z_test = true;
  c.max_viewport_index = 15;
  c.min_point_width = 8;      // 1.0 in u8.3
  c.max_point_width = 2047;
  CHECK(encode_clip(c, out) == MemStatus::Ok && out[0] == 0x78120002u);
  CHECK(bits(out[1], 7, 0) == 0x81 && bits(out[1], 10, 10) == 1 && bits(out[1], 17, 16) == 3 && bits(out[1], 18, 18) == 1 && bits(out[1], 20, 20) == 1);
  CHECK(bits(out[2], 1, 0) == 2 && bits(out[2], 3, 2) == 1 && bits(out[2], 5, 4) == 2 && bits(out[2], 15, 13) == 3 && bits(out[2], 23, 16) == 0x3c &&
        bits(out[2], 28, 26) == 7 && bits(out[2], 30, 30) == 1 && bits(out[2], 31, 31) == 1);
  CHECK(bits(out[3], 3, 0) == 15 && bits(out[3], 16, 6) == 2047 && bits(out[3], 27, 17) == 8);
  ClipState bad = c;
  bad.max_viewport_index = 16;
  CHECK(encode_clip(bad, out) == MemStatus::BadArgument && all_zero(out));
  bad = c;
  bad.mode = static_cast<ClipMode>(1);
  CHECK(encode_clip(bad, out) == MemStatus::BadArgument);
  bad = c;
  bad.provoking.line = 2;
  CHECK(encode_clip(bad, out) == MemStatus::BadArgument);
  bad = c;
  bad.min_point_width = 9;
  bad.max_point_width = 8;
  CHECK(encode_clip(bad, out) == MemStatus::BadArgument);

  for (uint16_t d : kChips) {
    const Gen7Variant v = variant(d);
    uint32_t sf[kSfDwords];
    SfState s;
    s.front_ccw = true;
    s.front_fill = FillMode::Wireframe;
    s.back_fill = FillMode::Point;
    s.depth_offset_solid = true;
    s.depth_format = DepthFormat::D24UnormX8;
    s.msaa_raster_mode = 3;
    s.scissor = true;
    s.line_width = 0x3ff;   // u3.7 maximum
    s.cull = CullMode::Front;
    s.point_width = 0x7ff;
    s.point_width_from_state = true;
    s.subpixel_4bit = true;
    s.provoking = {1, 1, 2};
    s.last_pixel = true;
    s.depth_offset_constant = 0x3f800000u;
    s.depth_offset_scale = 0x40000000u;
    s.depth_offset_clamp = 0xbf800000u;
    CHECK(encode_sf(v, s, sf) == MemStatus::Ok && sf[0] == 0x78130005u);
    CHECK(bits(sf[1], 0, 0) == 1 && bits(sf[1], 1, 1) == 1 && bits(sf[1], 4, 3) == 2 && bits(sf[1], 6, 5) == 1 && bits(sf[1], 9, 9) == 1 &&
          bits(sf[1], 10, 10) == 1 && bits(sf[1], 14, 12) == 3);
    CHECK(bits(sf[2], 9, 8) == 3 && bits(sf[2], 11, 11) == 1 && bits(sf[2], 27, 18) == 0x3ff && bits(sf[2], 30, 29) == 2);
    CHECK(bits(sf[3], 10, 0) == 0x7ff && bits(sf[3], 11, 11) == 1 && bits(sf[3], 12, 12) == 1 && bits(sf[3], 26, 25) == 1 &&
          bits(sf[3], 28, 27) == 1 && bits(sf[3], 30, 29) == 2 && bits(sf[3], 31, 31) == 1);
    CHECK(sf[4] == 0x3f800000u && sf[5] == 0x40000000u && sf[6] == 0xbf800000u);
    SfState h = s;
    h.line_stipple = true;
    h.rt_independent_rasterization = true;
    if (v.hsw()) CHECK(encode_sf(v, h, sf) == MemStatus::Ok && bits(sf[2], 14, 14) == 1 && bits(sf[2], 10, 10) == 1);
    else CHECK(encode_sf(v, h, sf) == MemStatus::Unsupported && all_zero(sf));
    h = s;
    h.depth_format = static_cast<DepthFormat>(4);
    CHECK(encode_sf(v, h, sf) == MemStatus::BadArgument);
    h = s;
    h.line_width = 0x400;
    CHECK(encode_sf(v, h, sf) == MemStatus::BadArgument);
    h = s;
    h.front_fill = static_cast<FillMode>(3);
    CHECK(encode_sf(v, h, sf) == MemStatus::BadArgument);
  }
}

void test_sbe_wm() {
  uint32_t out[kSbeDwords];
  SbeState s;
  s.attributes = 18;
  s.urb.offset = 1;
  s.urb.length = 9;
  s.swizzle_enable = true;
  s.swizzle_high = true;
  s.point_origin_lower_left = true;
  s.overrides[0] = {7, 1, 2, true, 0b0101};
  s.overrides[1] = {31, 3, 3, false, 0b1000};
  s.overrides[15] = {4, 2, 1, false, 0};
  s.point_sprite_enables = 0x80000001u;
  s.constant_interpolation = 0x12345678u;
  s.wrap_shortest[0] = 0xf;
  s.wrap_shortest[9] = 0x3;
  CHECK(encode_sbe(s, out) == MemStatus::Ok && out[0] == 0x781f000cu);
  CHECK(bits(out[1], 27, 22) == 18 && bits(out[1], 9, 4) == 1 && bits(out[1], 15, 11) == 9 && bits(out[1], 21, 21) == 1 &&
        bits(out[1], 28, 28) == 1 && bits(out[1], 20, 20) == 1);
  // SF_OUTPUT_ATTRIBUTE_DETAIL: source 4:0, swizzle 7:6, constant 10:9, control 11, overrides 15:12; two per dword from DW2.
  const uint32_t a0 = 7 | (1u << 6) | (2u << 9) | (1u << 11) | (0b0101u << 12);
  const uint32_t a1 = 31 | (3u << 6) | (3u << 9) | (0b1000u << 12);
  const uint32_t a15 = 4 | (2u << 6) | (1u << 9);
  CHECK(out[2] == (a0 | (a1 << 16)) && out[3] == 0 && bits(out[9], 31, 16) == a15);
  CHECK(out[10] == 0x80000001u && out[11] == 0x12345678u && bits(out[12], 3, 0) == 0xf && bits(out[13], 7, 4) == 3);
  SbeState bad = s;
  bad.attributes = 33;
  CHECK(encode_sbe(bad, out) == MemStatus::BadArgument && all_zero(out));
  bad = s;
  bad.overrides[3].source = 32;
  CHECK(encode_sbe(bad, out) == MemStatus::BadArgument);
  bad = s;
  bad.overrides[3].override_mask = 0x10;
  CHECK(encode_sbe(bad, out) == MemStatus::BadArgument);
  bad = s;
  bad.wrap_shortest[15] = 16;
  CHECK(encode_sbe(bad, out) == MemStatus::BadArgument);
  bad = s;
  bad.urb.length = 32;   // 5 bits in the SBE
  CHECK(encode_sbe(bad, out) == MemStatus::BadArgument);

  for (uint16_t d : kChips) {
    const Gen7Variant v = variant(d);
    uint32_t wm[kWmDwords];
    WmState w;
    w.thread_dispatch = true;
    w.msaa_raster_mode = 2;
    w.per_pixel_dispatch = false;
    w.point_rule_upper_right = true;
    w.polygon_stipple = true;
    w.line_aa_width = 2;
    w.line_end_cap_width = 1;
    w.barycentric_modes = 0b100001;
    w.position_zw = ZwInterpolation::Sample;
    w.uses_source_depth = true;
    w.early_depth = EarlyDepthStencil::PrePs;
    w.computed_depth = ComputedDepth::OnLessEqual;
    w.kills_pixel = true;
    w.hiz_resolve = true;
    CHECK(encode_wm(v, w, wm) == MemStatus::Ok && wm[0] == 0x78140001u);
    CHECK(bits(wm[1], 31, 31) == 1 && bits(wm[1], 29, 29) == 1 && bits(wm[1], 1, 0) == 2 && bits(wm[1], 2, 2) == 1 && bits(wm[1], 4, 4) == 1 &&
          bits(wm[1], 7, 6) == 2 && bits(wm[1], 9, 8) == 1 && bits(wm[1], 16, 11) == 0b100001 && bits(wm[1], 18, 17) == 3 &&
          bits(wm[1], 20, 20) == 1 && bits(wm[1], 22, 21) == 2 && bits(wm[1], 24, 23) == 3 && bits(wm[1], 25, 25) == 1 &&
          bits(wm[1], 27, 27) == 1 && bits(wm[1], 28, 28) == 0);
    CHECK(bits(wm[2], 31, 31) == 0);
    WmState h = w;
    h.ps_uav_only = true;
    h.rt_independent_rasterization = true;
    if (v.hsw()) CHECK(encode_wm(v, h, wm) == MemStatus::Ok && bits(wm[2], 30, 30) == 1 && bits(wm[1], 5, 5) == 1);
    else CHECK(encode_wm(v, h, wm) == MemStatus::Unsupported && all_zero(wm));
    h = w;
    h.depth_clear = true;   // two HiZ operations
    CHECK(encode_wm(v, h, wm) == MemStatus::BadArgument);
    h = w;
    h.position_zw = static_cast<ZwInterpolation>(1);
    CHECK(encode_wm(v, h, wm) == MemStatus::BadArgument);
    h = w;
    h.barycentric_modes = 64;
    CHECK(encode_wm(v, h, wm) == MemStatus::BadArgument);
    h = w;
    h.early_depth = static_cast<EarlyDepthStencil>(3);
    CHECK(encode_wm(v, h, wm) == MemStatus::BadArgument);
  }
}

void test_rast_multisample() {
  SamplePosition pos[16];
  for (uint32_t i = 0; i < 16; ++i) pos[i] = {static_cast<uint8_t>(i), static_cast<uint8_t>(15 - i)};
  for (uint16_t d : kChips) {
    const Gen7Variant v = variant(d);
    uint32_t out[kRastMultisampleDwords];
    const MemStatus st = encode_rast_multisample(v, ArrayView<const SamplePosition>(pos, 16), out);
    if (!v.hsw()) {
      CHECK(st == MemStatus::Unsupported && all_zero(out));
      continue;
    }
    CHECK(st == MemStatus::Ok && out[0] == 0x790e0004u && bits(out[1], 3, 1) == 4);
    for (uint32_t i = 0; i < 16; ++i) {
      const uint32_t w = out[2 + i / 4], s = 8 * (i % 4);
      CHECK(bits(w, s + 3, s) == 15 - i && bits(w, s + 7, s + 4) == i);
    }
    CHECK(encode_rast_multisample(v, ArrayView<const SamplePosition>(pos, 4), out) == MemStatus::Ok && bits(out[1], 3, 1) == 2 && out[3] == 0);
    CHECK(encode_rast_multisample(v, ArrayView<const SamplePosition>(pos, 1), out) == MemStatus::Ok && bits(out[1], 3, 1) == 0);
    CHECK(encode_rast_multisample(v, ArrayView<const SamplePosition>(pos, 3), out) == MemStatus::BadArgument && all_zero(out));
    CHECK(encode_rast_multisample(v, ArrayView<const SamplePosition>(), out) == MemStatus::BadArgument);
    SamplePosition big[2] = {{16, 0}, {0, 0}};
    CHECK(encode_rast_multisample(v, ArrayView<const SamplePosition>(big, 2), out) == MemStatus::BadArgument);
  }
}

void test_pointers_constants() {
  const Stage stages[] = {Stage::Vs, Stage::Hs, Stage::Ds, Stage::Gs, Stage::Ps};
  for (uint32_t i = 0; i < 5; ++i) {
    uint32_t out[kPointerDwords];
    CHECK(encode_binding_table_pointer(stages[i], 0xffe0, out) == MemStatus::Ok && out[0] == ((0x7826u + i) << 16) && out[1] == 0xffe0);
    CHECK(encode_binding_table_pointer(stages[i], 0x10000, out) == MemStatus::BadArgument && all_zero(out));   // 64 KiB
    CHECK(encode_binding_table_pointer(stages[i], 0x30, out) == MemStatus::BadArgument);
    CHECK(encode_sampler_state_pointer(stages[i], 0x12340, out) == MemStatus::Ok && out[0] == ((0x782bu + i) << 16) && out[1] == 0x12340);
    CHECK(encode_sampler_state_pointer(stages[i], 0x12348, out) == MemStatus::BadArgument);
  }
  struct P { StatePointer which; uint32_t header; uint32_t align; bool mbo; };
  const P ps[] = {{StatePointer::SfClipViewport, 0x7821, 64, false}, {StatePointer::CcViewport, 0x7823, 32, false},
                  {StatePointer::Scissor, 0x780f, 32, false},        {StatePointer::Blend, 0x7824, 64, true},
                  {StatePointer::DepthStencil, 0x7825, 64, true},    {StatePointer::ColorCalc, 0x780e, 64, true}};
  for (const P& p : ps) {
    uint32_t out[kPointerDwords];
    CHECK(encode_state_pointer(p.which, 0x4000 + p.align, out) == MemStatus::Ok && out[0] == (p.header << 16));
    CHECK(out[1] == ((0x4000 + p.align) | (p.mbo ? 1u : 0u)));
    CHECK(encode_state_pointer(p.which, 0x4000 + p.align / 2, out) == MemStatus::BadArgument && all_zero(out));
  }
  for (uint16_t d : kChips) {
    const Gen7Variant v = variant(d);
    const ConstantRange ranges[2] = {{0x1000, 4}, {0x2000, 2}};
    for (uint32_t i = 0; i < 5; ++i) {
      uint32_t out[kConstantDwords];
      const uint32_t headers[] = {0x7815, 0x7819, 0x781a, 0x7816, 0x7817};
      CHECK(encode_constant_command(v, stages[i], ArrayView<const ConstantRange>(ranges, 2), 1, out) == MemStatus::Ok);
      CHECK(out[0] == ((headers[i] << 16) | 5));
      // Gen7 fills slots from 0, Haswell from 3 down (section 11).
      if (v.hsw()) CHECK(bits(out[2], 15, 0) == 4 && bits(out[2], 31, 16) == 2 && out[5] == 0x1000 && out[6] == 0x2000);
      else CHECK(bits(out[1], 15, 0) == 4 && bits(out[1], 31, 16) == 2 && bits(out[3], 31, 5) == (0x1000u >> 5) && out[4] == 0x2000);
      const ConstantRange big[1] = {{0x1000, 65}};
      CHECK(encode_constant_command(v, stages[i], ArrayView<const ConstantRange>(big, 1), 1, out) == MemStatus::BadArgument && all_zero(out));
    }
  }
}

void test_dynamic_state() {
  uint32_t vp[kSfClipViewportDwords];
  SfClipViewport v{1, 2, 3, 4, 5, 6, 7, 8, 9, 10};
  encode_sf_clip_viewport(v, vp);
  CHECK(vp[0] == 1 && vp[1] == 2 && vp[2] == 3 && vp[3] == 4 && vp[4] == 5 && vp[5] == 6 && vp[6] == 0 && vp[7] == 0);
  CHECK(vp[8] == 7 && vp[9] == 8 && vp[10] == 9 && vp[11] == 10 && vp[12] == 0 && vp[15] == 0);
  uint32_t cc[kCcViewportDwords];
  encode_cc_viewport(0, 0x3f800000u, cc);
  CHECK(cc[0] == 0 && cc[1] == 0x3f800000u);
  uint32_t sc[kScissorDwords];
  CHECK(encode_scissor(1, 2, 0xffff, 300, sc) == MemStatus::Ok && sc[0] == (1u | (2u << 16)) && sc[1] == (0xffffu | (300u << 16)));
  CHECK(encode_scissor(0, 0, 0x10000, 0, sc) == MemStatus::BadArgument && all_zero(sc));

  uint32_t b[kBlendEntryDwords];
  BlendEntry e;
  e.blend = true;
  e.independent_alpha = true;
  e.src_color = 3;    // SRC_ALPHA
  e.dst_color = 19;   // INV_SRC_ALPHA
  e.color_function = 1;
  e.src_alpha = 1;
  e.dst_alpha = 26;
  e.alpha_function = 4;
  e.pre_blend_clamp = e.post_blend_clamp = true;
  e.clamp_range = 2;
  e.dither = true;
  e.dither_x = 3;
  e.dither_y = 1;
  e.alpha_test = true;
  e.alpha_test_function = 5;
  e.logic_op = true;
  e.logic_op_function = 12;
  e.write_disable = 0b1010;
  e.alpha_to_coverage = e.alpha_to_one = e.alpha_to_coverage_dither = true;
  CHECK(encode_blend_entry(e, b) == MemStatus::Ok);
  CHECK(bits(b[0], 4, 0) == 19 && bits(b[0], 9, 5) == 3 && bits(b[0], 13, 11) == 1 && bits(b[0], 19, 15) == 26 && bits(b[0], 24, 20) == 1 &&
        bits(b[0], 28, 26) == 4 && bits(b[0], 30, 30) == 1 && bits(b[0], 31, 31) == 1);
  CHECK(bits(b[1], 0, 0) == 1 && bits(b[1], 1, 1) == 1 && bits(b[1], 3, 2) == 2 && bits(b[1], 9, 8) == 1 && bits(b[1], 11, 10) == 3 &&
        bits(b[1], 12, 12) == 1 && bits(b[1], 15, 13) == 5 && bits(b[1], 16, 16) == 1 && bits(b[1], 21, 18) == 12 && bits(b[1], 22, 22) == 1 &&
        bits(b[1], 24, 24) == 0 && bits(b[1], 25, 25) == 1 && bits(b[1], 26, 26) == 0 && bits(b[1], 27, 27) == 1 && bits(b[1], 31, 29) == 7);
  const uint32_t bad_factors[] = {0, 11, 16, 22, 27};
  for (uint32_t f : bad_factors) {
    BlendEntry x = e;
    x.dst_alpha = f;
    CHECK(encode_blend_entry(x, b) == MemStatus::BadArgument && all_zero(b));
  }
  BlendEntry x = e;
  x.color_function = 5;
  CHECK(encode_blend_entry(x, b) == MemStatus::BadArgument);
  x = e;
  x.clamp_range = 3;
  CHECK(encode_blend_entry(x, b) == MemStatus::BadArgument);

  uint32_t ds[kDepthStencilDwords];
  DepthStencil s;
  s.depth_test = s.depth_write = s.stencil_test = s.stencil_write = s.double_sided = true;
  s.depth_function = 3;
  s.front = {7, 1, 2, 3, 0xf0, 0x0f};
  s.back = {6, 4, 5, 7, 0xaa, 0x55};
  CHECK(encode_depth_stencil(s, ds) == MemStatus::Ok);
  CHECK(bits(ds[0], 31, 31) == 1 && bits(ds[0], 30, 28) == 7 && bits(ds[0], 27, 25) == 1 && bits(ds[0], 24, 22) == 2 && bits(ds[0], 21, 19) == 3 &&
        bits(ds[0], 18, 18) == 1 && bits(ds[0], 15, 15) == 1 && bits(ds[0], 14, 12) == 6 && bits(ds[0], 11, 9) == 4 && bits(ds[0], 8, 6) == 5 &&
        bits(ds[0], 5, 3) == 7);
  CHECK(ds[1] == (0xf0u << 24 | 0x0fu << 16 | 0xaau << 8 | 0x55u));
  CHECK(bits(ds[2], 31, 31) == 1 && bits(ds[2], 29, 27) == 3 && bits(ds[2], 26, 26) == 1);
  s.front.function = 8;
  CHECK(encode_depth_stencil(s, ds) == MemStatus::BadArgument && all_zero(ds));

  uint32_t c[kColorCalcDwords];
  ColorCalc cs;
  cs.stencil_reference = 0x12;
  cs.back_stencil_reference = 0x34;
  cs.alpha_reference = 200;
  cs.round_disable = true;
  cs.blend_constant[0] = 0x3f800000u;
  cs.blend_constant[3] = 0x3f000000u;
  CHECK(encode_color_calc(cs, c) == MemStatus::Ok && bits(c[0], 31, 24) == 0x12 && bits(c[0], 23, 16) == 0x34 && bits(c[0], 15, 15) == 1 &&
        bits(c[0], 0, 0) == 0 && c[1] == 200 && c[2] == 0x3f800000u && c[5] == 0x3f000000u);
  cs.alpha_reference = 256;
  CHECK(encode_color_calc(cs, c) == MemStatus::BadArgument && all_zero(c));
  cs.alpha_reference_float = true;
  cs.alpha_reference = 0x3f000000u;
  CHECK(encode_color_calc(cs, c) == MemStatus::Ok && bits(c[0], 0, 0) == 1 && c[1] == 0x3f000000u);
  cs.stencil_reference = 256;
  CHECK(encode_color_calc(cs, c) == MemStatus::BadArgument);
}

void test_small_commands() {
  uint32_t ls[kLineStippleDwords];
  LineStipple s;
  s.pattern = 0xf0f0;
  s.repeat = 3;
  s.modify_current = true;
  s.current_index = 5;
  s.current_repeat = 2;
  CHECK(encode_line_stipple(s, ls) == MemStatus::Ok && ls[0] == 0x79080001u);
  CHECK(bits(ls[1], 15, 0) == 0xf0f0 && bits(ls[1], 19, 16) == 5 && bits(ls[1], 29, 21) == 2 && bits(ls[1], 31, 31) == 1);
  CHECK(bits(ls[2], 8, 0) == 3 && bits(ls[2], 31, 15) == 21845);   // round(65536 / 3)
  s.repeat = 1;
  CHECK(encode_line_stipple(s, ls) == MemStatus::Ok && bits(ls[2], 31, 15) == 0x10000);
  s.repeat = 511;
  CHECK(encode_line_stipple(s, ls) == MemStatus::Ok && bits(ls[2], 31, 15) == 128);
  s.repeat = 0;
  CHECK(encode_line_stipple(s, ls) == MemStatus::BadArgument && all_zero(ls));
  s.repeat = 512;
  CHECK(encode_line_stipple(s, ls) == MemStatus::BadArgument);

  uint32_t rows[kPolyStippleRows], pat[kPolyStipplePatternDwords];
  for (uint32_t i = 0; i < kPolyStippleRows; ++i) rows[i] = 0x01010101u * i;
  encode_poly_stipple_pattern(rows, pat);
  CHECK(pat[0] == 0x7907001fu && pat[1] == 0 && pat[32] == 0x01010101u * 31);

  uint32_t ck[kChromaKeyDwords];
  CHECK(encode_chroma_key(3, 0x10, 0x20, ck) == MemStatus::Ok && ck[0] == 0x79040002u && bits(ck[1], 31, 30) == 3 && ck[2] == 0x10 && ck[3] == 0x20);
  CHECK(encode_chroma_key(4, 0, 0, ck) == MemStatus::BadArgument && all_zero(ck));
  uint32_t mf[kMonofilterDwords];
  CHECK(encode_monofilter_size(5, 7, mf) == MemStatus::Ok && mf[0] == 0x79110000u && bits(mf[1], 5, 3) == 5 && bits(mf[1], 2, 0) == 7);
  CHECK(encode_monofilter_size(8, 0, mf) == MemStatus::BadArgument);
  CHECK(encode_vf_statistics(true) == 0x680b0001u && encode_vf_statistics(false) == 0x680b0000u);
}

// Random programs on every chip: a failed encode is all zeros; a successful one carries the kernel, the counts and the thread field.
void test_random_sweep() {
  srand(7);
  for (uint32_t round = 0; round < 4000; ++round) {
    const uint32_t c = static_cast<uint32_t>(rand()) % 6;
    const Gen7Variant v = variant(kChips[c]);
    VsState s;
    s.enable = true;
    s.program.kernel = static_cast<uint32_t>(rand()) & 0xffffffc7u;
    s.program.binding_table_entries = static_cast<uint32_t>(rand()) % 300;
    s.program.samplers = static_cast<uint32_t>(rand()) % 20;
    s.program.scratch_bytes = (rand() % 4) == 0 ? 0u : (1u << (static_cast<uint32_t>(rand()) % 24));
    s.program.scratch_base = s.program.scratch_bytes ? (static_cast<uint32_t>(rand()) & 0xfffffc00u) | ((rand() % 8) == 0 ? 0x200u : 0u) : 0u;
    s.program.max_threads = static_cast<uint32_t>(rand()) % 300;
    s.program.accesses_uav = (rand() % 5) == 0;
    s.urb.length = static_cast<uint32_t>(rand()) % 70;
    uint32_t out[kVsDwords];
    const MemStatus st = encode_vs(v, s, out);
    uint32_t scratch = 0;
    const bool scratch_ok = s.program.scratch_bytes == 0 || stage_scratch_field(s.program.scratch_bytes, &scratch);
    const bool valid = (s.program.kernel & 63u) == 0 && s.program.binding_table_entries < 256 && s.program.samplers <= 16 && scratch_ok &&
                       (s.program.scratch_base & 0x3ffu) == 0 && s.program.max_threads <= kLimits[c][0] && s.urb.length < 64 &&
                       (!s.program.accesses_uav || v.hsw());
    if (!valid) {
      CHECK(st != MemStatus::Ok && all_zero(out));
      continue;
    }
    CHECK(st == MemStatus::Ok);
    const uint32_t threads = s.program.max_threads ? s.program.max_threads : kLimits[c][0];
    CHECK(out[1] == s.program.kernel && bits(out[2], 25, 18) == s.program.binding_table_entries &&
          bits(out[2], 29, 27) == (s.program.samplers + 3) / 4 && bits(out[4], 16, 11) == s.urb.length);
    CHECK((v.hsw() ? bits(out[5], 31, 23) : bits(out[5], 31, 25)) == threads - 1);
    if (s.program.scratch_bytes) CHECK(bits(out[3], 3, 0) == scratch && (out[3] & 0xfffffc00u) == s.program.scratch_base);
  }
}

// Re-emission after STATE_BASE_ADDRESS and a push-constant allocation: only what the dirty bits ask for, the bits cleaned, all or
// nothing at every room size.
void test_pipeline_pointers() {
  const ScratchTarget scratch{0x00200040, true};
  for (uint16_t d : kChips) {
    const Gen7Variant v = variant(d);
    IntelGen7StateEmitter e(v, 0x00100080, scratch);
    PipelinePointers set;
    set.binding_table_stages = (1u << 0) | (1u << 4);   // VS, PS
    set.binding_table[0] = 0x40;
    set.binding_table[4] = 0x80;
    set.sampler_stages = 1u << 4;
    set.sampler_state[4] = 0x1000;
    set.state_mask = (1u << 3) | (1u << 5);             // blend, colour calc
    set.state[3] = 0x2000;
    set.state[5] = 0x2040;
    set.constant_stages = 1u << 4;
    set.constants[4][0] = {0x3000, 2};
    set.constant_count[4] = 1;
    uint32_t space[128];
    // Nothing dirty: nothing written.
    {
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
      CHECK(emit_pipeline_pointers(w, e, set, false) == MemStatus::Ok && w.count() == 0);
    }
    // A new surface and dynamic base: binding tables, then samplers and state pointers; no constants.
    BaseAddresses b;
    b.surface = {0x00100000, 2, true};
    b.dynamic = {0x00200000, 2, true};
    {
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
      CHECK(e.state_base_address(w, b) == MemStatus::Ok);
      CHECK((e.dirty() & (dirty::kBindingTables | dirty::kDynamicPointers)) == (dirty::kBindingTables | dirty::kDynamicPointers));
    }
    {
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
      CHECK(emit_pipeline_pointers(w, e, set, false) == MemStatus::Ok && w.count() == 10);
      CHECK(space[0] == 0x78260000u && space[1] == 0x40 && space[2] == 0x782a0000u && space[3] == 0x80 && space[4] == 0x782f0000u &&
            space[5] == 0x1000 && space[6] == 0x78240000u && space[7] == 0x2001 && space[8] == 0x780e0000u && space[9] == 0x2041);
      CHECK((e.dirty() & (dirty::kBindingTables | dirty::kDynamicPointers)) == 0);
    }
    // Everything: 10 + the PS constants.
    for (uint32_t room = 0; room <= 17; ++room) {
      for (uint32_t& x : space) x = 0xdeadbeefu;
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, room));
      const MemStatus st = emit_pipeline_pointers(w, e, set, true);
      if (room < 17) CHECK(st == MemStatus::NoSpace && w.count() == 0 && space[0] == 0xdeadbeefu);
      else CHECK(st == MemStatus::Ok && w.count() == 17 && space[10] == ((0x7817u << 16) | 5));
    }
    // A value that does not encode: nothing written, the bits stay.
    {
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
      CHECK(e.state_base_address(w, b) == MemStatus::Ok);
    }
    PipelinePointers bad = set;
    bad.state[5] = 0x2044;
    {
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
      CHECK(emit_pipeline_pointers(w, e, bad, false) == MemStatus::BadArgument && w.count() == 0);
      CHECK((e.dirty() & dirty::kDynamicPointers) != 0);
    }
    bad = set;
    bad.constant_count[4] = 5;
    {
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
      CHECK(emit_pipeline_pointers(w, e, bad, true) == MemStatus::BadArgument && w.count() == 0);
    }
    bad = set;
    bad.sampler_stages = 1u << 5;
    {
      hardware::intel_mem::IntelMemCommandWriter w(ArrayView<uint32_t>(space, 128));
      CHECK(emit_pipeline_pointers(w, e, bad, true) == MemStatus::BadArgument && w.count() == 0);
    }
  }
}

}  // namespace

int main() {
  test_helpers();
  test_vs();
  test_hs_te_ds();
  test_gs();
  test_ps();
  test_stream_output();
  test_clip_sf();
  test_sbe_wm();
  test_rast_multisample();
  test_pointers_constants();
  test_dynamic_state();
  test_small_commands();
  test_random_sweep();
  test_pipeline_pointers();
  if (g_failed) {
    printf("IntelGen7StageStateTest: %d failures\n", g_failed);
    return 1;
  }
  printf("IntelGen7StageStateTest: all passed\n");
  return 0;
}
