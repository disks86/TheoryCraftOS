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

// Host test of the vertex-type and compute-type thread payloads (docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.1 to 11.12.4, 11.12.7,
// 11.12.8; checklist items H1 and H3): every table of those sections written out by hand per generation, blocks moving down when a feature
// is off, refusals per generation and for oversized requests, the r0 and handle fields, the VUE header of both eras with the fixed-point
// point width checked against an exact model over many float values.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuPayload.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};

constexpr PayloadBlock B(uint16_t first, uint16_t count) { return PayloadBlock{first, count}; }

void test_vertex() {
  for (Generation g : kAll) {
    const Optional<VertexPayload> p = vertex_payload(g, 3, 7);
    CHECK(p.has_value());
    if (!p.has_value()) continue;
    if (g >= Generation::Gen8) {
      CHECK(p.value() == VertexPayload{B(0, 1), B(1, 1), B(2, 3), B(5, 7), 12});
    } else {
      CHECK(p.value() == VertexPayload{B(0, 1), B(0, 0), B(1, 3), B(4, 7), 11});
    }
    // No constants: Gen4 and Gen5 push one register of zeros; elsewhere the attributes move down.
    const Optional<VertexPayload> q = vertex_payload(g, 0, 2);
    CHECK(q.has_value());
    if (!q.has_value()) continue;
    if (g <= Generation::Gen5) CHECK(q.value().constants == B(1, 1) && q.value().attributes == B(2, 2));
    else if (g <= Generation::Gen7_5) CHECK(!q.value().constants.present() && q.value().attributes == B(1, 2));
    else CHECK(!q.value().constants.present() && q.value().attributes == B(2, 2));
  }
  CHECK(!vertex_payload(Generation::Gen9, 129, 0).has_value());
  CHECK(!vertex_payload(Generation::Gen9, 100, 40).has_value());   // past the thread's registers
  // Component registers: elements delivering 4, 0, 2 and 3 components.
  const Optional<VertexPayload> p = vertex_payload(Generation::Gen9, 1, 9);
  const uint8_t comps[] = {4, 0, 2, 3};
  CHECK(p.has_value());
  if (p.has_value()) {
    CHECK(vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(comps), 0, 0).value() == 3);
    CHECK(vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(comps), 0, 3).value() == 6);
    CHECK(vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(comps), 2, 1).value() == 8);
    CHECK(vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(comps), 3, 2).value() == 11);
    CHECK(!vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(comps), 1, 0).has_value());   // undelivered
    CHECK(!vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(comps), 3, 3).has_value());
    CHECK(!vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(comps), 4, 0).has_value());
    CHECK(!vertex_attribute_register(Generation::Gen7, p.value(), ConstByteView(comps), 0, 0).has_value());
    const uint8_t bad[] = {5, 4};
    CHECK(!vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(bad), 1, 0).has_value());
    const uint8_t short_list[] = {4, 4};   // 8 components, the payload has 9
    CHECK(!vertex_attribute_register(Generation::Gen9, p.value(), ConstByteView(short_list), 0, 0).has_value());
  }
}

