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

// Host test of the per-draw state and draw packets (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Draw packets", "Fixed-function state", 16): every
// encoder by hand (depth/stencil with the early-Z rule, stencil masks, colour control, blend control with the SRC_ALPHA_SATURATE rule, mode control,
// the 12.4 sizes, the vertex control), the float doubling against the host FPU, the whole state in order, the resource constants, the A22x and A20x
// draw sequences (UNKNOWN_2010, the DMA workaround, the post-draw idle), splitting with index-address advance, every refusal, memory failure.
#include <stdio.h>
#include <functional>
#include <vector>
#include "DmaArena.hpp"
#include "FakeAdrenoA2xxStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware;
using namespace hardware::adreno_a2xx;
using namespace a2xxtest;
using adreno_cs::Generation;
using adreno_cs::WriterError;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

std::vector<Item> run(DmaArena& arena, const std::function<void(StreamWriter&)>& emit, bool want_ok = true) {
  List<uint32_t> out(arena);
  StreamWriter w(Generation::A2xx, out);
  emit(w);
  CHECK(w.ok() == want_ok);
  if (!want_ok) CHECK(w.error() == WriterError::BadArgument && out.count() == 0);
  return parse(out);
}

float float_of(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}

void test_encoders() {
  DepthStencilState ds;
  ds.depth_test = ds.depth_write = true;
  ds.depth_func = 1;   // LESS
  CHECK_EQ(depth_control(ds, false, false), 0x2u | 0x4u | 0x8u | 1u << 4);
  CHECK_EQ(depth_control(ds, true, false), 0x2u | 0x4u | 1u << 4);    // the pixel shader kills: no early Z
  CHECK_EQ(depth_control(ds, false, true), 0x2u | 0x4u | 1u << 4);    // alpha test: no early Z
  ds.depth_write = false;
  CHECK_EQ(depth_control(ds, false, false), 0x2u | 0x8u | 1u << 4);
  DepthStencilState off;
  off.depth_write = true;   // no write without the test
  CHECK_EQ(depth_control(off, false, false), 7u << 4);
  ds.stencil = true;
  ds.front = {2, 3, 2, 4, 0x5A, 0x0F, 0xF0};   // EQUAL; fail INCR_CLAMP, zpass REPLACE, zfail DECR_CLAMP
  const uint32_t front = 1u | 2u << 8 | 3u << 11 | 2u << 14 | 4u << 17;
  CHECK_EQ(depth_control(ds, false, false), 0x2u | 0x8u | 1u << 4 | front);
  ds.two_sided = true;
  ds.back = {6, 5, 6, 7, 1, 2, 3};
  CHECK_EQ(depth_control(ds, false, false), 0x2u | 0x8u | 1u << 4 | front | 1u << 7 | 6u << 20 | 5u << 23 | 6u << 26 | 7u << 29);
  CHECK_EQ(stencil_ref_mask(ds.front), 0xFFF00F5Au);
  CHECK_EQ(stencil_ref_mask(StencilFace()), 0xFFFFFF00u);

  BlendState b;
  AlphaTest a;
  CHECK_EQ(color_control(b, a), 7u | 1u << 5 | 12u << 8);   // the copy state of the clears
  b.enable = true;
  a.enable = true;
  a.func = 4;   // GREATER
  CHECK_EQ(color_control(b, a), 4u | 1u << 3 | 12u << 8);
  BlendState logic;
  logic.logic_op = true;
  logic.rop = 6;
  logic.dither = true;
  CHECK_EQ(color_control(logic, AlphaTest()), 7u | 1u << 5 | 6u << 8 | 1u << 12);
  b.color_src = 6;    // SRC_ALPHA
  b.color_dst = 7;    // ONE_MINUS_SRC_ALPHA
  b.alpha_src = 16;   // SRC_ALPHA_SATURATE: ONE for alpha
  b.alpha_dst = 16;
  b.alpha_op = 3;     // MAX
  CHECK_EQ(blend_control(b), 6u | 7u << 8 | 1u << 16 | 3u << 21 | 1u << 24);
  b.color_src = 16;   // kept for colour
  CHECK_EQ(blend_control(b) & 0x1F, 16);

  RasterState r;
  CHECK_EQ(mode_control(r), 2u << 5 | 2u << 8 | 1u << 16);
  r.cull_back = true;
  r.front_clockwise = true;
  r.front_fill = FillMode::Lines;
  r.offset_front = r.offset_back = r.offset_para = true;
  r.line_stipple = true;
  r.provoking_last = true;
  CHECK_EQ(mode_control(r), 1u << 1 | 1u << 2 | 1u << 3 | 1u << 5 | 2u << 8 | 7u << 11 | 1u << 16 | 1u << 18 | 1u << 19);
  CHECK_EQ(half_size_field(16).value(), 8);
  CHECK_EQ(half_size_field(17).value(), 8);
  CHECK_EQ(half_size_field(131071).value(), 0xFFFF);   // 8192 - 1/16
  CHECK(!half_size_field(131072));
  CHECK_EQ(vtx_cntl(RasterState()), 1);
  RasterState d3d;
  d3d.pixel_center_ogl = false;
  CHECK_EQ(vtx_cntl(d3d), 0);

  // 2 x f against the host FPU, normal and subnormal values of both signs.
  uint32_t seed = 99;
  for (uint32_t i = 0; i < 50000; ++i) {
    seed = seed * 1103515245u + 12345u;
    uint32_t bits = seed;
    if ((bits >> 23 & 0xFF) == 0xFF) continue;
    if (i % 4 == 0) bits &= 0x807FFFFFu;   // subnormal
    const float want = float_of(bits) * 2.0f;
    uint32_t want_bits;
    memcpy(&want_bits, &want, 4);
    if (float_bits_times_two(bits) != want_bits) {
      printf("2 x 0x%x: 0x%x, expected 0x%x\n", bits, float_bits_times_two(bits), want_bits);
      ++g_failed;
      break;
    }
  }
  CHECK_EQ(float_bits_times_two(0x7F7FFFFFu), 0x7F800000u);   // overflow
  CHECK_EQ(float_bits_times_two(0xFF800000u), 0xFF800000u);
  CHECK_EQ(float_bits_times_two(0x7FC00001u), 0x7FC00001u);
  CHECK_EQ(float_bits_times_two(0x80000000u), 0x80000000u);
  CHECK_EQ(float_bits_times_two(0x00400000u), 0x00800000u);   // the largest-half subnormal becomes the smallest normal
}

