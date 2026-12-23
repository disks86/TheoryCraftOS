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

// Vertex input, draws and the RS block of R300-R500 (AMD/R300/AmdR300Vertex) against docs/Hardware/AMD/R300.md 11.2-11.4 and 11.9:
// stream element words, 3D_LOAD_VBPNTR with its relocations, every draw form with its set-up registers (long array draws and the
// index bias on R500, the odd 16-bit start), RS interpolators and instructions in both encodings with the dummy colour, and every
// rejection. Whole frames built from the state, texture and vertex encoders in the kernel stream form go through the command-stream
// checker (AmdR300CsChecker) of the family, which must accept them and reject them once a buffer is too small.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAmdR300Stream.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300CsChecker.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300HyperZ.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Texture.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Vertex.hpp"

using namespace hardware;
using namespace hardware::amd_r300;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdR300Chip chip(uint16_t id) {
  AmdR300Chip c;
  if (!AmdR300Chip::identify(id, BusFacts{}, &c)) CHECK(false);
  return c;
}
constexpr uint16_t kR300 = 0x4144, kRv350 = 0x4150, kR420 = 0x4A48, kRs480 = 0x5954, kRs690 = 0x791E, kRv515 = 0x7140;
constexpr uint16_t kR520 = 0x7100, kRv530 = 0x71C0;

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }

struct Out {
  DmaArena arena;
  List<uint32_t> list{arena};
  AmdR300CommandWriter writer{list};
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> w;
    for (uint64_t i = 0; i < list.count(); ++i) w.push_back(list[i]);
    return w;
  }
};

void check_words(const Out& out, std::initializer_list<uint32_t> want, int line) {
  const std::vector<uint32_t> got = out.words();
  bool same = got.size() == want.size();
  size_t i = 0;
  for (uint32_t w : want) {
    if (i < got.size() && got[i] != w) same = false;
    ++i;
  }
  if (!same) {
    printf("FAILED line %d: stream differs (%zu words, want %zu)\n", line, got.size(), want.size());
    for (size_t k = 0; k < got.size(); ++k) printf("  %zu: %08x\n", k, got[k]);
    ++g_failed;
  }
}
#define CHECK_WORDS(out, ...) check_words(out, __VA_ARGS__, __LINE__)