void test_tcs() {
  for (Generation g : kAll) {
    TcsPayloadRequest r;
    r.input_vertices = 3;
    r.constant_registers = 2;
    const Optional<TcsPayload> s = tcs_payload(g, r);
    const bool single = g >= Generation::Gen7 && g <= Generation::Gen12;
    CHECK(s.has_value() == single);
    if (s.has_value()) CHECK(s.value() == TcsPayload{B(0, 1), B(0, 0), B(0, 0), B(1, 4), B(5, 2), 7});   // constants from r5
    r.mode = TcsDispatch::MultiPatch8;
    const Optional<TcsPayload> m = tcs_payload(g, r);
    CHECK(m.has_value() == (g >= Generation::Gen12));
    if (m.has_value()) CHECK(m.value() == TcsPayload{B(0, 1), B(1, 1), B(0, 0), B(2, 3), B(5, 2), 7});
    r.primitive_id = true;
    const Optional<TcsPayload> mp = tcs_payload(g, r);
    if (mp.has_value()) CHECK(mp.value() == TcsPayload{B(0, 1), B(1, 1), B(2, 1), B(3, 3), B(6, 2), 8});
    r.mode = TcsDispatch::SinglePatch;
    CHECK(!tcs_payload(g, r).has_value());   // single patch: the primitive ID is in r0
  }
  TcsPayloadRequest r;
  r.input_vertices = 0;
  CHECK(!tcs_payload(Generation::Gen9, r).has_value());
  r.input_vertices = 33;
  CHECK(!tcs_payload(Generation::Gen9, r).has_value());
  r.input_vertices = 32;
  CHECK(tcs_payload(Generation::Gen9, r).has_value());
  r.mode = static_cast<TcsDispatch>(2);
  CHECK(!tcs_payload(Generation::Gen12, r).has_value());

  // ICP handles: single patch r1 + v / 8, DW v % 8; multi-patch one register per vertex, DW = patch.
  TcsPayloadRequest single;
  single.input_vertices = 32;
  const TcsPayload sp = tcs_payload(Generation::Gen9, single).value();
  CHECK(tcs_icp_handle(single, sp, 0).value() == PayloadDword{1, 0});
  CHECK(tcs_icp_handle(single, sp, 13).value() == PayloadDword{2, 5});
  CHECK(tcs_icp_handle(single, sp, 31).value() == PayloadDword{4, 7});
  CHECK(!tcs_icp_handle(single, sp, 32).has_value());
  CHECK(!tcs_icp_handle(single, sp, 0, 1).has_value());
  TcsPayloadRequest multi;
  multi.mode = TcsDispatch::MultiPatch8;
  multi.input_vertices = 4;
  multi.primitive_id = true;
  const TcsPayload mp = tcs_payload(Generation::Gen12_5, multi).value();
  CHECK(tcs_icp_handle(multi, mp, 0, 0).value() == PayloadDword{3, 0});
  CHECK(tcs_icp_handle(multi, mp, 3, 7).value() == PayloadDword{6, 7});
  CHECK(!tcs_icp_handle(multi, mp, 3, 8).has_value());
  CHECK(!tcs_icp_handle(multi, mp, 4, 0).has_value());

  CHECK(!tcs_instance_field(Generation::Gen8).has_value());
  CHECK(tcs_instance_field(Generation::Gen9).value() == PayloadField{0, 2, 17, 7});
  CHECK(tcs_instance_field(Generation::Gen9).value().mask() == 0x00FE0000u);
  CHECK(tcs_instance_field(Generation::Gen11).value() == PayloadField{0, 2, 16, 7});
  CHECK(tcs_instance_field(Generation::Gen12).value().mask() == 0x007F0000u);
  CHECK(tcs_instance_field(Generation::Gen12_5).value() == PayloadField{0, 2, 0, 8});
  CHECK(tcs_instance_field(Generation::Xe3P).value().mask() == 0xFFu);
}

