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

// Host test of AdrenoIr3Constants against docs/Hardware/Qualcomm/Ir3ShaderIsa.md sections 11.3.3, 11.3.5 and 11.6: the constant-area
// layout, the driver-parameter blocks dword by dword, the primitive parameters, the tessellation-factor records, the header fields, the
// primitive map, and the A4xx HLSQ_CL registers (checked against the vendor's own A4xx values quoted in 11.3.5). Every expected value was
// worked out by hand from the document.
#include <stdio.h>
#include <string.h>
#include "FakeAdrenoIr3StateSink.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Constants.hpp"

using namespace hardware::adreno_ir3;
using hardware::adreno_ir3::testing::FakeAdrenoIr3StateSink;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

ChipInfo chip(uint64_t id) { return identify_chip(id).value(); }

uint32_t& area(ConstLayoutRequest& r, ConstArea a) { return r.dwords[static_cast<uint32_t>(a)]; }

void test_layout_order_and_alignment() {
  const ChipInfo a630 = chip(0x06030001);
  ConstLayoutRequest r;
  r.stage = Stage::Vertex;
  area(r, ConstArea::UserConstants) = 5;          // 2 vec4
  area(r, ConstArea::DriverParams) = 40;          // 10 vec4
  area(r, ConstArea::UboRanges) = 16;             // 4 vec4
  area(r, ConstArea::PrimitiveParams) = 4;        // 1 vec4
  area(r, ConstArea::PrimitiveMap) = 6;           // 2 vec4
  area(r, ConstArea::Immediates) = 3;             // 1 vec4
  ConstLayout l;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::Ok);
  // Upload unit 4 vec4 on A6xx: 0..2, 4..14, 16..20, 20..21, 24..26, 28..29.
  CHECK_EQ(l.offset(ConstArea::UserConstants), 0);
  CHECK_EQ(l.size(ConstArea::UserConstants), 2);
  CHECK_EQ(l.offset(ConstArea::DriverParams), 4);
  CHECK_EQ(l.size(ConstArea::DriverParams), 10);
  CHECK_EQ(l.offset(ConstArea::UboRanges), 16);
  CHECK_EQ(l.offset(ConstArea::PrimitiveParams), 20);
  CHECK_EQ(l.offset(ConstArea::PrimitiveMap), 24);
  CHECK_EQ(l.offset(ConstArea::Immediates), 28);
  CHECK_EQ(l.used_vec4, 29);
  CHECK(!l.used(ConstArea::DynamicDescriptors));
  CHECK(!l.used(ConstArea::BindlessBases));
  // A3xx: upload unit 8 vec4.
  const ChipInfo a320 = chip(0x03020000);
  ConstLayoutRequest r3;
  r3.stage = Stage::Fragment;
  area(r3, ConstArea::UserConstants) = 4;
  area(r3, ConstArea::UboPointers) = 3;
  area(r3, ConstArea::Immediates) = 40;
  CHECK(const_layout(a320, r3, &l) == ConstLayoutStatus::Ok);
  CHECK_EQ(l.offset(ConstArea::UboPointers), 8);
  CHECK_EQ(l.offset(ConstArea::Immediates), 16);
  CHECK_EQ(l.used_vec4, 26);
  // Empty request: nothing used.
  ConstLayoutRequest empty;
  CHECK(const_layout(a630, empty, &l) == ConstLayoutStatus::Ok);
  CHECK_EQ(l.used_vec4, 0);
}