// ---------------------------------------------------------------------------------------------------------------------------- 11.2
void test_elements() {
  const uint32_t dwords[] = {1, 2, 3, 4, 1, 1, 1, 2, 1, 1, 8, 1, 2};
  for (uint32_t t = 0; t < 13; ++t) CHECK(vertex_type_dwords(static_cast<VertexType>(t)) == dwords[t]);
  CHECK(vertex_type_dwords(static_cast<VertexType>(13)) == 0);
  VertexElement e;
  e.type = VertexType::Float2;
  default_selects(&e);
  CHECK(e.select[0] == VertexSelect::X && e.select[1] == VertexSelect::Y && e.select[2] == VertexSelect::Zero &&
        e.select[3] == VertexSelect::One);
  e.type = VertexType::D3dColor;
  default_selects(&e);
  CHECK(e.select[2] == VertexSelect::Z && e.select[3] == VertexSelect::W);

  VertexElement elements[3];
  elements[0].type = VertexType::Float3, elements[0].destination = 0;
  default_selects(&elements[0]);
  elements[1].type = VertexType::D3dColor, elements[1].destination = 1, elements[1].normalize = true;
  elements[2].type = VertexType::Short2, elements[2].destination = 2, elements[2].is_signed = true, elements[2].skip_dwords = 1;
  elements[2].write_mask = 0x3;
  VertexStreamRegisters r;
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(elements, 3), &r) == VertexStatus::Ok);
  CHECK(r.cntl[0] == (2u | 0u << 8 | (5u | 1u << 8 | 1u << 15) << 16));
  CHECK(r.cntl[1] == (6u | 1u << 4 | 2u << 8 | 1u << 13 | 1u << 14));
  const uint32_t ext_pos = 0u | 1u << 3 | 2u << 6 | 5u << 9 | 0xFu << 12, ext_col = 0u | 1u << 3 | 2u << 6 | 3u << 9 | 0xFu << 12;
  const uint32_t ext_short = 0u | 1u << 3 | 2u << 6 | 3u << 9 | 0x3u << 12;
  CHECK(r.ext[0] == (ext_pos | ext_col << 16) && r.ext[1] == ext_short);
  CHECK(r.register_count == 2 && r.vertex_dwords == 3 + 1 + 1 + 1);
  {
    Out o;
    append_vertex_elements(o.writer, r);
    CHECK_WORDS(o, {packet::type0(0x2150, 2), r.cntl[0], r.cntl[1], packet::type0(0x21E0, 2), r.ext[0], r.ext[1]});
    append_vertex_elements(o.writer, VertexStreamRegisters{});
    CHECK(!o.writer.ok());
  }
  // A single element is the last one.
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(elements, 1), &r) == VertexStatus::Ok);
  CHECK(r.cntl[0] == (2u | 1u << 13) && r.register_count == 1 && r.vertex_dwords == 3);
  // Half floats from RV350 on.
  VertexElement half;
  half.type = VertexType::Half4;
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(&half, 1), &r) == VertexStatus::BadElements);
  CHECK(encode_vertex_elements(chip(kRv350), ArrayView<const VertexElement>(&half, 1), &r) == VertexStatus::Ok && r.vertex_dwords == 2);
  // Sixteen elements fill eight registers.
  VertexElement many[17];
  for (uint32_t i = 0; i < 17; ++i) many[i].type = VertexType::Float1, many[i].destination = i;
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(many, 16), &r) == VertexStatus::Ok && r.register_count == 8 &&
        (r.cntl[7] >> 16) == (15u << 8 | 1u << 13));
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(many, 17), &r) == VertexStatus::BadElements);
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(), &r) == VertexStatus::BadElements);
  VertexElement bad;
  bad.destination = 32;
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(&bad, 1), &r) == VertexStatus::BadElements);
  bad = VertexElement{}, bad.skip_dwords = 16;
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(&bad, 1), &r) == VertexStatus::BadElements);
  bad = VertexElement{}, bad.select[1] = static_cast<VertexSelect>(6);
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(&bad, 1), &r) == VertexStatus::BadElements);
  bad = VertexElement{}, bad.write_mask = 0x10;
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(&bad, 1), &r) == VertexStatus::BadElements);
  bad = VertexElement{}, bad.type = static_cast<VertexType>(13);
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(&bad, 1), &r) == VertexStatus::BadElements);
  // VAP_VTX_SIZE is 7 bits: 16 eight-float elements (128 dwords) do not fit.
  for (VertexElement& m : many) m.type = VertexType::Float8;
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(many, 16), &r) == VertexStatus::BadElements);
  CHECK(encode_vertex_elements(chip(kR300), ArrayView<const VertexElement>(many, 15), &r) == VertexStatus::Ok && r.vertex_dwords == 120);
  // TCL bypass and byte swapping.
  CHECK(vap_cntl_status(true, 2) == (2u | 1u << 8) && vap_cntl_status(false, 7) == 3);
  CHECK(bypass_slot::kTexcoord0 == 6 && bypass_slot::kPointSize == 15 && bypass_slot::kBackColor1 == 5);
  for (uint32_t i = 0; i <= static_cast<uint32_t>(VertexStatus::NoMemory); ++i) CHECK(vertex_status_name(static_cast<VertexStatus>(i))[0] != '?');
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.3
void test_arrays() {
  VertexArray arrays[3];
  arrays[0] = VertexArray{BufferRef{0x1000, -1}, 3, 4};
  arrays[1] = VertexArray{BufferRef{0x2000, -1}, 1, 1};
  arrays[2] = VertexArray{BufferRef{0x3000, -1}, 2, 0};
  {
    Out o;
    CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(arrays, 3), false) == VertexStatus::Ok);
    CHECK(vbpntr_parameter_count(3) == 6);
    CHECK_WORDS(o, {packet::type3(0x2F, 6), 3u | 1u << 5, 3u | 4u << 8 | 1u << 16 | 1u << 24, 0x1000, 0x2000, 2u, 0x3000});
  }
  {
    Out o;   // kernel form: one relocation per array after the packet, in order; indexed: no prefetch
    arrays[0].buffer.reloc = 2, arrays[1].buffer.reloc = 0, arrays[2].buffer.reloc = 5;
    CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(arrays, 2), true) == VertexStatus::Ok);
    CHECK_WORDS(o, {packet::type3(0x2F, 4), 2u, 3u | 4u << 8 | 1u << 16 | 1u << 24, 0x1000, 0x2000, 0xC0001000, 8, 0xC0001000, 0});
  }
  CHECK(vbpntr_parameter_count(1) == 3 && vbpntr_parameter_count(16) == 25);
  {
    VertexArray sixteen[17];
    for (VertexArray& a : sixteen) a = VertexArray{BufferRef{0x100, -1}, 4, 4};
    Out o;
    CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(sixteen, 16), false) == VertexStatus::Ok && o.words().size() == 26);
    CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(sixteen, 17), false) == VertexStatus::BadArrays);
    CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(), false) == VertexStatus::BadArrays);
  }
  Out o;
  VertexArray bad{BufferRef{0x1000, -1}, 0, 4};
  CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(&bad, 1), false) == VertexStatus::BadArrays);
  bad.size_dwords = 256;
  CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(&bad, 1), false) == VertexStatus::BadArrays);
  bad.size_dwords = 4, bad.stride_dwords = 256;
  CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(&bad, 1), false) == VertexStatus::BadArrays);
  bad.stride_dwords = 4, bad.buffer.address = 0x1002;
  CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(&bad, 1), false) == VertexStatus::BadArrays);
  bad.buffer.address = 0x100000000ull;
  CHECK(append_vertex_arrays(o.writer, ArrayView<const VertexArray>(&bad, 1), false) == VertexStatus::BadArrays);
  CHECK(o.words().empty());
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.4
DrawSetup setup(Primitive p = Primitive::Triangles, uint32_t max_index = 99) {
  DrawSetup s;
  s.primitive = p, s.color_control = 0xAAAA, s.max_index = max_index;
  return s;
}

