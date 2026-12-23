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

// The Gen2 3D engine (docs/Hardware/Intel/Gen3.Gen2Render.md, G1 to G6): every packet dword by dword against the bit positions of the
// document (written here as literal shifts, not through the generated constants), every refusal with nothing written, the i830 buffer
// info alignment, the LOD rules per chip, the invariant state and the per-draw order of section 6, the OpenGL texture environment run on
// the blend stage model against the formulas of the extension, and the textured copy of section 7 and the diffuse fill drawn by the
// model of tests/FakeIntelGen3Gen2Pipe.hpp and compared with what the blitter would produce (a byte copy of the rectangle).
#include <math.h>
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeIntelGen3Gen2Pipe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Gen2Render.hpp"

using namespace hardware;
using namespace hardware::intel_gen3;
using intel_mem::IntelMemCommandWriter;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

Chip chip_of(uint16_t id) {
  Chip c;
  if (!identify(id, &c)) printf("no chip %04x\n", id);
  return c;
}
const Chip kI830 = chip_of(0x3577), k845 = chip_of(0x2562), k855 = chip_of(0x3582), k854 = chip_of(0x358e), k865 = chip_of(0x2572);
const Chip k915 = chip_of(0x2582), k945 = chip_of(0x2772);

struct Batch {
  uint32_t space[8192] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> out;
    for (uint32_t d : w.written()) out.push_back(d);
    return out;
  }
};

uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}

RenderBuffer buffer(uint64_t address, uint32_t pitch, uint32_t width, uint32_t height, Tiling tiling = Tiling::None) {
  RenderBuffer b;
  b.address = address;
  b.pitch = pitch;
  b.width = width;
  b.height = height;
  b.bytes = uint64_t{pitch} * height;
  b.tiling = tiling;
  return b;
}

uint32_t g_rng = 0x1234567u;
uint32_t rnd() {
  g_rng ^= g_rng << 13;
  g_rng ^= g_rng >> 17;
  g_rng ^= g_rng << 5;
  return g_rng;
}

// ---- G1: buffers ----

void test_buffers() {
  {
    Batch b;
    CHECK(gen2::emit_buffer_info(k845, b.w, BufferId::Color, buffer(0x10000, 1024, 256, 256), 4) == Status::Ok);
    CHECK(b.words() == std::vector<uint32_t>({0x7d8e0001, (3u << 24) | 1024, 0x10000}));
  }
  {
    Batch b;
    RenderBuffer x = buffer(0x20000, 2048, 512, 64, Tiling::X);
    x.use_fence = true;
    CHECK(gen2::emit_buffer_info(k865, b.w, BufferId::Depth, x, 4) == Status::Ok);
    CHECK(b.words() == std::vector<uint32_t>({0x7d8e0001, (7u << 24) | (1u << 23) | (1u << 22) | 2048, 0x20000}));
    Batch y;
    CHECK(gen2::emit_buffer_info(k865, y.w, BufferId::Color, buffer(0x20000, 2048, 512, 64, Tiling::Y), 4) == Status::Ok);
    CHECK(y.words()[1] == ((3u << 24) | (1u << 22) | (1u << 21) | 2048));
  }
  // i830: the packet starts on an 8-dword boundary (8); the 845G needs nothing.
  for (uint32_t lead = 0; lead < 16; ++lead) {
    Batch b, c;
    for (uint32_t i = 0; i < lead; ++i) {
      CHECK(b.w.emit(0u));
      CHECK(c.w.emit(0u));
    }
    CHECK(gen2::emit_buffer_info(kI830, b.w, BufferId::Color, buffer(0x10000, 1024, 256, 256), 4) == Status::Ok);
    const uint32_t pad = (8 - lead % 8) % 8;
    CHECK(b.w.count() == lead + pad + 3);
    CHECK(b.space[lead + pad] == 0x7d8e0001);
    CHECK(gen2::buffer_info_padding(kI830, lead) == pad);
    CHECK(gen2::buffer_info_padding(k845, lead) == 0);
    CHECK(gen2::emit_buffer_info(k845, c.w, BufferId::Color, buffer(0x10000, 1024, 256, 256), 4) == Status::Ok);
    CHECK(c.w.count() == lead + 3);
  }
  // Refusals, nothing written.
  struct Bad {
    Chip chip;
    RenderBuffer buf;
    uint32_t cpp;
    BufferId id;
    Status expect;
  };
  RenderBuffer fence_untiled = buffer(0x10000, 1024, 256, 256);
  fence_untiled.use_fence = true;
  RenderBuffer short_bytes = buffer(0x10000, 1024, 256, 256);
  short_bytes.bytes -= 1;
  const Bad bad[] = {
      {k915, buffer(0x10000, 1024, 256, 256), 4, BufferId::Color, Status::Unsupported},          // Gen3: its own packets
      {k855, buffer(0, 2048, 512, 64, Tiling::Y), 4, BufferId::Color, Status::Unsupported},      // 85x: no Y render targets
      {k854, buffer(0, 2048, 512, 64, Tiling::Y), 4, BufferId::Depth, Status::Unsupported},
      {k845, buffer(0x10000, 16384, 2048, 4), 4, BufferId::Color, Status::BadArgument},         // pitch above 8192
      {k845, buffer(0x10000, 8192, 2049, 4), 2, BufferId::Color, Status::BadArgument},          // wider than 2048
      {k845, buffer(0x10000, 1022, 255, 4), 4, BufferId::Color, Status::BadArgument},           // pitch not a multiple of 4 / too small
      {k845, buffer(0x10002, 1024, 256, 4), 4, BufferId::Color, Status::BadArgument},           // address not dword aligned
      {k845, buffer(0xFFFFF000ull, 4096, 1024, 2), 4, BufferId::Color, Status::BadArgument},    // past 4 GiB
      {k845, short_bytes, 4, BufferId::Color, Status::BadArgument},
      {k845, fence_untiled, 4, BufferId::Color, Status::BadArgument},
      {k845, buffer(0, 1536, 384, 64, Tiling::X), 4, BufferId::Color, Status::BadArgument},     // tiled pitch not a power of two
      {k845, buffer(0x10000, 1024, 256, 256), 3, BufferId::Color, Status::BadArgument},
      {k845, buffer(0x10000, 1024, 256, 256), 4, BufferId::Auxiliary, Status::BadArgument},
  };
  for (const Bad& t : bad) {
    Batch b;
    CHECK(gen2::emit_buffer_info(t.chip, b.w, t.id, t.buf, t.cpp) == t.expect);
    CHECK(b.w.count() == 0);
  }
  {   // A full batch: nothing written, also with the i830 padding.
    uint32_t space[5] = {};
    IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
    CHECK(w.emit(0u));
    CHECK(gen2::emit_buffer_info(kI830, w, BufferId::Color, buffer(0x10000, 1024, 256, 256), 4) == Status::NoSpace);
    CHECK(w.count() == 1);
  }
  // Destination variables (4.7).
  {
    Batch b;
    gen2::DestinationVariables v;
    v.color = gen2::ColorFormat::Rgb565;
    v.depth = gen2::DepthFormat::Fixed16;
    v.depth_is_w = true;
    CHECK(gen2::emit_destination_variables(b.w, v) == Status::Ok);
    CHECK(b.words() == std::vector<uint32_t>({0x7d850000, (8u << 20) | (8u << 16) | (2u << 8) | (1u << 6) | (0u << 2)}));
    Batch c;
    v = gen2::DestinationVariables{};
    v.color = gen2::ColorFormat::Argb1555;
    v.horizontal_bias = 3;
    v.vertical_bias = 15;
    v.vertical_line_stride = v.vertical_line_offset = true;
    CHECK(gen2::emit_destination_variables(c.w, v) == Status::Ok);
    CHECK(c.words()[1] == ((3u << 20) | (15u << 16) | (9u << 8) | (2u << 2) | 3u));
    const uint8_t bad_color[] = {4, 5, 6, 7, 10, 15};
    for (uint8_t f : bad_color) {
      Batch d;
      v = gen2::DestinationVariables{};
      v.color = static_cast<gen2::ColorFormat>(f);
      CHECK(gen2::emit_destination_variables(d.w, v) == Status::BadArgument);
      CHECK(d.w.count() == 0);
    }
    Batch e;
    v = gen2::DestinationVariables{};
    v.depth = static_cast<gen2::DepthFormat>(1);   // 16-bit float exists on Gen3 only
    CHECK(gen2::emit_destination_variables(e.w, v) == Status::BadArgument);
    v = gen2::DestinationVariables{};
    v.horizontal_bias = 16;
    CHECK(gen2::emit_destination_variables(e.w, v) == Status::BadArgument);
    v = gen2::DestinationVariables{};
    v.vertical_line_offset = true;
    CHECK(gen2::emit_destination_variables(e.w, v) == Status::BadArgument);
    CHECK(e.w.count() == 0);
  }
  // Drawing rectangle behind the flush (8).
  {
    Batch b;
    DrawingRectangle r;
    r.xmin = 1;
    r.ymin = 2;
    r.xmax = 100;
    r.ymax = 200;
    r.origin_x = 1;
    r.origin_y = 2;
    CHECK(gen2::emit_drawing_rectangle_change(b.w, r, true) == Status::Ok);
    CHECK(b.words() == std::vector<uint32_t>({0x02000004, 0x7d800003, 0, (2u << 16) | 1, (200u << 16) | 100, (2u << 16) | 1}));
    Batch c;
    CHECK(gen2::emit_drawing_rectangle_change(c.w, r, false) == Status::Ok);
    CHECK(c.w.count() == 5);
    r.xmax = 2048;
    Batch d;
    CHECK(gen2::emit_drawing_rectangle_change(d.w, r, true) == Status::BadArgument);
    CHECK(d.w.count() == 0);
  }
}

