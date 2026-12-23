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

// Host test of the A4xx rendering state (AdrenoA4xxState, docs/Hardware/Qualcomm/AdrenoA4xx.md 11). The streams are run through the CP model of
// FakeAdrenoA4xxStream.hpp, which decodes the packets on its own, and the resulting register values are compared with values worked out by hand
// from the section's tables: the batch start in its order, CP_LOAD_STATE4 for every kind of state with the pairing and padding rules, vertex
// fetch with the dummy slot, blending and logic ops, the blend constant, the MRT registers in GMEM and system memory, depth/stencil/alpha with
// the early-Z rules, the depth buffer, the viewport with its WFI and depth clamp, scissors, the rasterizer and rasterizer discard; every
// refusal appends nothing; and an allocation failure at every point of a large stream is reported.
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAdrenoA4xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxState.hpp"
#include "ObjectContainer/List.hpp"

using namespace hardware;
using namespace hardware::adreno_a4xx;
using adreno_cs::Generation;
using adreno_cs::StreamWriter;
using formats::ApiFormat;
namespace r = hardware::adreno_a4xx::reg;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint32_t kOne = 0x3f800000u, kHalf = 0x3f000000u;

struct Stream {
  drivertest::DmaArena arena{1ull << 20};
  List<uint32_t> list{arena};
  StreamWriter out{Generation::A4xx, list};
  FakeAdrenoA4xxStream run() const { return FakeAdrenoA4xxStream::from(list); }
};

void test_batch_start() {
  Stream s;
  emit_batch_start(s.out);
  CHECK(s.out.ok());
  const FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  const uint32_t expected[][2] = {
      {r::kRbbmPerfctrCtl, 1}, {r::kGrasDebugEcoControl, 0}, {r::kSpModeControl, 0x1e}, {r::kTpl1TpModeControl, 0x3a},
      {r::kUnknown0d01, 1}, {r::kUnknown0e42, 0}, {r::kUcheCacheWaysVfd, 7}, {r::kUcheCacheModeControl, 0},
      {r::kUcheInvalidate0, 0}, {r::kUcheInvalidate1, 0x12}, {r::kHlsqModeControl, 3}, {r::kUnknown0cc5, 6}, {r::kUnknown0cc6, 0},
      {r::kUnknown0ec2, 0x40000}, {r::kUnknown2001, 0}, {r::kUnknown20ef, 0}, {0x20f0, 0}, {0x20f1, 0}, {0x20f2, 0}, {0x20f3, 0}, {0x20f4, 0},
      {0x20f5, 0}, {0x20f6, 0}, {0x20f7, 0}, {0x2152, 0}, {0x2157, 0}, {r::kUnknown21c3, 0x1d}, {r::kPcGsParam, 0}, {r::kUnknown21e6, 1},
      {r::kPcHsParam, 0}, {r::kUnknown22d7, 0}, {r::kTpl1TpTexOffset, 0}, {r::kTpl1TpTexCount, 16}, {r::kTpl1TpFsTexCount, 16},
      {r::kGrasScControl, 0x800}, {r::kRbMsaaControl, 0x1000}, {r::kGrasClGbClipAdj, 0}, {r::kRbAlphaControl, 7u << 9},
      {r::kRbFsOutput, 0xffff0000u}, {r::kGrasAlphaControl, 0},
  };
  int last = -1;
  for (const auto& e : expected) {
    CHECK(m.reg(e[0]) == e[1]);
    const int at = m.first_write(e[0]);
    CHECK(at > last);   // the table's order
    last = at;
  }
  const auto invalidate = m.commands_of(0x3b);
  CHECK(invalidate.size() == 1 && invalidate[0].payload.size() == 1 && invalidate[0].payload[0] == 0x1000);
  CHECK(invalidate[0].write_index == static_cast<uint32_t>(m.first_write(r::kUnknown20ef)));   // between UNKNOWN_2001 and UNKNOWN_20EF
  const auto draw_state = m.commands_of(0x43);
  CHECK(draw_state.size() == 1 && draw_state[0].payload.size() == 2 && draw_state[0].payload[0] == (1u << 18) && draw_state[0].payload[1] == 0);
  CHECK(draw_state[0].write_index == static_cast<uint32_t>(m.first_write(r::kGrasScControl)));
}

