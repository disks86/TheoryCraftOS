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

// The fixed-function kernels of the Intel Gen4 unit (IntelGen4FfKernels: the setup kernel of Gen4Gen5.md 11.9 and the geometry
// decomposition kernel of 11.7) assembled for 965G, G45 and Ironlake, decoded again and run on the fixed-function thread model of
// tests/FakeIntelGen4Eu.hpp with payloads laid out as ExecutionUnitIsa.md 11.12.10 gives them. The plane equations are compared with the
// formulas of 11.9 computed here in float; the geometry kernel's URB entries with the vertices they must carry.
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeIntelGen4Eu.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4FfKernels.hpp"

using namespace hardware::intel_gen4;
namespace e = hardware::intel_eu;
using fake_intel_gen4_eu::FfThread;
using fake_intel_eu_shader::Placed;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr Group kGroups[] = {Group::I965G, Group::G45, Group::Ironlake};
const char* gname(Group g) { return g == Group::I965G ? "965G" : (g == Group::G45 ? "G45" : "Ironlake"); }

uint32_t fb(float v) { uint32_t u; memcpy(&u, &v, 4); return u; }
float bf(uint32_t u) { float v; memcpy(&v, &u, 4); return v; }
bool near(float a, float b) { return fabsf(a - b) <= 1e-4f * (1.0f + fabsf(b)); }

bool load(Group group, const IntelGen4FfKernel& k, std::vector<Placed>& code) {
  const e::DeviceTraits d = eu_device(group);
  return fake_intel_gen4_eu::decode_program(d, k.code.qwords.view().data(), k.code.qwords.count(), code);
}

// --- Setup kernel ------------------------------------------------------------------------------------------------------------------

struct Tri {
  float x[3], y[3];
  float z[3] = {0.25f, 0.5f, 0.75f};
  float rhw[3] = {1.0f, 0.5f, 0.25f};
  float attr[3][32][4];   // [vertex][slot][component]
};

Tri make_tri() {
  Tri t;
  const float xs[3] = {10, 50, 20}, ys[3] = {5, 15, 45};
  for (int k = 0; k < 3; ++k) {
    t.x[k] = xs[k];
    t.y[k] = ys[k];
    for (int s = 0; s < 32; ++s)
      for (int c = 0; c < 4; ++c) t.attr[k][s][c] = float(1 + k * 7 + s * 3 + c) * (k == 1 ? -0.5f : 1.25f);
  }
  return t;
}

// The thread's payload: r0, r1 setup, r2 z and 1/w, from r3 the vertices from slot 2 on.
void fill_sf(FfThread& th, const Tri& t, uint32_t slots, uint32_t vertices, uint32_t topology, uint32_t provoking, float point_width,
             bool sprite) {
  th.set_r0(0x40, 0, 0x7);
  const float dx0 = t.x[1] - t.x[0], dx2 = t.x[2] - t.x[0], dy0 = t.y[1] - t.y[0], dy2 = t.y[2] - t.y[0];
  const float det = dx0 * dy2 - dx2 * dy0;
  th.m.set_dword(1, 0, topology | (sprite ? 1u << 16 : 0u));
  th.m.set_dword(1, 1, provoking);
  th.m.set_dword(1, 2, fb(det));
  th.m.set_dword(1, 3, fb(vertices == 1 ? point_width : dx0));
  th.m.set_dword(1, 4, fb(dx2));
  th.m.set_dword(1, 5, fb(dy0));
  th.m.set_dword(1, 6, fb(dy2));
  for (uint32_t k = 0; k < 3; ++k) {
    th.m.set_dword(2, 2 * k, fb(t.z[k]));
    th.m.set_dword(2, 2 * k + 1, fb(t.rhw[k]));
  }
  const uint32_t nr = (slots + 1) / 2 - 1;
  for (uint32_t k = 0; k < vertices; ++k)
    for (uint32_t s = 2; s < 2 + 2 * nr; ++s)
      for (uint32_t c = 0; c < 4; ++c) th.m.set_dword(3 + k * nr + (s - 2) / 2, ((s - 2) & 1) * 4 + c, fb(t.attr[k][s][c]));
}

