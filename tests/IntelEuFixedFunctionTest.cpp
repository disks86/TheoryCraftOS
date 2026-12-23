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

// Host test of the Gen4 to Gen6 fixed-function kernels (docs/Hardware/Intel/ExecutionUnitIsa.md 11.12.10; checklist item H4): topology codes
// per generation, the clip r0 DW2 fields of Gen4 and G45/Gen5, the plane mask with and without user planes and the Gen4 negative 1/W rule,
// the fixed plane table checked against the plane meanings by evaluating points, every layout, and each kernel's message sequence with the
// descriptor bits written out by hand from the URB descriptor of 11.11.4 (opcode 3:0, offset 9:4, swizzle 11:10, allocate 13, used 14,
// complete 15), plus the refusals.
#include <initializer_list>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuFixedFunction.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuUrb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuLegacyMessages.hpp"

using namespace hardware::intel_eu;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

const Generation kAll[] = {Generation::Gen4, Generation::G45,     Generation::Gen5, Generation::Gen6, Generation::Gen7,
                           Generation::Gen7_5, Generation::Gen8,  Generation::Gen9, Generation::Gen11, Generation::Gen12,
                           Generation::Gen12_5, Generation::Xe2, Generation::Xe3, Generation::Xe3P};
const Generation kFf[] = {Generation::Gen4, Generation::G45, Generation::Gen5};

constexpr uint32_t kAllocate = 1u << 13, kUsed = 1u << 14, kComplete = 1u << 15;

void test_topology() {
  for (Generation g : kAll) {
    const bool ff = g <= Generation::Gen6;
    CHECK(ff_topology_valid(g, prim::kTriFan) == ff);
    CHECK(ff_topology_valid(g, prim::kTriFanNoStipple) == ff);
    CHECK(ff_topology_valid(g, prim::kLineStripContBf) == ff);
    CHECK(!ff_topology_valid(g, 0));
    CHECK(!ff_topology_valid(g, 0x15));
    CHECK(!ff_topology_valid(g, 0x17));
    CHECK(!ff_topology_valid(g, 0x1F));
    for (uint8_t t = prim::kLineListAdj; t <= prim::kTriStripAdj; ++t) CHECK(ff_topology_valid(g, t) == (ff && g >= Generation::G45));
  }
  CHECK(ff_vertex_registers(1) == 1 && ff_vertex_registers(2) == 1 && ff_vertex_registers(3) == 2 && ff_vertex_registers(28) == 14);
  CHECK(ff_vertex_has_odd_half(3) && !ff_vertex_has_odd_half(4));
}