void test_tes_gs() {
  TesPayloadRequest t;
  t.constant_registers = 2;
  t.input_registers = 3;
  CHECK(tes_payload(Generation::Gen9, t).value() == TesPayload{B(0, 1), B(1, 3), B(4, 1), B(5, 2), B(7, 3), 10});
  CHECK(!tes_payload(Generation::Gen7, t).has_value());   // registers are a SIMD8 count
  t.input_registers = 0;
  t.input_slots = 5;
  CHECK(tes_payload(Generation::Gen7_5, t).value() == TesPayload{B(0, 1), B(0, 0), B(1, 1), B(2, 2), B(4, 3), 7});
  CHECK(!tes_payload(Generation::Gen8, t).has_value());
  CHECK(!tes_payload(Generation::Gen6, TesPayloadRequest{}).has_value());
  const Optional<TesPayload> bare = tes_payload(Generation::Xe2, TesPayloadRequest{});
  CHECK(bare.has_value() && bare.value().total == 5 && !bare.value().constants.present() && bare.value().constants.first == 5);

  GsPayloadRequest r;
  r.input_vertices = 3;
  r.constant_registers = 1;
  r.input_registers = 6;
  CHECK(gs_payload(Generation::Gen8, r).value() == GsPayload{B(0, 1), B(1, 1), B(0, 0), B(2, 3), B(5, 1), B(6, 6), 12});
  r.primitive_id = true;
  CHECK(gs_payload(Generation::Gen12_5, r).value() == GsPayload{B(0, 1), B(1, 1), B(2, 1), B(3, 3), B(6, 1), B(7, 6), 13});
  r.vertex_handles = false;
  CHECK(gs_payload(Generation::Gen9, r).value() == GsPayload{B(0, 1), B(1, 1), B(2, 1), B(0, 0), B(3, 1), B(4, 6), 10});
  CHECK(!gs_payload(Generation::Gen7, r).has_value());
  GsPayloadRequest o;
  o.input_vertices = 3;
  o.primitive_id = true;
  o.constant_registers = 2;
  o.input_slots = 9;
  CHECK(gs_payload(Generation::Gen7, o).value() == GsPayload{B(0, 1), B(0, 0), B(1, 1), B(0, 0), B(2, 2), B(4, 5), 9});
  o.dual_object = true;
  CHECK(gs_payload(Generation::Gen7, o).value().inputs == B(4, 9));
  o.input_slots = 25;
  CHECK(!gs_payload(Generation::Gen7, o).has_value());   // more than 24 input registers
  o.input_slots = 24;
  CHECK(gs_payload(Generation::Gen7, o).has_value());
  CHECK(!gs_payload(Generation::Gen8, o).has_value());   // dual object and slots: Gen7 only
  for (Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5, Generation::Gen6}) CHECK(!gs_payload(g, GsPayloadRequest{}).has_value());
  GsPayloadRequest seven;
  seven.input_vertices = 7;
  CHECK(!gs_payload(Generation::Gen9, seven).has_value());

  CHECK(!gs_urb_handle_field(Generation::Gen7).has_value());
  CHECK(gs_urb_handle_field(Generation::Gen9).value().mask() == 0xFFFFu);
  CHECK(gs_urb_handle_field(Generation::Xe2).value().mask() == 0xFFFFFFu);
  CHECK(gs_instance_field(Generation::Gen12).value().mask() == 0xF8000000u);
}

void test_compute() {
  for (Generation g : kAll) {
    ComputePayloadRequest r;
    r.constant_registers = 2;
    const Optional<ComputePayload> p = compute_payload(g, r);
    CHECK(p.has_value() == (g >= Generation::Gen7));
    if (!p.has_value()) continue;
    if (g < Generation::Gen12_5) {
      CHECK(p.value().constants == B(1, 2) && p.value().total == 3 && !p.value().inline_data.present());
      r.local_ids = true;
      CHECK(!compute_payload(g, r).has_value());
    } else {
      CHECK(p.value().inline_data == B(1, 1) && p.value().constants == B(2, 2) && p.value().total == 4);
    }
  }
  ComputePayloadRequest r;
  r.simd = 32;
  r.local_ids = true;
  r.stack_ids = true;
  const ComputePayload a = compute_payload(Generation::Gen12_5, r).value();   // SIMD32 before Xe2: two registers per word vector
  CHECK(a.local_id[0] == B(1, 2) && a.local_id[1] == B(3, 2) && a.local_id[2] == B(5, 2) && a.stack_ids == B(7, 2) && a.inline_data == B(9, 1));
  const ComputePayload b = compute_payload(Generation::Xe2, r).value();
  CHECK(b.local_id[0] == B(1, 1) && b.local_id[2] == B(3, 1) && b.stack_ids == B(4, 1) && b.inline_data == B(5, 1) && b.total == 6);
  r.simd = 16;
  r.stack_ids = false;
  const ComputePayload c = compute_payload(Generation::Gen12_5, r).value();
  CHECK(c.local_id[2] == B(3, 1) && !c.stack_ids.present() && c.inline_data == B(4, 1));
  r.simd = 8;
  CHECK(compute_payload(Generation::Gen12_5, r).has_value() && !compute_payload(Generation::Xe2, r).has_value());
  r.simd = 12;
  CHECK(!compute_payload(Generation::Gen9, r).has_value());
  CHECK(word_vector_registers(Generation::Gen9, 32).value() == 2 && word_vector_registers(Generation::Xe3, 32).value() == 1 &&
        word_vector_registers(Generation::Gen12_5, 8).value() == 1);

  for (MeshStage s : {MeshStage::Task, MeshStage::Mesh}) {
    CHECK(!mesh_payload(Generation::Gen12, s, 16, 0).has_value());
    CHECK(mesh_payload(Generation::Gen12_5, s, 32, 1).value() == MeshPayload{B(0, 1), B(1, 2), B(3, 1), B(4, 1), 5});
    CHECK(mesh_payload(Generation::Gen12_5, s, 16, 0).value() == MeshPayload{B(0, 1), B(1, 1), B(2, 1), B(3, 0), 3});
    CHECK(mesh_payload(Generation::Xe2, s, 32, 0).value().inline_data == B(2, 1));
  }
  CHECK(!mesh_payload(Generation::Xe2, static_cast<MeshStage>(2), 16, 0).has_value());

  CHECK(bindless_payload(Generation::Gen12_5, 16).value() == BindlessPayload{B(0, 1), B(1, 1), B(2, 1), 3});
  CHECK(bindless_payload(Generation::Gen12_5, 8).has_value() && bindless_payload(Generation::Xe2, 32).has_value());
  CHECK(!bindless_payload(Generation::Gen12_5, 32).has_value());   // the stack IDs would take r1 and r2
  CHECK(!bindless_payload(Generation::Gen12, 16).has_value());
}

