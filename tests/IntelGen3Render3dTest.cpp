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

// The Gen3 3D packets (docs/Hardware/Intel/Gen3.md 11.1 to 11.7, 11.10 to 11.12, 9.6) dword by dword, every refusal (with the proof
// that nothing was written), the fragment program rules of 11.10 (limits, one CONST, declarations, phases, U temporaries), and the state
// emitter of 11.2 (order, the two flushes, only changed groups sent again, clears, recovery after a full batch).
#include <stdio.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Program.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Render.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3State3d.hpp"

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

struct Batch {
  uint32_t space[4096] = {};
  IntelMemCommandWriter w{ArrayView<uint32_t>(space)};
  std::vector<uint32_t> words() const {
    std::vector<uint32_t> out;
    for (uint32_t d : w.written()) out.push_back(d);
    return out;
  }
  void reset() { w = IntelMemCommandWriter(ArrayView<uint32_t>(space)); }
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

void test_invariant_and_indirect() {
  Batch b;
  CHECK(emit_invariant_state(b.w) == Status::Ok);
  const std::vector<uint32_t> expected = {0x66014140, 0x7d990000, 0, 0x7d9a0000, 0, 0x7d980000, 0,
                                          0x76000000 | (1 << 3) | (2 << 6) | (3 << 9) | (4 << 12) | (5 << 15) | (6 << 18) | (7 << 21),
                                          0x67000000 | 0x8000 | 0x2000 | 0x400 | 0x200 | 0x100 | 0x40 | 0x20 | 0x10, 0x7c880002,
                                          0x7d070000, 0};
  CHECK(b.words() == expected);

  // No blocks: the two-dword form.
  IndirectState none[kIndirectBlocks] = {};
  b.reset();
  CHECK(emit_load_indirect(b.w, none, false) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d070000, 0}));

  // The MPEG client's first packet: dynamic present but not valid, sampler, program and constants valid and forced: 8 dwords, length 6.
  IndirectState blocks[kIndirectBlocks] = {};
  blocks[1] = {true, false, false, 0, 0};
  blocks[2] = {true, true, true, 0x10000, 8};
  blocks[4] = {true, true, true, 0x20000, 67};
  blocks[5] = {true, true, true, 0x30000, 6};
  b.reset();
  CHECK(emit_load_indirect(b.w, blocks, true) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d070000 | (0x36 << 8) | (1 << 14) | 6, 0, 0x10003, 7, 0x20003, 66, 0x30003, 5}));
  // The second: static and map, 5 dwords, length 3.
  IndirectState sm[kIndirectBlocks] = {};
  sm[0] = {true, true, true, 0x40000, 17};
  sm[3] = {true, true, true, 0x50000, 24};
  b.reset();
  CHECK(emit_load_indirect(b.w, sm, true) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d070000 | (0x09 << 8) | (1 << 14) | 3, 0x40003, 16, 0x50003, 23}));

  // Refusals write nothing.
  IndirectState bad[kIndirectBlocks] = {};
  bad[2] = {true, true, false, 0x10002, 8};   // not dword aligned
  b.reset();
  CHECK(emit_load_indirect(b.w, bad, true) == Status::BadArgument);
  bad[2] = {true, true, false, 0x10000, 0};   // empty block
  CHECK(emit_load_indirect(b.w, bad, true) == Status::BadArgument);
  bad[2] = {true, true, false, 0x10000, 257};
  CHECK(emit_load_indirect(b.w, bad, true) == Status::BadArgument);
  bad[2] = {true, false, false, 0x10000, 8};  // an invalid block with an address
  CHECK(emit_load_indirect(b.w, bad, true) == Status::BadArgument);
  bad[2] = {true, true, false, 0xFFFFFFF0ull, 8};   // runs past 4 GiB
  CHECK(emit_load_indirect(b.w, bad, true) == Status::BadArgument);
  CHECK(b.w.count() == 0);

  uint32_t tiny[3];
  IntelMemCommandWriter small{ArrayView<uint32_t>(tiny)};
  CHECK(emit_invariant_state(small) == Status::NoSpace);
  CHECK(small.count() == 0);
}

