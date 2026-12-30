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

// Vertex fetch of the Gen4Gen5 unit (docs/Hardware/Intel/Gen4Gen5.md 11.5): vertex buffers per generation (the Ironlake end address,
// the 965/G4X max-index dword, pitch limits), elements with the 0/0/0/1 fill, the no-attribute element, the vertex/instance ID element
// and the edge flag, the fetch substitutions, the index buffer, 3DPRIMITIVE, the topology plan, and every refusal (nothing written).
// Expected dwords are worked out by hand from the companion's field tables.
#include <stdio.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4VertexFetch.hpp"

using namespace hardware::intel_gen4;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

struct Buffer {
  std::vector<uint32_t> space;
  IntelMemCommandWriter w;
  explicit Buffer(size_t n = 256) : space(n, 0xDEADBEEF), w(ArrayView<uint32_t>(space.data(), space.size())) {}
  uint32_t operator[](size_t i) const { return space[i]; }
};

uint32_t controls(uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3) { return (c0 << 28) | (c1 << 24) | (c2 << 20) | (c3 << 16); }

void test_vertex_buffers() {
  VertexBuffer vb[2];
  vb[0] = {0, false, 0, 16, 0x1000, 64};
  vb[1] = {3, true, 1, 8, 0x2000, 32};
  {
    Buffer b;
    CHECK(emit_vertex_buffers(GenIndex::G4x, ArrayView<const VertexBuffer>(vb), b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 9 && b[0] == 0x78080007u);
    CHECK(b[1] == 16u && b[2] == 0x1000u && b[3] == 0u && b[4] == 0u);
    CHECK(b[5] == ((3u << 27) | (1u << 26) | 8u) && b[6] == 0x2000u && b[7] == 0u && b[8] == 1u);
  }
  {
    Buffer b;
    CHECK(emit_vertex_buffers(GenIndex::Ironlake, ArrayView<const VertexBuffer>(vb), b.w) == MemStatus::Ok);
    CHECK(b[3] == 0x103Fu && b[7] == 0x201Fu);   // the last valid byte
  }
  auto refused = [](GenIndex gen, VertexBuffer one) {
    Buffer b;
    const VertexBuffer arr[1] = {one};
    return emit_vertex_buffers(gen, ArrayView<const VertexBuffer>(arr), b.w) == MemStatus::BadArgument && b.w.count() == 0;
  };
  CHECK(refused(GenIndex::G4x, {0, false, 0, 2048, 0x1000, 64}));   // 11-bit pitch
  {
    Buffer b;
    const VertexBuffer wide[1] = {{0, false, 0, 2048, 0x1000, 64}};
    CHECK(emit_vertex_buffers(GenIndex::Ironlake, ArrayView<const VertexBuffer>(wide), b.w) == MemStatus::Ok);   // 12-bit pitch
  }
  CHECK(refused(GenIndex::Ironlake, {0, false, 0, 4096, 0x1000, 64}));
  CHECK(refused(GenIndex::G4x, {17, false, 0, 16, 0x1000, 64}));
  CHECK(refused(GenIndex::G4x, {0, false, 0, 16, 0x1000, 0}));
  CHECK(refused(GenIndex::Ironlake, {0, false, 0, 16, 0xFFFFFF00u, 0x200}));
  CHECK(refused(GenIndex::G4x, {0, false, 2, 16, 0x1000, 64}));   // a step rate on a per-vertex buffer
  {
    Buffer b;
    VertexBuffer dup[2] = {vb[0], vb[0]};
    CHECK(emit_vertex_buffers(GenIndex::G4x, ArrayView<const VertexBuffer>(dup), b.w) == MemStatus::BadArgument && b.w.count() == 0);
    CHECK(emit_vertex_buffers(GenIndex::G4x, ArrayView<const VertexBuffer>(), b.w) == MemStatus::BadArgument);
    std::vector<VertexBuffer> many(18);
    for (uint32_t i = 0; i < 18; ++i) many[i] = {i % 17, false, 0, 16, 0x1000, 64};
    CHECK(emit_vertex_buffers(GenIndex::G4x, ArrayView<const VertexBuffer>(many.data(), many.size()), b.w) == MemStatus::BadArgument);
    std::vector<VertexBuffer> all(17);
    for (uint32_t i = 0; i < 17; ++i) all[i] = {i, false, 0, 16, 0x1000, 64};
    CHECK(emit_vertex_buffers(GenIndex::G4x, ArrayView<const VertexBuffer>(all.data(), all.size()), b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 69 && b[0] == 0x78080000u + 67u);
  }
  {
    std::vector<uint32_t> small(8);
    IntelMemCommandWriter w(ArrayView<uint32_t>(small.data(), small.size()));
    CHECK(emit_vertex_buffers(GenIndex::G4x, ArrayView<const VertexBuffer>(vb), w) == MemStatus::NoSpace && w.count() == 0);
  }
}

constexpr GenIndex kGens[3] = {GenIndex::Gen4, GenIndex::G4x, GenIndex::Ironlake};

void test_vertex_elements() {
  namespace vc = enums::VertexComponentControl3d;
  {
    // No attribute at all: one R32G32B32A32_FLOAT element storing 0, 0, 0, 1.0.
    Buffer b;
    VertexElementsRequest r;
    CHECK(vertex_element_count(r) == 1);
    CHECK(emit_vertex_elements(GenIndex::Gen4, r, b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 3 && b[0] == 0x78090001u && b[1] == (1u << 26) &&
          b[2] == controls(vc::kStore0, vc::kStore0, vc::kStore0, vc::kStore1Fp));
  }
  {
    VertexAttribute attrs[2];
    attrs[0] = {0, 0, format::kR32g32b32Float, 3, false};
    attrs[1] = {1, 12, format::kR32g32Uint, 2, true};
    VertexElementsRequest r;
    r.attributes = ArrayView<const VertexAttribute>(attrs);
    r.system_values = true;
    r.system_buffer = 16;
    r.system_offset = 0;
    r.edge_flag = true;
    r.edge = {2, 4, format::kR32Float, 1, false};
    Buffer b;
    CHECK(vertex_element_count(r) == 4);
    CHECK(emit_vertex_elements(GenIndex::Ironlake, r, b.w) == MemStatus::Ok);
    CHECK(b.w.count() == 9 && b[0] == 0x78090007u);
    CHECK(b[1] == ((1u << 26) | (0x040u << 16)) && b[2] == controls(vc::kStoreSrc, vc::kStoreSrc, vc::kStoreSrc, vc::kStore1Fp));
    CHECK(b[3] == ((1u << 27) | (1u << 26) | (0x087u << 16) | 12u) && b[4] == (controls(vc::kStoreSrc, vc::kStoreSrc, vc::kStore0, vc::kStore1Int) | 4u));
    // Base vertex and base instance from buffer 16, vertex and instance ID in components 2 and 3.
    CHECK(b[5] == ((16u << 27) | (1u << 26) | (0x087u << 16)) && b[6] == (controls(vc::kStoreSrc, vc::kStoreSrc, vc::kStoreVid, vc::kStoreIid) | 8u));
    // The edge flag last: component 0 only.
    CHECK(b[7] == ((2u << 27) | (1u << 26) | (format::kR32Float << 16) | 4u) && b[8] == (controls(vc::kStoreSrc, 0, 0, 0) | 12u));
  }
  {
    // The kernels' form: the vertex ID as R32_UINT from the identity buffer into component 0, the instance ID (control 6) into 1, 0 in
    // the rest; on every generation the same dwords.
    for (const GenIndex gen : kGens) {
      VertexElementsRequest r;
      r.system_values = true;
      r.system_from_buffer = true;
      r.system_buffer = 3;
      r.vertex_id_component = 0;
      r.instance_id_component = 1;
      Buffer b;
      CHECK(emit_vertex_elements(gen, r, b.w) == MemStatus::Ok && b.w.count() == 3 && b[0] == 0x78090001u);
      CHECK(b[1] == ((3u << 27) | (1u << 26) | (uint32_t(format::kR32Uint) << 16)) && b[2] == controls(vc::kStoreSrc, vc::kStoreIid, vc::kStore0, vc::kStore0));
      // The instance ID alone, in component 3.
      r.vertex_id_component = kNoComponent;
      r.instance_id_component = 3;
      Buffer c;
      CHECK(emit_vertex_elements(gen, r, c.w) == MemStatus::Ok && c[2] == controls(vc::kStore0, vc::kStore0, vc::kStore0, vc::kStoreIid));
      // Refused: the vertex ID outside component 0, both in one component, neither, an instance component past 3.
      const uint8_t bad[4][2] = {{1, kNoComponent}, {0, 0}, {kNoComponent, kNoComponent}, {kNoComponent, 4}};
      for (const auto& v : bad) {
        r.vertex_id_component = v[0];
        r.instance_id_component = v[1];
        Buffer e;
        CHECK(emit_vertex_elements(gen, r, e.w) == MemStatus::BadArgument && e.w.count() == 0);
      }
    }
  }
  auto refused = [](GenIndex gen, VertexAttribute a) {
    Buffer b;
    const VertexAttribute arr[1] = {a};
    VertexElementsRequest r;
    r.attributes = ArrayView<const VertexAttribute>(arr);
    return emit_vertex_elements(gen, r, b.w) == MemStatus::BadArgument && b.w.count() == 0;
  };
  CHECK(refused(GenIndex::G4x, {0, 0, 0x006, 4, false}));   // R32G32B32X32_FLOAT: no VB capability
  CHECK(refused(GenIndex::G4x, {0, 0, format::kR32g32b32Float, 0, false}));
  CHECK(refused(GenIndex::G4x, {0, 0, format::kR32g32b32Float, 5, false}));
  CHECK(refused(GenIndex::G4x, {17, 0, format::kR32g32b32Float, 3, false}));
  CHECK(refused(GenIndex::G4x, {0, 2048, format::kR32g32b32Float, 3, false}));
  {
    std::vector<VertexAttribute> many(18, VertexAttribute{0, 0, format::kR32g32b32a32Float, 4, false});
    VertexElementsRequest r;
    r.attributes = ArrayView<const VertexAttribute>(many.data(), many.size());
    Buffer b;
    CHECK(emit_vertex_elements(GenIndex::G4x, r, b.w) == MemStatus::Ok && b.w.count() == 37 && b[0] == 0x78090000u + 35u);
    CHECK(b[36] == (controls(1, 1, 1, 1) | 68u));   // element 17 at VUE dword 68
    r.system_values = true;   // 19 elements
    Buffer c;
    CHECK(emit_vertex_elements(GenIndex::G4x, r, c.w) == MemStatus::BadArgument && c.w.count() == 0);
  }
}

void test_fetch_formats() {
  VertexFormatChoice c;
  CHECK(vertex_fetch_format(GenIndex::G4x, VertexBase::Float, 32, 3, false, false, &c) == MemStatus::Ok);
  CHECK(c.format == format::kR32g32b32Float && c.components == 3 && !c.integer && c.fixup == VertexFixup::None);
  CHECK(vertex_fetch_format(GenIndex::Gen4, VertexBase::Snorm, 16, 3, false, false, &c) == MemStatus::Ok && c.format == 0x19D);
  CHECK(vertex_fetch_format(GenIndex::Gen4, VertexBase::Unorm, 8, 4, false, false, &c) == MemStatus::Ok && c.format == format::kR8g8b8a8Unorm);
  // Three-component 8- and 16-bit integers: the four-component form.
  CHECK(vertex_fetch_format(GenIndex::Ironlake, VertexBase::Uint, 8, 3, false, false, &c) == MemStatus::Ok);
  CHECK(c.format == 0x0CB && c.components == 3 && c.integer && c.fixup == VertexFixup::Widen3To4);
  CHECK(vertex_fetch_format(GenIndex::Ironlake, VertexBase::Uint, 16, 3, false, false, &c) == MemStatus::Ok && c.format == 0x083);
  // 10-10-10-2: one raw dword.
  CHECK(vertex_fetch_format(GenIndex::G4x, VertexBase::Snorm, 10, 4, true, true, &c) == MemStatus::Ok);
  CHECK(c.format == format::kR32Uint && c.components == 1 && c.fixup == VertexFixup::Unpack1010102);
  // What cannot be fetched at all.
  CHECK(vertex_fetch_format(GenIndex::G4x, VertexBase::Float, 8, 4, false, false, &c) == MemStatus::Unsupported);
  // R16G16B16_FLOAT has no VB form ("-"): R16G16B16A16_FLOAT, three components stored, on every generation.
  for (GenIndex gen : {GenIndex::Gen4, GenIndex::G4x, GenIndex::Ironlake}) {
    CHECK(vertex_fetch_format(gen, VertexBase::Float, 16, 3, false, false, &c) == MemStatus::Ok);
    CHECK(c.format == 0x084 && c.components == 3 && !c.integer && c.fixup == VertexFixup::Widen3To4);
  }
  CHECK(vertex_fetch_format(GenIndex::G4x, VertexBase::Float, 16, 2, false, false, &c) == MemStatus::Ok && c.fixup == VertexFixup::None);
  // A three-component 32-bit integer has its own form; 32-bit floats of three components too.
  CHECK(vertex_fetch_format(GenIndex::Gen4, VertexBase::Uint, 32, 3, false, false, &c) == MemStatus::Ok && c.fixup == VertexFixup::None);
  CHECK(vertex_fetch_format(GenIndex::G4x, VertexBase::Float, 32, 5, false, false, &c) == MemStatus::BadArgument);
  CHECK(vertex_fetch_format(GenIndex::G4x, VertexBase::Float, 24, 2, false, false, &c) == MemStatus::BadArgument);
  CHECK(vertex_fetch_format(GenIndex::G4x, VertexBase::Float, 0, 4, true, false, &c) == MemStatus::Unsupported);
  CHECK(vertex_format_supported(GenIndex::Gen4, format::kR32g32b32a32Float) && !vertex_format_supported(GenIndex::Gen4, 0x006));
  CHECK(!vertex_format_supported(GenIndex::Gen4, 0x1FF));
}

void test_index_and_primitive() {
  Buffer b;
  IndexBuffer ib{2, 0x5000, 100, true};
  CHECK(emit_index_buffer(GenIndex::G4x, ib, b.w) == MemStatus::Ok);
  CHECK(b[0] == (0x780A0001u | (1u << 8) | (1u << 10)) && b[1] == 0x5000u && b[2] == 0x5063u);
  ib = {4, 0x6000, 8, false};
  CHECK(emit_index_buffer(GenIndex::Gen4, ib, b.w) == MemStatus::Ok && b[3] == (0x780A0001u | (2u << 8)) && b[5] == 0x6007u);
  ib = {1, 0x7001, 3, false};
  CHECK(emit_index_buffer(GenIndex::Gen4, ib, b.w) == MemStatus::Ok && b[6] == 0x780A0001u && b[7] == 0x7001u && b[8] == 0x7003u);
  CHECK(b.w.count() == 9);
  CHECK(emit_index_buffer(GenIndex::Gen4, {3, 0x5000, 99, false}, b.w) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(GenIndex::Gen4, {2, 0x5001, 100, false}, b.w) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(GenIndex::Gen4, {4, 0x5000, 6, false}, b.w) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(GenIndex::Gen4, {2, 0x5000, 0, false}, b.w) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(GenIndex::Gen4, {2, 0xFFFFFF00u, 0x200, false}, b.w) == MemStatus::BadArgument);
  CHECK(b.w.count() == 9);

  Buffer p;
  Primitive prim{enums::PrimTopoType3d::kTrilist, true, 6, 0, 2, 1, -3};
  CHECK(emit_primitive(GenIndex::G4x, prim, p.w) == MemStatus::Ok);
  CHECK(p[0] == (0x7B000004u | (4u << 10) | (1u << 15)) && p[1] == 6 && p[2] == 0 && p[3] == 2 && p[4] == 1 && p[5] == 0xFFFFFFFDu);
  CHECK(emit_primitive(GenIndex::Gen4, prim, p.w) == MemStatus::BadArgument);   // no start instance on the 965
  prim.start_instance = 0;
  CHECK(emit_primitive(GenIndex::Gen4, prim, p.w) == MemStatus::Ok && p[10] == 0 && p[11] == 0xFFFFFFFDu);
  prim.instance_count = 0;
  CHECK(emit_primitive(GenIndex::Gen4, prim, p.w) == MemStatus::BadArgument);
  prim.instance_count = 1;
  prim.topology = 21;
  CHECK(emit_primitive(GenIndex::Gen4, prim, p.w) == MemStatus::BadArgument);
  prim.topology = 0;
  CHECK(emit_primitive(GenIndex::Gen4, prim, p.w) == MemStatus::BadArgument);
  prim.topology = enums::PrimTopoType3d::kTrifanNostipple;
  CHECK(emit_primitive(GenIndex::Gen4, prim, p.w) == MemStatus::Ok);
  CHECK(p.w.count() == 18);
}

void test_plan() {
  namespace t = enums::PrimTopoType3d;
  PrimitivePlan pl = plan_primitive(DrawMode::Quads, 4, true, true);
  CHECK(pl.topology == t::kTrifan && pl.vertex_count == 4 && !pl.needs_gs);
  pl = plan_primitive(DrawMode::Quads, 9, true, true);   // two quads and a dangling vertex
  CHECK(pl.topology == t::kQuadlist && pl.vertex_count == 8 && pl.needs_gs);
  pl = plan_primitive(DrawMode::Quads, 3, true, true);
  CHECK(pl.vertex_count == 0 && !pl.needs_gs);
  pl = plan_primitive(DrawMode::QuadStrip, 7, true, true);
  CHECK(pl.topology == t::kTristrip && pl.vertex_count == 6 && !pl.needs_gs);
  pl = plan_primitive(DrawMode::QuadStrip, 6, true, false);   // flat shading: the GS keeps the provoking vertex right
  CHECK(pl.topology == t::kQuadstrip && pl.needs_gs);
  pl = plan_primitive(DrawMode::QuadStrip, 3, false, true);
  CHECK(pl.vertex_count == 0 && !pl.needs_gs);
  pl = plan_primitive(DrawMode::Polygon, 5, true, true);
  CHECK(pl.topology == t::kPolygon && !pl.needs_gs && pl.vertex_count == 5);
  pl = plan_primitive(DrawMode::Polygon, 5, false, true);
  CHECK(pl.needs_gs);
  pl = plan_primitive(DrawMode::LineLoop, 4, true, false);
  CHECK(pl.topology == t::kLineloop && pl.needs_gs);
  pl = plan_primitive(DrawMode::LineLoop, 4, true, true);
  CHECK(!pl.needs_gs);
  CHECK(plan_primitive(DrawMode::Triangles, 8, true, true).vertex_count == 6);
  CHECK(plan_primitive(DrawMode::Lines, 5, true, true).vertex_count == 4);
  CHECK(plan_primitive(DrawMode::TriangleStrip, 2, true, true).vertex_count == 0);
  CHECK(plan_primitive(DrawMode::TriangleFan, 3, true, true).topology == t::kTrifan);
  CHECK(plan_primitive(DrawMode::LineStrip, 1, true, true).vertex_count == 0);
  CHECK(plan_primitive(DrawMode::Rects, 7, true, true).topology == t::kRectlist);
  CHECK(plan_primitive(DrawMode::Points, 1, false, false).topology == t::kPointlist);
}

}  // namespace

int main() {
  test_vertex_buffers();
  test_vertex_elements();
  test_fetch_formats();
  test_index_and_primitive();
  test_plan();
  if (g_failed != 0) {
    printf("IntelGen4VertexFetchTest: %d failed\n", g_failed);
    return 1;
  }
  printf("IntelGen4VertexFetchTest: all passed\n");
  return 0;
}