// The value of component c of slot s at vertex k as the kernel sees it after step 1 (z and 1/w in the position slot).
float value(const Tri& t, uint32_t k, uint32_t s, uint32_t c) {
  if (s == 2 && c == 2) return t.z[k];
  if (s == 2 && c == 3) return t.rhw[k];
  return t.attr[k][s][c];
}

void expect_plane(const char* what, Group group, const FfThread& th, const Tri& t, const SfKernelDesc& d, SfPrimitiveClass prim,
                  uint32_t provoking, float point_width) {
  const uint32_t out_slots = sf_output_slots(d);
  const uint32_t nr = (out_slots + 1) / 2 - 1;
  CHECK(th.messages.size() == nr);
  const auto it = th.entries.find(0x40);
  CHECK(it != th.entries.end());
  if (it == th.entries.end()) return;
  const fake_intel_gen4_eu::UrbEntry& entry = it->second;
  CHECK(entry.complete && entry.rows.size() == 4 * nr - 1);
  for (uint32_t i = 0; i < th.messages.size(); ++i) {
    CHECK(th.messages[i].offset == 4 * i && th.messages[i].rows == 3 && th.messages[i].swizzle == 2);
    CHECK(th.messages[i].eot == (i + 1 == nr) && th.messages[i].complete == (i + 1 == nr) && !th.messages[i].allocate);
  }
  const float dx0 = t.x[1] - t.x[0], dx2 = t.x[2] - t.x[0], dy0 = t.y[1] - t.y[0], dy2 = t.y[2] - t.y[0];
  const float det = dx0 * dy2 - dx2 * dy0;
  for (uint32_t s = 2; s < out_slots; ++s) {
    const uint32_t row = 4 * ((s - 2) / 2), half = ((s - 2) & 1) * 4;
    const uint32_t src = s == 2 ? 2u : (d.source[s] ? d.source[s] : s);
    SfInterpolation mode = s == 2 ? SfInterpolation::Linear : d.slots[s];
    if (mode == SfInterpolation::SpriteCoord && prim != SfPrimitiveClass::Point) mode = SfInterpolation::Perspective;
    for (uint32_t c = 0; c < 4; ++c) {
      float a[3];
      for (uint32_t k = 0; k < 3; ++k) a[k] = value(t, k, src, c) * (mode == SfInterpolation::Perspective || mode == SfInterpolation::SpriteCoord ? t.rhw[k] : 1.0f);
      float cx = 0, cy = 0, c0 = a[0];
      if (mode == SfInterpolation::Flat) {
        c0 = prim == SfPrimitiveClass::Point ? a[0] : a[provoking];
      } else if (mode == SfInterpolation::SpriteCoord) {
        const float inv = 1.0f / point_width;
        const float c0v[4] = {0, d.sprite_lower_left ? 1.0f : 0.0f, 0, 1};
        cx = c == 0 ? inv * t.rhw[0] : 0;
        cy = c == 1 ? (d.sprite_lower_left ? -inv : inv) * t.rhw[0] : 0;
        c0 = c0v[c] * t.rhw[0];
      } else if (prim == SfPrimitiveClass::Triangle) {
        const float a10 = a[1] - a[0], a20 = a[2] - a[0];
        cx = (a10 * dy2 - a20 * dy0) / det;
        cy = (a20 * dx0 - a10 * dx2) / det;
      } else if (prim == SfPrimitiveClass::Line) {
        const float a10 = a[1] - a[0], len2 = dx0 * dx0 + dy0 * dy0;
        cx = a10 * dx0 / len2;
        cy = a10 * dy0 / len2;
      }
      const float got_cx = bf(entry.rows[row][half + c]), got_cy = bf(entry.rows[row + 1][half + c]), got_c0 = bf(entry.rows[row + 2][half + c]);
      if (!near(got_cx, cx) || !near(got_cy, cy) || !near(got_c0, c0)) {
        printf("  [%s %s] slot %u.%u: Cx %g/%g Cy %g/%g C0 %g/%g\n", gname(group), what, s, c, got_cx, cx, got_cy, cy, got_c0, c0);
        ++g_failed;
      }
    }
  }
}