void test_clip_r0() {
  // Topology POLYGON, edge 0 set, negative W, bad, user planes 0, 5 and 7, guard band X min, fixed planes 0 and 5.
  const uint32_t dw2 = prim::kPolygon | (1u << 8) | (1u << 12) | (1u << 13) | (0xA1u << 14) | (1u << 25) | (0x21u << 26);
  const Optional<ClipThreadFlags> g45 = parse_clip_r0_dw2(Generation::G45, dw2);
  CHECK(g45.has_value());
  if (g45.has_value()) {
    const ClipThreadFlags& f = g45.value();
    CHECK(f.topology == prim::kPolygon && f.edge0 && !f.edge1 && f.negative_w && f.bad_outcodes);
    CHECK(f.user_outcodes == 0xA1 && !f.negative_rhw && f.guard_band == 8 && f.fixed_outcodes == 0x21);
  }
  const Optional<ClipThreadFlags> gen4 = parse_clip_r0_dw2(Generation::Gen4, dw2);
  CHECK(gen4.has_value());
  if (gen4.has_value()) {
    // Gen4: six user planes, bit 20 (bit 6 of 0xA1 << 14 is clear) is the negative 1/W flag, bit 12 reserved.
    CHECK(gen4.value().user_outcodes == 0x21 && !gen4.value().negative_rhw && !gen4.value().negative_w);
  }
  const Optional<ClipThreadFlags> rhw = parse_clip_r0_dw2(Generation::Gen4, 1u << 20);
  CHECK(rhw.has_value() && rhw.value().negative_rhw && rhw.value().user_outcodes == 0);
  const Optional<ClipThreadFlags> rhw_g45 = parse_clip_r0_dw2(Generation::Gen5, 1u << 20);
  CHECK(rhw_g45.has_value() && !rhw_g45.value().negative_rhw && rhw_g45.value().user_outcodes == 0x40);
  for (Generation g : kAll) CHECK(parse_clip_r0_dw2(g, 0).has_value() == (g <= Generation::Gen5));
  CHECK(clip_user_plane_limit(Generation::Gen4) == 6 && clip_user_plane_limit(Generation::G45) == 8 &&
        clip_user_plane_limit(Generation::Gen5) == 8 && clip_user_plane_limit(Generation::Gen6) == 0);

  // Plane mask.
  ClipThreadFlags f;
  f.fixed_outcodes = 0x12;
  f.user_outcodes = 0x81;
  CHECK(clip_plane_mask(f, ClipPrimitive::Triangle, false) == ClipPlaneMask{0x12, false});
  CHECK(clip_plane_mask(f, ClipPrimitive::Triangle, true) == ClipPlaneMask{uint16_t(0x12 | (0x81 << 6)), false});
  f.negative_rhw = true;
  CHECK(clip_plane_mask(f, ClipPrimitive::Line, true) == ClipPlaneMask{uint16_t(0x3F | (0x81 << 6)), false});
  CHECK(clip_plane_mask(f, ClipPrimitive::Triangle, true) == ClipPlaneMask{uint16_t(0x81 << 6), true});
  CHECK(clip_plane_mask(f, ClipPrimitive::Point, false) == ClipPlaneMask{0x3F, false});

  // Polygon edge flags.
  ClipThreadFlags p;
  p.topology = prim::kPolygon;
  CHECK(clip_polygon_edge_flags(p) == PolygonEdgeFlags{true, true});
  p.edge0 = true;
  CHECK(clip_polygon_edge_flags(p) == PolygonEdgeFlags{false, true});
  p.edge1 = true;
  CHECK(clip_polygon_edge_flags(p) == PolygonEdgeFlags{false, false});
  p.topology = prim::kTriList;
  p.edge0 = p.edge1 = false;
  CHECK(clip_polygon_edge_flags(p) == PolygonEdgeFlags{false, false});
}

// Each fixed plane checked by its meaning: a point just inside and just outside the named half-space.
void test_fixed_planes() {
  struct V { int x, y, z, w; };
  // Plane i: the coordinate it bounds (0 z, 1 y, 2 x) and the bound's sign (<= w or >= -w).
  const int axis[6] = {2, 2, 1, 1, 0, 0};
  const int upper[6] = {1, 0, 1, 0, 1, 0};
  for (uint32_t i = 0; i < kClipFixedPlanes; ++i) {
    const Optional<ClipPlaneBytes> p = fixed_clip_plane(i);
    CHECK(p.has_value());
    if (!p.has_value()) continue;
    for (int value = -6; value <= 6; ++value) {
      V v{0, 0, 0, 4};
      int* c = axis[i] == 0 ? &v.x : (axis[i] == 1 ? &v.y : &v.z);
      *c = value;
      const int dot = p.value().x * v.x + p.value().y * v.y + p.value().z * v.z + p.value().w * v.w;
      const bool inside = upper[i] ? value <= v.w : value >= -v.w;
      CHECK((dot >= 0) == inside);
    }
    const Optional<uint32_t> d = fixed_clip_plane_dword(i);
    CHECK(d.has_value());
    if (d.has_value()) {
      CHECK(int8_t(d.value() & 0xFF) == p.value().x && int8_t((d.value() >> 8) & 0xFF) == p.value().y);
      CHECK(int8_t((d.value() >> 16) & 0xFF) == p.value().z && (d.value() >> 24) == 1);
    }
  }
  CHECK(fixed_clip_plane_dword(0).value() == 0x01FF0000u);   // (0, 0, -1, 1)
  CHECK(fixed_clip_plane_dword(5).value() == 0x01000001u);   // (1, 0, 0, 1)
  CHECK(!fixed_clip_plane(6).has_value() && !fixed_clip_plane_dword(6).has_value());

  CHECK(clip_plane_offset(Generation::Gen4, 5, false, 0).value() == 20);
  CHECK(!clip_plane_offset(Generation::Gen4, 6, false, 0).has_value());
  CHECK(clip_plane_offset(Generation::G45, 13, true, 8).value() == 13 * 16);
  CHECK(!clip_plane_offset(Generation::G45, 14, true, 8).has_value());
  CHECK(!clip_plane_offset(Generation::Gen4, 0, true, 7).has_value());   // Gen4 has 6 user planes
  CHECK(!clip_plane_offset(Generation::Gen5, 0, false, 2).has_value());  // a count without planes
  CHECK(!clip_plane_offset(Generation::Gen6, 0, false, 0).has_value());
  CHECK(clip_plane_registers(0) == 3 && clip_plane_registers(1) == 4 && clip_plane_registers(2) == 4 && clip_plane_registers(8) == 7);
}