void test_buffers() {
  const Chip i945 = chip_of(0x2772), i915 = chip_of(0x2582), i855 = chip_of(0x3582);
  Batch b;
  RenderBuffer color = buffer(0x100000, 2048, 512, 512, Tiling::X);
  CHECK(emit_buffer_info(i945, b.w, BufferId::Color, color, 4) == Status::Ok);
  RenderBuffer depth = buffer(0x200000, 2048, 512, 512, Tiling::Y);
  depth.use_fence = true;
  CHECK(emit_buffer_info(i945, b.w, BufferId::Depth, depth, 4) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d8e0001, 0x03400800, 0x100000, 0x7d8e0001, 0x07e00800, 0x200000}));
  b.reset();
  RenderBuffer chroma = buffer(0x300000, 256, 256, 64);
  CHECK(emit_buffer_info(i945, b.w, BufferId::Auxiliary, chroma, 1, true) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d8e0001, 0x14000100, 0x300000}));
  b.reset();

  // check_render_buffer refusals.
  CHECK(check_render_buffer(i855, buffer(0, 256, 64, 64), 4) == Status::Unsupported);   // Gen2
  CHECK(check_render_buffer(i945, buffer(0, 258, 64, 64), 4) == Status::BadArgument);   // pitch not a multiple of 4
  CHECK(check_render_buffer(i945, buffer(0, 128, 64, 64), 4) == Status::BadArgument);   // pitch below the row
  CHECK(check_render_buffer(i945, buffer(2, 256, 64, 64), 4) == Status::BadArgument);   // address not dword aligned
  CHECK(check_render_buffer(i945, buffer(0, 16384, 2049, 1), 4) == Status::BadArgument);   // width above 2048
  CHECK(check_render_buffer(i945, buffer(0, 16384, 4096, 4), 4) == Status::BadArgument);   // pitch above 16380
  CHECK(check_render_buffer(i945, buffer(0xFFFFF000ull, 4096, 1024, 2), 4) == Status::BadArgument);   // past 4 GiB
  RenderBuffer short_buffer = buffer(0, 256, 64, 64);
  short_buffer.bytes = 256 * 63 + 255;
  CHECK(check_render_buffer(i945, short_buffer, 4) == Status::BadArgument);
  short_buffer.bytes = 256 * 63 + 256;
  CHECK(check_render_buffer(i945, short_buffer, 4) == Status::Ok);
  CHECK(check_render_buffer(i945, buffer(0, 1536, 256, 8, Tiling::X), 4) == Status::BadArgument);   // tiled pitch not a power of two
  CHECK(check_render_buffer(i915, buffer(0, 256, 64, 8, Tiling::Y), 4) == Status::BadArgument);    // 915 Y tile 512 wide
  CHECK(check_render_buffer(i945, buffer(0, 256, 64, 8, Tiling::Y), 4) == Status::Ok);             // 945 Y tile 128 wide
  CHECK(check_render_buffer(i945, buffer(0, 16384, 2048, 2, Tiling::X), 4) == Status::BadArgument); // tiled pitch above 8192
  RenderBuffer fence_untiled = buffer(0, 256, 64, 64);
  fence_untiled.use_fence = true;
  CHECK(check_render_buffer(i945, fence_untiled, 4) == Status::BadArgument);
  CHECK(check_render_buffer(i945, buffer(0, 256, 64, 64), 3) == Status::BadArgument);
  CHECK(emit_buffer_info(i945, b.w, BufferId::Color, buffer(0, 256, 64, 64), 4, true) == Status::BadArgument);   // V plane on colour
  CHECK(b.w.count() == 0);

  // Destination variables.
  DestinationVariables v;
  v.classic_early_depth = true;
  CHECK(emit_destination_variables(i945, b.w, v) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d850000, 0x80000000u | 0x10000000 | (8 << 20) | (8 << 16) | (3 << 8) | (2 << 2)}));
  b.reset();
  CHECK(emit_destination_variables(i915, b.w, v) == Status::Unsupported);   // classic early depth: class 945 only
  v.classic_early_depth = false;
  v.color = ColorFormat::Rgb565;
  v.depth = DepthFormat::Fixed16;
  v.dither = 1;
  v.vertical_line_stride = v.vertical_line_offset = true;
  CHECK(emit_destination_variables(i915, b.w, v) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d850000, 0x10000000u | (1 << 26) | (8 << 20) | (8 << 16) | (2 << 8) | 3}));
  b.reset();
  v.color = ColorFormat::YcrcbNormal;
  CHECK(emit_destination_variables(i945, b.w, v) == Status::Unsupported);
  v.color = ColorFormat::Argb8888;
  v.dither = 3;
  CHECK(emit_destination_variables(i945, b.w, v) == Status::BadArgument);
  v.dither = 0;
  v.vertical_line_stride = false;   // an offset without the stride
  CHECK(emit_destination_variables(i945, b.w, v) == Status::BadArgument);
  v.vertical_line_offset = false;
  v.horizontal_bias = 16;
  CHECK(emit_destination_variables(i945, b.w, v) == Status::BadArgument);
  CHECK(b.w.count() == 0);

  // Drawing rectangle.
  DrawingRectangle r;
  r.xmin = 1, r.ymin = 2, r.xmax = 639, r.ymax = 479, r.origin_x = 1, r.origin_y = 2, r.dither_x = 1, r.dither_y = 2;
  CHECK(emit_drawing_rectangle(b.w, r) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d800003, (1u << 26) | (2u << 24), (2u << 16) | 1, (479u << 16) | 639, (2u << 16) | 1}));
  b.reset();
  r.xmax = 2048;
  CHECK(emit_drawing_rectangle(b.w, r) == Status::BadArgument);
  r.xmax = 0;   // below xmin
  CHECK(emit_drawing_rectangle(b.w, r) == Status::BadArgument);
  r.xmax = 10, r.dither_x = 4;
  CHECK(emit_drawing_rectangle(b.w, r) == Status::BadArgument);
  CHECK(b.w.count() == 0);
}

void test_place_image() {
  const Chip i945 = chip_of(0x2772);
  // A mip level at (256, 64) of a 1024 x 1536 buffer: origin and minimum at the image, address unchanged.
  RenderBuffer tree = buffer(0x1000000, 4096, 1024, 1536, Tiling::X);
  DrawingRectangle r;
  uint64_t address = 0;
  CHECK(place_image(i945, tree, 4, 256, 64, 128, 128, &r, &address) == Status::Ok);
  CHECK(address == 0x1000000 && r.xmin == 256 && r.ymin == 64 && r.xmax == 383 && r.ymax == 191 && r.origin_x == 256 && r.origin_y == 64);
  // An image reaching past row 2047 of a tall buffer: the address moves by whole tile rows.
  RenderBuffer tall = buffer(0x1000000, 4096, 1024, 4096, Tiling::X);
  CHECK(place_image(i945, tall, 4, 0, 2045, 64, 64, &r, &address) == Status::Ok);
  CHECK(address == 0x1000000 + uint64_t{2040} * 4096 && r.ymin == 5 && r.ymax == 68 && r.origin_y == 5);
  // Y tiling on the 945 (32-row tiles): the shift is a multiple of 32 rows.
  RenderBuffer tall_y = buffer(0x1000000, 4096, 1024, 4096, Tiling::Y);
  CHECK(place_image(i945, tall_y, 4, 0, 2045, 64, 64, &r, &address) == Status::Ok);
  CHECK(address == 0x1000000 + uint64_t{2016} * 4096 && r.ymin == 29);
  // Refusals.
  CHECK(place_image(i945, tall, 4, 0, 4000, 64, 128, &r, &address) == Status::BadArgument);   // leaves the buffer
  RenderBuffer wide = buffer(0, 4096, 4096, 4);
  CHECK(place_image(i945, wide, 1, 1000, 0, 64, 4, &r, &address) == Status::Ok);
  CHECK(place_image(i945, wide, 1, 2000, 0, 64, 4, &r, &address) == Status::BadArgument);   // x past 2047
  CHECK(place_image(i945, tall, 4, 0, 0, 0, 4, &r, &address) == Status::BadArgument);
}