SfKernelDesc sf_desc(SfPrimitiveClass prim, uint32_t slots) {
  SfKernelDesc d;
  d.primitive = prim;
  d.vue_slots = slots;
  const SfInterpolation cycle[4] = {SfInterpolation::Perspective, SfInterpolation::Linear, SfInterpolation::Flat, SfInterpolation::Perspective};
  for (uint32_t s = 3; s < slots; ++s) d.slots[s] = cycle[s % 4];
  return d;
}

void run_sf(Group group, const SfKernelDesc& d, SfPrimitiveClass prim, uint32_t topology, uint32_t provoking, const char* what) {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  CHECK(build_sf_kernel(arena, group, d, k) == KernelStatus::Ok);
  CHECK(k.vertex_read_length == (d.vue_slots + 1) / 2 - 1);
  CHECK(k.attribute_rows == (sf_output_slots(d) + 1) / 2 - 1);
  std::vector<Placed> code;
  CHECK(load(group, k, code));
  const Tri t = make_tri();
  FfThread th(eu_generation(group));
  const uint32_t vertices = prim == SfPrimitiveClass::Point ? 1u : (prim == SfPrimitiveClass::Line ? 2u : 3u);
  // The kernel's payload layout is the one of its primitive class (Any: the triangle layout).
  const uint32_t layout_vertices = d.primitive == SfPrimitiveClass::Any ? 3u : vertices;
  fill_sf(th, t, d.vue_slots, layout_vertices, topology, provoking, 4.0f, false);
  const bool ran = th.run(code);
  if (!ran) printf("  [%s %s] %s\n", gname(group), what, th.error ? th.error : "?");
  CHECK(ran);
  CHECK(k.grf_registers >= 3 + layout_vertices * k.vertex_read_length);
  expect_plane(what, group, th, t, d, prim, provoking, 4.0f);
}

void test_sf_triangles() {
  for (Group g : kGroups)
    for (uint32_t slots : {3u, 4u, 7u, 12u, 30u})
      for (uint32_t prov : {0u, 1u, 2u}) run_sf(g, sf_desc(SfPrimitiveClass::Triangle, slots), SfPrimitiveClass::Triangle, e::prim::kTriList, prov, "triangle");
}

void test_sf_lines_points() {
  for (Group g : kGroups) {
    for (uint32_t prov : {0u, 1u}) run_sf(g, sf_desc(SfPrimitiveClass::Line, 9), SfPrimitiveClass::Line, e::prim::kLineStrip, prov, "line");
    run_sf(g, sf_desc(SfPrimitiveClass::Point, 9), SfPrimitiveClass::Point, e::prim::kPointList, 0, "point");
    // Point sprites, both origins.
    for (bool lower : {false, true}) {
      SfKernelDesc d = sf_desc(SfPrimitiveClass::Point, 8);
      d.slots[4] = SfInterpolation::SpriteCoord;
      d.slots[7] = SfInterpolation::SpriteCoord;
      d.sprite_lower_left = lower;
      run_sf(g, d, SfPrimitiveClass::Point, e::prim::kPointList, 0, "sprite");
    }
    // A sprite slot of a triangle is a perspective varying.
    SfKernelDesc d = sf_desc(SfPrimitiveClass::Triangle, 6);
    d.slots[5] = SfInterpolation::SpriteCoord;
    run_sf(g, d, SfPrimitiveClass::Triangle, e::prim::kTriStrip, 2, "triangle sprite slot");
  }
}

void test_sf_any() {
  for (Group g : kGroups) {
    const SfKernelDesc d = sf_desc(SfPrimitiveClass::Any, 10);
    for (uint32_t topo : {e::prim::kTriList, e::prim::kTriFan, e::prim::kPolygon, e::prim::kRectList})
      run_sf(g, d, SfPrimitiveClass::Triangle, topo, 1, "any/triangle");
    for (uint32_t topo : {e::prim::kLineList, e::prim::kLineStrip, e::prim::kLineStripBf, e::prim::kLineStripContBf, e::prim::kLineLoop})
      run_sf(g, d, SfPrimitiveClass::Line, topo, 1, "any/line");
    for (uint32_t topo : {e::prim::kPointList, e::prim::kPointListBf}) run_sf(g, d, SfPrimitiveClass::Point, topo, 0, "any/point");
  }
}