// ---- G6: modes and enables ----

void test_modes() {
  Batch b;
  CHECK(gen2::emit_modes1(b.w, BlendFunc::ReverseSubtract, BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha) == Status::Ok);
  CHECK(gen2::emit_modes2(b.w, 0x5a, CompareFunc::GreaterEqual, 0x80) == Status::Ok);
  gen2::ShadeModes shade;
  shade.flat_alpha = shade.flat_color = true;
  CHECK(gen2::emit_modes3(b.w, CompareFunc::LessEqual, shade, CullMode::CounterClockwise) == Status::Ok);
  CHECK(gen2::emit_modes4(b.w, LogicOp::Xor, 0x0f, 0xf0) == Status::Ok);
  gen2::Modes5 m5;
  m5.flush_render_cache = m5.flush_texture_cache = true;
  m5.set_sprite_point = m5.sprite_point = true;
  CHECK(gen2::emit_modes5(b.w, m5) == Status::Ok);
  const std::vector<uint32_t> expected = {
      0x68000000 | (1u << 21) | (2u << 16) | (1u << 11) | (5u << 6) | (1u << 5) | 6u,
      0x6f000000 | (1u << 22) | (0x5au << 14) | (1u << 13) | (7u << 9) | (1u << 8) | 0x80,
      0x62000000 | (1u << 20) | (4u << 16) | (1u << 11) | (1u << 10) | (1u << 9) | (1u << 7) | (1u << 5) | (1u << 4) | (1u << 3) | 3u,
      0x76000000 | (1u << 23) | (6u << 18) | (1u << 17) | (0x0fu << 8) | (1u << 16) | 0xf0,
      0x6c000000 | (1u << 23) | (1u << 22) | (1u << 18) | (1u << 16),
  };
  CHECK(b.words() == expected);

  Batch e;
  gen2::Enables1 e1;
  e1.logic_op = e1.stencil_test = e1.fog = e1.depth_test = true;
  CHECK(gen2::emit_enables1(e.w, e1) == Status::Ok);
  gen2::Enables2 e2;
  e2.stencil_write = true;
  e2.texture_cache = false;
  e2.dither = true;
  e2.depth_write = true;
  e2.write_disable_alpha = e2.write_disable_green = true;
  CHECK(gen2::emit_enables2(e.w, e2) == Status::Ok);
  CHECK(e.words() == std::vector<uint32_t>({
                         0x63000000 | (3u << 22) | (3u << 20) | (2u << 10) | (2u << 8) | (3u << 6) | (2u << 4) | (2u << 2) | 3u,
                         0x64000000 | (3u << 20) | (2u << 16) | (1u << 10) | (1u << 7) | (1u << 5) | (3u << 8) | (3u << 2) | 3u,
                     }));

  Batch s;
  gen2::StencilTest st;
  st.fail = StencilOp::Replace;
  st.depth_fail = StencilOp::DecrementWrap;
  st.pass = StencilOp::Invert;
  st.func = CompareFunc::NotEqual;
  st.reference = 0x42;
  CHECK(gen2::emit_stencil_test(s.w, st) == Status::Ok);
  IndependentAlpha ia;
  ia.enable = true;
  ia.func = BlendFunc::Max;
  ia.src = BlendFactor::DstAlpha;
  ia.dst = BlendFactor::ConstAlpha;
  CHECK(gen2::emit_independent_alpha_blend(s.w, ia) == Status::Ok);
  gen2::RasterRules rr;
  rr.line_strip = 0;
  rr.triangle_fan = 1;
  rr.triangle_strip = 2;
  CHECK(gen2::emit_raster_rules(s.w, rr) == Status::Ok);
  CHECK(gen2::emit_antialiasing(s.w, 3, 0, true) == Status::Ok);
  CHECK(s.words() == std::vector<uint32_t>({
                         0x69000000 | (1u << 23) | (2u << 20) | (6u << 17) | (7u << 14) | (1u << 13) | (6u << 9) | (1u << 8) | 0x42,
                         0x6b000000 | (3u << 22) | (1u << 21) | (4u << 16) | (1u << 11) | (7u << 6) | (1u << 5) | 0xe,
                         0x67000000 | (1u << 15) | (1u << 13) | (1u << 8) | (0u << 6) | (1u << 5) | (1u << 3) | (1u << 2) | 2u,
                         0x66000000 | (1u << 16) | (3u << 14) | (1u << 8) | (0u << 6) | 3u,
                     }));

  // Refusals.
  Batch r;
  CHECK(gen2::emit_modes1(r.w, static_cast<BlendFunc>(5), BlendFactor::One, BlendFactor::Zero) == Status::BadArgument);
  CHECK(gen2::emit_modes1(r.w, BlendFunc::Add, static_cast<BlendFactor>(0), BlendFactor::Zero) == Status::BadArgument);
  CHECK(gen2::emit_modes2(r.w, 0, static_cast<CompareFunc>(8), 0) == Status::BadArgument);
  CHECK(gen2::emit_modes3(r.w, CompareFunc::Less, shade, static_cast<CullMode>(4)) == Status::BadArgument);
  CHECK(gen2::emit_modes4(r.w, static_cast<LogicOp>(16), 0, 0) == Status::BadArgument);
  st.pass = static_cast<StencilOp>(8);
  CHECK(gen2::emit_stencil_test(r.w, st) == Status::BadArgument);
  ia.dst = static_cast<BlendFactor>(16);
  CHECK(gen2::emit_independent_alpha_blend(r.w, ia) == Status::BadArgument);
  rr.triangle_fan = 3;
  CHECK(gen2::emit_raster_rules(r.w, rr) == Status::BadArgument);
  CHECK(gen2::emit_antialiasing(r.w, 4, 0, false) == Status::BadArgument);
  CHECK(r.w.count() == 0);

  // Fog (4.8), transform and W state (4.9), factors.
  Batch f;
  CHECK(gen2::emit_fog_mode(f.w, FogFunction::PixelLinear, true, 0x2000, 0x10000, 0x8000) == Status::Ok);
  CHECK(gen2::emit_vertex_transform_disabled(f.w) == Status::Ok);
  CHECK(gen2::emit_w_state(f.w, 1.0f) == Status::Ok);
  CHECK(gen2::emit_color_factor(f.w, 0x11223344) == Status::Ok);
  CHECK(gen2::emit_stage_color_factor(f.w, 3, 0x55667788) == Status::Ok);
  CHECK(f.words() == std::vector<uint32_t>({0x7d890002, (1u << 31) | (3u << 28) | (1u << 27) | (1u << 25) | (1u << 24) | (1u << 23) | (0x2000u << 4),
                                            0x10000, 0x8000, 0x7d8b0000, (1u << 31) | (1u << 29), 0x7d8d0001, 8, 0x3f800000, 0x7d010000,
                                            0x11223344, 0x7d930000, 0x55667788}));
  Batch g;
  CHECK(gen2::emit_fog_mode(g.w, FogFunction::PerVertex, false, 0x10000, 0, 0) == Status::BadArgument);
  CHECK(gen2::emit_fog_mode(g.w, FogFunction::PerVertex, false, 0, 0x80000000u, 0) == Status::BadArgument);
  CHECK(gen2::emit_fog_mode(g.w, FogFunction::PerVertex, false, 0, 0, 0x80000000u) == Status::BadArgument);
  CHECK(gen2::emit_fog_mode(g.w, static_cast<FogFunction>(4), false, 0, 0, 0) == Status::BadArgument);
  CHECK(gen2::emit_w_state(g.w, NAN) == Status::BadArgument);
  CHECK(gen2::emit_stage_color_factor(g.w, 4, 0) == Status::BadArgument);
  CHECK(g.w.count() == 0);
}

// ---- G6: vertex format and immediate 1 ----