DrawState sample_state() {
  DrawState s;
  s.viewport.scale[0] = bits_of(400.0f);
  s.viewport.offset[0] = bits_of(400.0f);
  s.viewport.scale[1] = bits_of(-240.0f);
  s.viewport.offset[1] = bits_of(240.0f);
  s.scissor = {0, 0, 800, 480};
  s.raster.cull_back = true;
  s.raster.offset_slope_bits = bits_of(1.5f);
  s.raster.offset_units_bits = bits_of(4.0f);
  s.raster.point_size_16ths = 64;   // 4 pixels
  s.raster.line_width_16ths = 32;
  s.depth_stencil.depth_test = s.depth_stencil.depth_write = true;
  s.depth_stencil.stencil = true;
  s.depth_stencil.front.ref = 7;
  s.alpha.ref_bits = bits_of(0.5f);
  s.blend.enable = true;
  s.blend.color_mask = 0x7;
  s.blend.constant[0] = 0x10;
  return s;
}

void test_draw_state(DmaArena& arena) {
  const DrawState s = sample_state();
  CHECK(draw_state_valid(s));
  const std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_draw_state(w, s); });
  CHECK(matches(items, 0, {R(reg::kPaClVportXscale, bits_of(400.0f)), R(reg::kPaClVportXoffset, bits_of(400.0f)), R(reg::kPaClVportYscale, bits_of(-240.0f)),
                           R(reg::kPaClVportYoffset, bits_of(240.0f)), R(reg::kPaClVportZscale, bits_of(0.5f)), R(reg::kPaClVportZoffset, bits_of(0.5f)),
                           P(0x2d)}));
  const Item& c65 = items[6];
  CHECK(c65.payload == (std::vector<uint32_t>{(0x20u + 65) * 4, bits_of(400.0f), bits_of(240.0f), bits_of(0.5f), 0, bits_of(400.0f), bits_of(-240.0f),
                                              bits_of(0.5f), 0}));
  const uint32_t one = bits_of(1.0f);
  CHECK(matches(items, 7,
                {R(reg::kPaClVteCntl, 0x43F), R(reg::kPaClClipCntl, 0), R(reg::kPaClGbVertClipAdj, one), R(reg::kPaClGbVertDiscAdj, one),
                 R(reg::kPaClGbHorzClipAdj, one), R(reg::kPaClGbHorzDiscAdj, one), R(reg::kPaScWindowScissorTl, 0),
                 R(reg::kPaScWindowScissorBr, 800u | 480u << 16), R(reg::kPaSuScModeCntl, 1u << 1 | 2u << 5 | 2u << 8 | 1u << 16),
                 R(reg::kPaSuPolyOffsetFrontScale, bits_of(3.0f)), R(reg::kPaSuPolyOffsetFrontOffset, bits_of(4.0f)),
                 R(reg::kPaSuPolyOffsetBackScale, bits_of(3.0f)), R(reg::kPaSuPolyOffsetBackOffset, bits_of(4.0f)),
                 R(reg::kPaSuPointSize, 32u | 32u << 16), R(reg::kPaSuPointMinmax, 0xFFFFu << 16), R(reg::kPaSuLineCntl, 16), R(reg::kPaSuVtxCntl, 1),
                 R(reg::kPaScLineStipple, 0xFFFF), R(reg::kRbDepthcontrol, 0x1Eu | 1u | 7u << 8), R(reg::kRbStencilrefmaskBf, 0xFFFFFF07u),
                 R(reg::kRbStencilrefmask, 0xFFFFFF07u), R(reg::kRbAlphaRef, bits_of(0.5f)), R(reg::kRbColorcontrol, 7u | 12u << 8),
                 R(reg::kRbBlendControl, 1u | 1u << 16), R(reg::kRbBlendRed, 0x10), R(reg::kRbBlendGreen, 0), R(reg::kRbBlendBlue, 0),
                 R(reg::kRbBlendAlpha, 0xFF), R(reg::kRbColorMask, 0x7)}));
  CHECK_EQ(items.size(), 36);
  // Two-sided stencil: the back face goes to _BF.
  DrawState two = s;
  two.depth_stencil.two_sided = true;
  two.depth_stencil.back.ref = 9;
  const std::vector<Item> t = run(arena, [&](StreamWriter& w) { emit_draw_state(w, two); });
  CHECK(matches(t, find_reg(t, reg::kRbStencilrefmaskBf), {R(reg::kRbStencilrefmaskBf, 0xFFFFFF09u), R(reg::kRbStencilrefmask, 0xFFFFFF07u)}));
  // Refusals.
  const auto refused = [&](const DrawState& bad) {
    CHECK(!draw_state_valid(bad));
    run(arena, [&](StreamWriter& w) { emit_draw_state(w, bad); }, false);
  };
  DrawState bad = s;
  bad.scissor = {10, 0, 5, 10};
  refused(bad);
  bad = s;
  bad.scissor.y1 = 0x8000;
  refused(bad);
  bad = s;
  bad.raster.point_size_16ths = 131072;
  refused(bad);
  bad = s;
  bad.raster.point_min_16ths = 100;
  bad.raster.point_max_16ths = 50;
  refused(bad);
  bad = s;
  bad.raster.front_fill = static_cast<FillMode>(3);
  refused(bad);
  bad = s;
  bad.depth_stencil.depth_func = 8;
  refused(bad);
  bad = s;
  bad.depth_stencil.back.zfail = 8;
  refused(bad);
  bad = s;
  bad.blend.color_src = 2;   // not a defined factor
  refused(bad);
  bad = s;
  bad.blend.alpha_op = 6;
  refused(bad);
  bad = s;
  bad.blend.color_mask = 0x10;
  refused(bad);
  bad = s;
  bad.alpha.func = 9;
  refused(bad);
}