void test_load_state() {
  VertexFormat f;
  f.position = PositionFormat::Xyzw;
  f.diffuse = true;
  f.texcoords[0] = TexCoordFormat::Float2;
  f.texcoords[1] = TexCoordFormat::Half4;
  f.texcoords[3] = TexCoordFormat::Float1;
  CHECK(vertex_dwords(f) == 4 + 1 + 2 + 2 + 1);
  CHECK(s2_word(f) == 0xffff3f50u);
  CHECK(s4_vertex_bits(f) == (0x400u | 0x80u));
  f.point_width = f.specular_fog = f.fog_parameter = true;
  CHECK(vertex_dwords(f) == 13);
  CHECK(s4_vertex_bits(f) == (0x1000u | 0x800u | 0x400u | 0x80u | 0x4u));

  uint32_t word = 0;
  CHECK(s0_word(0x0FFFFFFC, true, &word) && word == 0x0FFFFFFD);
  CHECK(!s0_word(0x10000000, false, &word));   // 9.6 / S0 27:2: below 256 MiB
  CHECK(!s0_word(0x1002, false, &word));
  CHECK(s1_word(8, 8, 0, &word) && word == 0x08080000);
  CHECK(!s1_word(64, 64, 0, &word) && !s1_word(0, 0, 0, &word) && !s1_word(8, 8, 0x10000, &word));

  TexCoordFlags flags[kTexCoordSets] = {};
  flags[0].no_perspective = true;
  flags[7].wrap_shortest_s = true;
  flags[2].wrap_shortest_t = flags[2].wrap_shortest_r = true;
  CHECK(s3_word(flags) == (0x1u | (0x6u << 8) | (0x8u << 28)));

  CHECK(point_width_field(0.2f) == 1 && point_width_field(2.5f) == 3 && point_width_field(1000.0f) == 255 && point_width_field(0.0f / 0.0f) == 1);
  CHECK(line_width_field(1.0f) == 2 && line_width_field(0.1f) == 1 && line_width_field(2.9f) == 5 && line_width_field(100.0f) == 15);
  RasterState raster;
  raster.point_size = 4.0f;
  raster.line_width = 1.0f;
  raster.flat_shade = true;
  raster.cull = CullMode::Clockwise;
  raster.sprite_points = true;
  VertexFormat xyz;
  CHECK(s4_word(raster, xyz) == ((4u << 23) | (2u << 19) | 0x40000u | 0x10000u | 0x8000u | (2u << 13) | 0x40u | 0x2u));

  CHECK(cull_mode_for(false, true, true) == CullMode::Clockwise);
  CHECK(cull_mode_for(false, true, false) == CullMode::CounterClockwise);
  CHECK(cull_mode_for(true, false, true) == CullMode::CounterClockwise);
  CHECK(cull_mode_for(true, true, false) == CullMode::Both);
  CHECK(cull_mode_for(false, false, true) == CullMode::None);

  PixelState p;
  p.write_disable_alpha = true;
  p.stencil_test = p.stencil_write = true;
  p.front = {CompareFunc::Equal, StencilOp::Zero, StencilOp::IncrementWrap, StencilOp::Invert, 0x5a, 0xff, 0xff};
  p.logic_op_enable = true;
  CHECK(s5_word(p) == (0x80000000u | (0x5au << 16) | (3u << 13) | (1u << 10) | (5u << 7) | (7u << 4) | 0x8u | 0x4u | 0x1u));
  p.alpha_test = true;
  p.alpha_func = CompareFunc::Greater;
  p.alpha_reference = 0x80;
  p.depth_test = p.depth_write = true;
  p.depth_func = CompareFunc::LessEqual;
  p.blend = true;
  p.blend_func = BlendFunc::ReverseSubtract;
  p.src_factor = BlendFactor::SrcAlpha;
  p.dst_factor = BlendFactor::InvSrcAlpha;
  CHECK(s6_word(p, &word));
  CHECK(word == (0x80000000u | (5u << 28) | (0x80u << 20) | 0x80000u | (4u << 16) | 0x8000u | (2u << 12) | (5u << 8) | (6u << 4) | 0x8u | 0x4u | 2u));
  p.provoking_vertex = 1;
  CHECK(!s6_word(p, &word));
  p.provoking_vertex = 0;
  p.src_factor = static_cast<BlendFactor>(0);
  CHECK(!s6_word(p, &word));

  Batch b;
  const uint32_t seven[7] = {0, 0x08080000, 0xffffffff, 0, 0, 0, 0};
  CHECK(emit_load_state_immediate1(b.w, 0x7f, ArrayView<const uint32_t>(seven)) == Status::Ok);
  CHECK(b.words()[0] == 0x7d0407f6);
  b.reset();
  CHECK(emit_load_state_immediate1(b.w, 0x03, ArrayView<const uint32_t>(seven)) == Status::BadArgument);   // count mismatch
  CHECK(emit_load_state_immediate1(b.w, 0, ArrayView<const uint32_t>()) == Status::BadArgument);
  CHECK(b.w.count() == 0);
  CHECK(emit_load_state_immediate1(b.w, 0x12, ArrayView<const uint32_t>(seven, 2)) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d040121, 0, 0x08080000}));
}

void test_per_draw_packets() {
  Batch b;
  CHECK(emit_modes4(b.w, LogicOp::Xor, 0x0f, 0xf0) == Status::Ok);
  IndependentAlpha a{true, BlendFunc::Max, BlendFactor::One, BlendFactor::One};
  CHECK(emit_independent_alpha_blend(b.w, a) == Status::Ok);
  CHECK(emit_constant_blend_color(b.w, 0x11223344) == Status::Ok);
  StencilFace back{CompareFunc::NotEqual, StencilOp::Replace, StencilOp::DecrementSaturate, StencilOp::IncrementSaturate, 0x7f, 0x3c, 0xc3};
  CHECK(emit_back_stencil(b.w, true, back) == Status::Ok);
  CHECK(emit_back_stencil(b.w, false, back) == Status::Ok);
  CHECK(emit_stipple(b.w, true, 0xa5c3) == Status::Ok);
  CHECK(emit_scissor_enable(b.w, true) == Status::Ok);
  CHECK(emit_scissor_enable(b.w, false) == Status::Ok);
  CHECK(emit_scissor_rectangle(b.w, 10, 20, 100, 200) == Status::Ok);
  CHECK(emit_depth_offset_scale(b.w, 2.0f) == Status::Ok);
  CHECK(emit_fog_color(b.w, 0x12, 0x34, 0x56) == Status::Ok);
  CHECK(emit_fog_mode(b.w, FogFunction::PixelLinear, true, 1u << 13, 1u << 16, 1u << 15) == Status::Ok);
  CHECK(emit_modes5(b.w, true, true) == Status::Ok);
  CHECK(emit_default_values(b.w, 0xff000000, 0x00ffffff, 1.0f) == Status::Ok);
  const std::vector<uint32_t> expected = {
      0x6d000000u | 0x800000 | (6u << 18) | 0x20000 | (0x0fu << 8) | 0x10000 | 0xf0,
      0x6b000000u | 0x800000 | 0x400000 | 0x200000 | (4u << 16) | 0x800 | (2u << 6) | 0x20 | 2,
      0x7d880000, 0x11223344,
      0x68000000u | 0x800000 | (0x7fu << 15) | 0x4000 | (6u << 11) | (2u << 8) | (4u << 5) | (3u << 2) | 0x3,
      0x69000000u | 0x20000 | (0x3cu << 8) | 0x10000 | 0xc3,
      0x68000002u,
      0x7d830000, 0x1a5c3,
      0x7c800003, 0x7c800002,
      0x7d810001, (20u << 16) | 10, (200u << 16) | 100,
      0x7d970000, fbits(2.0f),
      0x75123456,
      0x7d890002, 0x80000000u | (3u << 28) | 0x08000000 | 0x02000000 | 0x01000000 | 0x00800000 | ((1u << 13) << 4), 1u << 16, 1u << 15,
      0x6c050000,
      0x7d990000, 0xff000000, 0x7d9a0000, 0x00ffffff, 0x7d980000, fbits(1.0f)};
  CHECK(b.words() == expected);

  b.reset();
  CHECK(emit_scissor_rectangle(b.w, 10, 0, 9, 0) == Status::BadArgument);
  CHECK(emit_scissor_rectangle(b.w, 0, 0, 2048, 0) == Status::BadArgument);
  CHECK(emit_fog_mode(b.w, FogFunction::PixelExp, false, 0x10000, 0, 0) == Status::BadArgument);    // C1 is 16 bits
  CHECK(emit_fog_mode(b.w, FogFunction::PixelExp, false, 0, 0x80000000u, 0) == Status::BadArgument); // sign not documented
  CHECK(emit_depth_offset_scale(b.w, 0.0f / 0.0f) == Status::BadArgument);
  CHECK(emit_independent_alpha_blend(b.w, IndependentAlpha{true, static_cast<BlendFunc>(5), BlendFactor::One, BlendFactor::One}) == Status::BadArgument);
  CHECK(b.w.count() == 0);

  // Stipple reduction: rows 0, 4, 8, 12, low 4 bits.
  uint32_t rows[32] = {};
  rows[0] = 0xfffffff1;
  rows[4] = 0x2;
  rows[8] = 0x13;
  rows[12] = 0x4;
  rows[1] = rows[13] = 0xf;   // ignored
  CHECK(stipple_reduce(rows) == 0x1234);

  // Two-sided stencil: swapped for a counter-clockwise front.
  StencilFace f1, b1, hf, hb;
  f1.reference = 1;
  b1.reference = 2;
  stencil_faces_for(true, f1, b1, &hf, &hb);
  CHECK(hf.reference == 2 && hb.reference == 1);
  stencil_faces_for(false, f1, b1, &hf, &hb);
  CHECK(hf.reference == 1 && hb.reference == 2);
}