void test_vertex_and_immediate1() {
  gen2::VertexFormat f;
  f.position = PositionFormat::Xyzw;
  f.point_width = f.diffuse = f.specular_fog = true;
  f.coord_sets = 3;
  f.coords[0] = gen2::CoordFormat::Float2;
  f.coords[1] = gen2::CoordFormat::Float3;
  f.coords[2] = gen2::CoordFormat::Float1;
  CHECK(gen2::vertex_format_valid(f));
  CHECK(gen2::vertex_dwords(f) == 4 + 1 + 1 + 1 + 2 + 3 + 1);
  CHECK(gen2::vft0_word(f) == (0x65000000u | (1u << 12) | (3u << 8) | (1u << 7) | (1u << 6) | (2u << 1)));
  CHECK(gen2::vft1_word(f) == (0x6a000000u | (0u << 0) | (1u << 2) | (3u << 4)));
  gen2::Vertex v;
  v.x = 1;
  v.y = 2;
  v.z = 0.5f;
  v.w = 0.25f;
  v.point_width = 3;
  v.diffuse = 0x80112233;
  v.specular = 0xAA445566;   // the high byte is the fog factor's
  v.fog = 0x7f;
  v.coords[0][0] = 0.1f;
  v.coords[0][1] = 0.2f;
  v.coords[1][0] = 1.1f;
  v.coords[1][1] = 1.2f;
  v.coords[1][2] = 1.3f;
  v.coords[2][0] = 2.1f;
  uint32_t out[16] = {};
  CHECK(gen2::pack_vertex(f, v, ArrayView<uint32_t>(out)));
  const uint32_t expected[13] = {fbits(1), fbits(2), fbits(0.5f), fbits(0.25f), fbits(3), 0x80112233, 0x7f445566,
                                 fbits(0.1f), fbits(0.2f), fbits(1.1f), fbits(1.2f), fbits(1.3f), fbits(2.1f)};
  CHECK(memcmp(out, expected, sizeof(expected)) == 0);
  CHECK(!gen2::pack_vertex(f, v, ArrayView<uint32_t>(out, 12)));   // too small
  gen2::VertexFormat xyw;
  xyw.position = PositionFormat::Xyw;
  uint32_t o3[3] = {};
  CHECK(gen2::pack_vertex(xyw, v, ArrayView<uint32_t>(o3)) && o3[2] == fbits(0.25f));
  gen2::VertexFormat bad = f;
  bad.coord_sets = 5;
  CHECK(!gen2::vertex_format_valid(bad) && gen2::vertex_dwords(bad) == 0);
  bad = f;
  bad.position = static_cast<PositionFormat>(0);
  CHECK(!gen2::vertex_format_valid(bad));
  Batch vb;
  CHECK(gen2::emit_vertex_format(vb.w, bad) == Status::BadArgument && vb.w.count() == 0);
  CHECK(gen2::emit_vertex_format(vb.w, f) == Status::Ok && vb.words() == std::vector<uint32_t>({gen2::vft0_word(f), gen2::vft1_word(f)}));

  // S2, S3, S8.
  CHECK(gen2::s2_word(2) == (2u << 12));
  gen2::S3State s3;
  s3.point_width = 4.0f;
  s3.line_width = 2.0f;   // field 4
  s3.shade.flat_fog = s3.shade.flat_specular = true;
  s3.cull = CullMode::Clockwise;
  s3.specular_add = s3.fog = s3.local_depth_bias = s3.sprite_points = s3.antialiasing = true;
  CHECK(gen2::s3_word(s3, f) == ((4u << 23) | (4u << 19) | (1u << 17) | (1u << 16) | (2u << 13) | (1u << 12) | (1u << 11) | (1u << 10) |
                                 (2u << 6) | (1u << 5) | (1u << 4) | (1u << 3) | (1u << 1) | 1u));
  gen2::S8State s8;
  s8.alpha_test = true;
  s8.alpha_func = CompareFunc::Greater;
  s8.alpha_reference = 0x99;
  s8.depth_test = true;
  s8.depth_func = CompareFunc::Equal;
  s8.blend = true;
  s8.blend_func = BlendFunc::Min;
  s8.src = BlendFactor::DstColor;
  s8.dst = BlendFactor::InvConstColor;
  s8.depth_write = true;
  s8.color_write = false;
  uint32_t w8 = 0;
  CHECK(gen2::s8_word(s8, &w8));
  CHECK(w8 == ((1u << 31) | (5u << 28) | (0x99u << 20) | (1u << 19) | (3u << 16) | (1u << 15) | (3u << 12) | (9u << 8) | (0xdu << 4) |
               (1u << 3)));
  s8.dst = static_cast<BlendFactor>(0);
  CHECK(!gen2::s8_word(s8, &w8));

  Batch b;
  gen2::Immediate1 imm;
  imm.has_s2 = imm.has_s3 = imm.has_s7 = imm.has_s8 = true;
  imm.s2 = 0x1000;
  imm.s3 = 0x2000;
  imm.s7 = 1;
  imm.s8 = 0x4;
  CHECK(gen2::emit_load_state_immediate1(b.w, imm) == Status::Ok);
  CHECK(b.words() == std::vector<uint32_t>({0x7d040000 | (1u << 6) | (1u << 7) | (1u << 11) | (1u << 12) | 3u, 0x1000, 0x2000, 1, 0x4}));
  Batch c;
  gen2::Immediate1 one;
  one.has_s8 = true;
  one.s8 = 4;
  CHECK(gen2::emit_load_state_immediate1(c.w, one) == Status::Ok && c.words() == std::vector<uint32_t>({0x7d041000, 4}));
  Batch d;
  CHECK(gen2::emit_load_state_immediate1(d.w, gen2::Immediate1{}) == Status::BadArgument);
  imm.s7 = 2;
  CHECK(gen2::emit_load_state_immediate1(d.w, imm) == Status::BadArgument);
  CHECK(d.w.count() == 0);
}

// ---- G5: blend stages ----

void test_blend_packets() {
  gen2::BlendStage s;
  s.color.op = gen2::BlendOp::Blend;
  s.color.arg0 = {gen2::BlendSource::StageFactor, true, true};
  s.color.arg1 = {gen2::BlendSource::Texel2, false, false};
  s.color.arg2 = {gen2::BlendSource::Current, true, false};
  s.color.scale = 2;
  s.alpha.op = gen2::BlendOp::Modulate;
  s.alpha.arg1 = {gen2::BlendSource::Diffuse, false, false};
  s.alpha.arg2 = {gen2::BlendSource::Accumulator, false, false};
  s.alpha.accumulate = true;
  s.last = true;
  Batch b;
  CHECK(gen2::emit_blend_stage(b.w, 2, s) == Status::Ok);
  auto op = [](uint32_t stage, uint32_t pipe, uint32_t acc, uint32_t scale, uint32_t last, uint32_t code) {
    return 0x6d000000u | (stage << 20) | (pipe << 18) | (1u << 17) | (acc << 15) | (1u << 12) | (scale << 9) | (1u << 8) | (last << 7) | code;
  };
  auto arg = [](uint32_t stage, uint32_t pipe, uint32_t slot, uint32_t repl, uint32_t inv, uint32_t src) {
    return 0x6e000000u | (stage << 20) | (pipe << 18) | (slot << 15) | (1u << 6) | (repl << 5) | (inv << 4) | src;
  };
  CHECK(b.words() == std::vector<uint32_t>({op(2, 0, 0, 2, 1, 8), arg(2, 0, 0, 1, 1, 0xe), arg(2, 0, 1, 0, 0, 8), arg(2, 0, 2, 0, 1, 5),
                                            op(2, 1, 1, 0, 1, 3), arg(2, 1, 1, 0, 0, 3), arg(2, 1, 2, 0, 0, 2)}));
  // Arg1 reads ARG1 only, Arg2 ARG2 only.
  Batch c;
  gen2::BlendPipe p;
  p.op = gen2::BlendOp::Arg2;
  p.arg2.source = gen2::BlendSource::Specular;
  CHECK(gen2::emit_blend_pipe(c.w, 1, gen2::Pipe::Kill, p, false) == Status::Ok);
  CHECK(c.words() == std::vector<uint32_t>({op(1, 2, 0, 0, 0, 2), arg(1, 2, 2, 0, 0, 4)}));
  // Refusals.
  Batch r;
  const gen2::BlendOp named[] = {gen2::BlendOp::BlendAndAdd, gen2::BlendOp::ModulateAndAdd, gen2::BlendOp::Modulate2xAndAdd,
                                 gen2::BlendOp::Modulate4xAndAdd};
  for (gen2::BlendOp o : named) {
    gen2::BlendStage n = gen2::diffuse_stage();
    n.color.op = o;
    CHECK(gen2::emit_blend_stage(r.w, 0, n) == Status::Unsupported);
    uint32_t c1, a1;
    CHECK(gen2::blend_stage_words(n, &c1, &a1) == Status::Unsupported);
  }
  gen2::BlendStage n = gen2::diffuse_stage();
  CHECK(gen2::emit_blend_stage(r.w, 4, n) == Status::BadArgument);
  n.alpha.scale = 3;
  CHECK(gen2::emit_blend_stage(r.w, 0, n) == Status::BadArgument);
  n = gen2::diffuse_stage();
  n.alpha.arg1.source = static_cast<gen2::BlendSource>(0xa);
  CHECK(gen2::emit_blend_stage(r.w, 0, n) == Status::BadArgument);
  p.op = gen2::BlendOp::Modulate;
  CHECK(gen2::emit_blend_pipe(r.w, 0, gen2::Pipe::Kill, p, false) == Status::BadArgument);
  CHECK(r.w.count() == 0);

  // Compact words (4.3).
  gen2::BlendStage k;
  k.color.op = gen2::BlendOp::Modulate;
  k.color.arg1 = {gen2::BlendSource::Texel1, true, true};
  k.color.arg2 = {gen2::BlendSource::Factor, true, false};
  k.color.scale = 1;
  k.alpha.op = gen2::BlendOp::Subtract;
  k.alpha.arg1 = {gen2::BlendSource::Texel3, true, false};
  k.alpha.arg2 = {gen2::BlendSource::One, false, false};
  k.alpha.accumulate = true;
  k.last = true;
  uint32_t tbc = 0, tba = 0;
  CHECK(gen2::blend_stage_words(k, &tbc, &tba) == Status::Ok);
  CHECK(tbc == ((1u << 31) | (1u << 29) | (3u << 25) | (1u << 16) | (1u << 12) | (1u << 11) | (1u << 10) | (7u << 6)));
  CHECK(tba == ((0xau << 25) | (1u << 24) | (0u << 12) | (1u << 10) | (9u << 6)));
  k.color.arg1.source = gen2::BlendSource::Current;   // not a documented compact select
  CHECK(gen2::blend_stage_words(k, &tbc, &tba) == Status::Unsupported);
  k.color.arg1.source = gen2::BlendSource::Texel1;
  k.alpha.arg1.replicate_alpha = true;                // TBnA has no replicate bits
  CHECK(gen2::blend_stage_words(k, &tbc, &tba) == Status::Unsupported);
  k.alpha.arg1.replicate_alpha = false;
  k.color.op = gen2::BlendOp::Blend;                  // argument 3/0 has no select position
  CHECK(gen2::blend_stage_words(k, &tbc, &tba) == Status::Unsupported);
  k.color.op = gen2::BlendOp::Arg1;
  k.color.scale = 3;
  CHECK(gen2::blend_stage_words(k, &tbc, &tba) == Status::BadArgument);
}