void test_load_state() {
  Stream s;
  emit_shader_load(s.out, Stage::Vertex, 0x10000, 3);
  uint32_t code[64];
  for (uint32_t i = 0; i < 64; ++i) code[i] = 0x1000 + i;
  emit_shader_inline(s.out, Stage::Fragment, ArrayView<const uint32_t>(code, 64));
  const uint32_t constants[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  emit_constants(s.out, Stage::Vertex, 4, ArrayView<const uint32_t>(constants, 8));
  emit_constants_indirect(s.out, Stage::Fragment, 8, 12, 0x20000);
  const uint32_t addresses[5] = {0x100, 0x200, 0x300, 0x400, 0x500};
  emit_buffer_addresses(s.out, Stage::Compute, 16, ArrayView<const uint32_t>(addresses, 5));
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok() && m.loads().size() == 5);
  const auto& l = m.loads();
  CHECK(l[0].block == 8 && l[0].source == 2 && l[0].type == 0 && l[0].units == 3 && l[0].dst_offset == 0 && l[0].ext_address == 0x10000);
  CHECK(l[1].block == 12 && l[1].source == 0 && l[1].type == 0 && l[1].units == 2 && l[1].data.size() == 64 && l[1].data[63] == 0x1000 + 63);
  CHECK(l[2].block == 8 && l[2].type == 1 && l[2].dst_offset == 4 && l[2].units == 2 && l[2].data[7] == 8);
  CHECK(l[3].block == 12 && l[3].type == 1 && l[3].source == 2 && l[3].dst_offset == 8 && l[3].units == 12 && l[3].ext_address == 0x20000);
  CHECK(l[4].block == 13 && l[4].dst_offset == 16 && l[4].units == 2 && l[4].data.size() == 8 && l[4].data[4] == 0x500 && l[4].data[5] == 0xffffffffu &&
        l[4].data[7] == 0xffffffffu);
  // Exact words of the first header (dword 0: DST_OFF, STATE_SRC 2, block 8, 3 units; dword 1: type 0 | address).
  CHECK(m.commands()[0].payload[0] == ((2u << 16) | (8u << 18) | (3u << 22)) && m.commands()[0].payload[1] == 0x10000);

  // Refusals: nothing appended, the writer reports it.
  const auto refused = [](auto&& emit) {
    Stream t;
    emit(t.out);
    return !t.out.ok() && t.list.count() == 0;
  };
  CHECK(refused([](StreamWriter& o) { emit_shader_load(o, Stage::Vertex, 0x10002, 1); }));
  CHECK(refused([](StreamWriter& o) { emit_shader_load(o, Stage::Vertex, 0x10000, 0); }));
  CHECK(refused([&](StreamWriter& o) { emit_shader_inline(o, Stage::Vertex, ArrayView<const uint32_t>(code, 33)); }));
  CHECK(refused([&](StreamWriter& o) { emit_constants(o, Stage::Vertex, 0, ArrayView<const uint32_t>(constants, 6)); }));
  CHECK(refused([](StreamWriter& o) { emit_constants_indirect(o, Stage::Vertex, 2, 4, 0x1000); }));
  CHECK(refused([](StreamWriter& o) { emit_constants_indirect(o, Stage::Vertex, 4, 6, 0x1000); }));
  CHECK(refused([](StreamWriter& o) { emit_buffer_addresses(o, Stage::Vertex, 0, ArrayView<const uint32_t>()); }));
}

void test_samplers_textures() {
  Stream s;
  const uint32_t samplers[6] = {0x11, 0x12, 0x21, 0x22, 0x31, 0x32};
  emit_samplers(s.out, Stage::Fragment, ArrayView<const uint32_t>(samplers, 6), true);
  emit_samplers(s.out, Stage::Vertex, ArrayView<const uint32_t>(), true);     // textures without samplers: one zeroed pair
  emit_samplers(s.out, Stage::Vertex, ArrayView<const uint32_t>(), false);    // nothing
  uint32_t descriptors[16];
  for (uint32_t i = 0; i < 16; ++i) descriptors[i] = 0x500 + i;
  emit_textures(s.out, Stage::Fragment, ArrayView<const uint32_t>(descriptors, 16));
  emit_border_color_base(s.out, Stage::Fragment, 0x7000);
  emit_border_color_base(s.out, Stage::Vertex, 0x8000);
  emit_border_color_base(s.out, Stage::Compute, 0x9000);
  TextureCounts counts;
  counts.vs = 2;
  counts.gs = 3;
  counts.fs = 5;
  counts.cs = 4;
  emit_texture_counts(s.out, counts);
  counts.cs_images = true;
  emit_texture_counts(s.out, counts);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok() && m.loads().size() == 3);
  const auto& l = m.loads();
  CHECK(l[0].block == 4 && l[0].type == 0 && l[0].units == 4 && l[0].data.size() == 8 && l[0].data[5] == 0x32 && l[0].data[6] == 0 && l[0].data[7] == 0);
  CHECK(l[1].block == 0 && l[1].type == 0 && l[1].units == 2 && l[1].data.size() == 4 && l[1].data[0] == 0);
  CHECK(l[2].block == 4 && l[2].type == 1 && l[2].units == 2 && l[2].data[15] == 0x50f);
  CHECK(m.reg(r::kTpl1TpFsBorderColorBaseAddr) == 0x7000 && m.reg(r::kTpl1TpVsBorderColorBaseAddr) == 0x8000 &&
        m.reg(r::kTpl1TpCsBorderColorBaseAddr) == 0x9000);
  CHECK(m.reg(r::kTpl1TpTexCount) == (2u | (3u << 24)) && m.reg(r::kTpl1TpFsTexCount) == (5u | (0x80u << 8)));
  CHECK(m.writes_of(r::kTpl1TpFsTexCount) == 2);

  Stream t;
  uint32_t many[34] = {};
  emit_samplers(t.out, Stage::Fragment, ArrayView<const uint32_t>(many, 34), true);   // 17 samplers
  CHECK(!t.out.ok() && t.list.count() == 0);
  Stream u;
  emit_samplers(u.out, Stage::Fragment, ArrayView<const uint32_t>(many, 3), true);    // not whole samplers
  CHECK(!u.out.ok());
  Stream v;
  emit_textures(v.out, Stage::Fragment, ArrayView<const uint32_t>(descriptors, 12));
  CHECK(!v.out.ok());
  Stream w;
  emit_border_color_base(w.out, Stage::Fragment, 0);
  CHECK(!w.out.ok());
}