void test_primitives() {
  Batch b;
  const uint32_t tri[9] = {fbits(0), fbits(0), fbits(0.5f), fbits(10), fbits(0), fbits(0.5f), fbits(0), fbits(10), fbits(0.5f)};
  CHECK(emit_inline_primitive(b.w, PrimitiveType::TriangleList, 3, ArrayView<const uint32_t>(tri)) == Status::Ok);
  CHECK(b.words()[0] == (0x7f000000u | 8));
  CHECK(b.w.count() == 10);
  b.reset();
  CHECK(emit_inline_primitive(b.w, PrimitiveType::RectList, 3, ArrayView<const uint32_t>(tri)) == Status::Ok);
  CHECK(b.words()[0] == (0x7f000000u | (7u << 18) | 8));
  b.reset();
  CHECK(emit_inline_primitive(b.w, PrimitiveType::TriangleList, 3, ArrayView<const uint32_t>(tri, 6)) == Status::BadArgument);   // 2 vertices
  CHECK(emit_inline_primitive(b.w, PrimitiveType::TriangleList, 2, ArrayView<const uint32_t>(tri)) == Status::BadArgument);      // 4.5 vertices
  CHECK(emit_inline_primitive(b.w, PrimitiveType::Dib, 3, ArrayView<const uint32_t>(tri)) == Status::Unsupported);
  CHECK(emit_inline_primitive(b.w, PrimitiveType::ZoneInit, 3, ArrayView<const uint32_t>(tri)) == Status::Unsupported);
  CHECK(emit_inline_primitive(b.w, PrimitiveType::ClearRect, 3, ArrayView<const uint32_t>(tri)) == Status::Unsupported);
  CHECK(emit_inline_primitive(b.w, static_cast<PrimitiveType>(0xb), 3, ArrayView<const uint32_t>(tri)) == Status::BadArgument);
  CHECK(emit_inline_primitive(b.w, PrimitiveType::LineList, 3, ArrayView<const uint32_t>(tri)) == Status::BadArgument);   // 3 vertices
  CHECK(b.w.count() == 0);
  CHECK(vertex_count_valid(PrimitiveType::TriangleStrip, 3) && !vertex_count_valid(PrimitiveType::TriangleFan, 2));
  CHECK(vertex_count_valid(PrimitiveType::LineStrip, 2) && !vertex_count_valid(PrimitiveType::LineStrip, 1));
  CHECK(vertex_count_valid(PrimitiveType::PointList, 1) && !vertex_count_valid(PrimitiveType::PointList, 0));
  CHECK(vertex_count_valid(PrimitiveType::Polygon, 5) && vertex_count_valid(PrimitiveType::TriangleStripReversed, 4));

  CHECK(emit_indirect_sequential(b.w, PrimitiveType::TriangleStrip, 100, 4) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7f000000u | (1u << 18) | 0x800000 | 4, 100}));
  b.reset();
  CHECK(emit_indirect_sequential(b.w, PrimitiveType::TriangleStrip, 0x1ffff, 4) == Status::BadArgument);
  CHECK(emit_indirect_sequential(b.w, PrimitiveType::PointList, 0, 0x20000) == Status::BadArgument);
  CHECK(emit_indirect_sequential(b.w, PrimitiveType::PointList, 0, 0) == Status::BadArgument);

  const uint16_t idx[3] = {1, 2, 3};
  CHECK(emit_indirect_indexed(b.w, PrimitiveType::TriangleList, ArrayView<const uint16_t>(idx)) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7f000000u | 0x800000 | 0x20000 | 3, 0x00020001, 0x00000003}));
  b.reset();
  CHECK(emit_indirect_indexed(b.w, PrimitiveType::TriangleList, ArrayView<const uint16_t>(idx), true) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7f000000u | 0x800000 | 0x20000, 0x00020001, 0xffff0003}));
  b.reset();
  const uint16_t idx4[4] = {4, 5, 6, 7};
  CHECK(emit_indirect_indexed(b.w, PrimitiveType::LineList, ArrayView<const uint16_t>(idx4), true) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7f000000u | (5u << 18) | 0x800000 | 0x20000, 0x00050004, 0x00070006, 0x0000ffff}));
  b.reset();
  const uint16_t with_end[3] = {1, 0xffff, 3};
  CHECK(emit_indirect_indexed(b.w, PrimitiveType::TriangleList, ArrayView<const uint16_t>(with_end), true) == Status::BadArgument);
  CHECK(emit_indirect_indexed(b.w, PrimitiveType::TriangleList, ArrayView<const uint16_t>(with_end), false) == Status::Ok);   // fixed count: fine
  b.reset();
  CHECK(emit_indirect_indexed(b.w, PrimitiveType::TriangleList, ArrayView<const uint16_t>(idx, 2)) == Status::BadArgument);
  CHECK(b.w.count() == 0);
}