void test_draws() {
  const AmdR300Chip r300 = chip(kR300), r520 = chip(kR520);
  CHECK(vf_cntl(Primitive::TriangleStrip, 2, true, 0x12345, true) == (6u | 2u << 4 | 1u << 11 | 1u << 14 | 0x2345u << 16));
  {
    Out o;
    CHECK(append_draw_arrays(o.writer, r300, setup(), 100) == VertexStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x4278, 1), 0xAAAA, packet::type0(0x2134, 2), 99, 0, packet::type3(0x34, 1), vf_cntl(Primitive::Triangles, 2, false, 100)});
  }
  {
    Out o;   // R500: the index bias register; more than 65535 vertices through VAP_ALT_NUM_VERTICES
    DrawSetup s = setup();
    s.index_bias = -1;
    CHECK(append_draw_arrays(o.writer, r520, s, 70000) == VertexStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x4278, 1), 0xAAAA, packet::type0(0x2134, 2), 99, 0, packet::type0(0x208C, 1), 0x1FFFFFF,
                    packet::type0(0x2088, 1), 70000, packet::type3(0x34, 1), vf_cntl(Primitive::Triangles, 2, false, 0, true)});
  }
  {
    Out o;
    CHECK(append_draw_arrays(o.writer, r300, setup(), 70000) == VertexStatus::BadDraw);
    CHECK(append_draw_arrays(o.writer, r520, setup(), 0x1000000) == VertexStatus::BadDraw);
    CHECK(append_draw_arrays(o.writer, r300, setup(), 0) == VertexStatus::BadDraw);
    DrawSetup s = setup();
    s.index_bias = 5;
    CHECK(append_draw_arrays(o.writer, r300, s, 3) == VertexStatus::BadDraw);   // older chips fold the bias into the offsets
    s.index_bias = 1 << 24;
    CHECK(append_draw_arrays(o.writer, r520, s, 3) == VertexStatus::BadDraw);
    CHECK(append_draw_arrays(o.writer, r300, setup(Primitive::None), 3) == VertexStatus::BadDraw);
    CHECK(append_draw_arrays(o.writer, r300, setup(Primitive::Triangles, 0x1000000), 3) == VertexStatus::BadDraw);
    CHECK(o.words().empty());
  }
  // Index buffer, 32-bit.
  {
    Out o;
    IndexBuffer ib{BufferRef{0, 4}, 0x40, true};
    CHECK(append_draw_indexed(o.writer, r300, setup(), ib, 6) == VertexStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x4278, 1), 0xAAAA, packet::type0(0x2134, 2), 99, 0, packet::type3(0x36, 1),
                    vf_cntl(Primitive::Triangles, 1, true, 6), packet::type3(0x33, 3), 1u << 31 | (0x2040 >> 2), 0x40, 6, 0xC0001000, 16});
  }
  // 16-bit at an even position: (count + 1) / 2 dwords.
  {
    Out o;
    IndexBuffer ib{BufferRef{0x100000, -1}, 0x8, false};
    CHECK(append_draw_indexed(o.writer, r300, setup(Primitive::LineStrip), ib, 5) == VertexStatus::Ok);
    const std::vector<uint32_t> w = o.words();
    CHECK(w.size() == 11 && w[6] == vf_cntl(Primitive::LineStrip, 1, false, 5) && w[9] == 0x100008 && w[10] == 3);
  }
  // 16-bit at an odd position, triangle list: the first triangle inline, the rest 3 indices later.
  {
    Out o;
    IndexBuffer ib{BufferRef{0x100000, -1}, 0x6, false};
    const uint16_t first[] = {7, 8, 9};
    CHECK(append_draw_indexed(o.writer, r300, setup(), ib, 9, ArrayView<const uint16_t>(first, 3)) == VertexStatus::Ok);
    CHECK_WORDS(o, {packet::type0(0x4278, 1), 0xAAAA, packet::type0(0x2134, 2), 99, 0, packet::type3(0x36, 3),
                    vf_cntl(Primitive::Triangles, 1, false, 3), 8u << 16 | 7u, 9u, packet::type3(0x36, 1), vf_cntl(Primitive::Triangles, 1, false, 6),
                    packet::type3(0x33, 3), 1u << 31 | (0x2040 >> 2), 0x10000C, 3});
    Out three;
    CHECK(append_draw_indexed(three.writer, r300, setup(), ib, 3, ArrayView<const uint16_t>(first, 3)) == VertexStatus::Ok);
    CHECK(three.words().size() == 5 + 4);   // only the inline triangle
    Out bad;
    CHECK(append_draw_indexed(bad.writer, r300, setup(Primitive::TriangleStrip), ib, 9, ArrayView<const uint16_t>(first, 3)) ==
          VertexStatus::OddStart);
    CHECK(append_draw_indexed(bad.writer, r300, setup(), ib, 8, ArrayView<const uint16_t>(first, 3)) == VertexStatus::BadDraw);
    CHECK(append_draw_indexed(bad.writer, r300, setup(), ib, 9) == VertexStatus::BadDraw);
    CHECK(bad.words().empty());
  }
  {
    Out o;
    CHECK(append_draw_indexed(o.writer, r300, setup(), IndexBuffer{BufferRef{0x1000, -1}, 1, false}, 3) == VertexStatus::BadDraw);
    CHECK(append_draw_indexed(o.writer, r300, setup(), IndexBuffer{BufferRef{0x1000, -1}, 2, true}, 3) == VertexStatus::BadDraw);
    CHECK(append_draw_indexed(o.writer, r300, setup(), IndexBuffer{BufferRef{0x1002, -1}, 0, true}, 3) == VertexStatus::BadDraw);
    CHECK(append_draw_indexed(o.writer, r300, setup(), IndexBuffer{BufferRef{0xFFFFFFF0ull, -1}, 0, true}, 8) == VertexStatus::BadDraw);
    CHECK(append_draw_indexed(o.writer, r300, setup(), IndexBuffer{BufferRef{0, -1}, 0, true}, 0) == VertexStatus::BadDraw);
    CHECK(append_draw_indexed(o.writer, r300, setup(), IndexBuffer{BufferRef{0, -1}, 0, true}, 0x10000) == VertexStatus::BadDraw);
    CHECK(o.words().empty());
  }
  // Inline indices.
  {
    Out o;
    const uint32_t i32[] = {1, 2, 0x10003};
    CHECK(append_draw_inline_indices32(o.writer, r300, setup(Primitive::Triangles, 0x10003), ArrayView<const uint32_t>(i32, 3)) == VertexStatus::Ok);
    const std::vector<uint32_t> w = o.words();
    CHECK(w.size() == 5 + 5 && w[5] == packet::type3(0x36, 4) && w[6] == vf_cntl(Primitive::Triangles, 1, true, 3) && w[9] == 0x10003);
  }
  {
    Out o;
    const uint16_t i16[] = {1, 2, 3, 4, 5};
    CHECK(append_draw_inline_indices16(o.writer, r300, setup(Primitive::LineStrip), ArrayView<const uint16_t>(i16, 5)) == VertexStatus::Ok);
    const std::vector<uint32_t> w = o.words();
    CHECK(w.size() == 5 + 5 && w[5] == packet::type3(0x36, 4) && w[7] == (2u << 16 | 1u) && w[8] == (4u << 16 | 3u) && w[9] == 5u);
    std::vector<uint16_t> big(2 * 0x3FFF + 1, 0);
    CHECK(append_draw_inline_indices16(o.writer, r300, setup(), ArrayView<const uint16_t>(big.data(), big.size())) == VertexStatus::BadDraw);
    CHECK(append_draw_inline_indices16(o.writer, r300, setup(), ArrayView<const uint16_t>(big.data(), big.size() - 1)) == VertexStatus::Ok);
    std::vector<uint32_t> big32(0x4000, 0);
    CHECK(append_draw_inline_indices32(o.writer, r300, setup(), ArrayView<const uint32_t>(big32.data(), big32.size())) == VertexStatus::BadDraw);
    CHECK(append_draw_inline_indices32(o.writer, r300, setup(), ArrayView<const uint32_t>()) == VertexStatus::BadDraw);
  }
  // Immediate vertices.
  {
    Out o;
    const uint32_t v[] = {fb(0.f), fb(0.f), fb(1.f), fb(0.f), fb(0.f), fb(1.f)};
    CHECK(append_draw_immediate(o.writer, r300, setup(Primitive::Triangles, 2), 2, ArrayView<const uint32_t>(v, 6)) == VertexStatus::Ok);
    const std::vector<uint32_t> w = o.words();
    CHECK(w.size() == 5 + 2 + 8 && w[5] == packet::type0(0x20B4, 1) && w[6] == 2 && w[7] == packet::type3(0x35, 7) &&
          w[8] == vf_cntl(Primitive::Triangles, 3, false, 3) && w[14] == fb(1.f));
    CHECK(append_draw_immediate(o.writer, r300, setup(), 4, ArrayView<const uint32_t>(v, 6)) == VertexStatus::BadDraw);
    CHECK(append_draw_immediate(o.writer, r300, setup(), 0, ArrayView<const uint32_t>(v, 6)) == VertexStatus::BadDraw);
    CHECK(append_draw_immediate(o.writer, r300, setup(), 128, ArrayView<const uint32_t>(v, 6)) == VertexStatus::BadDraw);
  }
  // Allocation failure in the middle of a draw.
  for (uint32_t n = 0; n < 6; ++n) {
    DmaArena arena;
    List<uint32_t> words(arena);
    AmdR300CommandWriter writer(words);
    arena.fail_after(n);
    const VertexStatus s = append_draw_indexed(writer, r520, setup(), IndexBuffer{BufferRef{0, 1}, 0, true}, 3);
    arena.clear_failures();
    CHECK((s == VertexStatus::Ok) == writer.ok());
    if (n == 0) CHECK(s == VertexStatus::NoMemory);
  }
}