void test_clip_layout() {
  ClipLayoutRequest r;
  r.primitive = ClipPrimitive::Triangle;
  r.vue_slots = 5;   // 3 registers per vertex
  r.created_vertices = 6;
  r.temporaries = 4;
  for (Generation g : kFf) {
    const Optional<ClipLayout> l = clip_layout(g, r);
    CHECK(l.has_value());
    if (!l.has_value()) continue;
    const bool gen5 = g == Generation::Gen5;
    CHECK(l.value().header == PayloadBlock{0, 1} && !l.value().planes.present() && l.value().vertices == PayloadBlock{1, 27});
    CHECK(l.value().ff_sync == (gen5 ? PayloadBlock{28, 1} : PayloadBlock{0, 0}));
    CHECK(l.value().temporaries == PayloadBlock{uint16_t(gen5 ? 29 : 28), 4});
    CHECK(l.value().total == (gen5 ? 33 : 32) && l.value().vertex_registers == 3);
    CHECK(clip_vertex_register(l.value(), 0).value() == 1 && clip_vertex_register(l.value(), 8).value() == 25);
    CHECK(!clip_vertex_register(l.value(), 9).has_value());
  }
  r.user_planes = true;
  r.user_plane_count = 3;
  r.primitive = ClipPrimitive::Line;
  const Optional<ClipLayout> u = clip_layout(Generation::G45, r);
  CHECK(u.has_value() && u.value().planes == PayloadBlock{1, 5} && u.value().vertices == PayloadBlock{6, 24});
  r.primitive = ClipPrimitive::Point;
  r.created_vertices = 0;
  const Optional<ClipLayout> pt = clip_layout(Generation::Gen5, r);
  CHECK(pt.has_value() && pt.value().vertices == PayloadBlock{6, 3} && pt.value().ff_sync == PayloadBlock{9, 1});
  // Refusals.
  ClipLayoutRequest bad = r;
  bad.user_plane_count = 7;
  CHECK(!clip_layout(Generation::Gen4, bad).has_value() && clip_layout(Generation::G45, bad).has_value());
  bad.user_planes = false;
  CHECK(!clip_layout(Generation::G45, bad).has_value());
  bad = r;
  bad.vue_slots = 0;
  CHECK(!clip_layout(Generation::Gen4, bad).has_value());
  bad.vue_slots = 29;   // 15 registers: more than one write
  CHECK(!clip_layout(Generation::Gen4, bad).has_value());
  bad.vue_slots = 28;
  CHECK(clip_layout(Generation::Gen4, bad).has_value());
  bad.primitive = ClipPrimitive::Triangle;
  bad.created_vertices = 6;   // 9 x 14 registers overflow the thread
  CHECK(!clip_layout(Generation::Gen4, bad).has_value());
  CHECK(!clip_layout(Generation::Gen6, r).has_value());
}