// The OpenGL combiner (ARB_texture_env_combine) for one channel: a[i] are the arguments after their operands.
float gl_combine(gen2::TexEnvMode m, const float (&a)[3], float dot) {
  switch (m) {
    case gen2::TexEnvMode::Replace: return a[0];
    case gen2::TexEnvMode::Modulate: return a[0] * a[1];
    case gen2::TexEnvMode::Add: return a[0] + a[1];
    case gen2::TexEnvMode::AddSigned: return a[0] + a[1] - 0.5f;
    case gen2::TexEnvMode::Interpolate: return a[0] * a[2] + a[1] * (1.0f - a[2]);
    case gen2::TexEnvMode::Subtract: return a[0] - a[1];
    default: return dot;
  }
}

fake_gen2::Color gl_source(gen2::TexEnvSource s, uint32_t unit, bool first, const fake_gen2::Color& diffuse,
                           const fake_gen2::Color& previous, const fake_gen2::Color (&tex)[4], const fake_gen2::Color& constant,
                           uint8_t alpha_one) {
  fake_gen2::Color c;
  int t = -1;
  switch (s) {
    case gen2::TexEnvSource::Texture: t = static_cast<int>(unit); break;
    case gen2::TexEnvSource::Texture0: t = 0; break;
    case gen2::TexEnvSource::Texture1: t = 1; break;
    case gen2::TexEnvSource::Texture2: t = 2; break;
    case gen2::TexEnvSource::Texture3: t = 3; break;
    case gen2::TexEnvSource::Constant: c = constant; break;
    case gen2::TexEnvSource::PrimaryColor: c = diffuse; break;
    case gen2::TexEnvSource::Previous: c = first ? diffuse : previous; break;
  }
  if (t >= 0) {
    c = tex[t];
    if (alpha_one & (1u << t)) c.a = 1.0f;
  }
  return c;
}

float gl_operand(const fake_gen2::Color& c, gen2::TexEnvOperand o, int ch) {
  const float colour = ch == 0 ? c.r : ch == 1 ? c.g : ch == 2 ? c.b : c.a;
  switch (o) {
    case gen2::TexEnvOperand::SrcColor: return colour;
    case gen2::TexEnvOperand::OneMinusSrcColor: return 1.0f - colour;
    case gen2::TexEnvOperand::SrcAlpha: return c.a;
    case gen2::TexEnvOperand::OneMinusSrcAlpha: return 1.0f - c.a;
  }
  return 0;
}

float clamp01(float x) { return x < 0 ? 0 : x > 1 ? 1 : x; }

void test_texenv() {
  using gen2::TexEnvMode;
  using gen2::TexEnvOperand;
  using gen2::TexEnvSource;
  uint32_t runs = 0;
  for (uint32_t iter = 0; iter < 3000; ++iter) {
    gen2::TexEnvCombine env;
    env.rgb = static_cast<TexEnvMode>(rnd() % 8);
    env.alpha = static_cast<TexEnvMode>(rnd() % 6);
    for (int i = 0; i < 3; ++i) {
      env.rgb_source[i] = static_cast<TexEnvSource>(rnd() % 8);
      env.rgb_operand[i] = static_cast<TexEnvOperand>(rnd() % 4);
      env.alpha_source[i] = static_cast<TexEnvSource>(rnd() % 8);
      env.alpha_operand[i] = static_cast<TexEnvOperand>(2 + rnd() % 2);
    }
    const uint32_t scales[3] = {1, 2, 4};
    env.rgb_scale = scales[rnd() % 3];
    env.alpha_scale = scales[rnd() % 3];
    env.constant_argb = rnd();
    const uint32_t unit = rnd() % 4;
    const bool first = (rnd() & 1) != 0;
    const uint8_t alpha_one = static_cast<uint8_t>(rnd() & 0xf);
    gen2::TexEnvStage st;
    bool forced = false;
    for (int i = 0; i < 2; ++i) {
      const int t = env.rgb_source[i] == TexEnvSource::Texture ? static_cast<int>(unit)
                    : env.rgb_source[i] >= TexEnvSource::Texture0 && env.rgb_source[i] <= TexEnvSource::Texture3
                        ? static_cast<int>(env.rgb_source[i]) - static_cast<int>(TexEnvSource::Texture0)
                        : -1;
      forced |= t >= 0 && (alpha_one & (1u << t)) && (env.rgb_operand[i] == TexEnvOperand::SrcColor || env.rgb_operand[i] == TexEnvOperand::OneMinusSrcColor);
    }
    if (env.rgb == TexEnvMode::Dot3Rgba && forced) {
      CHECK(gen2::texenv_stage(env, unit, first, true, alpha_one, &st) == Status::Unsupported);
      continue;
    }
    CHECK(gen2::texenv_stage(env, unit, first, true, alpha_one, &st) == Status::Ok);

    // Run the stage on the model: a previous stage (stage 0) writes the "previous" colour from the factor, then this stage at index 1.
    fake_gen2::Gen2Pipe pipe(64);
    Batch b;
    const uint32_t prev_argb = rnd();
    gen2::BlendStage s0;
    s0.color.op = gen2::BlendOp::Arg1;
    s0.color.arg1.source = gen2::BlendSource::Factor;
    s0.alpha = s0.color;
    const uint32_t index = first ? 0 : 1;
    if (!first) CHECK(gen2::emit_blend_stage(b.w, 0, s0) == Status::Ok);
    CHECK(gen2::emit_color_factor(b.w, st.needs_half_factor ? 0x80808080u : prev_argb) == Status::Ok);
    CHECK(gen2::emit_stage_color_factor(b.w, index, env.constant_argb) == Status::Ok);
    CHECK(gen2::emit_blend_stage(b.w, index, st.stage) == Status::Ok);
    pipe.run(b.words());
    CHECK(!pipe.error);
    if (st.needs_half_factor && !first) continue;   // the previous colour came from the factor, which DOT3_RGBA needs at 0.5
    const fake_gen2::Color diffuse = fake_gen2::unpack_argb(rnd());
    fake_gen2::Color tex[4];
    for (auto& t : tex) t = fake_gen2::unpack_argb(rnd());
    fake_gen2::Color sampled[4];
    for (int t = 0; t < 4; ++t) {
      sampled[t] = tex[t];
      // The driver replaced a forced-one alpha by ONE; the model's texel keeps whatever the twin format returns.
    }
    const fake_gen2::Color got = pipe.shade(diffuse, sampled);
    CHECK(!pipe.error);
    const fake_gen2::Color previous = fake_gen2::unpack_argb(prev_argb), constant = fake_gen2::unpack_argb(env.constant_argb);
    // Reference.
    fake_gen2::Color src_rgb[3], src_a[3];
    for (int i = 0; i < 3; ++i) {
      src_rgb[i] = gl_source(env.rgb_source[i], unit, first, diffuse, previous, tex, constant, alpha_one);
      src_a[i] = gl_source(env.alpha_source[i], unit, first, diffuse, previous, tex, constant, alpha_one);
    }
    float dot = 0;
    for (int ch = 0; ch < 3; ++ch)
      dot += (gl_operand(src_rgb[0], env.rgb_operand[0], ch) - 0.5f) * (gl_operand(src_rgb[1], env.rgb_operand[1], ch) - 0.5f);
    dot *= 4.0f;
    float want[4];
    for (int ch = 0; ch < 3; ++ch) {
      const float a[3] = {gl_operand(src_rgb[0], env.rgb_operand[0], ch), gl_operand(src_rgb[1], env.rgb_operand[1], ch),
                          gl_operand(src_rgb[2], env.rgb_operand[2], ch)};
      float d = dot;
      if (env.rgb == TexEnvMode::Dot3Rgba) {   // DOT4: the hardware sum includes alpha (4.4)
        d = dot + 4.0f * (gl_operand(src_rgb[0], env.rgb_operand[0], 3) - 0.5f) * (gl_operand(src_rgb[1], env.rgb_operand[1], 3) - 0.5f);
      }
      want[ch] = clamp01(gl_combine(env.rgb, a, d) * static_cast<float>(env.rgb_scale));
    }
    const float aa[3] = {gl_operand(src_a[0], env.alpha_operand[0], 3), gl_operand(src_a[1], env.alpha_operand[1], 3),
                         gl_operand(src_a[2], env.alpha_operand[2], 3)};
    want[3] = clamp01(gl_combine(env.alpha, aa, 0) * static_cast<float>(env.alpha_scale));
    const float tol = 1e-4f;
    CHECK(fabsf(got.r - want[0]) < tol && fabsf(got.g - want[1]) < tol && fabsf(got.b - want[2]) < tol);
    if (env.rgb != TexEnvMode::Dot3Rgba) CHECK(fabsf(got.a - want[3]) < tol);
    else CHECK(got.a < 1e-3f);   // 4.4: DOT4 of three factor arguments at 0x80 (0.502) on the alpha pipe
    auto nargs = [](TexEnvMode m) { return m == TexEnvMode::Replace ? 1 : m == TexEnvMode::Interpolate ? 3 : 2; };
    bool uses = false;
    for (int i = 0; i < nargs(env.rgb); ++i) uses |= env.rgb_source[i] == TexEnvSource::Constant;
    if (env.rgb != TexEnvMode::Dot3Rgba)
      for (int i = 0; i < nargs(env.alpha); ++i) uses |= env.alpha_source[i] == TexEnvSource::Constant;
    CHECK(st.uses_stage_factor == uses);
    CHECK(st.needs_half_factor == (env.rgb == TexEnvMode::Dot3Rgba));
    ++runs;
  }
  CHECK(runs > 1500);
  // Refusals.
  gen2::TexEnvCombine env;
  gen2::TexEnvStage st;
  env.alpha = TexEnvMode::Dot3Rgb;
  CHECK(gen2::texenv_stage(env, 0, true, true, 0, &st) == Status::BadArgument);
  env = gen2::TexEnvCombine{};
  env.alpha_operand[0] = TexEnvOperand::SrcColor;
  CHECK(gen2::texenv_stage(env, 0, true, true, 0, &st) == Status::BadArgument);
  env = gen2::TexEnvCombine{};
  env.rgb_scale = 3;
  CHECK(gen2::texenv_stage(env, 0, true, true, 0, &st) == Status::BadArgument);
  env = gen2::TexEnvCombine{};
  CHECK(gen2::texenv_stage(env, 4, true, true, 0, &st) == Status::BadArgument);
  // The mapping itself for MODULATE(texture, previous): ARG1 = texel n, ARG2 = current (or diffuse on the first stage).
  CHECK(gen2::texenv_stage(env, 2, false, false, 0, &st) == Status::Ok);
  CHECK(st.stage.color.op == gen2::BlendOp::Modulate && st.stage.color.arg1.source == gen2::BlendSource::Texel2 &&
        st.stage.color.arg2.source == gen2::BlendSource::Current && !st.stage.last && !st.uses_stage_factor);
  CHECK(gen2::texenv_stage(env, 2, true, true, 0, &st) == Status::Ok && st.stage.color.arg2.source == gen2::BlendSource::Diffuse && st.stage.last);
}