// ---------------------------------------------------------------------------------------------------------------------------- 11.9
RsRouting color_and_two_sets() {
  RsRouting r;
  r.color_count = 1;
  r.colors[0] = RsColor{0, RsColorFormat::Rgba, 0, false};
  r.texcoord_count = 2;
  r.texcoords[0].temporary = 1;
  r.texcoords[1] = rs_fog_texcoord(2);
  return r;
}

void test_rs() {
  RsRegisters r;
  CHECK(encode_rs(chip(kR300), color_and_two_sets(), &r) == VertexStatus::Ok);
  CHECK(r.ip[0] == (0u | 0u << 13 | 1u << 16 | 2u << 19 | 3u << 22 | 0u << 6 | 0u << 9));
  CHECK(r.inst[0] == (0u | 1u << 3 | 1u << 6 | 0u << 11 | 1u << 14 | 0u << 17));
  CHECK(r.ip[1] == (4u | 0u << 13 | 4u << 16 | 4u << 19 | 5u << 22) && r.inst[1] == (1u | 1u << 3 | 2u << 6));
  CHECK(r.count == (8u | 1u << 7 | 1u << 18) && r.inst_count == 1 && r.interpolators == 2);
  CHECK(r.vsm_vtx_assm == (1u | 4u | 1u << 10 | 1u << 11) && r.output_fmt0 == (1u | 2u) && r.output_fmt1 == (4u | 4u << 3));
  {
    Out o;
    append_rs(o.writer, r);
    CHECK_WORDS(o, {packet::type0(0x2184, 1), r.vsm_vtx_assm, packet::type0(0x2090, 2), r.output_fmt0, r.output_fmt1, packet::type0(0x4300, 2),
                    r.count, r.inst_count, packet::type0(0x4310, 2), r.ip[0], r.ip[1], packet::type0(0x4330, 2), r.inst[0], r.inst[1]});
  }
  // R500: per-component pointers (62 = 0.0, 63 = 1.0), wider instruction fields.
  CHECK(encode_rs(chip(kR520), color_and_two_sets(), &r) == VertexStatus::Ok);
  CHECK(r.ip[0] == (0u | 1u << 6 | 2u << 12 | 3u << 18 | 0u << 24 | 0u << 27));
  CHECK(r.inst[0] == (0u | 1u << 4 | 1u << 5 | 0u << 12 | 1u << 16 | 0u << 18));
  CHECK(r.ip[1] == (4u | 62u << 6 | 62u << 12 | 63u << 18) && r.inst[1] == (1u | 1u << 4 | 2u << 5));
  {
    Out o;
    append_rs(o.writer, r);
    const R300Stream s = R300Stream::parse(o.words());
    CHECK(s.last(0x4074) == r.ip[0] && s.last(0x4078) == r.ip[1] && s.last(0x4320) == r.inst[0] && s.last(0x4324) == r.inst[1]);
  }
  // Two colours (front and back face) on R500, the second written as the back-face colour into temporary 100.
  RsRouting two;
  two.color_count = 2;
  two.colors[0] = RsColor{0, RsColorFormat::Rgb1, 3, false};
  two.colors[1] = RsColor{2, RsColorFormat::Rgba, 100, true};
  CHECK(encode_rs(chip(kRv515), two, &r) == VertexStatus::Ok);
  CHECK(r.ip[0] == (0u << 24 | 2u << 27) && r.inst[0] == (0u << 12 | 1u << 16 | 3u << 18));
  CHECK(r.ip[1] == (2u << 24) && r.inst[1] == (1u << 12 | 3u << 16 | 100u << 18));
  CHECK(r.count == (2u << 7 | 1u << 18) && r.output_fmt0 == (1u | 2u | 8u) && r.vsm_vtx_assm == (1u | 4u));
  CHECK(encode_rs(chip(kR300), two, &r) == VertexStatus::BadRouting);   // no back-face mode, temporary above 31
  // No colour: the dummy 0001 colour, not written.
  CHECK(encode_rs(chip(kR300), RsRouting{}, &r) == VertexStatus::Ok);
  CHECK(r.ip[0] == 6u << 9 && r.inst[0] == 0 && r.count == (1u << 7 | 1u << 18) && r.inst_count == 0 && r.vsm_vtx_assm == 1 &&
        r.output_fmt0 == 1 && r.output_fmt1 == 0);
  CHECK(encode_rs(chip(kR520), RsRouting{}, &r) == VertexStatus::Ok && r.ip[0] == 6u << 27);
  // Point sprites, unrouted sets, the point-size output, eight sets.
  RsRouting sprite;
  sprite.texcoord_count = 8;
  for (uint32_t i = 0; i < 8; ++i) sprite.texcoords[i].temporary = static_cast<int32_t>(i);
  sprite.texcoords[3] = rs_point_sprite_texcoord(kRsUnrouted);
  sprite.point_size = true;
  CHECK(encode_rs(chip(kR420), sprite, &r) == VertexStatus::Ok && r.interpolators == 8 && r.count == (32u | 1u << 7 | 1u << 18));
  CHECK(r.inst[3] == 3u && r.ip[3] == (12u | 0u << 13 | 1u << 16 | 4u << 19 | 5u << 22) && r.output_fmt0 == (1u | 1u << 16));
  CHECK(r.ip[0] == (0u | 1u << 16 | 2u << 19 | 3u << 22 | 6u << 9));   // the dummy colour shares the first interpolator
  CHECK(r.output_fmt1 == 0x924924u && r.vsm_vtx_assm == (1u | 0xFFu << 10));
  // Rejections.
  RsRouting bad = color_and_two_sets();
  bad.color_count = 5;
  CHECK(encode_rs(chip(kR300), bad, &r) == VertexStatus::BadRouting);
  bad = color_and_two_sets(), bad.texcoord_count = 9;
  CHECK(encode_rs(chip(kR300), bad, &r) == VertexStatus::BadRouting);
  bad = color_and_two_sets(), bad.colors[0].vap_color = 4;
  CHECK(encode_rs(chip(kR300), bad, &r) == VertexStatus::BadRouting);
  bad = color_and_two_sets(), bad.colors[0].format = static_cast<RsColorFormat>(3);
  CHECK(encode_rs(chip(kR300), bad, &r) == VertexStatus::BadRouting);
  bad = color_and_two_sets(), bad.texcoords[1].temporary = 32;
  CHECK(encode_rs(chip(kR300), bad, &r) == VertexStatus::BadRouting);
  CHECK(encode_rs(chip(kR520), bad, &r) == VertexStatus::Ok);
  bad.texcoords[1].temporary = 128;
  CHECK(encode_rs(chip(kR520), bad, &r) == VertexStatus::BadRouting);
  bad = color_and_two_sets(), bad.texcoords[0].select[2] = static_cast<RsSelect>(6);
  CHECK(encode_rs(chip(kR300), bad, &r) == VertexStatus::BadRouting);
  bad = color_and_two_sets(), bad.colors[0].temporary = -2;
  CHECK(encode_rs(chip(kR300), bad, &r) == VertexStatus::BadRouting);
  Out o;
  append_rs(o.writer, RsRegisters{});
  CHECK(!o.writer.ok());
}