void test_layout_refusals() {
  const ChipInfo a630 = chip(0x06030001);
  const ChipInfo a420 = chip(0x04020000);
  const ChipInfo a750 = chip(0x43051401);
  const ChipInfo a740 = chip(0x43050a01);
  ConstLayout l;
  l.used_vec4 = 77;
  ConstLayoutRequest r;
  // Driver parameters: DS and GS have none, the others a fixed size.
  r.stage = Stage::Domain;
  area(r, ConstArea::DriverParams) = 8;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::AreaNotOnStage);
  CHECK_EQ(l.used_vec4, 77);   // untouched on failure
  r.stage = Stage::Hull;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::Ok);
  area(r, ConstArea::DriverParams) = 12;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::WrongSize);
  r = ConstLayoutRequest();
  r.stage = Stage::Fragment;
  area(r, ConstArea::PrimitiveParams) = 4;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::AreaNotOnStage);
  r.stage = Stage::Hull;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::WrongSize);   // HS takes 8
  area(r, ConstArea::PrimitiveParams) = 8;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::Ok);
  r = ConstLayoutRequest();
  r.stage = Stage::Compute;
  area(r, ConstArea::PrimitiveMap) = 4;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::AreaNotOnStage);
  r.stage = Stage::Geometry;
  area(r, ConstArea::PrimitiveMap) = kMaxPrimitiveMapSlots + 1;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::WrongSize);
  // UBO pointers and TFBO: A3xx/A4xx only; TFBO only in the VS. Inline uniforms: A7xx gen3+.
  r = ConstLayoutRequest();
  area(r, ConstArea::UboPointers) = 4;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::AreaNotOnChip);
  CHECK(const_layout(a420, r, &l) == ConstLayoutStatus::Ok);
  r = ConstLayoutRequest();
  r.stage = Stage::Fragment;
  area(r, ConstArea::TransformFeedback) = 4;
  CHECK(const_layout(a420, r, &l) == ConstLayoutStatus::AreaNotOnStage);
  r.stage = Stage::Vertex;
  CHECK(const_layout(a420, r, &l) == ConstLayoutStatus::Ok);
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::AreaNotOnChip);
  r = ConstLayoutRequest();
  area(r, ConstArea::GlobalInline) = 4;
  CHECK(const_layout(a740, r, &l) == ConstLayoutStatus::AreaNotOnChip);
  CHECK(const_layout(a750, r, &l) == ConstLayoutStatus::Ok);
  // The usable constants: 512 vec4 on A6xx graphics, 256 for A6xx compute, 448/192 on A5xx.
  r = ConstLayoutRequest();
  area(r, ConstArea::UserConstants) = 512 * 4;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::Ok);
  CHECK_EQ(l.used_vec4, 512);
  area(r, ConstArea::Immediates) = 1;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::TooLarge);
  r = ConstLayoutRequest();
  r.stage = Stage::Compute;
  area(r, ConstArea::UserConstants) = 256 * 4;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::Ok);
  area(r, ConstArea::UserConstants) = 256 * 4 + 1;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::TooLarge);
  const ChipInfo a530 = chip(0x05030000);
  area(r, ConstArea::UserConstants) = 192 * 4;
  CHECK(const_layout(a530, r, &l) == ConstLayoutStatus::Ok);
  area(r, ConstArea::UserConstants) = 192 * 4 + 4;
  CHECK(const_layout(a530, r, &l) == ConstLayoutStatus::TooLarge);
  r.stage = Stage::Vertex;
  area(r, ConstArea::UserConstants) = 448 * 4;
  CHECK(const_layout(a530, r, &l) == ConstLayoutStatus::Ok);
  area(r, ConstArea::UserConstants) = 448 * 4 + 1;
  CHECK(const_layout(a530, r, &l) == ConstLayoutStatus::TooLarge);
  // Huge sizes do not wrap.
  r = ConstLayoutRequest();
  area(r, ConstArea::UserConstants) = 0xffffffffu;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::TooLarge);
  // Every name is defined.
  for (uint32_t i = 0; i < kConstAreaCount; ++i) CHECK(strcmp(const_area_name(static_cast<ConstArea>(i)), "unknown") != 0);
  CHECK(strcmp(const_area_name(static_cast<ConstArea>(kConstAreaCount)), "unknown") == 0);
  CHECK(strcmp(const_layout_status_name(ConstLayoutStatus::TooLarge), "too large") == 0);
}