// ---- G3/G4: textures ----

gen2::MapDesc map_for(const TextureLayout& l, uint64_t address) {
  gen2::MapDesc m;
  m.layout = &l;
  m.address = address;
  m.pitch = l.pitch;
  m.bytes = l.bytes;
  return m;
}

void test_textures() {
  // Formats (5).
  gen2::TexelCode c;
  CHECK(gen2::texel_code(k865, TextureFormat::Xrgb8888, &c) == Status::Ok && c.surface == 3 && c.texel == 2 && !c.alpha_one);
  CHECK(gen2::texel_code(k865, TextureFormat::Xbgr8888, &c) == Status::Ok && c.surface == 3 && c.texel == 3 && !c.alpha_one);
  const Chip older[] = {kI830, k845, k855, k854};
  for (const Chip& chip : older) {
    CHECK(gen2::texel_code(chip, TextureFormat::Xrgb8888, &c) == Status::Ok && c.surface == 3 && c.texel == 0 && c.alpha_one);
    CHECK(gen2::texel_code(chip, TextureFormat::Xbgr8888, &c) == Status::Ok && c.surface == 3 && c.texel == 1 && c.alpha_one);
  }
  struct Row {
    TextureFormat f;
    uint8_t surface, texel;
    bool alpha_one;
  };
  const Row rows[] = {{TextureFormat::I8, 1, 0, false},         {TextureFormat::L8, 1, 1, false},          {TextureFormat::A8, 1, 4, false},
                      {TextureFormat::Rgb565, 2, 0, false},     {TextureFormat::Argb1555, 2, 1, false},    {TextureFormat::Argb4444, 2, 2, false},
                      {TextureFormat::Ay88, 2, 3, false},       {TextureFormat::Argb8888, 3, 0, false},    {TextureFormat::Abgr8888, 3, 1, false},
                      {TextureFormat::YcrcbSwapY, 5, 0, false}, {TextureFormat::YcrcbNormal, 5, 1, false}, {TextureFormat::YcrcbSwapUv, 5, 2, false},
                      {TextureFormat::YcrcbSwapUvY, 5, 3, false}, {TextureFormat::Dxt1, 6, 0, false},     {TextureFormat::Dxt1Rgb, 6, 0, true},
                      {TextureFormat::Dxt23, 6, 1, false},      {TextureFormat::Dxt45, 6, 2, false}};
  for (const Row& r : rows) CHECK(gen2::texel_code(k845, r.f, &c) == Status::Ok && c.surface == r.surface && c.texel == r.texel && c.alpha_one == r.alpha_one);
  const TextureFormat none[] = {TextureFormat::I16, TextureFormat::L16, TextureFormat::A16, TextureFormat::Argb2101010,
                                TextureFormat::Abgr2101010, TextureFormat::Gr1616, TextureFormat::X8I24, TextureFormat::X8L24,
                                TextureFormat::X8A24, TextureFormat::Count};
  for (TextureFormat f : none) CHECK(gen2::texel_code(k865, f, &c) == Status::Unsupported);

  // Layouts: the 915 layout (5), 2D and cube only.
  const uint32_t sizes[] = {1, 3, 16, 64, 100, 256, 2048};
  for (uint32_t w : sizes)
    for (uint32_t h : sizes) {
      TextureDesc d;
      d.format = TextureFormat::Rgb565;
      d.width = w;
      d.height = h;
      d.levels = texture_full_levels(w, h, 1);
      TextureLayout g2, g3;
      CHECK(texture_layout_gen2(k855, d, &g2) == Status::Ok);
      CHECK(texture_layout(k915, d, &g3) == Status::Ok);
      CHECK(g2.pitch == g3.pitch && g2.rows == g3.rows && memcmp(g2.images, g3.images, sizeof(g2.images)) == 0);
      if (w == h && w <= 1024) {
        d.kind = TextureKind::Cube;
        d.levels = texture_full_levels(w, h, 1);
        CHECK(texture_layout_gen2(k855, d, &g2) == Status::Ok && texture_layout(k915, d, &g3) == Status::Ok);
        CHECK(g2.pitch == g3.pitch && g2.rows == g3.rows && memcmp(g2.images, g3.images, sizeof(g2.images)) == 0);
      }
    }
  {
    TextureDesc d;
    TextureLayout l;
    d.kind = TextureKind::Volume;
    d.depth = 4;
    d.width = d.height = 16;
    CHECK(texture_layout_gen2(k845, d, &l) == Status::Unsupported);
    d = TextureDesc{};
    d.kind = TextureKind::Tex1D;
    CHECK(texture_layout_gen2(k845, d, &l) == Status::Unsupported);
    d = TextureDesc{};
    d.kind = TextureKind::Cube;
    d.width = d.height = 2048;
    d.levels = 12;
    CHECK(texture_layout_gen2(k845, d, &l) == Status::BadArgument);   // cube maps: 11 levels
    d.levels = 11;
    CHECK(texture_layout_gen2(k845, d, &l) == Status::Ok);
    d = TextureDesc{};
    CHECK(texture_layout_gen2(k915, d, &l) == Status::Unsupported);
  }

  // Map words on the 855GM: every field.
  TextureDesc d;
  d.format = TextureFormat::Argb8888;
  d.width = 64;
  d.height = 32;
  d.levels = 7;
  TextureLayout l;
  CHECK(texture_layout_gen2(k855, d, &l) == Status::Ok);
  gen2::MapDesc m = map_for(l, 0x40000);
  m.mip = MipFilter::Linear;
  m.lod_bias = 0.5f;
  m.min_lod = 1.5f;
  m.max_lod = 3.3f;
  m.border_argb = 0xdeadbeef;
  gen2::MapWords mw;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok);
  CHECK(mw.tm[0] == 0x40000);
  CHECK(mw.tm[1] == ((31u << 21) | (63u << 10) | (3u << 6) | (0u << 3)));
  CHECK(mw.tm[2] == (((l.pitch / 4 - 1) << 21) | (1u << 15) | 1u));
  CHECK(mw.tm[3] == ((3u << 30) | (1u << 28) | (1u << 26) | (8u << 17) | (24u << 9) | (13u << 3)));
  CHECK(mw.tm[4] == 0xdeadbeef && !mw.alpha_one);
  // The same on the i830: a whole maximum level at bits 10:5, no pre-clamp.
  TextureLayout l830;
  CHECK(texture_layout_gen2(kI830, d, &l830) == Status::Ok);
  m.layout = &l830;
  CHECK(gen2::map_words(kI830, m, &mw) == Status::Ok);
  CHECK(mw.tm[2] == (((l830.pitch / 4 - 1) << 21) | (1u << 15)));
  CHECK(mw.tm[3] == ((3u << 30) | (1u << 28) | (1u << 26) | (8u << 17) | (24u << 9) | (3u << 5)));
  // Maximum raised to the minimum rounded up; limited to the levels of the tree.
  m.min_lod = 2.5f;
  m.max_lod = 1.0f;
  CHECK(gen2::map_words(kI830, m, &mw) == Status::Ok && ((mw.tm[3] >> 5) & 0x3f) == 3 && ((mw.tm[3] >> 9) & 0xff) == 40);
  m.layout = &l;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok && ((mw.tm[3] >> 3) & 0x3f) == 12 && ((mw.tm[3] >> 9) & 0xff) == 40);
  m.min_lod = 0;
  m.max_lod = 11;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok && ((mw.tm[3] >> 3) & 0x3f) == 24);   // 6 levels above the base: 6.0 in 4.2
  m.layout = &l830;
  CHECK(gen2::map_words(kI830, m, &mw) == Status::Ok && ((mw.tm[3] >> 5) & 0x3f) == 6);
  m.layout = &l;
  m.min_lod = 20;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok && ((mw.tm[3] >> 9) & 0xff) == 96);   // the minimum stays inside the tree too
  // Bias clamp (-4.0 to +3.94) and anisotropy (both filters anisotropic, mip nearest).
  m.min_lod = 0;
  m.lod_bias = -10;
  m.max_anisotropy = 16;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok);
  CHECK(((mw.tm[3] >> 17) & 0x1ff) == (static_cast<uint32_t>(-64) & 0x1ff));
  CHECK((mw.tm[3] >> 30) == 1 && ((mw.tm[3] >> 28) & 3) == 2 && ((mw.tm[3] >> 26) & 3) == 2);
  m.lod_bias = 5;
  m.max_anisotropy = 1;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok && ((mw.tm[3] >> 17) & 0x1ff) == 63);
  // Base level: TMnS0 at the level's image, its size in TMnS1; the stacked 915 tree below it is the tree of the smaller size.
  m = map_for(l, 0x40000);
  m.base_level = 2;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok);
  uint64_t off = 0;
  CHECK(image_offset(l, l.pitch, 2, 0, &off));
  CHECK(mw.tm[0] == 0x40000 + off && mw.tm[1] == ((7u << 21) | (15u << 10) | (3u << 6)));
  {
    TextureDesc sub = d;
    sub.width = 16;
    sub.height = 8;
    sub.levels = 5;
    TextureLayout sl;
    CHECK(texture_layout_gen2(k855, sub, &sl) == Status::Ok);
    for (uint32_t level = 0; level < 5; ++level) {
      uint64_t a = 0, b = 0;
      CHECK(image_offset(l, l.pitch, level + 2, 0, &a) && image_offset(sl, l.pitch, level, 0, &b) && a - off == b);
    }
  }
  m.mip = MipFilter::Nearest;
  m.max_lod = 11;
  CHECK(gen2::map_words(k855, m, &mw) == Status::Ok && ((mw.tm[3] >> 3) & 0x3f) == 16);   // levels 2 to 6: 4.0 above the base
  m.mip = MipFilter::None;
  m.base_level = 7;
  CHECK(gen2::map_words(k855, m, &mw) == Status::BadArgument);
  // Cube: map format bit; tiled with fence; XRGB on the 845G sets alpha_one; 4:2:2 the colour space conversion.
  TextureDesc cd;
  cd.kind = TextureKind::Cube;
  cd.format = TextureFormat::Xrgb8888;
  cd.width = cd.height = 32;
  cd.levels = 6;
  TextureLayout cl;
  CHECK(texture_layout_gen2(k845, cd, &cl) == Status::Ok);
  gen2::MapDesc cm = map_for(cl, 0x100000);
  cm.pitch = 256;   // power of two, multiple of the 128-byte Gen2 tile
  cm.bytes = uint64_t{cl.rows} * 256 + 4096;
  cm.tiling = Tiling::Y;
  cm.use_fence = true;
  CHECK(cl.pitch <= 256);
  CHECK(gen2::map_words(k845, cm, &mw) == Status::Ok);
  CHECK(mw.tm[0] == (0x100000u | 2u) && (mw.tm[1] & 3u) == 3u && (mw.tm[2] & (1u << 14)) && (mw.tm[2] & (1u << 15)) && mw.alpha_one);
  CHECK(((mw.tm[1] >> 3) & 7) == 0);
  cm.base_level = 1;
  cm.tiling = Tiling::None;
  cm.use_fence = false;
  cm.pitch = cl.pitch;
  CHECK(gen2::map_words(k845, cm, &mw) == Status::Ok);
  cm.mip = MipFilter::Linear;
  CHECK(gen2::map_words(k845, cm, &mw) == Status::BadArgument);   // a cube tree is not the tree of its smaller size
  TextureDesc yd;
  yd.format = TextureFormat::YcrcbNormal;
  yd.width = 64;
  yd.height = 16;
  TextureLayout yl;
  CHECK(texture_layout_gen2(k865, yd, &yl) == Status::Ok);
  CHECK(gen2::map_words(k865, map_for(yl, 0x1000), &mw) == Status::Ok && (mw.tm[1] & (1u << 2)) && ((mw.tm[1] >> 6) & 7) == 5);
  // Refusals.
  gen2::MapDesc bad = map_for(l, 0x40000);
  bad.pitch = l.pitch + 2;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40000);
  bad.pitch = l.pitch - 4;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40000);
  bad.bytes -= 1;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40002);
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40000);
  bad.use_fence = true;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40000);
  bad.tiling = Tiling::X;
  bad.pitch = 384;
  bad.bytes = uint64_t{l.rows} * 384;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40000);
  bad.min = TexFilter::Anisotropic;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40000);
  bad.min_lod = NAN;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad = map_for(l, 0x40000);
  bad.vertical_line_offset = true;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  bad.layout = nullptr;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);
  CHECK(gen2::map_words(k945, map_for(l, 0x40000), &mw) == Status::Unsupported);
  bad = map_for(l, 0x40000);
  bad.base_level = 1;
  bad.tiling = Tiling::X;
  bad.pitch = 512;
  bad.bytes = uint64_t{l.rows} * 512;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::Ok);            // level 1 at row 32: a tile row of 16 starts there
  bad.base_level = 3;
  CHECK(gen2::map_words(k855, bad, &mw) == Status::BadArgument);   // level 3 at row 56: inside a tile row

  // Immediate 2 (4.3): words in mask order.
  gen2::Immediate2 imm;
  imm.has_factor = true;
  imm.factor = 0x80808080;
  imm.has_stage[1] = true;
  imm.tbc[1] = 0x11;
  imm.tba[1] = 0x22;
  imm.has_map[3] = true;
  for (uint32_t i = 0; i < 5; ++i) imm.tm[3][i] = 0x100 + i;
  Batch b;
  CHECK(gen2::emit_load_state_immediate2(b.w, imm) == Status::Ok);
  CHECK(b.words() == std::vector<uint32_t>({0x7d030000 | (1u << 6) | (1u << 8) | (1u << 14) | 7u, 0x80808080, 0x11, 0x22, 0x100, 0x101,
                                            0x102, 0x103, 0x104}));
  Batch e;
  CHECK(gen2::emit_load_state_immediate2(e.w, gen2::Immediate2{}) == Status::BadArgument && e.w.count() == 0);

  // Coordinate routing (4.5).
  Batch r;
  gen2::CoordSet cs;
  cs.unit = 2;
  cs.normalized = false;
  cs.type = gen2::CoordType::Homogeneous;
  cs.u = gen2::CoordMode::Mirror;
  cs.v = gen2::CoordMode::ClampBorder;
  CHECK(gen2::emit_map_coord_set(r.w, cs) == Status::Ok);
  const uint8_t src[4] = {8, 1, 0, 11};
  CHECK(gen2::emit_coord_set_bindings(r.w, src) == Status::Ok);
  CHECK(gen2::emit_map_texture_stream(r.w, 3, 1, 2) == Status::Ok);
  CHECK(gen2::emit_map_cube(r.w, 1, true) == Status::Ok);
  CHECK(gen2::emit_map_coord_transform_disabled(r.w, 3) == Status::Ok);
  CHECK(r.words() == std::vector<uint32_t>({0x7c080000 | (2u << 16) | (1u << 15) | (1u << 11) | (1u << 7) | (4u << 4) | (1u << 3) | 1u,
                                            0x7d020000, 8u | (1u << 4) | (11u << 12), 0x7c280000 | (3u << 16) | (1u << 12) | (1u << 7) | (1u << 4) | (1u << 3) | 2u,
                                            0x7c500000 | (1u << 16) | 0x3f, 0x7d8c0000, (1u << 28) | (3u << 29)}));
  Batch rr;
  cs.u = static_cast<gen2::CoordMode>(5);
  CHECK(gen2::emit_map_coord_set(rr.w, cs) == Status::BadArgument);
  const uint8_t bad_src[4] = {8, 2, 0, 0};
  CHECK(gen2::emit_coord_set_bindings(rr.w, bad_src) == Status::BadArgument);
  const uint8_t bad_src2[4] = {12, 8, 8, 8};   // vertex sets 4 to 7 do not exist on Gen2
  CHECK(gen2::emit_coord_set_bindings(rr.w, bad_src2) == Status::BadArgument);
  CHECK(gen2::emit_map_texture_stream(rr.w, 4, 0, 0) == Status::BadArgument);
  CHECK(gen2::emit_map_cube(rr.w, 4, false) == Status::BadArgument);
  CHECK(gen2::emit_map_coord_transform_disabled(rr.w, 4) == Status::BadArgument);
  CHECK(rr.w.count() == 0);
}