// The pixel kernel's input order differs from the VUE's: output slots gathered from other VUE slots, fewer or more of them.
void test_sf_remap() {
  for (Group g : kGroups) {
    SfKernelDesc d = sf_desc(SfPrimitiveClass::Triangle, 9);
    d.output_slots = 6;
    d.source[3] = 8;
    d.source[4] = 3;
    d.source[5] = 6;
    run_sf(g, d, SfPrimitiveClass::Triangle, e::prim::kTriList, 2, "remap fewer");
    d.output_slots = 12;
    for (uint32_t s = 3; s < 12; ++s) d.source[s] = static_cast<uint8_t>(3 + (s * 5) % 6);
    run_sf(g, d, SfPrimitiveClass::Triangle, e::prim::kTriList, 0, "remap more");
    d.primitive = SfPrimitiveClass::Any;
    run_sf(g, d, SfPrimitiveClass::Line, e::prim::kLineStrip, 1, "remap any/line");
    run_sf(g, d, SfPrimitiveClass::Point, e::prim::kPointList, 0, "remap any/point");
    // Same order, fewer outputs: no staging copy.
    SfKernelDesc same = sf_desc(SfPrimitiveClass::Line, 10);
    same.output_slots = 5;
    run_sf(g, same, SfPrimitiveClass::Line, e::prim::kLineList, 0, "fewer outputs");
  }
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  SfKernelDesc d = sf_desc(SfPrimitiveClass::Triangle, 6);
  d.source[4] = 6;   // past the VUE
  CHECK(build_sf_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.source[4] = 2;   // the position is not a varying
  CHECK(build_sf_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.source[4] = 0;
  d.output_slots = 31;
  CHECK(build_sf_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
}

void test_sf_refusals() {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  SfKernelDesc d = sf_desc(SfPrimitiveClass::Triangle, 2);
  CHECK(build_sf_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.vue_slots = 31;
  CHECK(build_sf_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d = sf_desc(SfPrimitiveClass::Triangle, 6);
  d.slots[4] = static_cast<SfInterpolation>(9);
  CHECK(build_sf_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
}

// --- Geometry kernel -------------------------------------------------------------------------------------------------------------

void run_gs(Group group, GsDecomposition kind, uint32_t slots, bool first) {
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  GsKernelDesc d;
  d.kind = kind;
  d.vue_slots = slots;
  d.first_vertex_convention = first;
  CHECK(build_gs_kernel(arena, group, d, k) == KernelStatus::Ok);
  const GsOrder order = gs_output_order(d);
  const uint32_t nr = (slots + 1) / 2;
  CHECK(k.vertex_read_length == nr && k.output_vertices == order.count);
  std::vector<Placed> code;
  CHECK(load(group, k, code));
  FfThread th(eu_generation(group));
  th.sync_stage = true;
  const uint32_t input_topology = kind == GsDecomposition::Quads ? e::prim::kQuadList
                                  : kind == GsDecomposition::QuadStrip ? e::prim::kQuadStrip
                                  : kind == GsDecomposition::PolygonFlat ? e::prim::kPolygon
                                                                         : e::prim::kLineLoop;
  th.set_r0(0x21, input_topology | (3u << 8), 0x5);
  for (uint32_t v = 0; v < order.input_vertices; ++v)
    for (uint32_t r = 0; r < nr; ++r)
      for (uint32_t dw = 0; dw < 8; ++dw) th.m.set_dword(1 + v * nr + r, dw, 0x1000u * (v + 1) + 16 * r + dw);
  const bool ran = th.run(code);
  if (!ran) printf("  [%s gs %d] %s\n", gname(group), int(kind), th.error ? th.error : "?");
  CHECK(ran);
  CHECK(th.completed.size() == order.count);
  // Ironlake: FF_SYNC first with the primitive count in DW1.
  if (group == Group::Ironlake) CHECK(th.ff_syncs == 1 && th.ff_sync_dw1 == uint32_t(order.count / order.per_primitive));
  else CHECK(th.ff_syncs == 0 && !th.completed.empty() && th.completed[0] == 0x21);
  for (uint32_t i = 0; i < th.completed.size() && i < order.count; ++i) {
    const fake_intel_gen4_eu::UrbEntry& entry = th.entries[th.completed[i]];
    const uint32_t pos = i % order.per_primitive;
    const uint32_t dw2 = (uint32_t(order.topology) << 2) | (pos == 0 ? 2u : 0u) | (pos + 1 == order.per_primitive ? 1u : 0u);
    CHECK(entry.dw2 == dw2);
    CHECK(entry.rows.size() == nr);
    const uint32_t src = order.vertex[i];
    bool same = entry.rows.size() == nr;
    for (uint32_t r = 0; same && r < nr; ++r)
      for (uint32_t dw = 0; dw < 8; ++dw) same = same && entry.rows[r][dw] == 0x1000u * (src + 1) + 16 * r + dw;
    CHECK(same);
  }
}

void test_gs_orders() {
  // Last-vertex convention: the API's provoking vertex at triangle position 2; first: position 0. The outline's winding is kept.
  GsKernelDesc d;
  d.kind = GsDecomposition::Quads;
  GsOrder o = gs_output_order(d);
  CHECK(o.count == 6 && o.vertex[2] == 3 && o.vertex[5] == 3 && o.topology == e::prim::kTriList);
  d.first_vertex_convention = true;
  o = gs_output_order(d);
  CHECK(o.vertex[0] == 0 && o.vertex[3] == 0);
  d.kind = GsDecomposition::QuadStrip;
  d.first_vertex_convention = false;
  o = gs_output_order(d);
  CHECK(o.vertex[2] == 3 && o.vertex[5] == 3);
  d.kind = GsDecomposition::PolygonFlat;
  o = gs_output_order(d);
  CHECK(o.count == 3 && o.vertex[2] == 0 && o.input_vertices == 3);
  d.kind = GsDecomposition::LineLoop;
  o = gs_output_order(d);
  CHECK(o.count == 2 && o.per_primitive == 2 && o.topology == e::prim::kLineStrip);
}

void test_gs_kernels() {
  for (Group g : kGroups)
    for (GsDecomposition kind : {GsDecomposition::Quads, GsDecomposition::QuadStrip, GsDecomposition::PolygonFlat, GsDecomposition::LineLoop})
      for (uint32_t slots : {1u, 3u, 9u, 28u})
        for (bool first : {false, true}) run_gs(g, kind, slots, first);
  drivertest::DmaArena arena;
  IntelGen4FfKernel k(arena);
  GsKernelDesc d;
  d.vue_slots = 0;
  CHECK(build_gs_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.vue_slots = 29;
  CHECK(build_gs_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
  d.vue_slots = 4;
  d.kind = static_cast<GsDecomposition>(7);
  CHECK(build_gs_kernel(arena, Group::G45, d, k) == KernelStatus::BadArgument);
}

// Memory running out at every allocation of the builder and the assembler: OutOfMemory, nothing left allocated.
void test_out_of_memory() {
  for (int kernel = 0; kernel < 2; ++kernel) {
    bool done = false;
    for (uint32_t n = 0; n < 10000 && !done; ++n) {
      drivertest::DmaArena arena;
      const uint64_t before = arena.live_heap_allocations();
      KernelStatus s;
      {
        IntelGen4FfKernel k(arena);
        arena.fail_after(n);
        if (kernel == 0) s = build_sf_kernel(arena, Group::Ironlake, sf_desc(SfPrimitiveClass::Any, 12), k);
        else {
          GsKernelDesc d;
          d.vue_slots = 12;
          s = build_gs_kernel(arena, Group::Ironlake, d, k);
        }
        arena.clear_failures();
      }
      CHECK(s == KernelStatus::Ok || s == KernelStatus::OutOfMemory);
      CHECK(arena.live_heap_allocations() == before);
      done = s == KernelStatus::Ok;
    }
    CHECK(done);
  }
}

}  // namespace

int main() {
  test_sf_triangles();
  test_sf_lines_points();
  test_sf_any();
  test_sf_remap();
  test_sf_refusals();
  test_gs_orders();
  test_gs_kernels();
  test_out_of_memory();
  if (g_failed) {
    printf("IntelGen4FfKernelTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4FfKernelTest: all passed\n");
  return 0;
}