void test_ssbos() {
  Stream s;
  const uint32_t p0[8] = {0x1000, 0, 0, 0, 0x2000, 1, 2, 4};
  const uint32_t p1[4] = {0x10000, 0, 4 | (28u << 8), 7};
  emit_ssbos(s.out, Stage::Fragment, ArrayView<const uint32_t>(p0, 8), ArrayView<const uint32_t>(p1, 4));
  emit_ssbos(s.out, Stage::Compute, ArrayView<const uint32_t>(p0, 4), ArrayView<const uint32_t>(p1, 2));
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  const auto& l = m.loads();
  CHECK(m.ok() && l.size() == 4);
  CHECK(l[0].block == 14 && l[0].type == 0 && l[0].units == 2 && l[0].data.size() == 8 && l[0].data[4] == 0x2000);
  CHECK(l[1].block == 14 && l[1].type == 1 && l[1].units == 2 && l[1].data.size() == 4 && l[1].data[3] == 7);
  CHECK(l[2].block == 15 && l[2].type == 0 && l[2].units == 1 && l[3].block == 15 && l[3].type == 1);
  CHECK(!ssbo_block(Stage::Vertex) && *ssbo_block(Stage::Fragment) == 14 && *ssbo_block(Stage::Compute) == 15);
  Stream t;
  emit_ssbos(t.out, Stage::Vertex, ArrayView<const uint32_t>(p0, 4), ArrayView<const uint32_t>(p1, 2));
  CHECK(!t.out.ok() && t.list.count() == 0);
  Stream u;
  emit_ssbos(u.out, Stage::Fragment, ArrayView<const uint32_t>(p0, 8), ArrayView<const uint32_t>(p1, 2));   // 2 and 1
  CHECK(!u.out.ok() && u.list.count() == 0);
}

void test_vertex_fetch() {
  VertexAttribute a[2];
  a[0].address = 0x1000;
  a[0].size = 0x100;
  a[0].stride = 16;
  a[0].format = ApiFormat::R32G32B32A32_FLOAT;
  a[0].write_mask = 0xf;
  a[0].regid = regid(0, 0);
  a[1].address = 0x2004;
  a[1].size = 0x40;
  a[1].stride = 4;
  a[1].format = ApiFormat::R8G8B8A8_UINT;
  a[1].write_mask = 0x7;
  a[1].regid = regid(1, 0);
  a[1].instanced = true;
  a[1].divisor = 2;
  VertexInputs in;
  in.attributes = ArrayView<const VertexAttribute>(a, 2);
  in.vertex_id_regid = regid(2, 0);
  CHECK(vertex_input_components(in) == 7);
  Stream s;
  emit_vertex_fetch(s.out, in);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  CHECK(m.reg(r::kVfdFetchInstr0(0)) == (15u | (16u << 7) | (1u << 19)));
  CHECK(m.reg(r::kVfdFetchInstr1(0)) == 0x1000 && m.reg(r::kVfdFetchInstr2(0)) == 0x100 && m.reg(r::kVfdFetchInstr3(0)) == 1);
  CHECK(m.reg(r::kVfdDecodeInstr(0)) == (0xfu | (1u << 4) | (4u << 6) | (0u << 12) | (16u << 24) | (1u << 29) | (1u << 30)));
  // The last slot keeps SWITCHNEXT because the vertex id follows.
  CHECK(m.reg(r::kVfdFetchInstr0(1)) == (3u | (4u << 7) | (1u << 19) | (1u << 20)));
  CHECK(m.reg(r::kVfdFetchInstr1(1)) == 0x2004 && m.reg(r::kVfdFetchInstr2(1)) == 0x40 && m.reg(r::kVfdFetchInstr3(1)) == 2);
  CHECK(m.reg(r::kVfdDecodeInstr(1)) == (0x7u | (1u << 4) | (43u << 6) | (4u << 12) | (1u << 20) | (4u << 24) | (1u << 29) | (1u << 30)));
  CHECK(m.reg(r::kVfdControl0) == (7u | 0xa0000u | (2u << 20) | (2u << 26)));
  CHECK(m.reg(r::kVfdControl1) == (129u | (8u << 16) | (0xfcu << 24)) && m.reg(r::kVfdControl2) == 0 && m.reg(r::kVfdControl3) == (0xfcu << 8) &&
        m.reg(r::kVfdControl4) == 0);
  CHECK(m.reg(r::kUcheInvalidate1) == 0x12 && m.first_write(r::kUcheInvalidate0) > m.first_write(r::kVfdControl0));
  // Without a system value the last slot ends the chain.
  in.vertex_id_regid = kRegidNone;
  Stream s2;
  emit_vertex_fetch(s2.out, in);
  FakeAdrenoA4xxStream m2 = s2.run();
  CHECK(((m2.reg(r::kVfdFetchInstr0(1)) >> 19) & 1) == 0 && ((m2.reg(r::kVfdDecodeInstr(1)) >> 30) & 1) == 0 &&
        ((m2.reg(r::kVfdFetchInstr0(0)) >> 19) & 1) == 1);

  // The dummy fetch.
  VertexInputs none;
  none.dummy_address = 0x40000;
  Stream d;
  emit_vertex_fetch(d.out, none);
  FakeAdrenoA4xxStream md = d.run();
  CHECK(d.out.ok() && md.reg(r::kVfdFetchInstr0(0)) == 0 && md.reg(r::kVfdFetchInstr1(0)) == 0x40000 && md.reg(r::kVfdFetchInstr2(0)) == 1 &&
        md.reg(r::kVfdFetchInstr3(0)) == 1);
  CHECK(md.reg(r::kVfdDecodeInstr(0)) == (1u | (1u << 4) | (44u << 6) | (3u << 22) | (1u << 24) | (1u << 29)));
  CHECK(md.reg(r::kVfdControl0) == (0xa0000u | (1u << 20) | (1u << 26)));
  none.instance_id_regid = regid(3, 0);
  Stream d2;
  emit_vertex_fetch(d2.out, none);
  FakeAdrenoA4xxStream md2 = d2.run();
  CHECK(md2.reg(r::kVfdFetchInstr0(0)) == (1u << 19) && ((md2.reg(r::kVfdDecodeInstr(0)) >> 30) & 1) == 1 &&
        md2.reg(r::kVfdControl1) == (129u | (0xfcu << 16) | (12u << 24)));

  // Refusals append nothing.
  const auto refused = [](const VertexInputs& v) {
    Stream t;
    emit_vertex_fetch(t.out, v);
    return !t.out.ok() && t.list.count() == 0;
  };
  VertexAttribute bad = a[0];
  VertexInputs one;
  one.attributes = ArrayView<const VertexAttribute>(&bad, 1);
  bad.stride = 1024;
  CHECK(refused(one));
  bad.stride = 16;
  bad.write_mask = 0;
  CHECK(refused(one));
  bad.write_mask = 1;
  bad.size = 0;
  CHECK(refused(one));
  bad.size = 4;
  bad.format = ApiFormat::R8_SRGB;   // no vertex code
  CHECK(refused(one));
  bad.format = ApiFormat::R8_UNORM;
  bad.divisor = 512;
  CHECK(refused(one));
  VertexInputs empty;
  CHECK(refused(empty));
  VertexAttribute lots[33];
  for (VertexAttribute& x : lots) x = a[0];
  VertexInputs too_many;
  too_many.attributes = ArrayView<const VertexAttribute>(lots, 33);
  CHECK(refused(too_many));
  too_many.attributes = ArrayView<const VertexAttribute>(lots, 32);
  Stream full;
  emit_vertex_fetch(full.out, too_many);
  CHECK(full.out.ok() && full.run().reg(r::kVfdFetchInstr1(31)) == 0x1000);
}