// ---- G2: invariant state (6) ----

void test_invariant() {
  Batch b;
  CHECK(gen2::emit_invariant_state(b.w, false) == Status::Ok);
  std::vector<uint32_t> e = {0x7d990000, 0, 0x7d9a0000, 0, 0x7d980000, 0,
                             0x7d890002, (1u << 31) | (1u << 27) | (1u << 24) | (1u << 23), 0, 0};
  for (uint32_t u = 0; u < 4; ++u) {
    e.push_back(0x7c280000 | (u << 16) | (1u << 12) | (1u << 7) | (u << 4) | (1u << 3) | u);
    e.push_back(0x7d8c0000);
    e.push_back((1u << 28) | (u << 29));
    e.push_back(0x7c500000 | (u << 16));
  }
  const std::vector<uint32_t> rest = {
      0x7d020000, 0xba98,
      0x67000000 | (1u << 15) | (1u << 13) | (1u << 8) | (1u << 6) | (1u << 5) | (2u << 3) | (1u << 2) | 2u,
      0x7c800002, 0x7d8b0000, 0xa0000000, 0x7d8d0001, 8, 0x3f800000,
      0x6b000000 | (1u << 23) | (1u << 21), 0x7d880000, 0, 0x68000000 | (1u << 21) | (1u << 11) | (2u << 6) | (1u << 5) | 1u,
      0x63000000 | (1u << 23) | (1u << 21) | (1u << 11) | (1u << 9) | (1u << 7) | (1u << 5) | (1u << 3) | (1u << 1),
      0x64000000 | (1u << 21) | (3u << 16) | (1u << 10) | (1u << 9) | (3u << 2) | (1u << 1),
      0x7d830000, 0, 0x7d010000, 0x80808080,
      0x6d000000 | (1u << 17) | (1u << 12) | (1u << 8) | (1u << 7) | 1u, 0x6e000000 | (1u << 15) | (1u << 6) | 3u,
      0x6d000000 | (1u << 18) | (1u << 17) | (1u << 12) | (1u << 8) | (1u << 7) | 1u, 0x6e000000 | (1u << 18) | (1u << 15) | (1u << 6) | 3u,
  };
  e.insert(e.end(), rest.begin(), rest.end());
  CHECK(b.words() == e);
  Batch c;
  CHECK(gen2::emit_invariant_state(c.w, true) == Status::Ok);
  CHECK(c.words().size() == e.size());
  CHECK(c.words()[e.size() - 10] == (e[e.size() - 10] | (1u << 2)));   // Enables 1: colour blend on
  // Every short batch: nothing written.
  for (uint32_t n = 0; n < e.size(); ++n) {
    std::vector<uint32_t> space(n + 1, 0);
    IntelMemCommandWriter w{ArrayView<uint32_t>(space.data(), n)};
    CHECK(gen2::emit_invariant_state(w, false) == Status::NoSpace && w.count() == 0);
  }
  // The model accepts the whole block.
  fake_gen2::Gen2Pipe pipe(16);
  pipe.run(e);
  CHECK(!pipe.error);
  CHECK(pipe.stage[0].last && pipe.stage[0].pipe[0].op == 1 && pipe.stage[0].pipe[0].arg[1].source == 3 && pipe.global_factor == 0x80808080);
}