void test_driver_params() {
  ComputeDriverParams c;
  c.num_work_groups[0] = 10; c.num_work_groups[1] = 11; c.num_work_groups[2] = 12;
  c.work_dim = 3;
  c.base_group[0] = 20; c.base_group[1] = 21; c.base_group[2] = 22;
  c.subgroup_size = 64;
  c.local_size[0] = 30; c.local_size[1] = 31; c.local_size[2] = 32;
  c.subgroup_id_shift = 6;
  c.work_group_id[0] = 40; c.work_group_id[1] = 41; c.work_group_id[2] = 42;
  uint32_t cd[16];
  for (uint32_t& d : cd) d = 0xdead;
  fill_driver_params(c, cd);
  const uint32_t expected_cs[16] = {10, 11, 12, 3, 20, 21, 22, 64, 30, 31, 32, 6, 40, 41, 42, 0};
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(cd[i], expected_cs[i]);

  VertexDriverParams v;
  v.draw_id = 1; v.base_vertex = 0xfffffffeu; v.base_instance = 3; v.max_vertex_count = 4; v.is_indexed = true; v.view_index = 5;
  v.draw_id_offset = 6;
  for (uint32_t p = 0; p < 8; ++p) {
    for (uint32_t k = 0; k < 4; ++k) v.clip_planes[p][k] = 0x100 + p * 4 + k;
  }
  uint32_t vd[40];
  for (uint32_t& d : vd) d = 0xdead;
  fill_driver_params(v, vd);
  CHECK_EQ(vd[0], 1);
  CHECK_EQ(vd[1], 0xfffffffeu);
  CHECK_EQ(vd[2], 3);
  CHECK_EQ(vd[3], 4);
  CHECK_EQ(vd[4], 0xffffffffu);
  CHECK_EQ(vd[5], 5);
  CHECK_EQ(vd[6], 6);
  for (uint32_t i = 0; i < 32; ++i) CHECK_EQ(vd[7 + i], 0x100 + i);
  CHECK_EQ(vd[39], 0);
  v.is_indexed = false;
  fill_driver_params(v, vd);
  CHECK_EQ(vd[4], 0);

  TessControlDriverParams t;
  t.default_outer[0] = 0x3f800000; t.default_outer[1] = 0x40000000; t.default_outer[2] = 0x40400000; t.default_outer[3] = 0x40800000;
  t.default_inner[0] = 0x3f000000; t.default_inner[1] = 0x3e800000;
  uint32_t td[8];
  for (uint32_t& d : td) d = 0xdead;
  fill_driver_params(t, td);
  const uint32_t expected_tcs[8] = {0x3f800000, 0x40000000, 0x40400000, 0x40800000, 0x3f000000, 0x3e800000, 0, 0};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(td[i], expected_tcs[i]);

  FragmentDriverParams f;
  f.subgroup_size = 128; f.invocation_count = 4; f.alpha_to_coverage = 1;
  f.frag_size[0] = 2; f.frag_size[1] = 3; f.frag_offset[0] = 4; f.frag_offset[1] = 5;
  f.gmem_frag_scale[0] = 6; f.gmem_frag_scale[1] = 7; f.gmem_frag_offset[0] = 8; f.gmem_frag_offset[1] = 9;
  uint32_t fd[16];
  for (uint32_t& d : fd) d = 0xdead;
  fill_driver_params(f, fd);
  const uint32_t expected_fs[16] = {128, 0, 0, 0, 4, 1, 0, 0, 2, 3, 4, 5, 6, 7, 8, 9};
  for (uint32_t i = 0; i < 16; ++i) CHECK_EQ(fd[i], expected_fs[i]);

  CHECK_EQ(driver_param_dwords(Stage::Compute), 16);
  CHECK_EQ(driver_param_dwords(Stage::Vertex), 40);
  CHECK_EQ(driver_param_dwords(Stage::Hull), 8);
  CHECK_EQ(driver_param_dwords(Stage::Fragment), 16);
  CHECK_EQ(driver_param_dwords(Stage::Domain), 0);
  CHECK_EQ(driver_param_dwords(Stage::Geometry), 0);
}