void test_resources(DmaArena& arena) {
  const VertexBuffer vb[4] = {{0x1000, 64}, {0x2000, 128}, {0x3000, 12}, {0x4000, 4096}};
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_vertex_buffers(w, ArrayView<const VertexBuffer>(vb, 4)); });
  CHECK_EQ(items.size(), 1);
  CHECK(items[0].payload == (std::vector<uint32_t>{1u << 16 | 0x78, 0x1003, 64, 0x2003, 128, 0x3003, 12, 0x4003, 4096}));
  const VertexBuffer bad_vb[1] = {{0x1000, 6}};
  run(arena, [&](StreamWriter& w) { emit_vertex_buffers(w, ArrayView<const VertexBuffer>(bad_vb, 1)); }, false);
  run(arena, [&](StreamWriter& w) { emit_vertex_buffers(w, ArrayView<const VertexBuffer>()); }, false);
  std::vector<VertexBuffer> many(kMaxVertexStreams + 1, VertexBuffer{0x1000, 16});
  run(arena, [&](StreamWriter& w) { emit_vertex_buffers(w, ArrayView<const VertexBuffer>(many.data(), many.size())); }, false);
  many.pop_back();
  items = run(arena, [&](StreamWriter& w) { emit_vertex_buffers(w, ArrayView<const VertexBuffer>(many.data(), many.size())); });
  CHECK(items.size() == 1 && items[0].payload.size() == 1 + 2 * kMaxVertexStreams);

  uint32_t tex[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
  items = run(arena, [&](StreamWriter& w) { emit_texture_constants(w, 18, ArrayView<const uint32_t>(tex, 12)); });
  CHECK(items.size() == 1 && items[0].payload.size() == 13 && items[0].payload[0] == (1u << 16 | 108) && items[0].payload[12] == 12);
  run(arena, [&](StreamWriter& w) { emit_texture_constants(w, 19, ArrayView<const uint32_t>(tex, 12)); }, false);
  run(arena, [&](StreamWriter& w) { emit_texture_constants(w, 0, ArrayView<const uint32_t>(tex, 7)); }, false);
  run(arena, [&](StreamWriter& w) { emit_texture_constants(w, 20, ArrayView<const uint32_t>(tex, 6)); }, false);

  const uint32_t c[8] = {1, 2, 3, 4, 5, 6, 7, 8};
  items = run(arena, [&](StreamWriter& w) { emit_shader_constants(w, ShaderStage::Pixel, 1, ArrayView<const uint32_t>(c, 8)); });
  CHECK(items.size() == 1 && items[0].payload[0] == 0x484 && items[0].payload.size() == 9);
  items = run(arena, [&](StreamWriter& w) { emit_shader_constants(w, ShaderStage::Vertex, 254, ArrayView<const uint32_t>(c, 8)); });
  CHECK(items.size() == 1 && items[0].payload[0] == (0x20u + 254) * 4);
  run(arena, [&](StreamWriter& w) { emit_shader_constants(w, ShaderStage::Vertex, 255, ArrayView<const uint32_t>(c, 8)); }, false);
  run(arena, [&](StreamWriter& w) { emit_shader_constants(w, ShaderStage::Shared, 0, ArrayView<const uint32_t>(c, 4)); }, false);
  run(arena, [&](StreamWriter& w) { emit_shader_constants(w, ShaderStage::Pixel, 0, ArrayView<const uint32_t>(c, 3)); }, false);
}