void test_clip_messages() {
  // A fan of 5 vertices: start on the first, end on the last.
  for (uint32_t v = 0; v < 5; ++v) {
    const Optional<uint32_t> d = clip_output_dw2(Generation::Gen4, ClipOutput::TriFan, v, 5);
    CHECK(d.has_value() && d.value() == ((uint32_t(prim::kTriFan) << 2) | (v == 0 ? 2u : 0u) | (v == 4 ? 1u : 0u)));
  }
  CHECK(clip_output_dw2(Generation::G45, ClipOutput::LineStrip, 1, 2).value() == ((uint32_t(prim::kLineStrip) << 2) | 1u));
  CHECK(clip_output_dw2(Generation::Gen5, ClipOutput::PointList, 3, 7).value() == ((uint32_t(prim::kPointList) << 2) | 3u));
  CHECK(!clip_output_dw2(Generation::Gen4, ClipOutput::TriFan, 5, 5).has_value());
  CHECK(!clip_output_dw2(Generation::Gen6, ClipOutput::TriFan, 0, 3).has_value());

  CHECK(!clip_needs_ff_sync(Generation::Gen4) && !clip_needs_ff_sync(Generation::G45) && clip_needs_ff_sync(Generation::Gen5));

  for (Generation g : kFf) {
    const Optional<FfMessage> mid = clip_vertex_write(g, 3, false, 0x1A);
    CHECK(mid.has_value());
    if (mid.has_value()) {
      CHECK(mid.value().sfid == 6 && !mid.value().eot && mid.value().header_dw2 == 0x1A && mid.value().data_registers == 3);
      CHECK(mid.value().descriptor.mlen == 4 && mid.value().descriptor.rlen == 1);
      CHECK(mid.value().descriptor.function_control == (kAllocate | kUsed | kComplete));
      CHECK(mid.value().descriptor.header_present == (g == Generation::Gen5));
    }
    const Optional<FfMessage> last = clip_vertex_write(g, 3, true, 0x19);
    CHECK(last.has_value() && last.value().eot && last.value().descriptor.rlen == 0 &&
          last.value().descriptor.function_control == (kUsed | kComplete));
    const Optional<FfMessage> empty = clip_empty_end(g);
    CHECK(empty.has_value() && empty.value().eot && empty.value().descriptor.mlen == 1 && empty.value().descriptor.rlen == 0 &&
          empty.value().descriptor.function_control == kComplete);
    CHECK(clip_vertex_write(g, 14, true, 0).has_value());
    CHECK(!clip_vertex_write(g, 15, true, 0).has_value());
    CHECK(!clip_vertex_write(g, 0, true, 0).has_value());
  }
  CHECK(!clip_vertex_write(Generation::Gen6, 3, true, 0).has_value() && !clip_empty_end(Generation::Gen6).has_value());
  // The Gen5 FF_SYNC of the clip kernel: opcode 1, allocate, used and complete clear, mlen 1, rlen 1.
  const Optional<Descriptor> sync = ff_sync_descriptor(Generation::Gen5);
  CHECK(sync.has_value() && sync.value().function_control == (1u | kAllocate) && sync.value().mlen == 1 && sync.value().rlen == 1);
}

void test_sf() {
  for (Generation g : kFf) {
    const Optional<SfPayload> t = sf_payload(g, SfPrimitive::Triangle, 6);   // 3 rows, 2 after the skipped one
    CHECK(t.has_value());
    if (!t.has_value()) continue;
    CHECK(t.value().header == PayloadBlock{0, 1} && t.value().setup == PayloadBlock{1, 1} && t.value().depth_w == PayloadBlock{2, 1});
    CHECK(t.value().vertices == PayloadBlock{kSfDispatchGrfStart, 6} && t.value().vertex_registers == 2 && t.value().total == 9);
    CHECK(sf_vertex_register(t.value(), 2).value() == 7 && !sf_vertex_register(t.value(), 3).has_value());
    const Optional<SfDepthCopy> c = sf_depth_copy(t.value(), 2);
    CHECK(c.has_value() && c.value() == SfDepthCopy{PayloadDword{2, 4}, PayloadDword{2, 5}, PayloadDword{7, 2}, PayloadDword{7, 3}});
    const Optional<SfPayload> l = sf_payload(g, SfPrimitive::Line, 3);
    CHECK(l.has_value() && l.value().vertices == PayloadBlock{3, 2} && l.value().vertex_registers == 1);
    const Optional<SfPayload> p = sf_payload(g, SfPrimitive::Point, 2);   // only the header row: no attribute registers
    CHECK(p.has_value() && !p.value().vertices.present() && p.value().total == 3);
    CHECK(!sf_vertex_register(p.value(), 0).has_value() && !sf_depth_copy(p.value(), 0).has_value());
    CHECK(sf_payload(g, SfPrimitive::Triangle, 30).has_value() && !sf_payload(g, SfPrimitive::Triangle, 31).has_value());
    CHECK(!sf_payload(g, SfPrimitive::Triangle, 1).has_value());
  }
  CHECK(!sf_payload(Generation::Gen6, SfPrimitive::Triangle, 6).has_value());

  const uint32_t r1[8] = {prim::kTriList | (1u << 16), 2, 0x40000000u, 1, 2, 3, 4, 0xDEADu};
  const Optional<SfSetup> s = parse_sf_setup(ArrayView<const uint32_t>(r1));
  CHECK(s.has_value() && s.value() == SfSetup{prim::kTriList, true, 2, 0x40000000u, 1, 2, 3, 4});
  uint32_t bad[8] = {0, 3, 0, 0, 0, 0, 0, 0};
  CHECK(!parse_sf_setup(ArrayView<const uint32_t>(bad)).has_value());
  CHECK(!parse_sf_setup(ArrayView<const uint32_t>(r1, 7)).has_value());
  CHECK(sf_half_mask(false) == 0x0F && sf_half_mask(true) == 0xF0);

  const SpriteCoefficients ul = sf_sprite_coefficients(false);
  CHECK(!ul.cy_negative && ul.c0[0] == 0 && ul.c0[1] == 0 && ul.c0[2] == 0 && ul.c0[3] == 0x3F800000u);
  const SpriteCoefficients ll = sf_sprite_coefficients(true);
  CHECK(ll.cy_negative && ll.c0[1] == 0x3F800000u && ll.c0[3] == 0x3F800000u);

  // Attribute writes: mlen 4, transpose (2 in bits 11:10), offset 4 x i in bits 9:4, used, the last complete with EOT.
  for (Generation g : kFf) {
    const Optional<FfMessage> w = sf_attribute_write(g, 2, false);
    CHECK(w.has_value() && !w.value().eot && w.value().descriptor.mlen == 4 && w.value().descriptor.rlen == 0 &&
          w.value().descriptor.function_control == ((8u << 4) | (2u << 10) | kUsed));
    const Optional<FfMessage> e = sf_attribute_write(g, 15, true);
    CHECK(e.has_value() && e.value().eot && e.value().descriptor.function_control == ((60u << 4) | (2u << 10) | kUsed | kComplete));
    CHECK(!sf_attribute_write(g, 16, true).has_value());
  }
  CHECK(!sf_attribute_write(Generation::Gen6, 0, true).has_value());
}

