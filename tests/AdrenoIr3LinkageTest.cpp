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

// Host test of AdrenoIr3Linkage against docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 11.3.1, 11.3.2, 11.4 and 16 and the register
// companion Ir3ShaderIsa.StageRegisters.md: every register value below was assembled by hand from the companion's field positions, and
// the register offsets come from the companion's tables (A6xx and A7xx+ variants checked separately). A recording sink checks the writes
// in order, and every failure path (bad registers, missing features, quirks, a refusing sink) is driven.
#include <stdio.h>
#include "FakeAdrenoIr3StateSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Linkage.hpp"

using namespace hardware::adreno_ir3;
using hardware::adreno_ir3::testing::FakeAdrenoIr3StateSink;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

// Drives `call` with a sink that refuses its n-th call, for every n below the number of calls a full run makes.
template <typename Call>
void check_refusals(Call call, int line) {
  FakeAdrenoIr3StateSink full;
  if (call(full) != ProgramStatus::Ok) {
    printf("FAILED line %d: the full run failed\n", line);
    ++g_failed;
    return;
  }
  for (uint32_t limit = 0; limit < full.calls(); ++limit) {
    FakeAdrenoIr3StateSink refusing;
    refusing.limit = limit;
    if (call(refusing) != ProgramStatus::SinkRefused) {
      printf("FAILED line %d: limit %u did not report the refusal\n", line, limit);
      ++g_failed;
    }
  }
}

void expect(const FakeAdrenoIr3StateSink& sink, uint32_t index, uint32_t offset, uint32_t value, uint32_t mask, int line) {
  if (index >= sink.write_count) {
    printf("FAILED line %d: no write %u\n", line, index);
    ++g_failed;
    return;
  }
  const auto& w = sink.writes[index];
  if (w.offset != offset || w.value != value || w.mask != mask) {
    printf("FAILED line %d: write %u = {0x%x, 0x%x, 0x%x}, expected {0x%x, 0x%x, 0x%x}\n", line, index, w.offset, w.value, w.mask, offset, value,
           mask);
    ++g_failed;
  }
}
#define EXPECT(sink, i, offset, value, mask) expect(sink, i, offset, value, mask, __LINE__)

constexpr uint32_t kAll = 0xffffffffu;