void test_draws(DmaArena& arena) {
  const ChipInfo& a220 = chip_info(Model::A220);
  const ChipInfo& a200 = chip_info(Model::A200);
  DrawCall d;
  d.prim = Primitive::TriList;
  d.first = 10;
  d.count = 3;
  std::vector<Item> items = run(arena, [&](StreamWriter& w) { emit_draw(w, a220, d); });
  CHECK(matches(items, 0, {R(reg::kVgtIndxOffset, 10), R(reg::kTcCntlStatus, 1), P(0x26), R(reg::kVgtMaxVtxIndx, 0xFFFFFFFFu), R(reg::kVgtMinVtxIndx, 0),
                           P(0x22), R(reg::kUnknown2010, 0)}));
  CHECK_EQ(items.size(), 7);
  CHECK(items[5].payload == (std::vector<uint32_t>{0, 4u | 2u << 6 | 1u << 14, 3}));

  // A22x indexed with bounds and instances.
  DrawCall ix;
  ix.prim = Primitive::TriStrip;
  ix.source = IndexSource::Dma;
  ix.index_size = IndexSize::Bits32;
  ix.first = 4;
  ix.count = 6;
  ix.index_address = 0x00100000;
  ix.bounds_known = true;
  ix.min_index = 2;
  ix.max_index = 90;
  ix.num_instances = 3;
  items = run(arena, [&](StreamWriter& w) { emit_draw(w, a220, ix); });
  CHECK(matches(items, 0, {R(reg::kVgtIndxOffset, 0), R(reg::kTcCntlStatus, 1), P(0x26), R(reg::kVgtMaxVtxIndx, 90), R(reg::kVgtMinVtxIndx, 2), P(0x22),
                           R(reg::kUnknown2010, 0)}));
  CHECK(items[5].payload == (std::vector<uint32_t>{0, 6u | 1u << 11 | 1u << 14 | 3u << 24, 6, 0x00100000 + 16, 24}));

  // A20x indexed: the DMA workaround first, the count in the initiator, a wait after.
  DrawCall a = ix;
  a.num_instances = 0;
  a.bounds_known = false;
  a.index_size = IndexSize::Bits8;
  a.face_cull = FaceCull::Back;
  a.dummy_indices_address = 0x00800040;
  items = run(arena, [&](StreamWriter& w) { emit_draw(w, a200, a); });
  CHECK(matches(items, 0, {R(reg::kVgtIndxOffset, 0), R(reg::kTcCntlStatus, 1), P(0x52), P(0x34), P(0x22), P(0x26)}));
  CHECK_EQ(items.size(), 6);
  CHECK(items[2].payload == (std::vector<uint32_t>{0x5D0, 0, 0x1000, 1}));
  CHECK(items[3].payload == (std::vector<uint32_t>{0, 0x0003C004u, 0, 3, 0x00800040, 6}));
  CHECK(items[4].payload == (std::vector<uint32_t>{0, 6u | 2u << 8 | 1u << 13 | 6u << 16, 0x00100004, 6}));
  // A20x non-indexed: no workaround.
  items = run(arena, [&](StreamWriter& w) { emit_draw(w, a200, d); });
  CHECK(matches(items, 0, {R(reg::kVgtIndxOffset, 10), R(reg::kTcCntlStatus, 1), P(0x22), P(0x26)}));
  CHECK(items[2].payload == (std::vector<uint32_t>{0, 4u | 2u << 6 | 3u << 16}));

  // Splitting: a 70000-vertex strip in three chunks overlapping by two; the auto index advances.
  DrawCall strip;
  strip.prim = Primitive::TriStrip;
  strip.first = 100;
  strip.count = 70000;
  items = run(arena, [&](StreamWriter& w) { emit_draw(w, a220, strip); });
  CHECK_EQ(count_packets(items, 0x22), 3);
  std::vector<uint32_t> offsets, counts;
  for (const Item& it : items) {
    if (it.is_reg && it.reg == reg::kVgtIndxOffset) offsets.push_back(it.value);
    if (!it.is_reg && it.opcode == 0x22) counts.push_back(it.payload[2]);
  }
  CHECK(offsets == (std::vector<uint32_t>{100, 100 + 32764, 100 + 2 * 32764}));
  CHECK(counts == (std::vector<uint32_t>{32766, 32766, 70000 - 2 * 32764}));
  // An indexed line strip on A20x: the index address advances by 32765 indices per chunk.
  DrawCall ls;
  ls.prim = Primitive::LineStrip;
  ls.source = IndexSource::Dma;
  ls.count = 40000;
  ls.index_address = 0x00200000;
  ls.dummy_indices_address = 0x00800040;
  items = run(arena, [&](StreamWriter& w) { emit_draw(w, a200, ls); });
  std::vector<std::vector<uint32_t>> draws;
  for (const Item& it : items) {
    if (!it.is_reg && it.opcode == 0x22) draws.push_back(it.payload);
  }
  CHECK_EQ(draws.size(), 2);
  CHECK(draws.size() == 2 && draws[0][2] == 0x00200000 && draws[0][3] == 32766 * 2 && (draws[0][1] >> 16) == 32766);
  CHECK(draws.size() == 2 && draws[1][2] == 0x00200000 + 32765 * 2 && draws[1][3] == (40000 - 32765) * 2 && (draws[1][1] >> 16) == 40000 - 32765);
  CHECK_EQ(count_packets(items, 0x34), 2);   // a workaround before each chunk

  // Refusals.
  const auto refused = [&](const ChipInfo& chip, const DrawCall& bad) {
    CHECK(!draw_call_valid(chip, bad));
    run(arena, [&](StreamWriter& w) { emit_draw(w, chip, bad); }, false);
  };
  DrawCall bad = d;
  bad.prim = Primitive::LineLoop;
  CHECK(draw_call_valid(a220, bad));
  refused(a200, bad);
  bad = d;
  bad.prim = Primitive::TriFan;
  bad.count = 40000;
  refused(a220, bad);
  bad = d;
  bad.count = 0;
  refused(a220, bad);
  bad = d;
  bad.prim = static_cast<Primitive>(14);
  refused(a220, bad);
  bad = d;
  bad.source = IndexSource::Immediate;
  refused(a220, bad);
  bad = d;
  bad.first = 0xFFFFFFFEu;
  refused(a220, bad);
  bad = ix;
  bad.index_address = 0;
  refused(a220, bad);
  bad = ix;
  bad.index_address = 0x00100002;   // 32-bit indices on a 2-byte boundary
  refused(a220, bad);
  bad = ix;
  bad.index_address = 0xFFFFFFF0u;   // runs past 4 GiB
  refused(a220, bad);
  bad = ix;
  bad.min_index = 100;
  refused(a220, bad);
  bad = ix;
  bad.num_instances = 256;
  refused(a220, bad);
  refused(a200, ix);   // instances on A20x
  bad = a;
  bad.dummy_indices_address = 0;
  refused(a200, bad);
  bad = a;
  bad.face_cull = static_cast<FaceCull>(4);
  refused(a200, bad);

  // Memory failure at every allocation.
  const uint64_t heap = arena.live_heap_allocations();
  bool done = false;
  for (uint32_t n = 0; n < 64 && !done; ++n) {
    List<uint32_t> out(arena);
    StreamWriter w(Generation::A2xx, out);
    arena.fail_after(n);
    emit_draw_state(w, sample_state());
    emit_draw(w, a200, ls);
    arena.clear_failures();
    done = w.ok();
    if (!done) CHECK(w.error() == WriterError::OutOfMemory);
  }
  CHECK(done);
  CHECK_EQ(arena.live_heap_allocations(), heap);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_encoders();
  test_draw_state(arena);
  test_resources(arena);
  test_draws(arena);
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxDrawTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxDrawTest: all passed\n");
  return 0;
}