void test_blend() {
  CHECK(logic_op_code(LogicOp::Clear) == 0x0 && logic_op_code(LogicOp::And) == 0x8 && logic_op_code(LogicOp::AndReverse) == 0x4 &&
        logic_op_code(LogicOp::Copy) == 0xc && logic_op_code(LogicOp::AndInverted) == 0x2 && logic_op_code(LogicOp::Noop) == 0xa &&
        logic_op_code(LogicOp::Xor) == 0x6 && logic_op_code(LogicOp::Or) == 0xe && logic_op_code(LogicOp::Nor) == 0x1 &&
        logic_op_code(LogicOp::Equiv) == 0x9 && logic_op_code(LogicOp::Invert) == 0x5 && logic_op_code(LogicOp::OrReverse) == 0xd &&
        logic_op_code(LogicOp::CopyInverted) == 0x3 && logic_op_code(LogicOp::OrInverted) == 0xb && logic_op_code(LogicOp::Nand) == 0x7 &&
        logic_op_code(LogicOp::Set) == 0xf);
  CHECK(!logic_op_reads_destination(LogicOp::Clear) && !logic_op_reads_destination(LogicOp::Copy) &&
        !logic_op_reads_destination(LogicOp::CopyInverted) && !logic_op_reads_destination(LogicOp::Set) && logic_op_reads_destination(LogicOp::Xor));
  CHECK(format_has_alpha(ApiFormat::R8G8B8A8_UNORM) && !format_has_alpha(ApiFormat::R8G8B8X8_UNORM) && !format_has_alpha(ApiFormat::B5G6R5_UNORM) &&
        format_has_alpha(ApiFormat::R10G10B10A2_UNORM) && format_has_alpha(ApiFormat::A8_UNORM));

  BlendState b;
  b.independent = true;
  for (uint32_t i = 0; i < 2; ++i) {
    b.targets[i].blend = true;
    b.targets[i].rgb_src = b.targets[i].alpha_src = BlendFactor::SrcAlpha;
    b.targets[i].rgb_dst = b.targets[i].alpha_dst = BlendFactor::OneMinusSrcAlpha;
  }
  b.targets[1].rgb_op = BlendOp::ReverseSubtract;
  b.targets[1].alpha_op = BlendOp::Max;
  b.targets[1].write_mask = 0x7;
  b.targets[2].blend = true;
  TargetFormats f;
  f.formats[0] = ApiFormat::R8G8B8A8_UNORM;
  f.formats[1] = ApiFormat::R8G8B8X8_UNORM;
  f.formats[2] = ApiFormat::R32_UINT;
  Stream s;
  emit_blend(s.out, b, f);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  const uint32_t blend_func = 6u | (0u << 5) | (7u << 8) | (6u << 16) | (0u << 21) | (7u << 24);
  CHECK(m.reg(r::kRbMrtControl(0)) == ((0xfu << 24) | (0xcu << 8) | 0x8u | 0x10u | 0x20u) && m.reg(r::kRbMrtBlendControl(0)) == blend_func);
  CHECK(m.reg(r::kRbMrtControl(1)) == ((0x7u << 24) | (0xcu << 8) | 0x8u | 0x10u));   // no alpha: BLEND2 cleared
  CHECK(m.reg(r::kRbMrtBlendControl(1)) == (6u | (2u << 5) | (7u << 8) | (6u << 16) | (4u << 21) | (7u << 24)));
  CHECK(m.reg(r::kRbMrtControl(2)) == ((0xfu << 24) | (0xcu << 8)) && m.reg(r::kRbMrtBlendControl(2)) == 0);   // pure integer
  for (uint32_t i = 3; i < 8; ++i) CHECK(m.reg(r::kRbMrtControl(i)) == 0 && m.reg(r::kRbMrtBlendControl(i)) == 0);
  CHECK(m.reg(r::kRbFsOutput) == (3u | (1u << 8) | 0xffff0000u));

  // Logic ops, and target 0 for every slot when not independent.
  BlendState lo;
  lo.logic_op_enable = true;
  lo.logic_op = LogicOp::Xor;
  TargetFormats two;
  two.formats[0] = ApiFormat::R8G8B8A8_UNORM;
  two.formats[5] = ApiFormat::B5G6R5_UNORM;
  Stream t;
  emit_blend(t.out, lo, two);
  FakeAdrenoA4xxStream mt = t.run();
  CHECK(mt.reg(r::kRbMrtControl(0)) == ((0xfu << 24) | (0x6u << 8) | 0x40u | 0x8u) && mt.reg(r::kRbMrtControl(5)) == mt.reg(r::kRbMrtControl(0)));
  CHECK(mt.reg(r::kRbFsOutput) == 0xffff0000u);
  lo.logic_op = LogicOp::CopyInverted;
  Stream u;
  emit_blend(u.out, lo, two);
  CHECK(u.run().reg(r::kRbMrtControl(0)) == ((0xfu << 24) | (0x3u << 8) | 0x40u));
}