void test_clears() {
  Batch b;
  ClearRequest q;
  q.color = true;
  q.depth = true;
  q.color_argb = 0x80ff4020;
  q.depth_value = 1.0f;
  q.stencil_value = 0x33;
  q.x1 = 0, q.y1 = 0, q.x2 = 640, q.y2 = 480;
  CHECK(emit_clear(b.w, q) == Status::Ok);
  const std::vector<uint32_t> expected = {0x7c800002, 0x7d9c0005, 0x10006, 0x80ff4020, 0x00ffffff, 0x80ff4020, fbits(1.0f), 0x33,
                                          0x7f000000u | (0xau << 18) | 5, fbits(640), fbits(480), fbits(0), fbits(480), fbits(0), fbits(0)};
  CHECK(b.words() == expected);
  b.reset();
  q.scissored = true;
  q.color = false;
  q.stencil = true;
  CHECK(emit_clear(b.w, q) == Status::Ok);
  CHECK(b.words()[0] == 0x7d9c0005 && b.words()[1] == 0x10003 && b.w.count() == 14);
  b.reset();

  // 16-bit colour with 32-bit depth: two sequences, and 32-bit depth adds the stencil bit.
  ClearRequest mixed = q;
  mixed.color = true;
  mixed.stencil = false;
  mixed.color_format = ColorFormat::Rgb565;
  CHECK(emit_clear(b.w, mixed) == Status::BadArgument);
  ClearRequest plan[2];
  CHECK(clear_plan(mixed, false, plan) == 2);
  CHECK(plan[0].color && !plan[0].depth && !plan[0].stencil);
  CHECK(!plan[1].color && plan[1].depth && plan[1].stencil);
  CHECK(clear_plan(mixed, true, plan) == 2 && !plan[1].stencil);   // keep a real stencil plane
  ClearRequest same = mixed;
  same.color_format = ColorFormat::Argb8888;
  CHECK(clear_plan(same, false, plan) == 1 && plan[0].color && plan[0].depth && plan[0].stencil);
  ClearRequest d16 = same;
  d16.color_format = ColorFormat::Rgb565;
  d16.depth_format = DepthFormat::Fixed16;
  CHECK(clear_plan(d16, false, plan) == 1 && !plan[0].stencil);   // 16-bit depth: no stencil

  // Refusals.
  ClearRequest bad = same;
  bad.x2 = 0;
  CHECK(emit_clear(b.w, bad) == Status::BadArgument);
  bad = same;
  bad.y2 = 2049;
  CHECK(emit_clear(b.w, bad) == Status::BadArgument);
  bad = same;
  bad.depth_value = 1.5f;
  CHECK(emit_clear(b.w, bad) == Status::BadArgument);
  bad = d16;
  bad.color = false;
  bad.stencil = true;
  CHECK(emit_clear(b.w, bad) == Status::BadArgument);   // stencil in a 16-bit buffer
  ClearRequest nothing;
  nothing.x2 = nothing.y2 = 1;
  CHECK(emit_clear(b.w, nothing) == Status::BadArgument);
  CHECK(b.w.count() == 0);

  // Native packing (dwords 2 and 3).
  CHECK(pack_native_color(ColorFormat::Rgb565, 0xffff0000) == 0xf800f800u);
  CHECK(pack_native_color(ColorFormat::Argb1555, 0x8000ff00) == 0x83e083e0u);
  CHECK(pack_native_color(ColorFormat::Argb4444, 0x12345678) == 0x13571357u);
  CHECK(pack_native_color(ColorFormat::R8, 0x00aabbcc) == 0xbbbbbbbbu);
  CHECK(pack_native_color(ColorFormat::Argb2101010, 0xffffffff) == 0xffffffffu);
  CHECK(pack_native_depth(DepthFormat::Fixed16, 1.0f) == 0xffffffffu);
  CHECK(pack_native_depth(DepthFormat::Fixed16, 0.5f) == 0x80008000u);
  CHECK(pack_native_depth(DepthFormat::Fixed24, 0.0f) == 0);
  CHECK(pack_native_depth(DepthFormat::Float16, 0.5f) == 0);
}

void test_addresses() {
  CHECK(address_fits(0x1ffffffc, 4, kMapAddressBits));
  CHECK(!address_fits(0x1ffffffc, 8, kMapAddressBits));       // textures below 512 MiB (MS2 28:2)
  CHECK(!address_fits(0x0ffffffc, 8, kVertexBufferAddressBits));   // vertex buffers below 256 MiB (S0 27:2)
  CHECK(address_fits(0xfffffffc, 4, kBufferInfoAddressBits));
  CHECK(!address_fits(0x100000001ull, 4, kBufferInfoAddressBits));
  CHECK(!address_fits(0x1000, 0, kBufferInfoAddressBits));
  CHECK(!address_fits(0x1001, 4, kBufferInfoAddressBits));
}

// ---- fragment programs ----

const Reg R0{RegType::R, 0}, R1{RegType::R, 1}, U0{RegType::U, 0}, OC{RegType::OC, 0}, OD{RegType::OD, 0};
const Reg T0{RegType::T, 0}, T8{RegType::T, 8}, C0{RegType::Const, 0}, C1{RegType::Const, 1};

void test_program_encoding() {
  // 11.10 "minimal program": MOV OC with channel selects 5, 4, 4, 5 (opaque red), header 0x7d050002, third dword 0.
  FragmentProgramBuilder pb;
  CHECK(pb.alu(AluOp::Mov, OC, kMaskAll, false, src(R0, Channel::One, Channel::Zero, Channel::Zero, Channel::One)));
  FragmentProgram p;
  const char* message = nullptr;
  CHECK(pb.finish(&p, &message) == Status::Ok);
  Batch b;
  CHECK(emit_fragment_program(b.w, p) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d050002, 0x02000000u | (4u << 19) | (0xfu << 10), 0x54450000, 0}));
  CHECK(emit_fragment_constants(b.w, p) == Status::Ok && b.w.count() == 4);   // no constants: nothing

  // A textured, modulated program with a constant, encoded field by field.
  FragmentProgramBuilder t;
  CHECK(t.declare_input(0, kMaskXy));
  CHECK(t.declare_input(kTDiffuse, kMaskAll));
  CHECK(t.declare_sampler(0, SamplerType::Tex2D));
  CHECK(t.tex(TexOp::Texld, R0, 0, T0));
  CHECK(t.alu(AluOp::Mul, R0, kMaskAll, false, src(R0), src(T8)));
  CHECK(t.alu(AluOp::Mad, OC, kMaskAll, true, src(R0), negated(src(C1, Channel::X, Channel::Y, Channel::Z, Channel::One)), src(C1)));
  CHECK(t.set_constant(1, 0.5f, 0.25f, 0.125f, 1.0f));
  CHECK(t.finish(&p, &message) == Status::Ok);
  CHECK(p.instructions == 6 && p.declarations == 3 && p.alu == 2 && p.tex == 1 && p.phases == 1 && p.constant_mask == 2);
  CHECK(p.words[0] == (0x19000000u | (1u << 19) | (0u << 14) | (3u << 10)));
  CHECK(p.words[3] == (0x19000000u | (1u << 19) | (8u << 14) | (0xfu << 10)));
  CHECK(p.words[6] == (0x19000000u | (3u << 19)));
  CHECK(p.words[9] == 0x15000000u && p.words[10] == (1u << 24) && p.words[11] == 0);
  CHECK(p.words[12] == (0x03000000u | (0xfu << 10)));
  CHECK(p.words[13] == (0x01230000u | (1u << 13) | (8u << 8) | 0x01u));
  CHECK(p.words[14] == (0x23000000u));
  CHECK(p.words[15] == (0x04000000u | 0x400000u | (4u << 19) | (0xfu << 10)));
  CHECK(p.words[16] == (0x01230000u | (2u << 13) | (1u << 8) | 0x89u));
  CHECK(p.words[17] == (0xad000000u | (2u << 21) | (1u << 16) | 0x0123u));
  b.reset();
  CHECK(emit_fragment_constants(b.w, p) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x7d060004, 2, fbits(0.5f), fbits(0.25f), fbits(0.125f), fbits(1.0f)}));
  b.reset();
  CHECK(emit_fragment_program(b.w, p) == Status::Ok && b.words()[0] == (0x7d050000u | 17));

  // The output swizzle MOV and TEXKILL.
  FragmentProgramBuilder s;
  CHECK(s.declare_input(0, kMaskAll));
  CHECK(s.tex(TexOp::Texkill, Reg{}, 0, T0));
  CHECK(s.alu(AluOp::Mov, OC, kMaskAll, false, src(T0)));
  CHECK(s.output_swizzle(Channel::Z, Channel::Y, Channel::X, Channel::W));
  CHECK(s.finish(&p, &message) == Status::Ok);
  CHECK(p.words[3] == 0x18000000u && p.words[4] == (1u << 24));
  CHECK(p.words[9] == (0x02000000u | (4u << 19) | (0xfu << 10) | (4u << 7)) && p.words[10] == 0x21030000u);
}