// ------------------------------------------------------------------------------------ whole frames through the command-stream checker
struct Frame {
  std::vector<uint32_t> words;
  bool ok = false;
};

// One frame as a native 3D driver's user-space twin would send it to the kernel: every buffer relocated. Records: 0 colour,
// 1 depth, 2 vertices, 3 index buffer, 4 query result, 5 texture.
Frame build_frame(const AmdR300Chip& c, bool keep_tiling) {
  DmaArena arena;
  List<uint32_t> list(arena);
  AmdR300CommandWriter w(list);
  StreamForm form;
  form.keep_tiling = keep_tiling;
  bool ok = true;
  append_cache_flush(w, c, 64, 64);
  append_invariant_state(w, c);
  MultisampleRegisters ms;
  ok &= encode_multisample(1, &ms) == StateStatus::Ok;
  append_multisample(w, ms);
  FramebufferState f;
  f.width = 64, f.height = 64, f.color_count = 1;
  f.color[0].buffer = BufferRef{0, 0}, f.color[0].pitch_pixels = 64, f.color[0].format = 6;
  f.has_depth = true;
  f.depth.buffer = BufferRef{0, 1}, f.depth.pitch_pixels = 64;
  FramebufferRegisters fr;
  ok &= encode_framebuffer(c, f, &fr) == StateStatus::Ok;
  append_framebuffer(w, f, fr, form);
  HyperZRegisters hz;
  ok &= encode_hyperz(c, HyperZState{}, &hz) == StateStatus::Ok;
  append_hyperz(w, hz);
  DepthStencilAlphaState dsa;
  dsa.depth_test = true, dsa.depth_write = true;
  DepthStencilAlphaRegisters dr;
  ok &= encode_depth_stencil_alpha(c, dsa, &dr) == StateStatus::Ok;
  append_depth_stencil_alpha(w, dr);
  append_ztop(w, ztop_allowed(ZTopInputs{}));
  BlendState blend;
  blend.enable = true, blend.color = BlendChannel{BlendOp::Add, BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha}, blend.alpha = blend.color;
  BlendRegisters br;
  ok &= encode_blend(c, blend, &br) == StateStatus::Ok;
  append_blend(w, br);
  ok &= append_scissor(w, c, ScissorRect{0, 0, 64, 64}) == StateStatus::Ok;
  ViewportState vp;
  vp.scale[0] = fb(32.f), vp.scale[1] = fb(-32.f), vp.offset[0] = fb(32.f), vp.offset[1] = fb(32.f);
  ViewportRegisters vr;
  ok &= encode_viewport(c, vp, &vr) == StateStatus::Ok;
  append_viewport(w, vr);
  VertexElement elements[2];
  elements[0].type = VertexType::Float4, elements[0].destination = 0;
  elements[1].type = VertexType::Float2, elements[1].destination = 1;
  default_selects(&elements[1]);
  VertexStreamRegisters vs;
  ok &= encode_vertex_elements(c, ArrayView<const VertexElement>(elements, 2), &vs) == VertexStatus::Ok;
  append_vertex_elements(w, vs);
  RsRouting rs;
  rs.color_count = 0, rs.texcoord_count = 1, rs.texcoords[0].temporary = 0;
  RsRegisters rr;
  ok &= encode_rs(c, rs, &rr) == VertexStatus::Ok;
  append_rs(w, rr);
  RasterizerRegisters ras;
  ok &= encode_rasterizer(c, RasterizerState{}, &ras) == StateStatus::Ok;
  append_rasterizer(w, ras);
  // A 16 x 16 texture in unit 0.
  TextureDesc td;
  td.width = 16, td.height = 16;
  ok &= api_texture_view(c, ApiFormat::B8G8R8A8, &td.view);
  LayoutRequest lr;
  lr.width = 16, lr.height = 16, lr.format = td.view.format;
  BufferLayout layout;
  ok &= compute_layout(c, lr, &layout) == LayoutStatus::Ok;
  TextureRegisters tr;
  ok &= encode_texture(c, 0, td, layout, SamplerState{}, 0, &tr) == TextureStatus::Ok;
  w.reg(tex_reg::kFilter0, tr.filter0);
  w.reg(tex_reg::kFilter1, tr.filter1);
  w.reg(tex_reg::kFormat0, tr.format0);
  w.reg(tex_reg::kFormat1, tr.format1);
  w.reg(tex_reg::kFormat2, tr.format2);
  w.reg_address(tex_reg::kOffset, BufferRef{tr.offset, 5});
  append_texture_enable(w, 1);
  ok &= append_query_begin(w, c, QueryPipes{2, 2}) == StateStatus::Ok;
  const VertexArray arrays[] = {VertexArray{BufferRef{0, 2}, 4, 6}, VertexArray{BufferRef{16, 2}, 2, 6}};
  ok &= append_vertex_arrays(w, ArrayView<const VertexArray>(arrays, 2), false) == VertexStatus::Ok;
  DrawSetup ds;
  ds.primitive = Primitive::Triangles, ds.color_control = color_control_for(ras, Primitive::Triangles), ds.max_index = 2;
  ok &= append_draw_arrays(w, c, ds, 3) == VertexStatus::Ok;
  ok &= append_vertex_arrays(w, ArrayView<const VertexArray>(arrays, 2), true) == VertexStatus::Ok;
  ok &= append_draw_indexed(w, c, ds, IndexBuffer{BufferRef{0, 3}, 0, false}, 3) == VertexStatus::Ok;
  const uint32_t immediate[] = {0, 0, 0, fb(1.f), 0, 0, fb(1.f), 0, 0, 0, fb(1.f), fb(1.f), fb(1.f), 0, fb(1.f), 0, 0, fb(1.f)};
  ok &= append_draw_immediate(w, c, ds, 6, ArrayView<const uint32_t>(immediate, 18)) == VertexStatus::Ok;
  ok &= append_query_end(w, c, QueryPipes{2, 2}, BufferRef{0, 4}) == StateStatus::Ok;
  Frame frame;
  frame.ok = ok && w.ok();
  for (uint64_t i = 0; i < list.count(); ++i) frame.words.push_back(list[i]);
  return frame;
}