void test_blend_color() {
  const uint32_t c[4] = {kOne, kHalf, 0xbf000000u /* -0.5 */, 0x40000000u /* 2 */};
  Stream s;
  emit_blend_color(s.out, c);
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok() && m.type0_packets() == 1);
  CHECK(m.reg(0x20f0) == (255u | (127u << 8) | (0x3c00u << 16)) && m.reg(0x20f1) == kOne);
  CHECK(m.reg(0x20f2) == (127u | (63u << 8) | (0x3800u << 16)) && m.reg(0x20f3) == kHalf);
  CHECK(m.reg(0x20f4) == (0u | (0xc1u << 8) | (0xb800u << 16)) && m.reg(0x20f5) == 0xbf000000u);
  CHECK(m.reg(0x20f6) == (255u | (127u << 8) | (0x4000u << 16)) && m.reg(0x20f7) == 0x40000000u);
  CHECK(float_to_scaled(0x7fc00000u, 0, 1, 255, 8, false) == 0);
}

void test_mrt() {
  RenderTarget t[2];
  t[0].format = ApiFormat::R8G8B8A8_UNORM;
  t[0].gmem_base = 0;
  t[1].format = ApiFormat::B5G6R5_UNORM;
  t[1].gmem_base = 0x40000;
  MrtState g;
  g.targets = ArrayView<const RenderTarget>(t, 2);
  g.gmem = true;
  g.bin_width = 256;
  for (uint32_t i = 0; i < 8; ++i) g.unused_gmem_base[i] = 0x4000 * i;
  Stream s;
  emit_mrt(s.out, g);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.ok());
  CHECK(m.reg(r::kRbMrtBufInfo(0)) == (26u | (2u << 6) | (64u << 14)) && m.reg(r::kRbMrtBase(0)) == 0 && m.reg(r::kRbMrtControl3(0)) == (1024u << 3));
  CHECK(m.reg(r::kRbMrtBufInfo(1)) == (14u | (2u << 6) | (1u << 11) | (32u << 14)) && m.reg(r::kRbMrtBase(1)) == 0x40000 &&
        m.reg(r::kRbMrtControl3(1)) == (512u << 3));
  for (uint32_t i = 2; i < 8; ++i) CHECK(m.reg(r::kRbMrtBufInfo(i)) == 0 && m.reg(r::kRbMrtBase(i)) == 0x4000 * i && m.reg(r::kRbMrtControl3(i)) == 0);
  CHECK(m.reg(r::kRbRenderComponents) == 0xff && m.type0_packets() == 9);

  // System memory: linear, the surface pitch, no stride; sRGB and dithering.
  RenderTarget sys;
  sys.format = ApiFormat::R8G8B8A8_SRGB;
  sys.address = 0x100000;
  sys.pitch = 512;
  MrtState sm;
  sm.targets = ArrayView<const RenderTarget>(&sys, 1);
  sm.dither = true;
  Stream s2;
  emit_mrt(s2.out, sm);
  FakeAdrenoA4xxStream m2 = s2.run();
  CHECK(m2.reg(r::kRbMrtBufInfo(0)) == (26u | (1u << 9) | (1u << 13) | (32u << 14)) && m2.reg(r::kRbMrtBase(0)) == 0x100000 &&
        m2.reg(r::kRbMrtControl3(0)) == 0 && m2.reg(r::kRbMrtBase(1)) == 0 && m2.reg(r::kRbRenderComponents) == 0xf);
  sys.srgb = false;
  sm.dither = false;
  Stream s3;
  emit_mrt(s3.out, sm);
  CHECK(s3.run().reg(r::kRbMrtBufInfo(0)) == (26u | (32u << 14)));
  // The Z32F_S8X24 stencil plane: S8_UINT, 1 byte per pixel.
  RenderTarget plane;
  plane.format = ApiFormat::Z32_FLOAT_S8X24_UINT;
  plane.stencil_plane = true;
  plane.gmem_base = 0x80000;
  MrtState pm;
  pm.targets = ArrayView<const RenderTarget>(&plane, 1);
  pm.gmem = true;
  pm.bin_width = 64;
  Stream s4;
  emit_mrt(s4.out, pm);
  FakeAdrenoA4xxStream m4 = s4.run();
  CHECK(m4.reg(r::kRbMrtBufInfo(0)) == (2u | (2u << 6) | (4u << 14)) && m4.reg(r::kRbMrtBase(0)) == 0x80000 && m4.reg(r::kRbMrtControl3(0)) == (64u << 3));
  // Refusals.
  RenderTarget nine[9];
  MrtState bad;
  bad.targets = ArrayView<const RenderTarget>(nine, 9);
  Stream b1;
  emit_mrt(b1.out, bad);
  CHECK(!b1.out.ok() && b1.list.count() == 0);
  sys.pitch = 8;
  Stream b2;
  emit_mrt(b2.out, sm);
  CHECK(!b2.out.ok() && b2.list.count() == 0);
  sys.pitch = 512;
  sys.format = ApiFormat::R8_USCALED;
  Stream b3;
  emit_mrt(b3.out, sm);
  CHECK(!b3.out.ok() && b3.list.count() == 0);
  CHECK(render_components(0) == 0 && render_components(3) == 0xfff && render_components(8) == 0xffffffffu);
}