void test_program_rules() {
  FragmentProgram p;
  const char* message = nullptr;
  {  // two distinct constants in one instruction
    FragmentProgramBuilder b;
    b.set_constant(0, 1, 1, 1, 1);
    b.set_constant(1, 1, 1, 1, 1);
    CHECK(!b.alu(AluOp::Add, R0, kMaskAll, false, src(C0), src(C1)));
    CHECK(b.finish(&p, &message) == Status::BadArgument && message != nullptr);
  }
  {  // the same constant twice is fine
    FragmentProgramBuilder b;
    b.set_constant(0, 1, 1, 1, 1);
    CHECK(b.alu(AluOp::Mad, OC, kMaskAll, false, src(C0), src(C0), src(C0, Channel::W, Channel::W, Channel::W, Channel::W)));
    CHECK(b.finish(&p, &message) == Status::Ok);
  }
  {  // a constant read but never set
    FragmentProgramBuilder b;
    CHECK(b.alu(AluOp::Mov, OC, kMaskAll, false, src(C0)));
    CHECK(b.finish(&p, &message) == Status::BadArgument);
  }
  {  // undeclared T and S
    FragmentProgramBuilder b;
    CHECK(b.alu(AluOp::Mov, OC, kMaskAll, false, src(T0)));
    CHECK(b.finish(&p, &message) == Status::BadArgument);
    FragmentProgramBuilder c;
    c.declare_input(0, kMaskAll);
    CHECK(c.tex(TexOp::Texld, OC, 3, T0));
    CHECK(c.finish(&p, &message) == Status::BadArgument);
  }
  {  // declarations: twice, masks, numbers
    FragmentProgramBuilder b;
    CHECK(b.declare_input(1, kMaskXyz));
    CHECK(!b.declare_input(1, kMaskXyz));
    FragmentProgramBuilder c;
    CHECK(!c.declare_input(8, kMaskX | kMaskZ));   // XZ
    FragmentProgramBuilder d;
    CHECK(!d.declare_input(9, kMaskX | kMaskW));   // XW
    FragmentProgramBuilder e;
    CHECK(!e.declare_input(11, kMaskAll));
    FragmentProgramBuilder f;
    CHECK(!f.declare_sampler(16, SamplerType::Tex2D));
    FragmentProgramBuilder g;
    CHECK(g.declare_input(kTFogW, kMaskW) && g.declare_sampler(15, SamplerType::Volume));
  }
  {  // 27 declarations at most
    FragmentProgramBuilder b;
    for (uint8_t i = 0; i < 11; ++i) CHECK(b.declare_input(i, kMaskAll));
    for (uint8_t i = 0; i < 16; ++i) CHECK(b.declare_sampler(i, SamplerType::Tex2D));
    CHECK(b.alu(AluOp::Mov, OC, kMaskAll, false, src(T0)));
    CHECK(b.finish(&p, &message) == Status::Ok && p.declarations == 27);
  }
  {  // 64 arithmetic instructions at most, 32 texture instructions at most
    FragmentProgramBuilder b;
    for (int i = 0; i < 64; ++i) CHECK(b.alu(AluOp::Mov, R0, kMaskAll, false, src(R0, Channel::One, Channel::One, Channel::One, Channel::One)));
    CHECK(!b.alu(AluOp::Mov, R0, kMaskAll, false, src(R0)));
    FragmentProgramBuilder c;
    c.declare_input(0, kMaskAll);
    c.declare_sampler(0, SamplerType::Tex2D);
    for (int i = 0; i < 32; ++i) CHECK(c.tex(TexOp::Texld, R1, 0, T0));
    CHECK(!c.tex(TexOp::Texld, R1, 0, T0));
  }
  {  // phases: a dependent read starts a new phase; four at most
    FragmentProgramBuilder b;
    b.declare_input(0, kMaskAll);
    b.declare_sampler(0, SamplerType::Tex2D);
    CHECK(b.tex(TexOp::Texld, R0, 0, T0));    // phase 1
    CHECK(b.phase() == 1);
    CHECK(b.tex(TexOp::Texld, R1, 0, R0));    // R0 written in phase 1: phase 2
    CHECK(b.phase() == 2);
    CHECK(b.tex(TexOp::Texld, R0, 0, R1));    // phase 3
    CHECK(b.tex(TexOp::Texld, R1, 0, R0));    // phase 4
    CHECK(b.phase() == 4);
    CHECK(!b.tex(TexOp::Texld, R0, 0, R1));   // a fifth
    FragmentProgramBuilder c;
    c.declare_input(0, kMaskAll);
    c.declare_sampler(0, SamplerType::Tex2D);
    CHECK(c.alu(AluOp::Mov, R0, kMaskAll, false, src(T0)));
    CHECK(c.tex(TexOp::Texld, OC, 0, R0));    // OC destination and an R coordinate of this phase: two more
    CHECK(c.phase() == 3);
    FragmentProgramBuilder d;
    d.declare_input(0, kMaskAll);
    d.declare_sampler(0, SamplerType::Tex2D);
    CHECK(d.tex(TexOp::Texld, R0, 0, T0));
    CHECK(d.tex(TexOp::Texld, R1, 0, T0));    // T coordinates never add a phase
    CHECK(d.phase() == 1);
  }
  {  // U temporaries do not survive a phase boundary
    FragmentProgramBuilder b;
    b.declare_input(0, kMaskAll);
    b.declare_sampler(0, SamplerType::Tex2D);
    CHECK(b.alu(AluOp::Mov, U0, kMaskAll, false, src(T0)));
    CHECK(b.tex(TexOp::Texld, R0, 0, T0));
    CHECK(b.tex(TexOp::Texld, R1, 0, R0));    // phase 2
    CHECK(!b.alu(AluOp::Mov, OC, kMaskAll, false, src(U0)));
    FragmentProgramBuilder c;
    c.declare_input(0, kMaskAll);
    c.declare_sampler(0, SamplerType::Tex2D);
    CHECK(c.alu(AluOp::Mov, U0, kMaskAll, false, src(T0)));
    CHECK(c.tex(TexOp::Texld, R0, 0, U0));    // same phase: fine
    CHECK(c.alu(AluOp::Mov, OC, kMaskAll, false, src(U0)));
    CHECK(c.finish(&p, &message) == Status::Ok);
    FragmentProgramBuilder d;
    CHECK(!d.alu(AluOp::Mov, OC, kMaskAll, false, src(U0)));   // never written
    FragmentProgramBuilder e;
    CHECK(!e.alu(AluOp::Mov, Reg{RegType::U, 3}, kMaskAll, false, src(R0)));   // U3 does not exist
  }
  {  // operand rules
    FragmentProgramBuilder b;
    b.set_constant(0, 0, 0, 0, 0);
    CHECK(!b.tex(TexOp::Texld, R0, 0, C0));   // a CONST coordinate
    FragmentProgramBuilder c;
    CHECK(!c.alu(AluOp::Mov, Reg{RegType::T, 0}, kMaskAll, false, src(R0)));   // T is not a destination
    FragmentProgramBuilder d;
    CHECK(!d.alu(AluOp::Mov, Reg{RegType::OC, 1}, kMaskAll, false, src(R0)));  // OC register 0 only
    FragmentProgramBuilder e;
    CHECK(!e.alu(AluOp::Add, R0, kMaskAll, false, src(R0)));   // ADD needs two sources
    FragmentProgramBuilder f;
    CHECK(!f.alu(AluOp::Mov, R0, kMaskAll, false, src(R0), src(R1)));   // MOV takes one
    FragmentProgramBuilder g;
    CHECK(!g.alu(AluOp::Mod, R0, kMaskAll, false, src(R0)));   // MOD: undocumented
    FragmentProgramBuilder h;
    CHECK(!h.alu(AluOp::Mov, R0, 0, false, src(R0)));          // empty mask
    FragmentProgramBuilder i;
    CHECK(!i.alu(AluOp::Mov, R0, kMaskAll, false, src(Reg{RegType::S, 0})));
    FragmentProgramBuilder j;
    CHECK(!j.alu(AluOp::Mov, R0, kMaskAll, false, src(R0, Channel::X, Channel::Y, Channel::Z, static_cast<Channel>(6))));
    FragmentProgramBuilder k;
    CHECK(k.finish(&p, &message) == Status::BadArgument);    // empty program
    FragmentProgramBuilder l;
    CHECK(l.alu(AluOp::Mov, OD, kMaskAll, false, src(R0)));
    CHECK(l.alu(AluOp::Mov, OD, kMaskW, false, src(OD, Channel::Z, Channel::Z, Channel::Z, Channel::Z)));
    CHECK(l.finish(&p, &message) == Status::Ok && p.writes_depth);
  }
}

