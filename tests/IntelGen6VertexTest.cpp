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

// Vertex input, drawing and stream output of the Sandy Bridge unit (Gen6SandyBridge.md 11.6, 11.8): fetch plans for the formats the
// fetcher converts and for those it cannot, the exact dwords of 3DSTATE_VERTEX_BUFFERS (inclusive end, null buffers), of
// 3DSTATE_VERTEX_ELEMENTS (component controls, the constant element, system values, the edge flag rule), 3DSTATE_INDEX_BUFFER and
// 3DPRIMITIVE, and the stream-output surface sizes, SVBI commands and the software vertex count; every refusal writes nothing.
#include "FakeIntelGen6Batch.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6StateTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Vertex.hpp"

using namespace hardware::intel_gen6;
using namespace gen6_batch_test;
using hardware::intel_mem::IntelMemCommandWriter;
using hardware::intel_mem::MemStatus;

namespace {

namespace topo = state::x3d_prim_topo_type;
constexpr uint32_t kSrc = 1, k0 = 2, k1f = 3, k1i = 4, kVid = 5, kIid = 6;
constexpr uint32_t controls(uint32_t c0, uint32_t c1, uint32_t c2, uint32_t c3) { return (c0 << 28) | (c1 << 24) | (c2 << 20) | (c3 << 16); }
constexpr uint32_t element(uint32_t buffer, uint32_t format, uint32_t offset, bool edge = false) {
  return (buffer << 26) | (1u << 25) | (format << 16) | (edge ? 1u << 15 : 0u) | offset;
}

void test_fetch_plans() {
  uint8_t n = 0;
  bool integer = true;
  CHECK(format_components(format::kR32g32b32Float, &n, &integer) && n == 3 && !integer);
  CHECK(format_components(format::kR8g8b8a8Uint, &n, &integer) && n == 4 && integer);
  CHECK(format_components(format::kR32Float, &n, &integer) && n == 1 && !integer);
  CHECK(format_components(format::kR16g16Sscaled, &n, &integer) && n == 2 && !integer);
  CHECK(format_components(format::kR32g32b32a32Sint, &n, &integer) && n == 4 && integer);
  CHECK(format_components(format::kR10g10b10a2Uint, &n, &integer) && n == 4 && integer);
  CHECK(!format_components(0x1FF, &n, &integer));
  VertexFetch f;
  CHECK(vertex_fetch(format::kR32g32b32Float, EmulatedVertexFormat::None, &f) && f.format == format::kR32g32b32Float && f.components == 3 &&
        f.fixup == VertexFixup::None);
  CHECK(!vertex_fetch(format::kBc1Unorm, EmulatedVertexFormat::None, &f));   // no vertex input
  // Every emulated format and its plan.
  struct Case {
    EmulatedVertexFormat e;
    uint16_t format;
    uint8_t components;
    bool integer;
    VertexFixup fixup;
    bool swap;
  };
  const Case cases[] = {
      {EmulatedVertexFormat::R10G10B10A2Snorm, format::kR10g10b10a2Uint, 4, false, VertexFixup::Snorm1010102, false},
      {EmulatedVertexFormat::R10G10B10A2Uscaled, format::kR10g10b10a2Uint, 4, false, VertexFixup::Uscaled1010102, false},
      {EmulatedVertexFormat::R10G10B10A2Sscaled, format::kR10g10b10a2Uint, 4, false, VertexFixup::Sscaled1010102, false},
      {EmulatedVertexFormat::R10G10B10A2Sint, format::kR10g10b10a2Uint, 4, true, VertexFixup::Sint1010102, false},
      {EmulatedVertexFormat::B10G10R10A2Unorm, format::kR10g10b10a2Uint, 4, false, VertexFixup::Unorm1010102, true},
      {EmulatedVertexFormat::B10G10R10A2Snorm, format::kR10g10b10a2Uint, 4, false, VertexFixup::Snorm1010102, true},
      {EmulatedVertexFormat::B10G10R10A2Uscaled, format::kR10g10b10a2Uint, 4, false, VertexFixup::Uscaled1010102, true},
      {EmulatedVertexFormat::B10G10R10A2Sscaled, format::kR10g10b10a2Uint, 4, false, VertexFixup::Sscaled1010102, true},
      {EmulatedVertexFormat::B10G10R10A2Uint, format::kR10g10b10a2Uint, 4, true, VertexFixup::Uint1010102, true},
      {EmulatedVertexFormat::B10G10R10A2Sint, format::kR10g10b10a2Uint, 4, true, VertexFixup::Sint1010102, true},
      {EmulatedVertexFormat::R8G8B8Uint, format::kR8g8b8a8Uint, 3, true, VertexFixup::Integer3, false},
      {EmulatedVertexFormat::R8G8B8Sint, format::kR8g8b8a8Sint, 3, true, VertexFixup::Integer3, false},
      {EmulatedVertexFormat::R16G16B16Uint, format::kR16g16b16a16Uint, 3, true, VertexFixup::Integer3, false},
      {EmulatedVertexFormat::R16G16B16Sint, format::kR16g16b16a16Sint, 3, true, VertexFixup::Integer3, false},
  };
  for (const Case& c : cases) {
    CHECK(vertex_fetch(0x1FF, c.e, &f));
    CHECK(f.format == c.format && f.components == c.components && f.integer == c.integer && f.fixup == c.fixup && f.swap_red_blue == c.swap);
    const format::FormatInfo* info = format_info(f.format);
    CHECK(info != nullptr && (info->caps & format::kVertexInput) != 0);   // the replacement itself can be fetched
  }
  CHECK(!vertex_fetch(0, static_cast<EmulatedVertexFormat>(15), &f));
}

void test_vertex_buffers() {
  VertexBuffer b[3];
  b[0] = VertexBuffer{0, false, 32, 0x100000, 0x1000, 0};
  b[1] = VertexBuffer{5, true, 16, 0x200000, 64, 2};
  b[2] = VertexBuffer{32, false, 0, 0, 0, 0};   // null
  Buffer w;
  CHECK(emit_vertex_buffers(w.writer, ArrayView<const VertexBuffer>(b)) == MemStatus::Ok);
  CHECK(same(w.written(), {0x7808000B, 32, 0x100000, 0x100FFF, 0, (5u << 26) | (1u << 20) | 16u, 0x200000, 0x20003F, 2,
                           (32u << 26) | (1u << 13), 0, 0, 0}));
  CHECK(vertex_buffers_dwords(3) == 13);
  every_short_writer(13, [&](IntelMemCommandWriter& x) { return emit_vertex_buffers(x, ArrayView<const VertexBuffer>(b)); });
  // Refusals.
  VertexBuffer bad[2] = {b[0], b[0]};   // the same index twice
  Buffer e;
  CHECK(emit_vertex_buffers(e.writer, ArrayView<const VertexBuffer>(bad)) == MemStatus::BadArgument && e.untouched());
  bad[1].index = 33;
  CHECK(emit_vertex_buffers(e.writer, ArrayView<const VertexBuffer>(bad)) == MemStatus::BadArgument);
  bad[1] = b[0];
  bad[1].index = 1;
  bad[1].pitch = 2049;
  CHECK(emit_vertex_buffers(e.writer, ArrayView<const VertexBuffer>(bad)) == MemStatus::BadArgument);
  bad[1].pitch = 2048;
  bad[1].address = (uint64_t{1} << 32) - 16;
  bad[1].size = 32;   // past 4 GiB
  CHECK(emit_vertex_buffers(e.writer, ArrayView<const VertexBuffer>(bad)) == MemStatus::BadArgument);
  bad[1].size = 16;   // ends at the last byte below 4 GiB
  CHECK(emit_vertex_buffers(e.writer, ArrayView<const VertexBuffer>(bad)) == MemStatus::Ok && e.space[7] == 0xFFFFFFFFu);
  Buffer g;
  VertexBuffer rate = b[0];
  rate.step_rate = 1;   // a step rate on per-vertex data
  CHECK(emit_vertex_buffers(g.writer, ArrayView<const VertexBuffer>(&rate, 1)) == MemStatus::BadArgument && g.untouched());
  CHECK(emit_vertex_buffers(g.writer, ArrayView<const VertexBuffer>()) == MemStatus::BadArgument);
  VertexBuffer all[34];
  for (uint32_t i = 0; i < 34; ++i) all[i].index = i;
  CHECK(emit_vertex_buffers(g.writer, ArrayView<const VertexBuffer>(all)) == MemStatus::BadArgument);
  Buffer h(200);
  CHECK(emit_vertex_buffers(h.writer, ArrayView<const VertexBuffer>(all, 33)) == MemStatus::Ok && h.writer.count() == 133);
}

void test_vertex_elements() {
  // No attributes: the constant element.
  Buffer a;
  CHECK(emit_vertex_elements(a.writer, ArrayView<const VertexElement>()) == MemStatus::Ok &&
        same(a.written(), {0x78090001, element(0, 0, 0), controls(k0, k0, k0, k1f)}));
  // A float3 position, a 10-10-10-2 snorm normal (emulated), an RGBA8 colour, an int2, vertex + instance IDs, and the edge flag.
  VertexElement e[6];
  e[0].format = format::kR32g32b32Float;
  e[1].buffer = 1;
  e[1].offset = 12;
  e[1].emulated = EmulatedVertexFormat::R10G10B10A2Snorm;
  e[2].buffer = 1;
  e[2].offset = 16;
  e[2].format = format::kR8g8b8a8Unorm;
  e[3].buffer = 2;
  e[3].offset = 2044;
  e[3].format = format::kR32g32Sint;   // R32G32_SINT
  e[4].kind = VertexElement::Kind::SystemValues;
  e[4].vertex_id = true;
  e[4].instance_id = true;
  e[5].buffer = 3;
  e[5].format = format::kR32Float;
  e[5].edge_flag = true;
  VertexFetch plans[6];
  Buffer b;
  CHECK(emit_vertex_elements(b.writer, ArrayView<const VertexElement>(e), ArrayView<VertexFetch>(plans)) == MemStatus::Ok);
  CHECK(same(b.written(), {0x7809000B,
                           element(0, format::kR32g32b32Float, 0), controls(kSrc, kSrc, kSrc, k1f),
                           element(1, format::kR10g10b10a2Uint, 12), controls(kSrc, kSrc, kSrc, kSrc),
                           element(1, format::kR8g8b8a8Unorm, 16), controls(kSrc, kSrc, kSrc, kSrc),
                           element(2, format::kR32g32Sint, 2044), controls(kSrc, kSrc, k0, k1i),
                           element(0, format::kR32g32Uint, 0), controls(kVid, kIid, k0, k0),
                           element(3, format::kR32Float, 0, true), controls(kSrc, k0, k0, k1f)}));
  CHECK(plans[1].fixup == VertexFixup::Snorm1010102 && plans[3].integer && plans[0].components == 3);
  every_short_writer(vertex_elements_dwords(6),
                     [&](IntelMemCommandWriter& w) { return emit_vertex_elements(w, ArrayView<const VertexElement>(e)); });
  // Integer3: four components fetched, w forced to integer 1.
  VertexElement i3;
  i3.emulated = EmulatedVertexFormat::R16G16B16Sint;
  Buffer c;
  CHECK(emit_vertex_elements(c.writer, ArrayView<const VertexElement>(&i3, 1)) == MemStatus::Ok &&
        c.space[2] == controls(kSrc, kSrc, kSrc, k1i));
  // Only vertex ID.
  VertexElement vid;
  vid.kind = VertexElement::Kind::SystemValues;
  vid.vertex_id = true;
  Buffer d;
  CHECK(emit_vertex_elements(d.writer, ArrayView<const VertexElement>(&vid, 1)) == MemStatus::Ok &&
        d.space[2] == controls(kVid, k0, k0, k0));
  // w forced to 1 on a four-component format (B8G8R8X8 fetched as B8G8R8A8), and on an integer one.
  VertexElement x8;
  x8.buffer = 4;
  x8.offset = 8;
  x8.format = format::kB8g8r8a8Unorm;
  x8.w_one = true;
  Buffer x;
  CHECK(emit_vertex_elements(x.writer, ArrayView<const VertexElement>(&x8, 1)) == MemStatus::Ok &&
        same(x.written(), {0x78090001, element(4, format::kB8g8r8a8Unorm, 8), controls(kSrc, kSrc, kSrc, k1f)}));
  x8.format = format::kR16g16b16a16Uint;
  Buffer xi;
  CHECK(emit_vertex_elements(xi.writer, ArrayView<const VertexElement>(&x8, 1)) == MemStatus::Ok && xi.space[2] == controls(kSrc, kSrc, kSrc, k1i));
  x8.format = format::kR32g32Float;   // (a format without w is not changed)
  Buffer x2;
  CHECK(emit_vertex_elements(x2.writer, ArrayView<const VertexElement>(&x8, 1)) == MemStatus::Ok && x2.space[2] == controls(kSrc, kSrc, k0, k1f));
  // The instance ID from a buffer: component y of an R32G32_UINT element of buffer 32, x still the vertex ID.
  VertexElement idb;
  idb.kind = VertexElement::Kind::SystemValues;
  idb.vertex_id = true;
  idb.instance_id = true;
  idb.instance_id_from_buffer = true;
  idb.buffer = 32;
  Buffer ib;
  CHECK(emit_vertex_elements(ib.writer, ArrayView<const VertexElement>(&idb, 1)) == MemStatus::Ok &&
        same(ib.written(), {0x78090001, element(32, format::kR32g32Uint, 0), controls(kVid, kSrc, k0, k0)}));
  idb.vertex_id = false;
  Buffer ib2;
  CHECK(emit_vertex_elements(ib2.writer, ArrayView<const VertexElement>(&idb, 1)) == MemStatus::Ok && ib2.space[2] == controls(k0, kSrc, k0, k0));
  idb.buffer = 33;   // (out of range)
  Buffer ib3;
  CHECK(emit_vertex_elements(ib3.writer, ArrayView<const VertexElement>(&idb, 1)) == MemStatus::BadArgument && ib3.untouched());
  idb.buffer = 32;
  idb.offset = 2048;
  CHECK(emit_vertex_elements(ib3.writer, ArrayView<const VertexElement>(&idb, 1)) == MemStatus::BadArgument && ib3.untouched());
  // Refusals.
  VertexFetch untouched[6];
  untouched[0].format = 0x1234;
  VertexElement bad[2] = {e[5], e[0]};   // the edge flag not last
  Buffer f;
  CHECK(emit_vertex_elements(f.writer, ArrayView<const VertexElement>(bad), ArrayView<VertexFetch>(untouched, 2)) == MemStatus::BadArgument &&
        f.untouched() && untouched[0].format == 0x1234);
  VertexElement none_sv;
  none_sv.kind = VertexElement::Kind::SystemValues;
  CHECK(emit_vertex_elements(f.writer, ArrayView<const VertexElement>(&none_sv, 1)) == MemStatus::BadArgument);
  VertexElement far = e[0];
  far.offset = 2048;
  CHECK(emit_vertex_elements(f.writer, ArrayView<const VertexElement>(&far, 1)) == MemStatus::BadArgument);
  far = e[0];
  far.buffer = 33;
  CHECK(emit_vertex_elements(f.writer, ArrayView<const VertexElement>(&far, 1)) == MemStatus::BadArgument);
  far = e[0];
  far.format = format::kBc1Unorm;
  CHECK(emit_vertex_elements(f.writer, ArrayView<const VertexElement>(&far, 1)) == MemStatus::BadArgument);
  CHECK(emit_vertex_elements(f.writer, ArrayView<const VertexElement>(e), ArrayView<VertexFetch>(plans, 5)) == MemStatus::BadArgument);
  VertexElement many[35];
  for (VertexElement& m : many) m = e[0];
  CHECK(emit_vertex_elements(f.writer, ArrayView<const VertexElement>(many)) == MemStatus::BadArgument && f.untouched());
  Buffer g(100);
  CHECK(emit_vertex_elements(g.writer, ArrayView<const VertexElement>(many, 34)) == MemStatus::Ok && g.writer.count() == 69);
}

void test_index_and_draw() {
  Buffer a;
  CHECK(emit_index_buffer(a.writer, IndexBuffer{IndexFormat::Dword, true, 0x300000, 0x400}) == MemStatus::Ok &&
        same(a.written(), {0x780A0601, 0x300000, 0x3003FF}));
  Buffer b;
  CHECK(emit_index_buffer(b.writer, IndexBuffer{IndexFormat::Word, false, 0x300001, 2}) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(b.writer, IndexBuffer{IndexFormat::Word, false, 0x300000, 3}) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(b.writer, IndexBuffer{IndexFormat::Byte, false, 0x300000, 0}) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(b.writer, IndexBuffer{static_cast<IndexFormat>(3), false, 0x300000, 8}) == MemStatus::BadArgument);
  CHECK(emit_index_buffer(b.writer, IndexBuffer{IndexFormat::Byte, false, 0xFFFFFFFF, 2}) == MemStatus::BadArgument && b.untouched());
  CHECK(emit_index_buffer(b.writer, IndexBuffer{IndexFormat::Byte, false, 0xFFFFFFFF, 1}) == MemStatus::Ok && b.space[2] == 0xFFFFFFFFu);

  Primitive p;
  p.vertex_count = 36;
  p.start = 6;
  Buffer c;
  CHECK(emit_primitive(c.writer, p, false) == MemStatus::Ok && same(c.written(), {0x7B001004, 36, 6, 1, 0, 0}));
  p.indexed = true;
  p.topology = topo::kTristrip;
  p.instance_count = 10;
  p.start_instance = 3;
  p.base_vertex = -100;
  Buffer d;
  CHECK(emit_primitive(d.writer, p, false) == MemStatus::Ok &&
        same(d.written(), {0x7B000004u | (1u << 15) | (5u << 10), 36, 6, 10, 3, static_cast<uint32_t>(-100)}));
  Primitive so;
  so.topology = topo::kPointlist;
  so.internal_vertex_count = true;
  Buffer e;
  CHECK(emit_primitive(e.writer, so, false) == MemStatus::Ok && e.space[0] == (0x7B000004u | (1u << 10) | (1u << 9)) && e.space[1] == 0);
  every_short_writer(kPrimitiveDwords, [&](IntelMemCommandWriter& w) { return emit_primitive(w, p, false); });
  // Topologies: every defined one passes (adjacency only with a GS), the gaps and out-of-range values do not.
  for (uint32_t t = 0; t < 32; ++t) {
    Primitive q;
    q.topology = t;
    Buffer x;
    const bool known = (t >= 1 && t <= 20) || t == 22;
    const bool adj = t >= 9 && t <= 12;
    CHECK((emit_primitive(x.writer, q, true) == MemStatus::Ok) == known);
    CHECK((emit_primitive(x.writer, q, false) == MemStatus::Ok) == (known && !adj));
  }
  Primitive bad = p;
  bad.instance_count = 0;
  Buffer f;
  CHECK(emit_primitive(f.writer, bad, false) == MemStatus::BadArgument);
  bad = so;
  bad.vertex_count = 3;
  CHECK(emit_primitive(f.writer, bad, false) == MemStatus::BadArgument && f.untouched());
}

void test_stream_output() {
  // Buffer of 100 dwords, stride 8 dwords; varying at offset 4 with 4 components: n = 100 - 4 - 4 + 8 = 100 dwords, 400 bytes, 12 entries.
  const SoBuffer buffer{0x500000, 400, 32};
  SoSurface s;
  CHECK(so_surface(buffer, SoVarying{0, 4, 4}, &s) && s.address == 0x500010 && s.entries == 12 && s.pitch == 32 &&
        s.format == format::kR32g32b32a32Float);
  // Offset 0, one component: n = 99 + 8 = 107 dwords, 428 bytes, 13 entries (the 13th vertex would not fit and is rejected by its
  // last element falling past the surface).
  CHECK(so_surface(buffer, SoVarying{0, 0, 1}, &s) && s.entries == 13 && s.format == format::kR32Float);
  CHECK(so_surface(buffer, SoVarying{0, 1, 2}, &s) && s.format == format::kR32g32Float && s.address == 0x500004);
  CHECK(so_surface(buffer, SoVarying{0, 5, 3}, &s) && s.format == format::kR32g32b32Float);
  // A buffer smaller than one vertex: n is just the stride.
  CHECK(so_surface(SoBuffer{0x500000, 8, 32}, SoVarying{0, 4, 4}, &s) && s.entries == 1);
  CHECK(!so_surface(buffer, SoVarying{0, 5, 4}, &s));            // past the stride
  CHECK(!so_surface(buffer, SoVarying{0, 0, 0}, &s));
  CHECK(!so_surface(SoBuffer{0x500002, 400, 32}, SoVarying{0, 0, 1}, &s));
  CHECK(!so_surface(SoBuffer{0x500000, 402, 32}, SoVarying{0, 0, 1}, &s));
  CHECK(!so_surface(SoBuffer{0x500000, 400, 30}, SoVarying{0, 0, 1}, &s));
  CHECK(!so_surface(SoBuffer{0x500000, 400, 2052}, SoVarying{0, 0, 1}, &s));

  std::vector<uint32_t> space(64, 0xCCCCCCCCu);
  StateBuffer state(ArrayView<uint32_t>(space.data(), space.size()));
  const SoBuffer buffers[2] = {buffer, SoBuffer{0x600000, 256, 16}};
  const SoVarying varyings[2] = {{0, 4, 4}, {1, 0, 4}};
  uint32_t surfaces[2] = {};
  CHECK(write_so_surfaces(state, ArrayView<const SoBuffer>(buffers), ArrayView<const SoVarying>(varyings), ArrayView<uint32_t>(surfaces)) ==
        MemStatus::Ok);
  CHECK(surfaces[0] == 0 && surfaces[1] == 32 && space[0] == ((4u << 29) | (format::kR32g32b32a32Float << 18)) && space[1] == 0x500010);
  CHECK(((space[2] >> 6) & 0x7Fu) == 11u && ((space[3] >> 3) & 0x1FFFFu) == 31u);   // 12 entries, pitch 32
  CHECK(((space[8 + 2] >> 6) & 0x7Fu) == 15u);   // 64 - 4 + 4 = 64 dwords / 4 = 16 entries
  // A varying naming a buffer that is not bound; a full state buffer keeps nothing.
  const SoVarying stray[1] = {{2, 0, 4}};
  CHECK(write_so_surfaces(state, ArrayView<const SoBuffer>(buffers), ArrayView<const SoVarying>(stray), ArrayView<uint32_t>(surfaces, 1)) ==
        MemStatus::BadArgument);
  SoVarying lots[3] = {{0, 0, 4}, {0, 0, 4}, {0, 0, 4}};
  uint32_t lots_out[3];
  // 56 bytes used; each call takes three 32-aligned surfaces (152, then 248 of 256); the third does not fit and keeps nothing.
  CHECK(write_so_surfaces(state, ArrayView<const SoBuffer>(buffers), ArrayView<const SoVarying>(lots), ArrayView<uint32_t>(lots_out)) ==
        MemStatus::Ok);
  CHECK(write_so_surfaces(state, ArrayView<const SoBuffer>(buffers), ArrayView<const SoVarying>(lots), ArrayView<uint32_t>(lots_out)) ==
            MemStatus::Ok &&
        lots_out[2] == 224);
  const uint32_t used = state.used_bytes();
  lots_out[0] = 0x5A5A;
  CHECK(write_so_surfaces(state, ArrayView<const SoBuffer>(buffers), ArrayView<const SoVarying>(lots), ArrayView<uint32_t>(lots_out)) ==
            MemStatus::NoSpace &&
        state.used_bytes() == used && lots_out[0] == 0x5A5A && lots_out[2] == 224);
  CHECK(write_so_surfaces(state, ArrayView<const SoBuffer>(buffers), ArrayView<const SoVarying>(varyings), ArrayView<uint32_t>(lots_out)) ==
        MemStatus::BadArgument);

  uint32_t max = 0;
  CHECK(so_max_index(ArrayView<const SoBuffer>(buffers), &max) && max == 12);   // 400 / 32 = 12, 256 / 16 = 16
  CHECK(!so_max_index(ArrayView<const SoBuffer>(), &max));
  Buffer w;
  CHECK(emit_svb_indices(w.writer, 7, 12) == MemStatus::Ok &&
        same(w.written(), {0x790B0002, 0, 7, 12, 0x790B0002, 1u << 29, 0, 0xFFFFFFFF, 0x790B0002, 2u << 29, 0, 0xFFFFFFFF, 0x790B0002,
                           3u << 29, 0, 0xFFFFFFFF}));
  every_short_writer(kSvbIndexDwords, [](IntelMemCommandWriter& x) { return emit_svb_indices(x, 7, 12); });

  SoState so;
  so.bind(12);
  so.record(2, 3);
  CHECK(so.vertices() == 6);
  so.record(2, 3);
  CHECK(so.vertices() == 12);
  so.record(1, 3);                       // nothing more fits
  CHECK(so.vertices() == 12);
  so.bind(100);
  so.record(~uint64_t{0}, 3);            // a huge count cannot wrap
  CHECK(so.vertices() == 100);
  so.bind(10);
  so.record(5, 0);
  CHECK(so.vertices() == 0);
  so.record(3, 2);
  Buffer x;
  CHECK(so.emit(x.writer) == MemStatus::Ok && x.space[2] == 6 && x.space[3] == 10);
}

}  // namespace

int main() {
  test_fetch_plans();
  test_vertex_buffers();
  test_vertex_elements();
  test_index_and_draw();
  test_stream_output();
  if (g_failed) {
    printf("IntelGen6VertexTest: %d FAILED\n", g_failed);
    return 1;
  }
  printf("IntelGen6VertexTest: all passed\n");
  return 0;
}