void test_depth_stencil_alpha() {
  DepthStencilAlpha d;
  d.depth_test = true;
  d.depth_write = true;
  d.depth_func = CompareFunc::LessEqual;
  d.stencil = true;
  d.two_sided = true;
  d.front.func = CompareFunc::Equal;
  d.front.fail = StencilOp::Replace;
  d.front.zpass = StencilOp::IncrementWrap;
  d.front.zfail = StencilOp::Invert;
  d.front.reference = 0x12;
  d.front.value_mask = 0x34;
  d.front.write_mask = 0x56;
  d.back.func = CompareFunc::NotEqual;
  d.back.fail = StencilOp::Zero;
  d.back.zpass = StencilOp::DecrementClamp;
  d.back.zfail = StencilOp::Keep;
  d.back.reference = 0x9a;
  d.alpha_test = true;
  d.alpha_func = CompareFunc::Greater;
  d.alpha_ref = kHalf;
  FragmentDepthUse fs;
  fs.kills = true;
  fs.reads_frag_coord = true;
  Stream s;
  emit_depth_stencil_alpha(s.out, d, fs, false);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.reg(r::kRbDepthControl) == ((3u << 4) | 2u | 4u | (1u << 31) | (1u << 16) | (1u << 17)));
  CHECK(m.reg(r::kGrasAlphaControl) == (4u | 8u));
  CHECK(m.reg(r::kRbAlphaControl) == (127u | (1u << 8) | (4u << 9)));
  const uint32_t front = (2u << 8) | (2u << 11) | (6u << 14) | (5u << 17);
  const uint32_t back = (5u << 20) | (1u << 23) | (4u << 26) | (0u << 29);
  CHECK(m.reg(r::kRbStencilControl) == (1u | 2u | 4u | front | back) && m.reg(r::kRbStencilControl2) == 1);
  CHECK(m.reg(r::kRbStencilrefmask) == (0xff000000u | (0x56u << 16) | (0x34u << 8) | 0x12u));
  CHECK(m.reg(r::kRbStencilrefmaskBf) == (0xff000000u | (0xffu << 16) | (0xffu << 8) | 0x9au));

  // A pure-integer RT0 drops the alpha test; early fragment tests keep early Z for a killing shader.
  fs.early_fragment_tests = true;
  Stream t;
  emit_depth_stencil_alpha(t.out, d, fs, true);
  FakeAdrenoA4xxStream mt = t.run();
  CHECK(mt.reg(r::kRbDepthControl) == ((3u << 4) | 2u | 4u | (1u << 31)) && mt.reg(r::kGrasAlphaControl) == 0 && mt.reg(r::kRbAlphaControl) == (7u << 9));
  // Depth writes without the test do nothing; depth clip off clamps; the FS writing depth.
  DepthStencilAlpha w;
  w.depth_write = true;
  w.depth_clip = false;
  FragmentDepthUse wd;
  wd.writes_depth = true;
  Stream u;
  emit_depth_stencil_alpha(u.out, w, wd, false);
  FakeAdrenoA4xxStream mu = u.run();
  CHECK(mu.reg(r::kRbDepthControl) == ((1u << 4) | (1u << 7) | 1u | (1u << 16)) && mu.reg(r::kGrasAlphaControl) == 4u);
  CHECK(mu.reg(r::kRbStencilControl) == 0 && mu.reg(r::kRbStencilControl2) == 0 && mu.reg(r::kRbStencilrefmaskBf) == mu.reg(r::kRbStencilrefmask));
}