void test_driver_param_upload() {
  const ChipInfo a630 = chip(0x06030001);
  ConstLayoutRequest r;
  r.stage = Stage::Compute;
  area(r, ConstArea::UserConstants) = 8;     // 2 vec4 -> driver params at vec4 4
  area(r, ConstArea::DriverParams) = 16;
  ConstLayout l;
  CHECK(const_layout(a630, r, &l) == ConstLayoutStatus::Ok);
  CHECK_EQ(indirect_dispatch_dword(l).value(), 16);   // vec4 4 = dword 16
  ConstLayout none;
  CHECK(!indirect_dispatch_dword(none).has_value());

  ComputeDriverParams c;
  c.num_work_groups[0] = 7;
  c.work_dim = 1;
  uint32_t dwords[16];
  fill_driver_params(c, dwords);
  FakeAdrenoIr3StateSink sink;
  CHECK(write_const_area(a630, Stage::Compute, l, ConstArea::DriverParams, 8, ArrayView<const uint32_t>(dwords, 16), sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.packet_count, 1);
  CHECK_EQ(sink.packets[0].opcode, kOpLoadState6Frag);
  // dword 0: DST_OFF 4, ST6_CONSTANTS (1 << 14), SS6_DIRECT, SB6_CS_SHADER 0xd << 18, NUM_UNIT 4 << 22.
  CHECK_EQ(sink.payload(0)[0], 4u | (1u << 14) | (0xdu << 18) | (4u << 22));
  CHECK_EQ(sink.payload(0)[3], 7);
  CHECK_EQ(sink.payload(0)[6], 1);
  // Cut at constlen: with constlen 6 only vec4 4 and 5 are loaded.
  sink.reset();
  CHECK(write_const_area(a630, Stage::Compute, l, ConstArea::DriverParams, 6, ArrayView<const uint32_t>(dwords, 16), sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.payload(0)[0] >> 22, 2);
  // Refusals: an unused area, more data than the area, an empty view, a sink that refuses.
  sink.reset();
  CHECK(write_const_area(a630, Stage::Compute, l, ConstArea::Immediates, 8, ArrayView<const uint32_t>(dwords, 16), sink) == ProgramStatus::BadArgument);
  uint32_t big[17] = {};
  CHECK(write_const_area(a630, Stage::Compute, l, ConstArea::DriverParams, 8, ArrayView<const uint32_t>(big, 17), sink) == ProgramStatus::BadArgument);
  CHECK(write_const_area(a630, Stage::Compute, l, ConstArea::DriverParams, 8, ArrayView<const uint32_t>(), sink) == ProgramStatus::BadArgument);
  sink.limit = 0;
  CHECK(write_const_area(a630, Stage::Compute, l, ConstArea::DriverParams, 8, ArrayView<const uint32_t>(dwords, 16), sink) == ProgramStatus::SinkRefused);
  CHECK(write_const_area(chip(0x05030000), Stage::Compute, l, ConstArea::DriverParams, 8, ArrayView<const uint32_t>(dwords, 16), sink) ==
        ProgramStatus::WrongGeneration);
}

void test_primitive_params() {
  // A VS writing 3 vec4 slots (12 dwords) feeding a 3-vertex patch: vertex stride 48 bytes, primitive stride 144.
  const LinkStrides vs = link_strides(12, 3).value();
  CHECK_EQ(vs.vertex_stride, 48);
  CHECK_EQ(vs.primitive_stride, 144);
  CHECK(!link_strides(0, 3).has_value());
  CHECK(!link_strides(12, 0).has_value());
  CHECK(!link_strides(0x40000000u, 2).has_value());   // overflows 32 bits
  uint32_t p4[4] = {9, 9, 9, 9};
  vs_gs_primitive_params(vs, p4);
  CHECK_EQ(p4[0], 144);
  CHECK_EQ(p4[1], 48);
  CHECK_EQ(p4[2], 0);
  CHECK_EQ(p4[3], 0);
  TessBuffers buffers;
  buffers.tess_param_base = 0x123456789abcull;
  buffers.tess_factor_base = 0xfedcba987650ull;
  uint32_t p8[8];
  hs_primitive_params(vs, 32, 3, buffers, p8);
  const uint32_t expected_hs[8] = {144, 48, 32, 3, 0x56789abc, 0x1234, 0xba987650, 0xfedc};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(p8[i], expected_hs[i]);
  const LinkStrides ds = link_strides(8, 3).value();
  ds_primitive_params(ds, 32, 4, buffers, p8);
  const uint32_t expected_ds[8] = {96, 32, 32, 4, 0x56789abc, 0x1234, 0xba987650, 0xfedc};
  for (uint32_t i = 0; i < 8; ++i) CHECK_EQ(p8[i], expected_ds[i]);
  CHECK_EQ(primitive_param_dwords(Stage::Vertex), 4);
  CHECK_EQ(primitive_param_dwords(Stage::Geometry), 4);
  CHECK_EQ(primitive_param_dwords(Stage::Hull), 8);
  CHECK_EQ(primitive_param_dwords(Stage::Domain), 8);
  CHECK_EQ(primitive_param_dwords(Stage::Fragment), 0);
}

void test_tess_factors_and_headers() {
  const TessFactorRecord tri = tess_factor_record(TessPrimitive::Triangles);
  CHECK_EQ(tri.outer, 3);
  CHECK_EQ(tri.inner, 1);
  CHECK_EQ(tri.stride_bytes, 20);
  CHECK_EQ(tri.outer_dword, 1);
  CHECK_EQ(tri.inner_dword, 4);
  const TessFactorRecord quad = tess_factor_record(TessPrimitive::Quads);
  CHECK_EQ(quad.stride_bytes, 28);
  CHECK_EQ(quad.inner_dword, 5);
  const TessFactorRecord iso = tess_factor_record(TessPrimitive::Isolines);
  CHECK_EQ(iso.stride_bytes, 12);
  CHECK_EQ(iso.inner, 0);
  CHECK_EQ(tess_factor_offset(TessPrimitive::Quads, 10).value(), 280);
  CHECK(!tess_factor_offset(TessPrimitive::Quads, 0xffffffffu).has_value());

  // A header with vertex 5, invocation 9, local primitive 33 in [5:0] and 17 in [21:16], local thread 0x2a5 in [25:16].
  const uint32_t header = 33u | (5u << 6) | (9u << 11) | (17u << 16);
  CHECK_EQ(kHeaderVertexIndex.take(header), 5);
  CHECK_EQ(kHeaderInvocationId.take(header), 9);
  CHECK_EQ(tess_local_primitive_id_field(false).take(header), 33);
  CHECK_EQ(tess_local_primitive_id_field(true).take(header), 17);
  CHECK_EQ(kHeaderGsLocalThreadId.take(0x2a5u << 16 | 0xffff), 0x2a5);
  CHECK_EQ(kRegTessHeader, 0x00);
  CHECK_EQ(kRegTessRelPatchId, 0x01);
  CHECK_EQ(kRegGsViewIndex, 0x02);

  CHECK_EQ(gs_vertex_flags(0, true).value(), 4);
  CHECK_EQ(gs_vertex_flags(2, false).value(), 2);
  CHECK_EQ(gs_vertex_flags(3, true).value(), 7);
  CHECK(!gs_vertex_flags(4, false).has_value());
}

void test_primitive_map() {
  // A VS writing slots 0, 5, 13 (in that order): byte offsets 0, 16, 32; stride 12 dwords.
  const uint8_t vs_slots[] = {0, 5, 13};
  PrimitiveMapInput in;
  in.producer = Stage::Vertex;
  in.slots = ArrayView<const uint8_t>(vs_slots, 3);
  PrimitiveMap map;
  CHECK(build_primitive_map(in, &map));
  CHECK_EQ(map.loc[0], 0);
  CHECK_EQ(map.loc[5], 16);
  CHECK_EQ(map.loc[13], 32);
  CHECK_EQ(map.loc[1], kPrimitiveMapUnused);
  CHECK_EQ(map.stride_dwords, 12);
  uint32_t consts[14];
  CHECK(primitive_map_constants(map, 14, ArrayView<uint32_t>(consts, 14)));
  CHECK_EQ(consts[0], 0);
  CHECK_EQ(consts[5], 16);
  CHECK_EQ(consts[13], 32);
  CHECK_EQ(consts[7], 0);
  CHECK(!primitive_map_constants(map, 15, ArrayView<uint32_t>(consts, 14)));
  CHECK(!primitive_map_constants(map, kMaxPrimitiveMapSlots + 1, ArrayView<uint32_t>(consts, 14)));

  // An HS with 4 output vertices, 2 per-patch slots, writing slots 1 and 3: dword offsets 8 and 24 (16 dwords per slot), stride 40
  // aligned to 48.
  const uint8_t hs_slots[] = {1, 3};
  in.producer = Stage::Hull;
  in.slots = ArrayView<const uint8_t>(hs_slots, 2);
  in.hs_output_vertices = 4;
  in.hs_patch_slots = 2;
  CHECK(build_primitive_map(in, &map));
  CHECK_EQ(map.loc[1], 8);
  CHECK_EQ(map.loc[3], 24);
  CHECK_EQ(map.stride_dwords, 48);
  // Already aligned: 1 vertex, 0 patch slots, 4 slots = 16 dwords.
  const uint8_t four[] = {0, 1, 2, 3};
  in.slots = ArrayView<const uint8_t>(four, 4);
  in.hs_output_vertices = 1;
  in.hs_patch_slots = 0;
  CHECK(build_primitive_map(in, &map));
  CHECK_EQ(map.stride_dwords, 16);

  // Refusals: a duplicate slot, a slot out of range, HS without output vertices, HS fields on another stage, FS/CS producers.
  PrimitiveMap untouched;
  untouched.stride_dwords = 99;
  const uint8_t dup[] = {2, 2};
  in = PrimitiveMapInput();
  in.slots = ArrayView<const uint8_t>(dup, 2);
  CHECK(!build_primitive_map(in, &untouched));
  CHECK_EQ(untouched.stride_dwords, 99);
  const uint8_t far[] = {kMaxPrimitiveMapSlots};
  in.slots = ArrayView<const uint8_t>(far, 1);
  CHECK(!build_primitive_map(in, &untouched));
  in.slots = ArrayView<const uint8_t>(four, 4);
  in.hs_output_vertices = 3;
  CHECK(!build_primitive_map(in, &untouched));
  in.producer = Stage::Hull;
  in.hs_output_vertices = 0;
  CHECK(!build_primitive_map(in, &untouched));
  in.hs_output_vertices = 33;
  CHECK(!build_primitive_map(in, &untouched));
  in.producer = Stage::Fragment;
  in.hs_output_vertices = 0;
  CHECK(!build_primitive_map(in, &untouched));
  // An empty VS map is allowed (stride 0).
  in = PrimitiveMapInput();
  CHECK(build_primitive_map(in, &map));
  CHECK_EQ(map.stride_dwords, 0);
}

void test_a4xx_compute() {
  const ChipInfo a420 = chip(0x04020000);
  // The vendor's A4xx power-on values (11.3.5): CONTROL_0 0x0001201f, CONTROL_1 0x0000f003, KERNEL_CONST 0x0001800b, WG_OFFSET 0x22.
  // They do not share one base-group id, so check the field placement with each register separately.
  A4xxComputeIds ids;
  ids.local_id_regid = 0;
  ids.work_group_id = 0x01f;
  ids.work_dim = 0x012;
  ids.local_size = 0x00f;
  ids.num_work_groups = 0x018;
  ids.base_group = 0x003;
  A4xxComputeRegisters r;
  CHECK(a4xx_compute_registers(a420, ids, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.control0, 0x0001201f);
  CHECK_EQ(r.control1, 0x0000f003);
  CHECK_EQ(r.kernel_const & 0xfff000u, 0x00018000);
  ids.base_group = 0x00b;
  CHECK(a4xx_compute_registers(a420, ids, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.kernel_const, 0x0001800b);
  ids.base_group = 0x022;
  CHECK(a4xx_compute_registers(a420, ids, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.wg_offset, 0x22);
  // A local id in r5.y: regid 0x15 at [31:24].
  ids.local_id_regid = 0x15;
  CHECK(a4xx_compute_registers(a420, ids, &r) == ProgramStatus::Ok);
  CHECK_EQ(r.control0 >> 24, 0x15);

  FakeAdrenoIr3StateSink sink;
  CHECK(write_a4xx_compute_registers(a420, ids, sink) == ProgramStatus::Ok);
  CHECK_EQ(sink.write_count, 4);
  CHECK_EQ(sink.writes[0].offset, 0x23d4);
  CHECK_EQ(sink.writes[1].offset, 0x23d5);
  CHECK_EQ(sink.writes[2].offset, 0x23d6);
  CHECK_EQ(sink.writes[3].offset, 0x23da);
  CHECK_EQ(sink.writes[3].value, 0x22);
  for (uint32_t limit = 0; limit < 4; ++limit) {
    sink.reset();
    sink.limit = limit;
    CHECK(write_a4xx_compute_registers(a420, ids, sink) == ProgramStatus::SinkRefused);
  }
  // Refusals: other generations, a vector id that runs past c511.w, a local id that leaves the GPR file.
  CHECK(a4xx_compute_registers(chip(0x03020000), ids, &r) == ProgramStatus::WrongGeneration);
  CHECK(a4xx_compute_registers(chip(0x05030000), ids, &r) == ProgramStatus::WrongGeneration);
  CHECK(write_a4xx_compute_registers(chip(0x06030001), ids, sink) == ProgramStatus::WrongGeneration);
  A4xxComputeIds bad = ids;
  bad.work_group_id = 2046;   // c511.z: x, y fit, z would be past the end
  CHECK(a4xx_compute_registers(a420, bad, &r) == ProgramStatus::BadArgument);
  bad.work_group_id = 2045;   // c511.y .. c511.w
  CHECK(a4xx_compute_registers(a420, bad, &r) == ProgramStatus::Ok);
  bad = ids;
  bad.work_dim = 2048;
  CHECK(a4xx_compute_registers(a420, bad, &r) == ProgramStatus::BadArgument);
  bad = ids;
  bad.local_id_regid = 0xbe;  // r47.z: z would be r48.x (shared)
  CHECK(a4xx_compute_registers(a420, bad, &r) == ProgramStatus::BadArgument);
  bad.local_id_regid = 0xbd;
  CHECK(a4xx_compute_registers(a420, bad, &r) == ProgramStatus::Ok);
}

}  // namespace

int main() {
  test_layout_order_and_alignment();
  test_layout_refusals();
  test_driver_params();
  test_driver_param_upload();
  test_primitive_params();
  test_tess_factors_and_headers();
  test_primitive_map();
  test_a4xx_compute();
  if (g_failed != 0) {
    printf("AdrenoIr3ConstantsTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoIr3ConstantsTest: all passed\n");
  return 0;
}