// ---- G6: the per-draw order ----

void test_draw_state() {
  TextureDesc d;
  d.width = d.height = 16;
  TextureLayout l;
  CHECK(texture_layout_gen2(kI830, d, &l) == Status::Ok);
  gen2::DrawState s;
  s.color = buffer(0x100000, 512, 128, 64);
  s.has_depth = true;
  s.depth = buffer(0x200000, 512, 128, 64);
  s.destination.color = gen2::ColorFormat::Argb8888;
  s.scissor = true;
  s.scissor_xmax = 10;
  s.scissor_ymax = 10;
  s.rect = DrawingRectangle{};
  s.rect.xmax = 127;
  s.rect.ymax = 63;
  s.stipple = true;
  s.stipple_pattern = 0xa5a5;
  s.vertex.position = PositionFormat::Xy;
  s.vertex.coord_sets = 1;
  s.units[1].enabled = true;
  s.units[1].map = map_for(l, 0x300000);
  s.stages = 2;
  s.stage[0] = gen2::diffuse_stage();
  s.stage[1].color.op = gen2::BlendOp::Modulate;
  s.stage[1].color.arg1.source = gen2::BlendSource::Texel1;
  s.stage[1].color.arg2.source = gen2::BlendSource::Current;
  s.stage_factor[1] = true;
  s.stage_factor_argb[1] = 0x12345678;
  for (uint32_t lead = 0; lead < 8; ++lead) {
    Batch b;
    for (uint32_t i = 0; i < lead; ++i) CHECK(b.w.emit(0u));
    CHECK(gen2::emit_draw_state(kI830, b.w, s) == Status::Ok);
    const std::vector<uint32_t> all = b.words();
    // The order of section 6 by packet header.
    std::vector<uint32_t> heads;
    for (size_t i = lead; i < all.size();) {
      const uint32_t h = all[i];
      if (h == 0) {
        ++i;
        continue;
      }
      const uint32_t op = (h >> 24) & 0x1f;
      size_t len = 1;
      if (h >> 29 == 3 && op == 0x1d) {
        const uint32_t sub = (h >> 16) & 0xff;
        len = (sub == 3 ? (h & 0x3f) : sub == 4 ? (h & 0xf) : (h & 0xff)) + 2;
        heads.push_back(0x1d00 | sub);
      } else if (h >> 29 == 3) {
        heads.push_back(op);
      } else {
        heads.push_back(0xff);   // MI_FLUSH
      }
      if (h >> 29 == 3 && op == 0x1d && ((h >> 16) & 0xff) == 0x8e) CHECK(i % 8 == 0);   // i830: buffer info on 8-dword lines
      i += len;
    }
    const std::vector<uint32_t> expected = {0x07, 0x08, 0x0f, 0x02, 0x16, 0x0c, 0x0b, 0x09, 0x03, 0x04, 0x06, 0x15, 0x1d88, 0x05, 0x0a,
                                            0x1d02, 0x1d8e, 0x1d8e, 0x1d85, 0x1d81, 0x1c, 0xff, 0x1d80, 0x1d83, 0x1d03, 0x1c, 0x1c,
                                            0x0d, 0x0e, 0x0d, 0x0e, 0x1d91, 0x0d, 0x0e, 0x0e, 0x0d, 0x0e};
    CHECK(heads == expected);
  }
  // Refusals leave the batch empty.
  struct Case {
    void (*change)(gen2::DrawState&);
    Status expect;
  };
  const Case cases[] = {
      {[](gen2::DrawState& x) { x.stages = 0; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.stages = 5; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.color.pitch = 9000; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.depth.address = 2; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.units[1].cube = true; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.units[1].map.pitch = 3; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.stage[1].color.op = gen2::BlendOp::ModulateAndAdd; }, Status::Unsupported},
      {[](gen2::DrawState& x) { x.rect.xmax = 4000; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.scissor_xmin = 20; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.vertex.coord_sets = 9; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.coord_sources[0] = 3; }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.destination.color = static_cast<gen2::ColorFormat>(4); }, Status::BadArgument},
      {[](gen2::DrawState& x) { x.cull = static_cast<CullMode>(9); }, Status::BadArgument},
  };
  for (const Case& c : cases) {
    gen2::DrawState t = s;
    c.change(t);
    Batch b;
    CHECK(gen2::emit_draw_state(kI830, b.w, t) == c.expect);
    CHECK(b.w.count() == 0);
  }
  Batch g3;
  CHECK(gen2::emit_draw_state(k945, g3.w, s) == Status::Unsupported && g3.w.count() == 0);
  uint32_t small[20] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(small)};
  CHECK(gen2::emit_draw_state(kI830, w, s) == Status::NoSpace && w.count() == 0);
}

// ---- G1 to G3: drawn by the model ----