void test_depth_buffer() {
  DepthBuffer d;
  d.format = ApiFormat::Z24_UNORM_S8_UINT;
  d.gmem_base = 0x80000;
  d.bin_width = 256;
  Stream s;
  emit_depth_buffer(s.out, d);
  FakeAdrenoA4xxStream m = s.run();
  CHECK(s.out.ok() && m.reg(r::kRbDepthInfo) == (2u | 0x80000u) && m.reg(r::kRbDepthPitch) == 32 && m.reg(r::kRbDepthPitch2) == 32 &&
        m.reg(r::kRbStencilInfo) == 0 && m.reg(r::kRbStencilPitch) == 0 && m.reg(r::kGrasDepthControl) == 2);
  d.format = ApiFormat::Z32_FLOAT_S8X24_UINT;
  d.stencil_gmem_base = 0xc0000;
  Stream s2;
  emit_depth_buffer(s2.out, d);
  FakeAdrenoA4xxStream m2 = s2.run();
  CHECK(m2.reg(r::kRbDepthInfo) == (3u | 0x80000u) && m2.reg(r::kRbStencilInfo) == (1u | 0xc0000u) && m2.reg(r::kRbStencilPitch) == 8 &&
        m2.reg(r::kGrasDepthControl) == 3);
  d.format = ApiFormat::Z16_UNORM;
  Stream s3;
  emit_depth_buffer(s3.out, d);
  CHECK(s3.run().reg(r::kRbDepthPitch) == 16);
  DepthBuffer none;
  Stream s4;
  emit_depth_buffer(s4.out, none);
  FakeAdrenoA4xxStream m4 = s4.run();
  CHECK(s4.out.ok() && m4.has(r::kRbDepthInfo) && m4.reg(r::kRbDepthInfo) == 0 && m4.reg(r::kRbDepthPitch2) == 0 && m4.reg(r::kRbStencilPitch) == 0 &&
        m4.reg(r::kGrasDepthControl) == 0);
  d.gmem_base = 0x80010;
  Stream b1;
  emit_depth_buffer(b1.out, d);
  CHECK(!b1.out.ok() && b1.list.count() == 0);
  d.gmem_base = 0;
  d.format = ApiFormat::R8G8B8A8_UNORM;
  Stream b2;
  emit_depth_buffer(b2.out, d);
  CHECK(!b2.out.ok());
  d.format = ApiFormat::Z16_UNORM;
  d.bin_width = 0;
  Stream b3;
  emit_depth_buffer(b3.out, d);
  CHECK(!b3.out.ok());
}

void test_viewport_scissor() {
  Viewport v;
  v.x_offset = 0x43000000u;   // 128
  v.x_scale = 0x43000000u;
  v.y_offset = 0x42800000u;   // 64
  v.y_scale = 0xc2800000u;
  v.z_offset = 0;
  v.z_scale = kOne;
  v.depth_min = 0x3e800000u;   // 0.25
  v.depth_max = 0x3f400000u;   // 0.75
  Stream s;
  emit_viewport(s.out, v, ApiFormat::Z24X8_UNORM);
  FakeAdrenoA4xxStream m = s.run();
  CHECK(s.out.ok() && m.commands().size() == 1 && m.commands()[0].opcode == 0x26 && m.commands()[0].write_index == 0);
  CHECK(m.writes()[0].reg == r::kGrasClVportXoffset0 && m.reg(r::kGrasClVportXscale0) == 0x43000000u && m.reg(r::kGrasClVportYscale0) == 0xc2800000u &&
        m.reg(r::kGrasClVportZscale0) == kOne);
  CHECK(m.reg(r::kRbVportZClampMin(0)) == 0x3fffff && m.reg(r::kRbVportZClampMax(0)) == 12582911u);
  v.depth_min = 0;
  v.depth_max = kOne;
  Stream s2;
  emit_viewport(s2.out, v, ApiFormat::Z16_UNORM);
  CHECK(s2.run().reg(r::kRbVportZClampMax(0)) == 0xffff);
  Stream s3;
  emit_viewport(s3.out, v, ApiFormat::Z32_FLOAT);
  CHECK(s3.run().reg(r::kRbVportZClampMax(0)) == kOne);
  Stream s4;
  emit_viewport(s4.out, v, Optional<ApiFormat>());
  CHECK(s4.run().reg(r::kRbVportZClampMax(0)) == 0xffffff);

  Stream sc;
  emit_scissor(sc.out, Rect{10, 20, 100, 50});
  FakeAdrenoA4xxStream ms = sc.run();
  CHECK(ms.writes().size() == 2 && ms.writes()[0].reg == r::kGrasScWindowScissorBr && ms.writes()[0].value == (109u | (69u << 16)) &&
        ms.writes()[1].value == (10u | (20u << 16)));
  Stream se;
  emit_scissor(se.out, Rect{5, 5, 0, 10});
  FakeAdrenoA4xxStream me = se.run();
  CHECK(me.reg(r::kGrasScWindowScissorTl) == (1u | (1u << 16)) && me.reg(r::kGrasScWindowScissorBr) == 0);
  Stream sb;
  emit_scissor(sb.out, Rect{0x7f00, 0, 0x101, 1});
  CHECK(!sb.out.ok() && sb.list.count() == 0);
  Stream ss;
  emit_screen_scissor(ss.out, Rect{0, 0, 1920, 1080});
  FakeAdrenoA4xxStream mss = ss.run();
  CHECK(mss.reg(r::kGrasScScreenScissorTl) == 0 && mss.reg(r::kGrasScScreenScissorBr) == (1919u | (1079u << 16)));
  Stream sse;
  emit_screen_scissor(sse.out, Rect{0, 0, 0, 1});
  CHECK(!sse.out.ok());
}