void test_gs() {
  FfGsLayoutRequest r;
  r.vue_slots = 7;   // 4 registers
  r.input_vertices = 3;
  for (Generation g : {Generation::Gen4, Generation::G45, Generation::Gen5, Generation::Gen6}) {
    const Optional<FfGsLayout> l = ff_gs_layout(g, r);
    CHECK(l.has_value() && l.value().vertices == PayloadBlock{1, 12} && l.value().urb_header == PayloadBlock{13, 1} &&
          l.value().temporary == PayloadBlock{14, 1} && !l.value().svbi.present() && !l.value().destination_indices.present() &&
          l.value().total == 15);
    if (l.has_value()) CHECK(ff_gs_vertex_register(l.value(), 2).value() == 9 && !ff_gs_vertex_register(l.value(), 3).has_value());
  }
  r.stream_output = true;
  const Optional<FfGsLayout> sol = ff_gs_layout(Generation::Gen6, r);
  CHECK(sol.has_value() && sol.value().svbi == PayloadBlock{1, 1} && sol.value().vertices == PayloadBlock{2, 12} &&
        sol.value().urb_header == PayloadBlock{14, 1} && sol.value().temporary == PayloadBlock{15, 1} &&
        sol.value().destination_indices == PayloadBlock{16, 1} && sol.value().total == 17);
  CHECK(!ff_gs_layout(Generation::Gen5, r).has_value());   // no stream output before Gen6
  r.stream_output = false;
  r.input_vertices = 7;
  CHECK(!ff_gs_layout(Generation::Gen4, r).has_value());
  r.input_vertices = 0;
  CHECK(!ff_gs_layout(Generation::Gen4, r).has_value());
  r.input_vertices = 1;
  CHECK(!ff_gs_layout(Generation::Gen7, r).has_value());

  // Output topology.
  CHECK(ff_gs_output_topology(Generation::Gen4, prim::kQuadList).value() == prim::kPolygon);
  CHECK(ff_gs_output_topology(Generation::Gen5, prim::kQuadStrip).value() == prim::kPolygon);
  CHECK(ff_gs_output_topology(Generation::G45, prim::kLineLoop).value() == prim::kLineStrip);
  CHECK(ff_gs_output_topology(Generation::Gen5, prim::kTriStrip).value() == prim::kTriStrip);
  CHECK(ff_gs_output_topology(Generation::Gen6, prim::kQuadList).value() == prim::kQuadList);
  CHECK(ff_gs_output_topology(Generation::Gen6, prim::kLineLoop).value() == prim::kLineLoop);
  CHECK(!ff_gs_output_topology(Generation::Gen4, prim::kLineListAdj).has_value());
  CHECK(!ff_gs_output_topology(Generation::Gen5, 0x15).has_value());
  CHECK(!ff_gs_needs_ff_sync(Generation::Gen4) && !ff_gs_needs_ff_sync(Generation::G45) && ff_gs_needs_ff_sync(Generation::Gen5) &&
        ff_gs_needs_ff_sync(Generation::Gen6));

  // A 15-register vertex: two writes, 14 + 1.
  CHECK(ff_gs_vertex_write_count(15) == 2 && ff_gs_vertex_write_count(14) == 1 && ff_gs_vertex_write_count(28) == 2);
  for (Generation g : {Generation::Gen5, Generation::Gen6}) {
    const bool gen6 = g == Generation::Gen6;
    const Optional<FfMessage> a = ff_gs_vertex_write(g, 15, false, 0, 0x11);
    CHECK(a.has_value() && !a.value().eot && a.value().descriptor.mlen == 15 && a.value().descriptor.rlen == 0 &&
          a.value().descriptor.function_control == kUsed && a.value().first_register == 0 && a.value().data_registers == 14 &&
          a.value().header_dw2 == 0x11);
    const Optional<FfMessage> b = ff_gs_vertex_write(g, 15, false, 1, 0x11);
    CHECK(b.has_value() && !b.value().eot && b.value().descriptor.mlen == (gen6 ? 3 : 2) && b.value().descriptor.rlen == 1 &&
          b.value().descriptor.function_control == ((14u << 4) | kAllocate | kUsed | kComplete) && b.value().first_register == 14 &&
          b.value().data_registers == (gen6 ? 2 : 1));
    const Optional<FfMessage> c = ff_gs_vertex_write(g, 15, true, 1, 0x12);
    CHECK(c.has_value() && c.value().eot && c.value().descriptor.rlen == 0 &&
          c.value().descriptor.function_control == ((14u << 4) | kUsed | kComplete));
    const Optional<FfMessage> d = ff_gs_vertex_write(g, 4, true, 0, 0);
    CHECK(d.has_value() && d.value().eot && d.value().descriptor.mlen == 5 && d.value().descriptor.function_control == (kUsed | kComplete));
    CHECK(!ff_gs_vertex_write(g, 15, true, 2, 0).has_value());
    CHECK(!ff_gs_vertex_write(g, 0, true, 0, 0).has_value());
  }
  // Gen6: odd count padded.
  const Optional<FfMessage> odd = ff_gs_vertex_write(Generation::Gen6, 3, true, 0, 0);
  CHECK(odd.has_value() && odd.value().descriptor.mlen == 5 && odd.value().data_registers == 4);
  CHECK(!ff_gs_vertex_write(Generation::Gen7, 4, true, 0, 0).has_value());

  // Polygon gates on Gen6.
  CHECK(ff_gs_polygon_gate(Generation::Gen6, prim::kPolygon).value() == FfGsPolygonGate{false, false});
  CHECK(ff_gs_polygon_gate(Generation::Gen6, prim::kQuadList | (1u << 8)).value() == FfGsPolygonGate{true, false});
  CHECK(ff_gs_polygon_gate(Generation::Gen6, prim::kQuadStrip | (1u << 9)).value() == FfGsPolygonGate{false, true});
  CHECK(ff_gs_polygon_gate(Generation::Gen6, prim::kTriList).value() == FfGsPolygonGate{true, true});
  CHECK(!ff_gs_polygon_gate(Generation::Gen5, prim::kPolygon).has_value());
}