// ---- the emitter ----

FragmentProgram simple_program(bool depth_out) {
  FragmentProgramBuilder b;
  b.declare_input(kTDiffuse, kMaskAll);
  b.alu(AluOp::Mov, OC, kMaskAll, false, src(T8));
  if (depth_out) b.alu(AluOp::Mov, OD, kMaskW, false, src(T8, Channel::Z, Channel::Z, Channel::Z, Channel::Z));
  FragmentProgram p;
  const char* m = nullptr;
  if (b.finish(&p, &m) != Status::Ok) printf("program: %s\n", m);
  return p;
}

RenderState base_state(const FragmentProgram* program) {
  RenderState s;
  s.vertex.diffuse = true;
  s.color = buffer(0x100000, 4096, 1024, 768, Tiling::X);
  s.has_depth = true;
  s.depth = buffer(0x600000, 4096, 1024, 768, Tiling::Y);
  s.program = program;
  s.rect.xmax = 1023;
  s.rect.ymax = 767;
  return s;
}

// Index of the first dword equal to `value` at or after `from`, or -1.
int find(const std::vector<uint32_t>& v, uint32_t value, size_t from = 0) {
  for (size_t i = from; i < v.size(); ++i)
    if (v[i] == value) return static_cast<int>(i);
  return -1;
}