void test_rasterizer() {
  CHECK(varying_out_count(0) == 0 && varying_out_count(1) == 1 && varying_out_count(16) == 1 && varying_out_count(17) == 2 &&
        varying_out_count(20) == 2 && varying_out_count(33) == 4 && varying_out_count(128) == 8);
  Rasterizer rs;
  rs.cull_back = true;
  rs.front_cw = true;
  rs.line_width = 0x40000000u;   // 2
  rs.polygon_offset = true;
  rs.offset_scale = 0x40800000u;   // 4
  rs.offset_units = 0x3fc00000u;   // 1.5 -> 3
  rs.offset_clamp = 0x3c23d70au;
  rs.depth_clip = false;
  rs.zero_to_one_depth = true;
  rs.per_vertex_point_size = true;
  rs.point_size_min = kOne;
  rs.front_mode = PolygonMode::Line;
  rs.back_mode = PolygonMode::Point;
  Stream s;
  emit_rasterizer(s.out, rs, 20, true, true);
  CHECK(s.out.ok());
  FakeAdrenoA4xxStream m = s.run();
  CHECK(m.reg(r::kGrasClClipCntl) == (0x80000u | (1u << 16) | (1u << 17) | (1u << 22)));
  CHECK(m.reg(r::kGrasSuModeControl) == (2u | 4u | (4u << 3) | (1u << 11) | (1u << 20)));
  CHECK(m.reg(r::kGrasSuPointMinmax) == (16u | (0xffc0u << 16)) && m.reg(r::kGrasSuPointSize) == 16);
  CHECK(m.reg(r::kGrasSuPolyOffsetScale) == 0x40800000u && m.reg(r::kGrasSuPolyOffsetOffset) == 0x40400000u &&
        m.reg(r::kGrasSuPolyOffsetClamp) == 0x3c23d70au);
  CHECK(m.reg(r::kPcPrimVtxCntl) == (2u | (1u << 20) | (1u << 25) | (1u << 26)));
  CHECK(m.reg(r::kPcPrimVtxCntl2) == (1u | (0u << 3) | (1u << 6)));

  Rasterizer plain;
  plain.point_size = 0x40600000u;   // 3.5 -> 56
  plain.flat_first_vertex = true;
  Stream t;
  emit_rasterizer(t.out, plain, 0, false, false);
  FakeAdrenoA4xxStream mt = t.run();
  CHECK(mt.reg(r::kGrasClClipCntl) == 0x80000u && mt.reg(r::kGrasSuModeControl) == ((2u << 3) | (1u << 20)));
  CHECK(mt.reg(r::kGrasSuPointMinmax) == (56u | (56u << 16)) && mt.reg(r::kGrasSuPointSize) == 56);
  CHECK(mt.reg(r::kPcPrimVtxCntl) == 0 && mt.reg(r::kPcPrimVtxCntl2) == (2u | (2u << 3)));
  Stream bad;
  emit_rasterizer(bad.out, plain, 16 * 16 + 1, false, false);   // VAROUT 18 does not fit 4 bits
  CHECK(!bad.out.ok() && bad.list.count() == 0);

  Stream d;
  d.out.write_register(r::kRbRenderControl, 0x8);
  emit_rasterizer_discard_begin(d.out);
  FakeAdrenoA4xxStream md = d.run();
  CHECK(md.reg(r::kRbRenderControl) == 0x28);
  CHECK(md.commands().size() == 2 && md.commands()[0].opcode == 0x26 && md.commands()[1].opcode == 0x21 &&
        md.commands()[1].payload[1] == ~0x20u && md.commands()[1].payload[2] == 0x20u);
  emit_rasterizer_discard_end(d.out);
  CHECK(d.run().reg(r::kRbRenderControl) == 0x8);
}

// Allocation failure at every point of a long stream: the writer reports OutOfMemory, nothing crashes, nothing leaks.
void test_out_of_memory() {
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    drivertest::DmaArena arena(1ull << 20);
    {
      List<uint32_t> list(arena);
      StreamWriter out(Generation::A4xx, list);
      arena.fail_after(n);
      emit_batch_start(out);
      VertexInputs none;
      none.dummy_address = 0x1000;
      emit_vertex_fetch(out, none);
      arena.clear_failures();
      if (n == 0) CHECK(!out.ok());
      if (!out.ok()) CHECK(out.error() == adreno_cs::WriterError::OutOfMemory);
      succeeded = out.ok();
      if (succeeded) CHECK(FakeAdrenoA4xxStream::from(list).ok());
    }
    CHECK(arena.live_heap_allocations() == 0);
  }
  CHECK(succeeded);
}

}  // namespace

int main() {
  test_batch_start();
  test_load_state();
  test_samplers_textures();
  test_ssbos();
  test_vertex_fetch();
  test_blend();
  test_blend_color();
  test_mrt();
  test_depth_stencil_alpha();
  test_depth_buffer();
  test_viewport_scissor();
  test_rasterizer();
  test_out_of_memory();
  if (g_failed) {
    printf("AdrenoA4xxStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA4xxStateTest: all passed\n");
  return 0;
}