void test_sol() {
  const uint32_t dwords[5] = {10, 20, 30, 40, 12};
  const Optional<SvbiPayload> s = parse_svbi_payload(ArrayView<const uint32_t>(dwords));
  CHECK(s.has_value() && s.value() == SvbiPayload{{10, 20, 30, 40}, 12});
  CHECK(!parse_svbi_payload(ArrayView<const uint32_t>(dwords, 4)).has_value());
  if (s.has_value()) {
    CHECK(sol_has_room(s.value(), 2) && !sol_has_room(s.value(), 3));
    SvbiPayload over = s.value();
    over.svbi[0] = 20;   // already past the end
    CHECK(!sol_has_room(over, 0));
    over.svbi[0] = 0xFFFFFFFFu;
    over.max_index = 0xFFFFFFFFu;
    CHECK(sol_has_room(over, 0) && !sol_has_room(over, 1));   // no wrap
  }
  CHECK(sol_destination_indices(5, 3, prim::kTriList, ProvokingVertex::First).value() == SolIndices{{5, 6, 7}, 3});
  CHECK(sol_destination_indices(5, 3, prim::kTriStripReverse, ProvokingVertex::First).value() == SolIndices{{5, 7, 6}, 3});
  CHECK(sol_destination_indices(5, 3, prim::kTriStripReverse, ProvokingVertex::Last).value() == SolIndices{{6, 5, 7}, 3});
  CHECK(sol_destination_indices(5, 2, prim::kTriStripReverse, ProvokingVertex::Last).value() == SolIndices{{5, 6, 0}, 2});
  CHECK(sol_destination_indices(9, 1, prim::kPointList, ProvokingVertex::First).value() == SolIndices{{9, 0, 0}, 1});
  CHECK(!sol_destination_indices(0, 0, prim::kPointList, ProvokingVertex::First).has_value());
  CHECK(!sol_destination_indices(0, 4, prim::kTriList, ProvokingVertex::First).has_value());
  CHECK(!sol_destination_indices(0xFFFFFFFEu, 3, prim::kTriList, ProvokingVertex::First).has_value());
  CHECK(sol_svbi_increment(3) == 3);

  SolBinding b;
  b.slot = 3;
  b.components[0] = 2;
  b.components[1] = 0;
  b.component_count = 2;
  CHECK(sol_header_source(b, 0).value() == PayloadDword{1, 6});
  CHECK(sol_header_source(b, 1).value() == PayloadDword{1, 4});
  CHECK(!sol_header_source(b, 2).has_value());
  b.point_size = true;
  CHECK(sol_header_source(b, 0).value() == PayloadDword{1, 7} && sol_header_source(b, 1).value() == PayloadDword{1, 7});
  b.point_size = false;
  b.components[0] = 4;
  CHECK(!sol_header_source(b, 0).has_value());
  b.component_count = 5;
  CHECK(!sol_header_source(b, 0).has_value());

  // Streamed vertex buffer writes: render cache, header only, commit (response 1) on the last.
  const Optional<FfMessage> w = sol_write(Generation::Gen6, 2, false);
  CHECK(w.has_value());
  LegacyDataPortMessage m;
  m.op = LegacyDataPortOp::StreamedVertexBufferWrite;
  m.binding_table_index = 2;
  const Optional<Descriptor> ref = legacy_data_port_descriptor(Generation::Gen6, m);
  CHECK(ref.has_value() && w.has_value() && w.value().descriptor == ref.value() && w.value().sfid == 5 && w.value().descriptor.mlen == 1 &&
        w.value().descriptor.rlen == 0 && (w.value().descriptor.function_control & 0xFFu) == 2);
  const Optional<FfMessage> last = sol_write(Generation::Gen6, 3, true);
  CHECK(last.has_value() && last.value().descriptor.rlen == 1 && !last.value().eot);
  CHECK(!sol_write(Generation::Gen5, 0, false).has_value() && !sol_write(Generation::Gen6, 256, false).has_value());

  // Programmable geometry shader thread end.
  const uint32_t resp[5] = {0x80010005u, 1, 2, 3, 4};
  CHECK(parse_gs_ff_sync_svbi(ArrayView<const uint32_t>(resp)).value() == GsFfSyncSvbi{{1, 2, 3, 4}});
  CHECK(!parse_gs_ff_sync_svbi(ArrayView<const uint32_t>(resp, 4)).has_value());
  const Optional<FfMessage> fin = gs_final_write(Generation::Gen6, 7);
  CHECK(fin.has_value() && fin.value().eot && fin.value().header_dw2 == (7u << 16) && fin.value().descriptor.mlen == 1 &&
        fin.value().descriptor.function_control == kComplete);
  CHECK(!gs_final_write(Generation::Gen5, 0).has_value());
  FfSyncHeader h;
  h.so_vertices = 6;
  h.so_primitives = 2;
  h.primitives = 2;
  CHECK(ff_sync_header_dw0(h).value() == ((6u << 16) | 2u) && ff_sync_header_dw1(h).value() == 2);
}

}  // namespace

int main() {
  test_topology();
  test_clip_r0();
  test_fixed_planes();
  test_clip_layout();
  test_clip_messages();
  test_sf();
  test_gs();
  test_sol();
  if (g_failed) {
    printf("IntelEuFixedFunctionTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelEuFixedFunctionTest: all passed\n");
  return 0;
}