void test_r0_fields() {
  struct Row { R0Field f; MeshStage s; PayloadField want; };
  const Row rows[] = {
      {R0Field::WorkgroupIdX, MeshStage::Mesh, {0, 1, 0, 32}},     {R0Field::WorkgroupIdY, MeshStage::Mesh, {0, 6, 0, 32}},
      {R0Field::WorkgroupIdZ, MeshStage::Mesh, {0, 7, 0, 32}},     {R0Field::SubgroupId, MeshStage::Mesh, {0, 2, 0, 8}},
      {R0Field::ExtendedParameter0, MeshStage::Task, {0, 3, 0, 32}}, {R0Field::OutputUrbOffset, MeshStage::Task, {0, 6, 0, 16}},
      {R0Field::TaskUrbEntryOffset, MeshStage::Mesh, {0, 7, 0, 16}}, {R0Field::TaskUrbSliceId, MeshStage::Mesh, {0, 7, 16, 8}},
      {R0Field::TaskUrbSliceIdValid, MeshStage::Mesh, {0, 7, 24, 1}}, {R0Field::NumWorkgroupsX, MeshStage::Mesh, {0, 6, 16, 16}},
      {R0Field::NumWorkgroupsY, MeshStage::Mesh, {0, 4, 0, 16}},   {R0Field::NumWorkgroupsZ, MeshStage::Mesh, {0, 4, 16, 16}},
      {R0Field::LinearWorkgroupIndex, MeshStage::Task, {0, 1, 0, 32}}, {R0Field::BindlessShaderType, MeshStage::Mesh, {0, 3, 0, 4}},
  };
  for (const Row& r : rows) {
    const Optional<PayloadField> f = r0_field(Generation::Gen12_5, r.f, r.s);
    CHECK(f.has_value() && f.value() == r.want);
    CHECK(!r0_field(Generation::Gen12, r.f, r.s).has_value());
  }
  CHECK(r0_field(Generation::Xe2, R0Field::OutputUrbOffset).value() == PayloadField{0, 8, 0, 32});
  CHECK(!r0_field(Generation::Gen12_5, R0Field::TaskUrbEntryOffset, MeshStage::Task).has_value());
  CHECK(!r0_field(Generation::Gen12_5, R0Field::TaskUrbSliceIdValid, MeshStage::Task).has_value());
  CHECK(r0_field(Generation::Gen12_5, R0Field::TaskUrbSliceIdValid).value().mask() == 0x01000000u);
  CHECK(!r0_field(Generation::Gen12_5, static_cast<R0Field>(40)).has_value());
}