void test_vertex_inputs() {
  const ChipInfo a630 = chip(0x06030001);
  const VertexAttribute attrs[] = {{0x04, 0xf}, {0x10, 0x3}, {0xbc, 0xf}};   // r1.x xyzw, r4.x xy, r47.x xyzw
  FakeAdrenoIr3StateSink sink;
  CHECK(write_vertex_attributes(a630, ArrayView<const VertexAttribute>(attrs, 3), sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 3);
  EXPECT(sink, 0, 0xa0d0, 0x04f, kAll);   // WRITEMASK[3:0], REGID[11:4]
  EXPECT(sink, 1, 0xa0d1, 0x103, kAll);
  EXPECT(sink, 2, 0xa0d2, 0xbcf, kAll);
  // Refusals: writemask 0 or above 0xf, a register run past r47.w, 0xfc, too many, pre-A6xx, a refusing sink.
  const VertexAttribute bad1[] = {{0x04, 0}};
  const VertexAttribute bad2[] = {{0xbd, 0xf}};   // r47.y .. r48.x
  const VertexAttribute bad3[] = {{0xfc, 0x1}};
  const VertexAttribute bad4[] = {{0x04, 0x10}};
  CHECK(write_vertex_attributes(a630, ArrayView<const VertexAttribute>(bad1, 1), sink) == ProgramStatus::BadArgument);
  CHECK(write_vertex_attributes(a630, ArrayView<const VertexAttribute>(bad2, 1), sink) == ProgramStatus::BadArgument);
  CHECK(write_vertex_attributes(a630, ArrayView<const VertexAttribute>(bad3, 1), sink) == ProgramStatus::BadArgument);
  CHECK(write_vertex_attributes(a630, ArrayView<const VertexAttribute>(bad4, 1), sink) == ProgramStatus::BadArgument);
  VertexAttribute many[33];
  CHECK(write_vertex_attributes(a630, ArrayView<const VertexAttribute>(many, 33), sink) == ProgramStatus::BadArgument);
  CHECK(write_vertex_attributes(a630, ArrayView<const VertexAttribute>(many, 32), sink) == ProgramStatus::Ok);
  CHECK(write_vertex_attributes(chip(0x05030000), ArrayView<const VertexAttribute>(attrs, 3), sink) == ProgramStatus::WrongGeneration);
  check_refusals([&](FakeAdrenoIr3StateSink& s) { return write_vertex_attributes(a630, ArrayView<const VertexAttribute>(attrs, 3), s); },
                 __LINE__);

  VertexSystemValues v;
  v.vertex_id = 0x08;     // r2.x
  v.instance_id = 0x09;   // r2.y
  v.view_id = 0x0a;
  v.tess_x = 0x10;
  v.tess_y = 0x11;
  v.gs_header = 0x00;
  v.primitive_id_to_fs = true;
  uint32_t regs[6];
  CHECK(vertex_system_value_registers(v, regs) == ProgramStatus::Ok);
  CHECK_EQ(regs[0], 0x0afc0908);
  CHECK_EQ(regs[1], 0xfcfc);
  CHECK_EQ(regs[2], 0x1110fcfc);
  CHECK_EQ(regs[3], 0xfc);
  CHECK_EQ(regs[4], 0xfc00);
  CHECK_EQ(regs[5], 1);
  sink.reset();
  CHECK(write_vertex_system_values(a630, v, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 6);
  for (uint32_t i = 0; i < 6; ++i) EXPECT(sink, i, 0xa001 + i, regs[i], kAll);
  // A8xx adds PC_VS_INPUT_CNTL.SIDEBAND_CNT[8:6] = 3 (vertex id, instance id, view id), masked.
  const ChipInfo a830 = chip(0x44050001);
  sink.reset();
  CHECK(write_vertex_system_values(a830, v, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 7);
  EXPECT(sink, 6, 0x9b0c, 3u << 6, 7u << 6);
  v.instance_id = kRegNotUsed;
  sink.reset();
  CHECK(write_vertex_system_values(a830, v, sink) == ProgramStatus::Ok);
  EXPECT(sink, 6, 0x9b0c, 2u << 6, 7u << 6);
  // A shared register or a0.x is not a system-value register.
  v.instance_id = 0xc0;
  CHECK(vertex_system_value_registers(v, regs) == ProgramStatus::BadArgument);
  v.instance_id = kRegA0;
  CHECK(write_vertex_system_values(a630, v, sink) == ProgramStatus::BadArgument);
  v.instance_id = 0xbf;
  CHECK(vertex_system_value_registers(v, regs) == ProgramStatus::Ok);
  CHECK(write_vertex_system_values(chip(0x05030000), v, sink) == ProgramStatus::WrongGeneration);
  check_refusals([&](FakeAdrenoIr3StateSink& s) { return write_vertex_system_values(a830, v, s); }, __LINE__);
}

FragmentInputs typical_inputs() {
  FragmentInputs in;
  in.ij[static_cast<uint32_t>(Barycentric::PerspPixel)] = 0x00;   // r0.x/r0.y
  in.ij[static_cast<uint32_t>(Barycentric::PerspCentroid)] = 0x02;
  in.face = 0x04;
  in.sample_id = 0x05;
  in.frag_coord = 0x08;        // r2.x..r2.w
  in.frag_coord_mask = 0x5;    // x and z: z needs the zw register too
  in.varyings = true;
  return in;
}

void test_fragment_inputs() {
  const ChipInfo a630 = chip(0x06030001);
  const FragmentInputs in = typical_inputs();
  FragmentInputRegisters r;
  CHECK(fragment_input_registers(a630, in, &r) == ProgramStatus::Ok);
  // SP_REG_PROG_ID_0: FACE 0x04, SAMPLEID 0x05, SAMPLEMASK 0xfc, CENTERRHW 0xfc.
  CHECK_EQ(r.prog_id[0], 0xfcfc0504);
  // _1: persp pixel 0x00, linear pixel 0xfc, persp centroid 0x02, linear centroid 0xfc.
  CHECK_EQ(r.prog_id[1], 0xfc02fc00);
  // _2: persp sample 0xfc, linear sample 0xfc, xy 0x08, zw 0x0a.
  CHECK_EQ(r.prog_id[2], 0x0a08fcfc);
  // _3: line length 0xfc, shading rate 0xfc.
  CHECK_EQ(r.prog_id[3], 0xfcfc);
  // 2 + 2 (two pairs) + 1 + 1 (face, sample id) + 2 + 2 (xy, zw).
  CHECK_EQ(r.sysval_regs, 10);
  // A630 is before A7xx gen2: face and frag coord force IJ_LINEAR_PIXEL (bit 3). Persp pixel bit 0, persp centroid bit 1, COORD_MASK 5 << 6.
  CHECK_EQ(r.interp, 0x1u | 0x2u | 0x8u | (5u << 6));
  CHECK_EQ(r.interp_mask, 0x3ffu);
  CHECK_EQ(r.rb_interp, 0x1u | 0x2u | 0x8u | (5u << 6) | (1u << 10));
  // RB_PS_INPUT_CNTL: FACENESS bit 2, SAMPLEID bit 3, FRAGCOORDSAMPLEMODE center (0).
  CHECK_EQ(r.ps_input, 0x4u | 0x8u);

  FakeAdrenoIr3StateSink sink;
  CHECK(write_fragment_inputs(a630, in, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 7);   // no SP_PS_CNTL_1 on A6xx
  EXPECT(sink, 0, 0xb983, r.prog_id[0], kAll);
  EXPECT(sink, 3, 0xb986, r.prog_id[3], kAll);
  EXPECT(sink, 4, 0x8005, r.interp, 0x3ff);
  EXPECT(sink, 5, 0x8809, r.rb_interp, kAll);
  EXPECT(sink, 6, 0x880a, r.ps_input, kAll);

  // A730 (A7xx gen1): still forces the linear pair; adds FACENESS[10] and CENTERRHW[11] to GRAS_CL_INTERP_CNTL and SP_PS_CNTL_1.
  const ChipInfo a730 = chip(0x07030001);
  CHECK(fragment_input_registers(a730, in, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.interp, 0x1u | 0x2u | 0x8u | (5u << 6) | (1u << 10));
  CHECK_EQ(r.interp_mask, 0xfffu);
  sink.reset();
  CHECK(write_fragment_inputs(a730, in, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 8);
  EXPECT(sink, 0, 0xa9c8, r.prog_id[0], kAll);
  EXPECT(sink, 4, 0xa9ae, 10, 0xff);
  EXPECT(sink, 5, 0x8005, r.interp, 0xfff);

  // A740 (A7xx gen2): the linear pair is implicit.
  const ChipInfo a740 = chip(0x43050a01);
  CHECK(fragment_input_registers(a740, in, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.interp & 0x3f, 0x3);
  // A830: GRAS_CL_INTERP_CNTL moved to 0x8080.
  const ChipInfo a830 = chip(0x44050001);
  sink.reset();
  CHECK(write_fragment_inputs(a830, in, sink) == ProgramStatus::Ok);
  EXPECT(sink, 5, 0x8080, 0x3u | (5u << 6) | (1u << 10), 0xfff);

  // CENTERRHW: the linear per-pixel enable, or the per-sample one under sample shading (with the sample frag-coord mode 3 << 4).
  FragmentInputs rhw;
  rhw.center_rhw = 0x10;
  CHECK(fragment_input_registers(a740, rhw, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.interp, 0x8u | (1u << 11));
  CHECK_EQ(r.prog_id[0], 0x10fcfcfc);
  CHECK_EQ(r.sysval_regs, 1);
  CHECK_EQ(r.ps_input, 1u << 6);
  rhw.sample_shading = true;
  CHECK(fragment_input_registers(a740, rhw, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.interp & 0x3f, 0x20);
  CHECK_EQ(r.ps_input, (1u << 6) | (3u << 4));

  // Only x/y of the fragment coordinate: no zw register.
  FragmentInputs xy;
  xy.frag_coord = 0xbe;        // r47.z, r47.w: enough for x, y
  xy.frag_coord_mask = 0x3;
  CHECK(fragment_input_registers(a740, xy, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.prog_id[2], 0xfcbefcfc);
  CHECK_EQ(r.sysval_regs, 2);
  xy.frag_coord_mask = 0x4;    // z needs r47.z + 2 = r48.x: refused
  CHECK(fragment_input_registers(a740, xy, &r) == ProgramStatus::BadArgument);

  // Shading rate: on A7xx gen1/gen2 it needs the sample mask; A750 (gen3) does not.
  FragmentInputs rate;
  rate.shading_rate = 0x0c;
  CHECK(fragment_input_registers(a740, rate, &r) == ProgramStatus::BadArgument);
  CHECK(write_fragment_inputs(a730, rate, sink) == ProgramStatus::BadArgument);
  rate.sample_mask = 0x0d;
  CHECK(fragment_input_registers(a740, rate, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.prog_id[3], 0x0cfc);
  CHECK_EQ(r.ps_input, 0x1u | (1u << 8));
  rate.sample_mask = kRegNotUsed;
  CHECK(fragment_input_registers(chip(0x43051401), rate, &r) == ProgramStatus::Ok);

  // Refusals: an i/j pair at r47.w, a mask without a coordinate, a coordinate without a mask, a mask above 0xf, a shared register.
  FragmentInputs bad;
  bad.ij[0] = 0xbf;
  CHECK(fragment_input_registers(a630, bad, &r) == ProgramStatus::BadArgument);
  bad = FragmentInputs();
  bad.frag_coord_mask = 1;
  CHECK(fragment_input_registers(a630, bad, &r) == ProgramStatus::BadArgument);
  bad = FragmentInputs();
  bad.frag_coord = 0;
  CHECK(fragment_input_registers(a630, bad, &r) == ProgramStatus::BadArgument);
  bad.frag_coord_mask = 0x13;
  CHECK(fragment_input_registers(a630, bad, &r) == ProgramStatus::BadArgument);
  bad = FragmentInputs();
  bad.face = 0xc0;
  CHECK(fragment_input_registers(a630, bad, &r) == ProgramStatus::BadArgument);
  CHECK(fragment_input_registers(chip(0x05030000), in, &r) == ProgramStatus::WrongGeneration);
  check_refusals([&](FakeAdrenoIr3StateSink& s) { return write_fragment_inputs(a730, in, s); }, __LINE__);
}

void test_texture_prefetch() {
  const ChipInfo a630 = chip(0x06030001);
  TexturePrefetch p[2];
  p[0].src_location = 4;
  p[0].samp = 3;
  p[0].tex = 17;
  p[0].dst = 0x08;
  p[0].wrmask = 0xf;
  p[1].src_location = 0x7f;
  p[1].samp = 15;
  p[1].tex = 31;
  p[1].dst = 0x3c;      // r15.x
  p[1].wrmask = 0x3;
  p[1].half = true;
  p[1].command = PrefetchCommand::Gather4g;
  TexturePrefetchState state;
  state.prefetches = ArrayView<const TexturePrefetch>(p, 2);
  state.ij_persp_pixel = 0x00;
  state.helpers_needed_after = false;
  FakeAdrenoIr3StateSink sink;
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 5);
  // CNTL: COUNT 2, IJ_WRITE_DISABLE 0, ENDOFQUAD 1 (bit 4); A6xx: only those fields.
  EXPECT(sink, 0, 0xa99e, 2u | (1u << 4), 0x1f);
  // A6xx CMD: SRC[6:0] 4, SAMP_ID[10:7] 3, TEX_ID[15:11] 17, DST[21:16] 8, WRMASK[25:22] 0xf, HALF[26], BINDLESS[28], CMD[31:29] 1.
  EXPECT(sink, 1, 0xa99f, 4u | (3u << 7) | (17u << 11) | (8u << 16) | (0xfu << 22) | (1u << 29), kAll);
  EXPECT(sink, 2, 0xa9a0, 0x7fu | (15u << 7) | (31u << 11) | (0x3cu << 16) | (0x3u << 22) | (1u << 26) | (3u << 29), kAll);
  EXPECT(sink, 3, 0xa9a3, 0, kAll);
  EXPECT(sink, 4, 0xa9a4, 0, kAll);

  // A7xx: narrower fields (SAMP_ID[9:7], TEX_ID[12:10], DST[18:13], WRMASK[22:19], HALF[23], BINDLESS[25], CMD[29:26]) and CONSTSLOTID.
  const ChipInfo a730 = chip(0x07030001);
  TexturePrefetch b;
  b.src_location = 8;
  b.samp = 1;            // descriptor sets with bindless
  b.tex = 2;
  b.bindless = true;
  b.bindless_samp = 0x1234;
  b.bindless_tex = 0xabcd;
  b.dst = 0x04;
  b.wrmask = 0x7;
  state.prefetches = ArrayView<const TexturePrefetch>(&b, 1);
  state.ij_persp_pixel = kRegNotUsed;
  state.helpers_needed_after = true;
  sink.reset();
  CHECK(write_texture_prefetch(a730, state, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0xa99e, 1u | (1u << 3) | (0x1ffu << 6) | (0x1ffu << 16), 0x1ff7fdf);
  EXPECT(sink, 1, 0xa99f, 8u | (1u << 7) | (2u << 10) | (4u << 13) | (7u << 19) | (1u << 25) | (1u << 26), kAll);
  EXPECT(sink, 2, 0xa9a3, 0x1234u | (0xabcdu << 16), kAll);
  // The A7xx sampler field is 3 bits.
  b.samp = 8;
  CHECK(write_texture_prefetch(a730, state, sink) == ProgramStatus::FieldOverflow);
  b.samp = 1;

  // No prefetches: only the control register (COUNT 0, IJ_WRITE_DISABLE when unused).
  state.prefetches = ArrayView<const TexturePrefetch>();
  sink.reset();
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 1);
  EXPECT(sink, 0, 0xa99e, 1u << 3, 0x1f);
  // A810 and A8xx gen2 have no texture prefetch.
  CHECK(write_texture_prefetch(chip(0x44010000), state, sink) == ProgramStatus::Ok);
  state.prefetches = ArrayView<const TexturePrefetch>(p, 1);
  CHECK(write_texture_prefetch(chip(0x44010000), state, sink) == ProgramStatus::NotSupported);
  CHECK(write_texture_prefetch(chip(0x44050001), state, sink) == ProgramStatus::FieldOverflow);   // texture 17: 3-bit field from A7xx
  state.prefetches = ArrayView<const TexturePrefetch>(&b, 1);
  CHECK(write_texture_prefetch(chip(0x44050001), state, sink) == ProgramStatus::Ok);   // A830 keeps the prefetch
  state.prefetches = ArrayView<const TexturePrefetch>(p, 1);

  // Refusals: the shader's persp pixel pair elsewhere than r0.x, more than 4, a destination past r15.w, the unknown commands, a
  // write mask of 0, bindless indices without bindless, a source location above 7 bits, pre-A6xx.
  state.ij_persp_pixel = 0x04;
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::BadArgument);
  state.ij_persp_pixel = 0x00;
  TexturePrefetch five[5];
  state.prefetches = ArrayView<const TexturePrefetch>(five, 5);
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::BadArgument);
  TexturePrefetch q = p[0];
  state.prefetches = ArrayView<const TexturePrefetch>(&q, 1);
  q.dst = 0x3d;   // r15.y + 4 components = past r15.w
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::FieldOverflow);
  q.wrmask = 0x7;
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::Ok);
  q = p[0];
  q.command = static_cast<PrefetchCommand>(6);
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::BadArgument);
  q.command = static_cast<PrefetchCommand>(0);
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::BadArgument);
  q = p[0];
  q.wrmask = 0;
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::BadArgument);
  q = p[0];
  q.bindless_tex = 1;
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::BadArgument);
  q = p[0];
  q.src_location = 0x80;
  CHECK(write_texture_prefetch(a630, state, sink) == ProgramStatus::FieldOverflow);
  CHECK(write_texture_prefetch(chip(0x05030000), state, sink) == ProgramStatus::WrongGeneration);
  state.prefetches = ArrayView<const TexturePrefetch>(p, 2);
  check_refusals([&](FakeAdrenoIr3StateSink& s) { return write_texture_prefetch(a630, state, s); }, __LINE__);
}

void test_fragment_outputs() {
  const ChipInfo a630 = chip(0x06030001);
  const ColorOutput colors[3] = {{0x00, false, 0xf}, {kRegNotUsed, false, 0xf}, {0x10, true, 0x3}};
  FragmentOutputs out;
  out.depth = 0x0c;
  out.colors = ArrayView<const ColorOutput>(colors, 3);
  FakeAdrenoIr3StateSink sink;
  CHECK(write_fragment_outputs(a630, out, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 9);
  // SP_PS_OUTPUT_CNTL: DEPTH_REGID[15:8] 0x0c, SAMPMASK 0xfc, STENCILREF 0xfc.
  EXPECT(sink, 0, 0xa98c, 0xfcfc0c00, kAll);
  EXPECT(sink, 1, 0xa98d, 3, kAll);
  EXPECT(sink, 2, 0xa98e, 0x000, kAll);
  EXPECT(sink, 3, 0xa98f, 0x0fc, kAll);
  EXPECT(sink, 4, 0xa990, 0x110, kAll);   // HALF_PRECISION[8]
  // SP_PS_OUTPUT_MASK: RT0 0xf, RT1 0 (not written), RT2 0x3.
  EXPECT(sink, 5, 0xa98b, 0x30f, kAll);
  EXPECT(sink, 6, 0x880b, 0x2, kAll);     // FRAG_WRITES_Z
  EXPECT(sink, 7, 0x880c, 3, kAll);
  EXPECT(sink, 8, 0x880d, 0x30f, kAll);
  // Dual source, sample mask and stencil.
  out.dual_source = true;
  out.sample_mask = 0x0d;
  out.stencil_ref = 0x0e;
  sink.reset();
  CHECK(write_fragment_outputs(a630, out, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0xa98c, 0x0e0d0c01, kAll);
  EXPECT(sink, 6, 0x880b, 0xf, kAll);
  // Refusals: dual source with one target, more than 8, a colour running past r47.w, a depth in a shared register, A5xx.
  const ColorOutput one[1] = {{0x00, false, 0xf}};
  out.colors = ArrayView<const ColorOutput>(one, 1);
  CHECK(write_fragment_outputs(a630, out, sink) == ProgramStatus::BadArgument);
  out.dual_source = false;
  CHECK(write_fragment_outputs(a630, out, sink) == ProgramStatus::Ok);
  ColorOutput nine[9];
  out.colors = ArrayView<const ColorOutput>(nine, 9);
  CHECK(write_fragment_outputs(a630, out, sink) == ProgramStatus::BadArgument);
  const ColorOutput past[1] = {{0xbd, false, 0xf}};
  out.colors = ArrayView<const ColorOutput>(past, 1);
  CHECK(write_fragment_outputs(a630, out, sink) == ProgramStatus::BadArgument);
  out.colors = ArrayView<const ColorOutput>(one, 1);
  out.depth = 0xc0;
  CHECK(write_fragment_outputs(a630, out, sink) == ProgramStatus::BadArgument);
  out.depth = kRegNotUsed;
  CHECK(write_fragment_outputs(chip(0x05030000), out, sink) == ProgramStatus::WrongGeneration);
  out.colors = ArrayView<const ColorOutput>(colors, 3);
  check_refusals([&](FakeAdrenoIr3StateSink& s) { return write_fragment_outputs(a630, out, s); }, __LINE__);
}

void test_output_map() {
  const ChipInfo a630 = chip(0x06030001);
  // Position r1 at location 0, a vec2 in r2.x at 4, a vec3 in r3.y at 8.
  const VaryingOutput outs[3] = {{0x04, 0xf, 0}, {0x08, 0x3, 4}, {0x0d, 0x7, 8}};
  FakeAdrenoIr3StateSink sink;
  CHECK(write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(outs, 3), kRegNotUsed, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 4);
  EXPECT(sink, 0, 0xa802, 3, kAll);
  EXPECT(sink, 1, 0xa803, 0x04u | (0xfu << 8) | (0x08u << 16) | (0x3u << 24), kAll);
  EXPECT(sink, 2, 0xa804, 0x0du | (0x7u << 8), kAll);
  EXPECT(sink, 3, 0xa813, 0x00u | (4u << 8) | (8u << 16), kAll);
  // DS and GS use their own blocks; the GS carries FLAGS_REGID[13:6].
  sink.reset();
  CHECK(write_output_map(a630, Stage::Domain, ArrayView<const VaryingOutput>(outs, 1), kRegNotUsed, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0xa842, 1, kAll);
  EXPECT(sink, 1, 0xa843, 0xf04, kAll);
  EXPECT(sink, 2, 0xa853, 0, kAll);
  sink.reset();
  CHECK(write_output_map(a630, Stage::Geometry, ArrayView<const VaryingOutput>(outs, 1), 0x14, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0xa873, 1u | (0x14u << 6), kAll);
  EXPECT(sink, 1, 0xa874, 0xf04, kAll);
  EXPECT(sink, 2, 0xa884, 0, kAll);
  // 32 outputs fill all 16 + 8 registers; the last location lands in the top byte of VPC_DEST[7].
  VaryingOutput many[33];
  for (uint32_t i = 0; i < 33; ++i) many[i] = {static_cast<uint8_t>(i * 4 % 0xc0), 0x1, static_cast<uint8_t>(i * 4)};
  sink.reset();
  CHECK(write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(many, 32), kRegNotUsed, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 1 + 16 + 8);
  EXPECT(sink, 24, 0xa81a, (112u) | (116u << 8) | (120u << 16) | (124u << 24), kAll);
  // Refusals: 33 outputs, HS/FS/CS, flags outside the GS, an empty mask, 0xfc, a register run past r47.w, A5xx.
  CHECK(write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(many, 33), kRegNotUsed, sink) == ProgramStatus::BadArgument);
  CHECK(write_output_map(a630, Stage::Hull, ArrayView<const VaryingOutput>(outs, 1), kRegNotUsed, sink) == ProgramStatus::BadArgument);
  CHECK(write_output_map(a630, Stage::Fragment, ArrayView<const VaryingOutput>(outs, 1), kRegNotUsed, sink) == ProgramStatus::BadArgument);
  CHECK(write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(outs, 1), 0x14, sink) == ProgramStatus::BadArgument);
  CHECK(write_output_map(a630, Stage::Geometry, ArrayView<const VaryingOutput>(outs, 1), 0xc0, sink) == ProgramStatus::BadArgument);
  const VaryingOutput bad1[1] = {{0x04, 0x0, 0}};
  const VaryingOutput bad2[1] = {{kRegNotUsed, 0x1, 0}};
  const VaryingOutput bad3[1] = {{0xbe, 0x7, 0}};
  CHECK(write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(bad1, 1), kRegNotUsed, sink) == ProgramStatus::BadArgument);
  CHECK(write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(bad2, 1), kRegNotUsed, sink) == ProgramStatus::BadArgument);
  CHECK(write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(bad3, 1), kRegNotUsed, sink) == ProgramStatus::BadArgument);
  CHECK(write_output_map(chip(0x05030000), Stage::Vertex, ArrayView<const VaryingOutput>(outs, 1), kRegNotUsed, sink) ==
        ProgramStatus::WrongGeneration);
  check_refusals(
      [&](FakeAdrenoIr3StateSink& s) { return write_output_map(a630, Stage::Vertex, ArrayView<const VaryingOutput>(outs, 3), kRegNotUsed, s); },
      __LINE__);
}

void test_fragment_varyings() {
  FragmentVaryings v;
  v.total_components = 6;   // 2 vec4 slots: even
  v.read_mask[0] = 0x3f;
  v.primitive_id_location = 8;
  // A630: no padding quirk.
  FakeAdrenoIr3StateSink sink;
  CHECK(write_fragment_varyings(chip(0x06030001), v, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 5);
  // NUMNONPOSVAR 6, PRIMIDLOC 8 << 8, VARYING bit 16, VIEWIDLOC 0xff << 24.
  EXPECT(sink, 0, 0x9304, 6u | (8u << 8) | (1u << 16) | (0xffu << 24), kAll);
  EXPECT(sink, 1, 0x9212, 0xffffffc0, kAll);
  EXPECT(sink, 4, 0x9215, 0xffffffff, kAll);
  // A730 (QCTDD08049535): 6 components = 2 vec4, even, no padding; 9 components = 3 vec4, odd: 13.
  sink.reset();
  CHECK(write_fragment_varyings(chip(0x07030001), v, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0x9304, 6u | (8u << 8) | (1u << 16) | (0xffu << 24), kAll);
  v.total_components = 9;
  sink.reset();
  CHECK(write_fragment_varyings(chip(0x07030001), v, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0x9304, 13u | (8u << 8) | (1u << 16) | (0xffu << 24), kAll);
  // A750 (gen3) has no quirk; A830 moves the registers.
  sink.reset();
  CHECK(write_fragment_varyings(chip(0x43051401), v, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0x9304, 9u | (8u << 8) | (1u << 16) | (0xffu << 24), kAll);
  sink.reset();
  CHECK(write_fragment_varyings(chip(0x44050001), v, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0x9303, 9u | (8u << 8) | (1u << 16) | (0xffu << 24), kAll);
  EXPECT(sink, 1, 0x9252, 0xffffffc0, kAll);
  // No varyings: VARYING clear.
  FragmentVaryings none;
  sink.reset();
  CHECK(write_fragment_varyings(chip(0x06030001), none, sink) == ProgramStatus::Ok);
  EXPECT(sink, 0, 0x9304, 0xff00ff00u, kAll);
  // NUMNONPOSVAR is 8 bits.
  v.total_components = 256;
  CHECK(write_fragment_varyings(chip(0x06030001), v, sink) == ProgramStatus::FieldOverflow);
  v.total_components = 253;   // 64 vec4 (even), no padding on A630
  CHECK(write_fragment_varyings(chip(0x06030001), v, sink) == ProgramStatus::Ok);
  v.total_components = 252;   // 63 vec4: padded to 256 on A730
  CHECK(write_fragment_varyings(chip(0x07030001), v, sink) == ProgramStatus::FieldOverflow);
  CHECK(write_fragment_varyings(chip(0x05030000), none, sink) == ProgramStatus::WrongGeneration);
  check_refusals([&](FakeAdrenoIr3StateSink& s) { return write_fragment_varyings(chip(0x06030001), none, s); }, __LINE__);
}

void test_varying_modes() {
  uint8_t interp[20] = {};
  interp[0] = 1;
  interp[15] = 3;
  interp[16] = 2;
  uint8_t replace[3] = {0, 3, 0};
  FakeAdrenoIr3StateSink sink;
  CHECK(write_varying_modes(chip(0x06030001), ArrayView<const uint8_t>(interp, 20), ArrayView<const uint8_t>(replace, 3), sink) ==
        ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 16);
  EXPECT(sink, 0, 0x9200, 1u | (3u << 30), kAll);
  EXPECT(sink, 1, 0x9201, 2, kAll);
  EXPECT(sink, 7, 0x9207, 0, kAll);
  EXPECT(sink, 8, 0x9208, 3u << 2, kAll);
  sink.reset();
  CHECK(write_varying_modes(chip(0x44050001), ArrayView<const uint8_t>(interp, 20), ArrayView<const uint8_t>(replace, 3), sink) ==
        ProgramStatus::Ok);
  EXPECT(sink, 0, 0x9240, 1u | (3u << 30), kAll);
  EXPECT(sink, 8, 0x9248, 3u << 2, kAll);
  // The last of 128 components lands in the top bits of the last register.
  uint8_t all[129];
  for (uint8_t& c : all) c = 0;
  all[127] = 2;
  sink.reset();
  CHECK(write_varying_modes(chip(0x06030001), ArrayView<const uint8_t>(all, 128), ArrayView<const uint8_t>(), sink) == ProgramStatus::Ok);
  EXPECT(sink, 7, 0x9207, 2u << 30, kAll);
  CHECK(write_varying_modes(chip(0x06030001), ArrayView<const uint8_t>(all, 129), ArrayView<const uint8_t>(), sink) == ProgramStatus::BadArgument);
  interp[3] = 4;
  CHECK(write_varying_modes(chip(0x06030001), ArrayView<const uint8_t>(interp, 20), ArrayView<const uint8_t>(), sink) == ProgramStatus::BadArgument);
  replace[2] = 7;
  CHECK(write_varying_modes(chip(0x06030001), ArrayView<const uint8_t>(), ArrayView<const uint8_t>(replace, 3), sink) == ProgramStatus::BadArgument);
  CHECK(write_varying_modes(chip(0x05030000), ArrayView<const uint8_t>(), ArrayView<const uint8_t>(), sink) == ProgramStatus::WrongGeneration);
  check_refusals([&](FakeAdrenoIr3StateSink& s) {
    return write_varying_modes(chip(0x06030001), ArrayView<const uint8_t>(), ArrayView<const uint8_t>(), s);
  }, __LINE__);
}

void test_legacy_linkage() {
  const ChipInfo a320 = chip(0x03020000);
  const ChipInfo a420 = chip(0x04020000);
  const ChipInfo a530 = chip(0x05030000);
  const ChipInfo a630 = chip(0x06030001);
  CHECK_EQ(bary_location(a320, 0), 8);
  CHECK_EQ(bary_location(a420, 5), 13);
  CHECK_EQ(bary_location(a530, 5), 5);
  CHECK_EQ(bary_location(a630, 5), 5);

  // The VS writes location 0-3 (xyzw) and 4-5 (xy); the FS reads 0-1, 5, 6 and 9: 6 and 9 are missing.
  const VaryingOutput outs[2] = {{0x04, 0xf, 0}, {0x08, 0x3, 4}};
  const uint32_t read[4] = {0x263, 0, 0, 0};
  VaryingOutput extra[4];
  LegacyMapCompletion result;
  CHECK(complete_legacy_output_map(a530, ArrayView<const VaryingOutput>(outs, 2), read, true, ArrayView<VaryingOutput>(extra, 4), &result));
  CHECK_EQ(result.added, 2);
  CHECK(!result.position_at_r0);
  CHECK_EQ(extra[0].regid, 0);
  CHECK_EQ(extra[0].location, 6);
  CHECK_EQ(extra[0].compmask, 1);
  CHECK_EQ(extra[1].location, 9);
  // A3xx also needs a position output when the VS has none.
  CHECK(complete_legacy_output_map(a320, ArrayView<const VaryingOutput>(outs, 2), read, false, ArrayView<VaryingOutput>(extra, 4), &result));
  CHECK(result.position_at_r0);
  CHECK(complete_legacy_output_map(a420, ArrayView<const VaryingOutput>(outs, 2), read, false, ArrayView<VaryingOutput>(extra, 4), &result));
  CHECK(!result.position_at_r0);
  // A gap in the component mask is not covered: a mask 0x5 output at 12 covers 12 and 14, not 13.
  const VaryingOutput holey[1] = {{0x04, 0x5, 12}};
  const uint32_t read13[4] = {1u << 13 | 1u << 14, 0, 0, 0};
  CHECK(complete_legacy_output_map(a530, ArrayView<const VaryingOutput>(holey, 1), read13, true, ArrayView<VaryingOutput>(extra, 4), &result));
  CHECK_EQ(result.added, 1);
  CHECK_EQ(extra[0].location, 13);
  // The last location (127) and a too small buffer.
  const uint32_t read_last[4] = {0, 0, 0, 0x80000000u};
  CHECK(complete_legacy_output_map(a530, ArrayView<const VaryingOutput>(), read_last, true, ArrayView<VaryingOutput>(extra, 4), &result));
  CHECK_EQ(extra[0].location, 127);
  CHECK(!complete_legacy_output_map(a530, ArrayView<const VaryingOutput>(outs, 2), read, true, ArrayView<VaryingOutput>(extra, 1), &result));
  // A6xx+: nothing to add.
  CHECK(complete_legacy_output_map(a630, ArrayView<const VaryingOutput>(outs, 2), read, false, ArrayView<VaryingOutput>(), &result));
  CHECK_EQ(result.added, 0);
  CHECK(!result.position_at_r0);
}

}  // namespace

int main() {
  test_vertex_inputs();
  test_fragment_inputs();
  test_texture_prefetch();
  test_fragment_outputs();
  test_output_map();
  test_fragment_varyings();
  test_varying_modes();
  test_legacy_linkage();
  if (g_failed != 0) {
    printf("AdrenoIr3LinkageTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3LinkageTest: all passed\n");
  return 0;
}