uint32_t pixel(const fake_gen2::Gen2Pipe& p, uint64_t a, uint32_t cpp) { return cpp == 4 ? p.read32(a) : p.read16(a); }

void run_copy(const Chip& chip, TextureFormat tf, gen2::ColorFormat cf, uint32_t cpp, uint32_t lead) {
  constexpr uint64_t kSrc = 0x10000, kDst = 0x80000;
  TextureDesc d;
  d.format = tf;
  d.width = 37;
  d.height = 23;
  TextureLayout l;
  CHECK(texture_layout_gen2(chip, d, &l) == Status::Ok);
  fake_gen2::Gen2Pipe pipe(0x100000);
  for (uint64_t i = 0; i < l.bytes; ++i) pipe.memory[kSrc + i] = static_cast<uint8_t>(rnd());
  const RenderBuffer dst = buffer(kDst, 256, 50, 40);
  for (uint64_t i = 0; i < dst.bytes; ++i) pipe.memory[kDst + i] = static_cast<uint8_t>(rnd());
  const std::vector<uint8_t> before = pipe.memory;
  gen2::CopyRequest r;
  r.destination = dst;
  r.destination_format = cf;
  r.source = map_for(l, kSrc);
  r.dst_x = 9;
  r.dst_y = 5;
  r.src_x = 3;
  r.src_y = 7;
  r.width = 30;
  r.height = 15;
  Batch b;
  for (uint32_t i = 0; i < lead; ++i) CHECK(b.w.emit(0u));
  CHECK(gen2::emit_textured_copy(chip, b.w, r) == Status::Ok);
  pipe.run(b.words());
  CHECK(!pipe.error);
  if (pipe.error) printf("  model: %s\n", pipe.message.c_str());
  CHECK(!pipe.unmodelled && pipe.rectangles == 1 && pipe.pixels == r.width * r.height);
  // What the blitter's source copy produces: the rectangle's bytes, nothing else changed.
  for (uint32_t y = 0; y < dst.height; ++y)
    for (uint32_t x = 0; x < dst.width; ++x) {
      const uint64_t da = kDst + uint64_t(y) * dst.pitch + uint64_t(x) * cpp;
      const bool inside = x >= r.dst_x && x < r.dst_x + r.width && y >= r.dst_y && y < r.dst_y + r.height;
      if (!inside) {
        CHECK(memcmp(&pipe.memory[da], &before[da], cpp) == 0);
        continue;
      }
      const uint64_t sa = kSrc + uint64_t(y - r.dst_y + r.src_y) * l.pitch + uint64_t(x - r.dst_x + r.src_x) * cpp;
      uint32_t want = pixel(pipe, sa, cpp);
      if (tf == TextureFormat::Xrgb8888) want |= 0xff000000u;   // an XRGB copy into ARGB writes opaque alpha
      CHECK(pixel(pipe, da, cpp) == want);
    }
}

void test_copy_and_fill() {
  const Chip chips[] = {kI830, k845, k855, k865};
  for (const Chip& chip : chips) {
    for (uint32_t lead = 0; lead < 3; ++lead) {
      run_copy(chip, TextureFormat::Argb8888, gen2::ColorFormat::Argb8888, 4, lead);
      run_copy(chip, TextureFormat::Rgb565, gen2::ColorFormat::Rgb565, 2, lead);
    }
    run_copy(chip, TextureFormat::Xrgb8888, gen2::ColorFormat::Argb8888, 4, 0);
  }
  // XRGB on the 845G goes through ARGB with the stage's alpha = ONE.
  {
    TextureDesc d;
    d.format = TextureFormat::Xrgb8888;
    TextureLayout l;
    CHECK(texture_layout_gen2(k845, d, &l) == Status::Ok);
    gen2::CopyRequest r;
    r.destination = buffer(0x80000, 64, 1, 1);
    r.source = map_for(l, 0x10000);
    r.width = r.height = 1;
    Batch b;
    CHECK(gen2::emit_textured_copy(k845, b.w, r) == Status::Ok);
    fake_gen2::Gen2Pipe pipe(0x100000);
    pipe.run(b.words());
    CHECK(!pipe.error && pipe.stage[0].pipe[1].arg[1].source == 0 && pipe.stage[0].pipe[0].arg[1].source == 6);
    CHECK(((pipe.map[0].s[1] >> 3) & 7) == 0);
  }
  // Copy refusals.
  {
    TextureDesc d;
    d.width = 16;
    d.height = 16;
    d.levels = 2;
    TextureLayout l;
    CHECK(texture_layout_gen2(k845, d, &l) == Status::Ok);
    gen2::CopyRequest r;
    r.destination = buffer(0x80000, 256, 64, 64);
    r.source = map_for(l, 0x10000);
    r.width = r.height = 16;
    Batch b;
    CHECK(gen2::emit_textured_copy(k845, b.w, r) == Status::Ok);
    gen2::CopyRequest t = r;
    t.width = 17;
    CHECK(gen2::emit_textured_copy(k845, b.w, t) == Status::BadArgument);
    t = r;
    t.dst_x = 49;
    CHECK(gen2::emit_textured_copy(k845, b.w, t) == Status::BadArgument);
    t = r;
    t.source.mip = MipFilter::Nearest;
    CHECK(gen2::emit_textured_copy(k845, b.w, t) == Status::BadArgument);
    t = r;
    t.source.layout = nullptr;
    CHECK(gen2::emit_textured_copy(k845, b.w, t) == Status::BadArgument);
    t = r;
    t.destination_format = static_cast<gen2::ColorFormat>(5);
    CHECK(gen2::emit_textured_copy(k845, b.w, t) == Status::BadArgument);
    t = r;
    t.source.base_level = 1;   // level 1 is 8 x 8
    CHECK(gen2::emit_textured_copy(k845, b.w, t) == Status::BadArgument);
    t.width = t.height = 8;
    const uint64_t before = b.w.count();
    CHECK(gen2::emit_textured_copy(k845, b.w, t) == Status::Ok && b.w.count() > before);
    CHECK(gen2::emit_textured_copy(k945, b.w, r) == Status::Unsupported);
    // Every short batch: NoSpace and nothing written.
    Batch full;
    CHECK(gen2::emit_textured_copy(kI830, full.w, r) == Status::Ok);
    for (uint64_t n = 0; n < full.w.count(); ++n) {
      std::vector<uint32_t> space(n + 1, 0);
      IntelMemCommandWriter w{ArrayView<uint32_t>(space.data(), n)};
      CHECK(gen2::emit_textured_copy(kI830, w, r) == Status::NoSpace && w.count() == 0);
    }
  }
  // Fill (9 step 2): ARGB8888 and RGB565, with the i830 padding.
  for (uint32_t lead = 0; lead < 9; ++lead) {
    const gen2::ColorFormat fmts[2] = {gen2::ColorFormat::Argb8888, gen2::ColorFormat::Rgb565};
    for (gen2::ColorFormat cf : fmts) {
      const uint32_t cpp = cf == gen2::ColorFormat::Argb8888 ? 4 : 2;
      fake_gen2::Gen2Pipe pipe(0x100000);
      gen2::FillRequest f;
      f.destination = buffer(0x40000, 512, 100, 50);
      f.destination_format = cf;
      f.x = 7;
      f.y = 3;
      f.width = 60;
      f.height = 40;
      f.argb = 0x80ff8040;
      Batch b;
      for (uint32_t i = 0; i < lead; ++i) CHECK(b.w.emit(0u));
      CHECK(gen2::emit_fill(kI830, b.w, f) == Status::Ok);
      pipe.run(b.words());
      CHECK(!pipe.error && pipe.pixels == 60 * 40);
      const uint32_t want = cpp == 4 ? 0x80ff8040u : ((31u << 11) | (32u << 5) | 8u);   // 0x80 -> 32 of 63, 0x40 -> 8 of 31
      uint32_t wrong = 0;
      for (uint32_t y = 0; y < 50; ++y)
        for (uint32_t x = 0; x < 100; ++x) {
          const bool inside = x >= 7 && x < 67 && y >= 3 && y < 43;
          const uint32_t v = pixel(pipe, 0x40000 + uint64_t(y) * 512 + x * cpp, cpp);
          wrong += inside ? v != want : v != 0;
        }
      CHECK(wrong == 0);
    }
  }
  Batch b;
  gen2::FillRequest f;
  f.destination = buffer(0x40000, 512, 100, 50);
  f.width = 101;
  f.height = 1;
  CHECK(gen2::emit_fill(k845, b.w, f) == Status::BadArgument && b.w.count() == 0);
  f.width = 0;
  CHECK(gen2::emit_fill(k845, b.w, f) == Status::BadArgument && b.w.count() == 0);
  f.width = 1;
  CHECK(gen2::emit_fill(k915, b.w, f) == Status::Unsupported && b.w.count() == 0);
}

}  // namespace

int main() {
  test_buffers();
  test_modes();
  test_vertex_and_immediate1();
  test_blend_packets();
  test_texenv();
  test_textures();
  test_invariant();
  test_draw_state();
  test_copy_and_fill();
  if (g_failed) {
    printf("IntelGen3Gen2RenderTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3Gen2RenderTest: all checks passed\n");
  return 0;
}