void test_emitter() {
  const Chip i945 = chip_of(0x2772), i915 = chip_of(0x2582);
  const FragmentProgram program = simple_program(false), depth_program = simple_program(true);
  IntelGen3StateEmitter e(i945);
  Batch b;
  RenderState s = base_state(&program);
  CHECK(e.emit(b.w, s) == Status::Ok);
  std::vector<uint32_t> first = b.words();
  // Order of 11.2: invariant (AA first), LIS, dynamic (modes 4), static (buffer info), program, drawing rectangle last; no flush.
  const int aa = find(first, 0x66014140), lis = find(first, 0x7d0407f6), modes4 = find(first, 0x6d000000u | 0x800000 | (0xcu << 18) | 0x2ff00 | 0x100ff);
  const int bufinfo = find(first, 0x7d8e0001), program_at = find(first, 0x7d050000u | 5), rect = find(first, 0x7d800003);
  CHECK(aa == 0 && lis > aa && modes4 > lis && bufinfo > modes4 && program_at > bufinfo && rect > program_at);
  CHECK(rect == static_cast<int>(first.size()) - 5);
  CHECK(find(first, 0x02000001) < 0 && find(first, 0x02000004) < 0);
  // Classic early depth: 945, tiled depth, program without depth output.
  const int vars = find(first, 0x7d850000);
  CHECK(vars > 0 && (first[vars + 1] & 0x80000000u) != 0);
  CHECK(classic_early_depth(i945, s) && !classic_early_depth(i915, s));

  // Same state again: nothing.
  b.reset();
  CHECK(e.emit(b.w, s) == Status::Ok && b.w.count() == 0);

  // A new colour buffer: MI_FLUSH | map cache invalidate first, then the static group and the drawing rectangle.
  b.reset();
  s.color.address = 0x2000000;
  CHECK(e.emit(b.w, s) == Status::Ok);
  std::vector<uint32_t> change = b.words();
  CHECK(change.size() == 1 + 8 + 5 && change[0] == 0x02000001 && change[1] == 0x7d8e0001 && change[3] == 0x2000000 && change[9] == 0x7d800003);
  CHECK(e.buffer_flushes() == 1 && e.pipeline_flushes() == 0);

  // Only the drawing origin moves: the pipeline flush and the rectangle.
  b.reset();
  s.rect.origin_x = 16;
  CHECK(e.emit(b.w, s) == Status::Ok);
  CHECK(b.words() == (std::vector<uint32_t>{0x02000004, 0x7d800003, 0, 0, (767u << 16) | 1023, 16}));
  // The clip changes, the origin stays: no flush.
  b.reset();
  s.rect.xmax = 511;
  CHECK(e.emit(b.w, s) == Status::Ok && b.words().size() == 5 && b.words()[0] == 0x7d800003);

  // A program writing depth turns early depth off: a pipeline flush, the static group, the new program, the rectangle.
  b.reset();
  s.program = &depth_program;
  CHECK(e.emit(b.w, s) == Status::Ok);
  std::vector<uint32_t> toggle = b.words();
  CHECK(toggle[0] == 0x02000004 && e.pipeline_flushes() == 2 && e.buffer_flushes() == 1);
  const int v2 = find(toggle, 0x7d850000);
  CHECK(v2 > 0 && (toggle[v2 + 1] & 0x80000000u) == 0 && find(toggle, 0x7d050000u | 8) > v2);

  // A blend change: only the LIS group.
  b.reset();
  s.pixel.blend = true;
  s.pixel.src_factor = BlendFactor::SrcAlpha;
  s.pixel.dst_factor = BlendFactor::InvSrcAlpha;
  CHECK(e.emit(b.w, s) == Status::Ok && b.words().size() == 8 && b.words()[0] == 0x7d0407f6);
  // A scissor change: only the dynamic group.
  b.reset();
  s.scissor = true;
  s.scissor_xmax = 100;
  s.scissor_ymax = 100;
  CHECK(e.emit(b.w, s) == Status::Ok && b.words().size() == 13 && b.words()[0] == (0x6d000000u | 0x800000 | (0xcu << 18) | 0x2ff00 | 0x100ff));

  // A clear: the scissor is turned off, so the dynamic group goes out again on the next emit.
  b.reset();
  ClearRequest q;
  q.color = q.depth = true;
  q.x2 = 512, q.y2 = 768;
  CHECK(e.clear(b.w, q, false) == Status::Ok);
  CHECK(b.words()[0] == 0x7c800002 && b.words()[2] == 0x10007);   // 32-bit depth: the stencil bit added
  b.reset();
  CHECK(e.emit(b.w, s) == Status::Ok && b.words().size() == 13);

  // A full batch: the emitter forgets everything and the next emit sends it all again.
  uint32_t tiny[8];
  IntelMemCommandWriter small{ArrayView<uint32_t>(tiny)};
  s.color.address = 0x3000000;   // a flush, the static group and the rectangle: 14 dwords
  CHECK(e.emit(small, s) == Status::NoSpace);
  CHECK(small.count() == 0);
  b.reset();
  CHECK(e.emit(b.w, s) == Status::Ok && b.words()[0] == 0x66014140);

  // invalidate(): the invariant block and every group again, no flush.
  e.invalidate();
  b.reset();
  CHECK(e.emit(b.w, s) == Status::Ok && b.words()[0] == 0x66014140 && b.w.count() > 40);

  // Refusals: no program, a bad buffer, a bad rectangle, Gen2; clear before any state.
  IntelGen3StateEmitter fresh(i945);
  b.reset();
  ClearRequest q2 = q;
  CHECK(fresh.clear(b.w, q2, false) == Status::NotReady);
  RenderState bad = s;
  bad.program = nullptr;
  CHECK(fresh.emit(b.w, bad) == Status::BadArgument);
  bad = s;
  bad.color.pitch = 4095;
  CHECK(fresh.emit(b.w, bad) == Status::BadArgument);
  bad = s;
  bad.rect.xmax = 4000;
  CHECK(fresh.emit(b.w, bad) == Status::BadArgument);
  CHECK(b.w.count() == 0);
  IntelGen3StateEmitter gen2(chip_of(0x3582));
  CHECK(gen2.emit(b.w, s) == Status::Unsupported);
}

void test_targets() {
  Channel sw[4];
  CHECK(target_output_swizzle(TargetOrder::Rgba, sw) && sw[0] == Channel::Z && sw[2] == Channel::X && sw[3] == Channel::W);
  CHECK(target_output_swizzle(TargetOrder::Luminance8, sw) && sw[0] == Channel::X && sw[1] == Channel::X && sw[3] == Channel::W);
  CHECK(target_output_swizzle(TargetOrder::Alpha8, sw) && sw[0] == Channel::W && sw[1] == Channel::W);
  CHECK(!target_output_swizzle(TargetOrder::Argb, sw) && !target_output_swizzle(TargetOrder::Xrgb, sw));

  PixelState p;
  IndependentAlpha a;
  uint32_t color = 0x11223344;
  p.write_disable_red = true;
  p.src_factor = BlendFactor::DstAlpha;
  p.dst_factor = BlendFactor::InvDstAlpha;
  adapt_to_target(TargetOrder::Rgba, &p, &a, &color);
  CHECK(!p.write_disable_red && p.write_disable_blue && color == 0x11443322 && p.src_factor == BlendFactor::DstAlpha);
  adapt_to_target(TargetOrder::Xrgb, &p, &a, &color);
  CHECK(p.src_factor == BlendFactor::One && p.dst_factor == BlendFactor::Zero);
  PixelState q;
  q.src_factor = BlendFactor::InvDstAlpha;
  q.dst_factor = BlendFactor::DstAlpha;
  q.write_disable_alpha = true;
  IndependentAlpha qa;
  qa.src = BlendFactor::DstAlpha;
  adapt_to_target(TargetOrder::Alpha8, &q, &qa, &color);
  CHECK(q.src_factor == BlendFactor::InvDstColor && q.dst_factor == BlendFactor::DstColor && qa.src == BlendFactor::DstColor && q.write_disable_green);
}

}  // namespace

int main() {
  test_invariant_and_indirect();
  test_buffers();
  test_place_image();
  test_load_state();
  test_per_draw_packets();
  test_primitives();
  test_clears();
  test_addresses();
  test_program_encoding();
  test_program_rules();
  test_emitter();
  test_targets();
  if (g_failed) {
    printf("IntelGen3Render3dTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("IntelGen3Render3dTest: all checks passed\n");
  return 0;
}