// An exact model of trunc(size x 2^11) & 0x7ff00 for the test: scale the IEEE value by integer arithmetic on a 128-bit fraction.
uint32_t model_width(uint32_t bits) {
  const uint32_t e = (bits >> 23) & 0xFF;
  if (e == 0) return 0;
  const unsigned __int128 m = (bits & 0x7FFFFF) | 0x800000;
  const int shift = int(e) - 139;
  unsigned __int128 v = shift >= 0 ? (shift >= 100 ? 0 : m << shift) : (-shift >= 100 ? 0 : m >> -shift);
  return static_cast<uint32_t>(v & 0x7FF00);
}

void test_vue() {
  CHECK(vue_point_width_fixed(0x3F800000u).value() == 0x800u);     // 1.0 -> 2048
  CHECK(vue_point_width_fixed(0x40200000u).value() == 0x1400u);    // 2.5 -> 5120
  CHECK(vue_point_width_fixed(0x3E000000u).value() == 0x100u);     // 0.125 -> 256
  CHECK(vue_point_width_fixed(0x3D800000u).value() == 0);          // 0.0625 -> 128, below bit 8
  CHECK(vue_point_width_fixed(0x437F0000u).value() == 0x7F800u);   // 255.0
  CHECK(vue_point_width_fixed(0x43800000u).value() == 0);          // 256.0 wraps away
  CHECK(vue_point_width_fixed(0).value() == 0 && vue_point_width_fixed(0x80000000u).value() == 0);
  CHECK(!vue_point_width_fixed(0xBF800000u).has_value());          // -1.0
  CHECK(!vue_point_width_fixed(0x7F800000u).has_value());          // infinity
  CHECK(!vue_point_width_fixed(0x7FC00000u).has_value());          // NaN
  uint64_t seed = 12345;
  for (uint32_t i = 0; i < 200000; ++i) {
    seed = seed * 6364136223846793005ull + 1442695040888963407ull;
    const uint32_t bits = static_cast<uint32_t>(seed >> 33);   // positive floats of every exponent
    const Optional<uint32_t> w = vue_point_width_fixed(bits);
    if (((bits >> 23) & 0xFF) == 0xFF) {
      CHECK(!w.has_value());
      continue;
    }
    CHECK(w.has_value() && w.value() == model_width(bits));
  }

  const Optional<VueHeader> h = vue_header_gen4(Generation::Gen4, 0x40000000u, 0x25, true);   // 2.0, distances 0, 2, 5 negative
  CHECK(h.has_value() && h.value() == VueHeader{0, 0, 0, 0x1000u | 0x25u | 0x40u});
  CHECK(vue_header_gen4(Generation::Gen5, 0x3F800000u, 0xFF, false).value() == VueHeader{0, 0, 0, 0x8FFu});
  CHECK(!vue_header_gen4(Generation::G45, 0x3F800000u, 0, true).has_value());   // the 1/W bug is the 965's
  CHECK(!vue_header_gen4(Generation::Gen6, 0x3F800000u, 0, false).has_value());
  CHECK(!vue_header_gen4(Generation::Gen4, 0xBF800000u, 0, false).has_value());
  CHECK(vue_header_gen6(Generation::Gen6, 3, 5, 0x40400000u).value() == VueHeader{0, 3, 5, 0x40400000u});
  CHECK(!vue_header_gen6(Generation::Gen5, 0, 0, 0).has_value());
  CHECK(vue_position_slot(Generation::Gen5) == 2 && vue_position_slot(Generation::Gen6) == 1 && vue_position_slot(Generation::Xe3P) == 1);
  CHECK(vue_ndc_slot(Generation::Gen4).value() == 1 && !vue_ndc_slot(Generation::Gen6).has_value());
}

}  // namespace

int main() {
  test_vertex();
  test_tcs();
  test_tes_gs();
  test_compute();
  test_r0_fields();
  test_vue();
  if (g_failed) {
    printf("IntelEuPayloadTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuPayloadTest: all passed\n");
  return 0;
}