CsCheckResult check_frame(const AmdR300Chip& c, Frame& frame, std::vector<CsBuffer> buffers, bool keep_tiling) {
  std::vector<uint32_t> relocs(4 * buffers.size(), 0);
  CsCheckOptions options;
  options.keep_tiling = keep_tiling;
  AmdR300CsChecker checker(c);
  return checker.check(ArrayView<uint32_t>(frame.words.data(), frame.words.size()), ArrayView<const uint32_t>(relocs.data(), relocs.size()),
                       ArrayView<const CsBuffer>(buffers.data(), buffers.size()), options);
}

std::vector<CsBuffer> frame_buffers() {
  std::vector<CsBuffer> b(6);
  const uint64_t sizes[] = {64 * 64 * 4, 64 * 64 * 4, 4096, 4096, 64, 16 * 16 * 4};
  for (uint32_t i = 0; i < 6; ++i) b[i] = CsBuffer{true, 0x1000000ull * (i + 1), sizes[i], 0};
  return b;
}

void test_frames_through_checker() {
  for (uint16_t id : {kR300, kRv350, kR420, kRs480, kRs690, kRv515, kR520, kRv530}) {
    const AmdR300Chip c = chip(id);
    for (bool keep : {false, true}) {
      Frame frame = build_frame(c, keep);
      CHECK(frame.ok);
      const CsCheckResult result = check_frame(c, frame, frame_buffers(), keep);
      if (!result.ok()) {
        printf("  %s keep=%d: %s at word %u reg %#x\n", c.name(), keep, cs_check_error_name(result.error), result.word, result.reg);
      }
      CHECK(result.ok());
      // The relocated colour offset now holds the buffer's address.
      bool patched = false;
      for (size_t i = 0; i + 1 < frame.words.size(); ++i) {
        if (frame.words[i] == packet::type0(0x4E28, 1) && frame.words[i + 1] == 0x1000000u) patched = true;
      }
      CHECK(patched);
    }
    // A colour buffer one row short, a vertex buffer too small for the arrays, a texture too small: rejected at the draw.
    for (uint32_t which : {0u, 2u, 5u}) {
      Frame frame = build_frame(c, false);
      std::vector<CsBuffer> b = frame_buffers();
      b[which].size = which == 0 ? 64 * 63 * 4 : which == 2 ? 16 : 16 * 16 * 4 - 4;
      const CsCheckResult result = check_frame(c, frame, b, false);
      CHECK(result.error == CsCheckError::BufferTooSmall);
    }
  }
}

}  // namespace

int main() {
  test_elements();
  test_arrays();
  test_draws();
  test_rs();
  test_frames_through_checker();
  if (g_failed) {
    printf("AmdR300VertexTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR300VertexTest: all passed\n");
  return 0;
}
