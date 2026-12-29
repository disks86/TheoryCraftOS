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

// The draw side of a Mali CSF render pass (MaliValhallCsf/MaliCsfDraw) against docs/Hardware/Arm/MaliValhallCsf.md 10.10 and 11, the Descriptors and
// Commands companions and MaliValhallJm.md 11.5..11.7: blend equations worked out by hand as A + B x C (every case of the mapping, and the ones fixed
// function cannot do), the Blend, Depth/stencil and Draw descriptors and the DCD and Primitive flag words read back at the companion's bit positions, the
// pixel-kill rules, the IDVS staging registers of every version through the stream model (tests/FakeMaliCsfStream.hpp) at the register numbers of the
// IDVS SR enums, the RUN_IDVS / RUN_IDVS2 words, the tiler heap instructions; every refused draw.
#include <stdint.h>
#include <stdio.h>
#include <vector>
#include "FakeMaliCsfStream.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDraw.hpp"

using namespace hardware;
using namespace hardware::mali_csf;
using fake_mali_csf::Memory;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

constexpr uint64_t kArenaVa = 0x0000'0040'0010'0000ull;

// A Blend Function: A [1:0], negate A [3], B [5:4], negate B [7], C [10:8], invert C [11] (A: Zero 1, Src 2, Dest 3; B: Src Minus Dest 0, Src Plus
// Dest 1, Src 2, Dest 3; C: Zero 1, Src 2, Dest 3, Src x 2 4, Src Alpha 5, Dest Alpha 6, Constant 7).
constexpr uint32_t fn(uint32_t a, bool na, uint32_t b, bool nb, uint32_t c, bool ic) {
  return a | uint32_t{na} << 3 | b << 4 | uint32_t{nb} << 7 | c << 8 | uint32_t{ic} << 11;
}
constexpr uint32_t eq(uint32_t rgb, uint32_t alpha, uint32_t mask) { return rgb | alpha << 12 | mask << 28; }
constexpr uint32_t kReplace = fn(2, false, 2, false, 1, false);

BlendTarget blended(BlendFactor cs, BlendFactor cd, BlendOp cop, BlendFactor as, BlendFactor ad, BlendOp aop) {
  BlendTarget t;
  t.enabled = true;
  t.color = BlendChannel{cs, cd, cop};
  t.alpha = BlendChannel{as, ad, aop};
  return t;
}

uint32_t equation_of(uint32_t arch, const BlendTarget& t, Status* status, bool* reads) {
  uint32_t e = 0;
  *status = blend_equation(arch, t, &e, reads);
  return e;
}

void test_blend_equations() {
  Status s;
  bool reads = true;
  BlendTarget off;
  CHECK(equation_of(10, off, &s, &reads) == eq(kReplace, kReplace, 0xF) && s == Status::Ok && !reads);
  // Source over: rgb (SrcAlpha, InvSrcAlpha): complementary, dst + (src - dst) x src.a; alpha (One, InvSrcAlpha): src + dst x (1 - src.a).
  const uint32_t over = eq(fn(3, false, 0, false, 5, false), fn(2, false, 3, false, 2, true), 0xF);
  CHECK(equation_of(10, blended(BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, BlendOp::Add, BlendFactor::One, BlendFactor::InvSrcAlpha, BlendOp::Add),
                    &s, &reads) == over && s == Status::Ok && reads);
  // Additive (One, One); multiply (DstColor, Zero); 2 x src x dst; reverse subtract; subtract of a complementary pair; constants.
  const uint32_t add = fn(2, false, 3, false, 1, true);
  CHECK(equation_of(12, blended(BlendFactor::One, BlendFactor::One, BlendOp::Add, BlendFactor::One, BlendFactor::One, BlendOp::Add), &s, &reads) ==
        eq(add, add, 0xF));
  const uint32_t mul = fn(1, false, 2, false, 3, false);
  CHECK(equation_of(12, blended(BlendFactor::DstColor, BlendFactor::Zero, BlendOp::Add, BlendFactor::DstAlpha, BlendFactor::Zero, BlendOp::Add), &s, &reads) ==
        eq(mul, mul, 0xF) && reads);
  const uint32_t twice = fn(1, false, 3, false, 4, false);
  CHECK(equation_of(14, blended(BlendFactor::DstColor, BlendFactor::SrcColor, BlendOp::Add, BlendFactor::DstAlpha, BlendFactor::SrcAlpha, BlendOp::Add), &s,
                    &reads) == eq(twice, twice, 0xF));
  const uint32_t rsub = fn(2, true, 3, false, 1, true);
  CHECK(equation_of(10, blended(BlendFactor::One, BlendFactor::One, BlendOp::ReverseSubtract, BlendFactor::One, BlendFactor::One, BlendOp::ReverseSubtract),
                    &s, &reads) == eq(rsub, rsub, 0xF));
  const uint32_t sub = fn(3, true, 1, false, 5, false);   // src.a x s - (1 - src.a) x d = -d + (s + d) x src.a
  CHECK(equation_of(10, blended(BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, BlendOp::Subtract, BlendFactor::One, BlendFactor::Zero, BlendOp::Add), &s,
                    &reads) == eq(sub, fn(1, false, 2, false, 1, true), 0xF));
  const uint32_t rsub_pair = fn(3, false, 1, true, 5, false);   // (1 - src.a) x d - src.a x s = d - (s + d) x src.a
  CHECK(equation_of(10, blended(BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, BlendOp::ReverseSubtract, BlendFactor::One, BlendFactor::Zero, BlendOp::Add),
                    &s, &reads) == eq(rsub_pair, fn(1, false, 2, false, 1, true), 0xF));
  const uint32_t same = fn(1, false, 0, false, 5, false);   // (s - d) x src.a
  CHECK(equation_of(10, blended(BlendFactor::SrcAlpha, BlendFactor::SrcAlpha, BlendOp::Subtract, BlendFactor::One, BlendFactor::Zero, BlendOp::Add), &s,
                    &reads) == eq(same, fn(1, false, 2, false, 1, true), 0xF));
  const uint32_t dst_only = fn(1, false, 3, true, 6, true);   // 0 - d x (1 - dst.a)
  CHECK(equation_of(10, blended(BlendFactor::Zero, BlendFactor::InvDstAlpha, BlendOp::Subtract, BlendFactor::One, BlendFactor::Zero, BlendOp::Add), &s,
                    &reads) == eq(dst_only, fn(1, false, 2, false, 1, true), 0xF));
  const uint32_t one_dst = fn(3, true, 2, false, 2, false);   // s x s - d
  CHECK(equation_of(10, blended(BlendFactor::SrcColor, BlendFactor::One, BlendOp::Subtract, BlendFactor::One, BlendFactor::Zero, BlendOp::Add), &s,
                    &reads) == eq(one_dst, fn(1, false, 2, false, 1, true), 0xF));
  const uint32_t constant = fn(3, false, 0, false, 7, false);
  CHECK(equation_of(10, blended(BlendFactor::Constant, BlendFactor::InvConstant, BlendOp::Add, BlendFactor::One, BlendFactor::Zero, BlendOp::Add), &s,
                    &reads) == eq(constant, fn(1, false, 2, false, 1, true), 0xF));
  // Fixed function cannot do these.
  equation_of(10, blended(BlendFactor::SrcAlpha, BlendFactor::DstColor, BlendOp::Add, BlendFactor::One, BlendFactor::Zero, BlendOp::Add), &s, &reads);
  CHECK(s == Status::Unsupported);
  equation_of(10, blended(BlendFactor::DstColor, BlendFactor::SrcColor, BlendOp::Subtract, BlendFactor::One, BlendFactor::Zero, BlendOp::Add), &s, &reads);
  CHECK(s == Status::Unsupported);
  // A partial write mask reads the destination, even as a replace.
  BlendTarget masked;
  masked.write_mask = 0x7;
  CHECK(equation_of(10, masked, &s, &reads) == eq(kReplace, kReplace, 0x7) && reads);
  masked.write_mask = 0x10;
  equation_of(10, masked, &s, &reads);
  CHECK(s == Status::InvalidArgument);
}

void test_blend_descriptors() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    Memory m(kArenaVa, 512);
    DescriptorArena arena(ByteView(m.host.data(), m.host.size()), kArenaVa);
    std::vector<BlendTarget> targets(4);
    targets[1].write_mask = 0;   // not written: Off
    targets[2] = blended(BlendFactor::SrcAlpha, BlendFactor::InvSrcAlpha, BlendOp::Add, BlendFactor::One, BlendFactor::InvSrcAlpha, BlendOp::Add);
    targets[2].format = ColorFormat::B8G8R8A8Srgb;
    targets[3] = blended(BlendFactor::Constant, BlendFactor::InvConstant, BlendOp::Add, BlendFactor::One, BlendFactor::Zero, BlendOp::Add);
    targets[3].constant = 0x8000;
    uint64_t va = 0, value = 0;
    CHECK(encode_blend_array(arch, ArrayView<const BlendTarget>(targets.data(), targets.size()), arena, &va, &value) == Status::Ok);
    CHECK(va % 64 == 0 && value == (va | 4));
    // 0: Opaque (1) with the fixed-function words (4 components [4:3], RT 0, RGBA8 UNORM); enable [9], round to FB precision [11].
    CHECK(m.word(va, 0) == (1u << 9 | 1u << 11) && m.word(va, 1) == eq(kReplace, kReplace, 0xF));
    CHECK(m.word(va, 2) == (1u | 3u << 3) && m.word(va, 3) == (0xBBu << 12));
    // 1: Off (3), not enabled.
    CHECK(m.word(va + 16, 0) == (1u << 11) && m.word(va + 16, 2) == 3 && m.word(va + 16, 3) == 0 && m.word(va + 16, 1) == eq(kReplace, kReplace, 0));
    // 2: fixed function (2) for RT 2, loads the destination [0], sRGB [10]; BGRA order 4, sRGB bit 20 in the conversion.
    CHECK(m.word(va + 32, 0) == (1u | 1u << 9 | 1u << 10 | 1u << 11));
    CHECK(m.word(va + 32, 2) == (2u | 3u << 3 | 2u << 16) && m.word(va + 32, 3) == (1u << 20 | 0xBBu << 12 | 4));
    // 3: the constant 0x8000 is 128 / 255 in 8 bits, left-aligned: 0x8000 in [31:16].
    CHECK(m.word(va + 48, 0) == (1u | 1u << 9 | 1u << 11 | 0x8000u << 16) && m.word(va + 48, 2) == (2u | 3u << 3 | 3u << 16));
    // Refused: no targets, too many, a target fixed function cannot do, a full arena.
    std::vector<BlendTarget> nine(9);
    CHECK(encode_blend_array(arch, ArrayView<const BlendTarget>(), arena, &va, &value) == Status::InvalidArgument);
    CHECK(encode_blend_array(arch, ArrayView<const BlendTarget>(nine.data(), nine.size()), arena, &va, &value) == Status::InvalidArgument);
    std::vector<BlendTarget> bad(1, blended(BlendFactor::SrcAlpha, BlendFactor::DstColor, BlendOp::Add, BlendFactor::One, BlendFactor::Zero, BlendOp::Add));
    Memory m2(kArenaVa, 512);
    DescriptorArena arena2(ByteView(m2.host.data(), m2.host.size()), kArenaVa);
    CHECK(encode_blend_array(arch, ArrayView<const BlendTarget>(bad.data(), 1), arena2, &va, &value) == Status::Unsupported);
    for (uint64_t size = 0; size < 64; size += 8) {
      std::vector<uint8_t> host(size + 1);
      DescriptorArena small(ByteView(host.data(), size), kArenaVa);
      CHECK(encode_blend_array(arch, ArrayView<const BlendTarget>(targets.data(), targets.size()), small, &va, &value) == Status::OutOfMemory);
    }
    uint8_t one[16];
    CHECK(encode_blend(arch, targets[0], 8, ByteView(one)) == Status::InvalidArgument);
  }
}

void test_depth_stencil() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    uint8_t bytes[32];
    Memory m(kArenaVa, 32);
    DepthStencilState state;
    state.depth_test = true;
    state.depth_write = true;
    state.depth_func = CompareFunc::LessEqual;
    CHECK(encode_depth_stencil(arch, state, ByteView(m.host.data(), 32)) == Status::Ok);
    // Type Depth/stencil (7), both faces Always (7) with Keep, no stencil test; masks 0xFF; depth cull [22] (default), clamp [0, 1] (1) [24:23],
    // source fixed function (2) [26:25], write [27], Lequal (3) [31:29].
    CHECK(m.word(kArenaVa, 0) == (7u | 7u << 4 | 7u << 16) && m.word(kArenaVa, 1) == 0xFFFF'FFFFu && m.word(kArenaVa, 2) == 0);
    CHECK(m.word(kArenaVa, 4) == (1u << 22 | 1u << 23 | 2u << 25 | 1u << 27 | 3u << 29) && m.word(kArenaVa, 5) == 0);
    CHECK(!depth_stencil_trivial(state));
    // Depth write without the test writes nothing; the function is Always.
    state.depth_test = false;
    CHECK(encode_depth_stencil(arch, state, ByteView(m.host.data(), 32)) == Status::Ok);
    CHECK(m.word(kArenaVa, 4) == (1u << 22 | 1u << 23 | 2u << 25 | 7u << 29) && depth_stencil_trivial(state));
    // Stencil and bias, bounds clamping, shader depth.
    state = DepthStencilState();
    state.stencil_test = true;
    state.front = StencilFace{CompareFunc::Equal, StencilOperation::Replace, StencilOperation::Zero, StencilOperation::IncrementWrap, 0x0F, 0xF0, 0x42};
    state.back = StencilFace{CompareFunc::NotEqual, StencilOperation::DecrementClamp, StencilOperation::Invert, StencilOperation::Keep, 0x33, 0xCC, 0x24};
    state.depth_bias = true;
    state.bias_units_bits = 0x3F80'0000u;
    state.bias_factor_bits = 0x4000'0000u;
    state.bias_clamp_bits = 0x3F00'0000u;
    state.clamp_to_viewport = true;
    state.shader_writes_depth = true;
    CHECK(encode_depth_stencil(arch, state, ByteView(m.host.data(), 32)) == Status::Ok);
    CHECK(m.word(kArenaVa, 0) == (7u | 2u << 4 | 1u << 7 | 2u << 10 | 4u << 13 | 5u << 16 | 7u << 19 | 3u << 22 | 0u << 25 | 1u << 31));
    CHECK(m.word(kArenaVa, 1) == (0xF0u | 0xCCu << 8 | 0x0Fu << 16 | 0x33u << 24) && m.word(kArenaVa, 2) == (0x42u | 0x24u << 8));
    CHECK(m.word(kArenaVa, 4) == (1u << 22 | 2u << 23 | 3u << 25 | 1u << 28 | 7u << 29));
    CHECK(m.word(kArenaVa, 5) == 0x3F80'0000u && m.word(kArenaVa, 6) == 0x4000'0000u && m.word(kArenaVa, 7) == 0x3F00'0000u);
    CHECK(!depth_stencil_trivial(state));
    CHECK(encode_depth_stencil(arch, state, ByteView(bytes, 16)) == Status::InvalidArgument);
  }
}

void test_dcd_flags() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    DcdWords w;
    DrawFlags f;
    // No fragment shader: force early both, forward pixel kill allowed both ways; front CCW [16]; sample mask, RT mask 1.
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok);
    CHECK(w.flags0 == (1u | 2u | 1u << 16) && w.flags1 == (0xFFFFu | 1u << 16) && w.flags2 == (1u << 12));
    // A plain shader with a trivial depth/stencil state: weak early (2) for both; may be killed, never kills.
    f.fragment.present = true;
    f.render_target_mask = 0x5;
    f.cull_back = true;
    f.front_ccw = false;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok);
    CHECK(w.flags0 == (2u | 2u << 2 | 2u << 4 | 1u << 18) && w.flags1 == (0xFFFFu | 5u << 16) && w.flags2 == (5u << 12));
    // A real depth test: force early (0).
    f.depth_stencil_trivial = false;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok && w.flags0 == (2u | 1u << 18));
    // Discard with depth written: late update (3) [5:4], shader modifies coverage [20].
    f.fragment.discards = true;
    f.depth_stencil_written = true;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok && w.flags0 == (2u | 3u << 4 | 1u << 18 | 1u << 20));
    // Depth written by the shader: both late.
    f.fragment.discards = false;
    f.fragment.writes_depth = true;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok && w.flags0 == (2u | 3u << 2 | 3u << 4 | 1u << 18));
    // Side effects: late kill, not killable; early fragment tests override everything.
    f.fragment.writes_depth = false;
    f.fragment.side_effects = true;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok && w.flags0 == (3u << 2 | 1u << 18));
    f.fragment.early_fragment_tests = true;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok && w.flags0 == (1u << 18));
    // Alpha to coverage: late update, coverage modified [20], alpha to coverage [22]; occlusion counter (3) [15:14]; multisample [19].
    f = DrawFlags();
    f.fragment.present = true;
    f.alpha_to_coverage = true;
    f.occlusion = true;
    f.multisample = true;
    f.sample_mask = 0xF;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::Ok && w.flags0 == (2u | 2u << 2 | 3u << 4 | 3u << 14 | 1u << 16 | 1u << 19 | 1u << 20 | 1u << 22));
    CHECK(w.flags1 == (0xFu | 1u << 16));
    f.render_target_mask = 0x100;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::InvalidArgument);
    f.render_target_mask = 1;
    f.sample_mask = 0x10000;
    CHECK(encode_dcd_flags(arch, f, &w) == Status::InvalidArgument);
  }
}

void test_primitive_flags() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    uint32_t v = 0;
    PrimitiveInfo p;
    p.index_bytes = 2;
    p.secondary_shader = true;
    // Triangles (8), UINT16 (2) [10:8], rotating [15], low and high depth cull [16], [17], secondary [18], basic FIFO (1) [23:22].
    CHECK(encode_primitive_flags(arch, p, &v) == Status::Ok && v == (8u | 2u << 8 | 1u << 15 | 1u << 16 | 1u << 17 | 1u << 18 | 1u << 22));
    p = PrimitiveInfo();
    p.topology = Topology::Points;
    p.point_size = true;
    p.depth_clip = false;
    // Points (1), extended FIFO (2), and on v10..v12 the FP16 size array (2) [12:11].
    CHECK(encode_primitive_flags(arch, p, &v) == Status::Ok && v == (1u | (arch <= 12 ? 2u << 11 : 0u) | 2u << 22));
    p = PrimitiveInfo();
    p.topology = Topology::LineStrip;
    p.index_bytes = 4;
    p.primitive_restart = true;
    CHECK(encode_primitive_flags(arch, p, &v) == Status::Ok && v == (4u | 3u << 8 | 1u << 16 | 1u << 17 | 1u << 19 | 1u << 22));
    p = PrimitiveInfo();
    p.topology = Topology::TriangleFan;
    p.flat_shading = true;
    p.index_bytes = 1;
    CHECK(encode_primitive_flags(arch, p, &v) == Status::Ok && v == (12u | 1u << 8 | 1u << 16 | 1u << 17 | 1u << 22));
    p = PrimitiveInfo();
    p.index_bytes = 3;
    CHECK(encode_primitive_flags(arch, p, &v) == Status::InvalidArgument);
    p.index_bytes = 0;
    p.point_size = true;   // only points carry a size
    CHECK(encode_primitive_flags(arch, p, &v) == Status::InvalidArgument);
    p.point_size = false;
    p.primitive_restart = true;   // restart needs indices
    CHECK(encode_primitive_flags(arch, p, &v) == Status::InvalidArgument);
    uint64_t scissor = 0;
    CHECK(encode_scissor(arch, 1, 2, 639, 479, &scissor) == Status::Ok && scissor == (1u | 2u << 16 | uint64_t{639u | 479u << 16} << 32));
    CHECK(encode_scissor(arch, 5, 0, 4, 0, &scissor) == Status::InvalidArgument);
    CHECK(encode_scissor(arch, 0, 0, 65536, 0, &scissor) == Status::InvalidArgument);
  }
}

IdvsDraw draw_for(uint32_t arch) {
  IdvsDraw d;
  d.vertex = ShaderBinding{0x0000'0041'0000'0000ull, 0x0000'0041'0000'1004ull, 0x0000'0041'0000'2000ull | uint64_t{3} << 56, 0x0000'0041'0000'3000ull};
  d.varying_spd_va = d.vertex.spd_va + (arch >= 12 ? 32 : 0x100);
  d.fragment = ShaderBinding{0x0000'0042'0000'0000ull, 0x0000'0042'0000'1008ull, 0x0000'0042'0000'2000ull | uint64_t{1} << 56, 0x0000'0042'0000'3000ull};
  d.tiler_context_va = 0x0000'0043'0000'0000ull;
  CHECK(encode_scissor(arch, 0, 0, 639, 479, &d.scissor) == Status::Ok);
  d.viewport_max_x = 639;
  d.viewport_max_y = 479;
  d.min_depth_bits = 0x3E80'0000u;
  d.max_depth_bits = 0x3F40'0000u;
  d.index_buffer_va = 0x0000'0044'0000'0000ull;
  d.index_buffer_bytes = 600;
  d.count = 300;
  d.instance_count = 2;
  d.first_index = 6;
  d.vertex_offset = -3;
  d.first_instance = 1;
  d.varying_bytes = 48;
  d.blend = 0x0000'0045'0000'0000ull | 2;
  d.zsd_va = 0x0000'0046'0000'0000ull;
  d.occlusion_va = 0x0000'0047'0000'0000ull;
  PrimitiveInfo p;
  p.index_bytes = 2;
  p.secondary_shader = true;
  CHECK(encode_primitive_flags(arch, p, &d.primitive_flags) == Status::Ok);
  d.dcd = DcdWords{0x11, 0x22, 0x33};
  d.primitive_size_bits = 0x4000'0000u;
  return d;
}

void test_idvs(uint32_t arch) {
  const IdvsDraw d = draw_for(arch);
  CsEncoding e;
  CHECK(e.resolve(arch));
  std::vector<uint64_t> words(128);
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  CHECK(encode_idvs(arch, d, b) == Status::Ok);
  CHECK(b.finish());
  fake_mali_csf::Stream s;
  s.run(b.words(), {});
  const uint32_t run_op = arch >= 12 ? 12 : 6;
  const auto runs = s.find(run_op);
  CHECK(runs.size() == 1 && s.events.size() == 1);
  if (runs.size() != 1) return;
  const fake_mali_csf::Event& r = *runs[0];
  // Common registers (IDVS SR of every version).
  CHECK(r.regs[32] == 0 && r.regs[33] == 300 && r.regs[34] == 2 && r.regs[35] == 6 && r.regs[36] == static_cast<uint32_t>(-3) && r.regs[37] == 1);
  CHECK(r.reg64(40) == d.tiler_context_va && r.reg64(42) == d.scissor && r.regs[56] == d.primitive_flags && r.regs[57] == 0x11 && r.regs[58] == 0x22);
  if (arch >= 12) {
    CHECK(r.reg64(0) == d.vertex.srt && r.reg64(2) == d.fragment.srt && r.reg64(8) == d.vertex.fau && r.reg64(10) == d.fragment.fau);
    CHECK(r.reg64(16) == d.vertex.spd_va && r.reg64(18) == d.fragment.spd_va && r.reg64(24) == d.vertex.tsd_va && r.reg64(26) == d.fragment.tsd_va);
    // VIEWPORT_LOW: min x | min y << 16, max x | max y << 16; VIEWPORT_HIGH: the depth range.
    CHECK(r.reg64(46) == (uint64_t{639u | 479u << 16} << 32) && r.reg64(44) == (0x3E80'0000ull | 0x3F40'0000ull << 32));
    CHECK(r.reg64(48) == d.index_buffer_va && r.regs[50] == 600 && r.regs[51] == 48 && r.reg64(52) == d.zsd_va && r.reg64(54) == d.blend);
    CHECK(r.regs[59] == 0x33 && r.regs[60] == 0x4000'0000u && r.regs[61] == 0 && r.reg64(64) == d.occlusion_va);
    // RUN_IDVS2: malloc [33]; draw ID, shading mode and stage at their defaults (0).
    CHECK((r.word >> 32 & 0xFFFFFF) == 2 && static_cast<uint32_t>(r.word) == 0);
  } else {
    CHECK(r.reg64(0) == d.vertex.srt && r.reg64(4) == d.fragment.srt && r.reg64(8) == d.vertex.fau && r.reg64(12) == d.fragment.fau);
    CHECK(r.reg64(16) == d.vertex.spd_va && r.reg64(18) == d.varying_spd_va && r.reg64(20) == d.fragment.spd_va);
    CHECK(r.reg64(24) == d.vertex.tsd_va && r.reg64(28) == d.fragment.tsd_va);
    CHECK(r.regs[38] == 0x33 && r.regs[39] == 600 && r.regs[44] == 0x3E80'0000u && r.regs[45] == 0x3F40'0000u && r.reg64(46) == d.occlusion_va);
    CHECK(r.regs[48] == 48 && r.reg64(50) == d.blend && r.reg64(52) == d.zsd_va && r.reg64(54) == d.index_buffer_va && r.regs[60] == 0x4000'0000u);
    if (arch == 11) CHECK(r.regs[61] == 0);
    // RUN_IDVS: malloc [33], fragment SRT select [38], fragment TSD select [39]; the varying selects clear.
    CHECK((r.word >> 32 & 0xFFFFFF) == (2u | 1u << 6 | 1u << 7) && static_cast<uint32_t>(r.word) == 0);
  }
  // A non-indexed draw: no index offset; the first vertex in VERTEX_OFFSET.
  IdvsDraw plain = d;
  plain.index_buffer_va = 0;
  plain.index_buffer_bytes = 0;
  PrimitiveInfo p;
  p.secondary_shader = true;
  CHECK(encode_primitive_flags(arch, p, &plain.primitive_flags) == Status::Ok);
  plain.vertex_offset = 10;
  std::vector<uint64_t> w2(128);
  CsBuilder b2(e, ArrayView<uint64_t>(w2.data(), w2.size()), 96);
  CHECK(encode_idvs(arch, plain, b2) == Status::Ok);
  fake_mali_csf::Stream s2;
  s2.run(b2.words(), {});
  CHECK(!s2.events.empty() && s2.events.back().regs[35] == 0 && s2.events.back().regs[36] == 10);

  // Refused draws.
  auto refused = [&](auto change) {
    IdvsDraw x = draw_for(arch);
    change(x);
    std::vector<uint64_t> w(128);
    CsBuilder bb(e, ArrayView<uint64_t>(w.data(), w.size()), 96);
    return encode_idvs(arch, x, bb) == Status::InvalidArgument && bb.count() == 0;
  };
  CHECK(refused([](IdvsDraw& x) { x.vertex.spd_va = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.vertex.tsd_va = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.tiler_context_va = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.tiler_context_va += 32; }));
  CHECK(refused([](IdvsDraw& x) { x.zsd_va = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.blend &= ~uint64_t{15}; }));
  CHECK(refused([](IdvsDraw& x) { x.fragment.tsd_va = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.count = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.instance_count = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.vertex.spd_va += 16; }));
  CHECK(refused([](IdvsDraw& x) { x.index_buffer_va = 0; }));         // the flags say indexed
  CHECK(refused([](IdvsDraw& x) { x.index_buffer_bytes = 0; }));
  CHECK(refused([](IdvsDraw& x) { x.varying_spd_va = 0; }));          // the flags say secondary shader
  if (arch >= 12) CHECK(refused([](IdvsDraw& x) { x.varying_spd_va += 64; }));
  std::vector<uint64_t> w3(4);
  CsBuilder b3(e, ArrayView<uint64_t>(w3.data(), w3.size()), 96);
  CHECK(encode_idvs(arch, d, b3) == Status::Unsupported && b3.error() == CsError::Full);
  // Registers above the stream's own (a CS with 64 registers: r60 is the kernel's).
  std::vector<uint64_t> w4(128);
  CsBuilder b4(e, ArrayView<uint64_t>(w4.data(), w4.size()), 64);
  CHECK(encode_idvs(arch, d, b4) == Status::Unsupported && b4.error() == CsError::BadRegister);
}

void test_tiling(uint32_t arch) {
  CsEncoding e;
  CHECK(e.resolve(arch));
  std::vector<uint64_t> words(32);
  CsBuilder b(e, ArrayView<uint64_t>(words.data(), words.size()), 96);
  CHECK(encode_heap_set(b, 80, 0x0000'0048'0000'0040ull) == Status::Ok);
  CHECK(encode_tiling_start(arch, b, 2) == Status::Ok);
  CHECK(encode_tiling_finish(arch, b, 1, 2) == Status::Ok);
  CHECK(b.finish());
  fake_mali_csf::Stream s;
  s.run(b.words(), {});
  const auto sets = s.find(48), ops = s.find(49), finishes = s.find(9);
  CHECK(sets.size() == 1 && ops.size() == 2 && finishes.size() == 1);
  if (sets.size() == 1) CHECK(((sets[0]->word >> 40) & 0xFF) == 80 && sets[0]->reg64(80) == 0x0000'0048'0000'0040ull);
  if (ops.size() == 2) {
    // Operation [34:32], signal [51:48], wait mask [31:16]: started (0) without a wait, completed (1) after the endpoint.
    CHECK(((ops[0]->word >> 32) & 7) == 0 && ((ops[0]->word >> 16) & 0xFFFF) == 0 && ((ops[0]->word >> 48) & 0xF) == 2);
    CHECK(((ops[1]->word >> 32) & 7) == 1 && ((ops[1]->word >> 16) & 0xFFFF) == 2 && ((ops[1]->word >> 48) & 0xF) == 2);
  }
  // The order: HEAP_SET, started, FINISH_TILING, completed.
  CHECK(s.events.size() == 4 && s.events[0].opcode == 48 && s.events[1].opcode == 49 && s.events[2].opcode == 9 && s.events[3].opcode == 49);
  std::vector<uint64_t> w2(32);
  CsBuilder b2(e, ArrayView<uint64_t>(w2.data(), w2.size()), 96);
  CHECK(encode_heap_set(b2, 80, 0) == Status::InvalidArgument);
  CHECK(encode_heap_set(b2, 81, 0x1000) == Status::Unsupported);   // an odd register pair
  std::vector<uint64_t> w3(32);
  CsBuilder b3(e, ArrayView<uint64_t>(w3.data(), w3.size()), 96);
  CHECK(encode_tiling_finish(arch, b3, 1, 1) == Status::InvalidArgument);
  CHECK(encode_tiling_start(arch, b3, 16) == Status::Unsupported);   // no such scoreboard entry
}

void test_frame_shader_draw() {
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    Memory m(kArenaVa, 128);
    FrameShaderDraw d;
    d.fragment = ShaderBinding{0x0000'0042'0000'0000ull, 0x0000'0042'0000'1004ull, 0x0000'0042'0000'2000ull | uint64_t{2} << 56, 0x0000'0042'0000'3000ull};
    d.dcd = DcdWords{0x101, 0x202, 0x303};
    d.blend = 0x0000'0045'0000'0040ull | 1;
    d.zsd_va = 0x0000'0046'0000'0020ull;
    CHECK(encode_frame_shader_draw(arch, d, ByteView(m.host.data(), 128)) == Status::Ok);
    CHECK(m.word(kArenaVa, 0) == 0x101 && m.word(kArenaVa, 1) == 0x202 && m.word(kArenaVa, 5) == 0x303);
    CHECK(m.word64(kArenaVa, 10) == d.zsd_va && m.word64(kArenaVa, 12) == d.blend && m.word64(kArenaVa, 14) == 0);
    if (arch >= 12) {
      CHECK(m.word64(kArenaVa, 24) == d.fragment.srt && m.word64(kArenaVa, 26) == d.fragment.spd_va && m.word64(kArenaVa, 28) == d.fragment.tsd_va &&
            m.word64(kArenaVa, 30) == d.fragment.fau);
    } else {
      // The Shader Environment at word 16: FAU count [word 1], resources, shader, thread storage, FAU address.
      CHECK(m.word(kArenaVa, 6) == 0 && m.word(kArenaVa, 7) == 0x3F80'0000u);
      CHECK(m.word(kArenaVa, 16) == 0 && m.word(kArenaVa, 17) == 2 && m.word64(kArenaVa, 24) == d.fragment.srt && m.word64(kArenaVa, 26) == d.fragment.spd_va &&
            m.word64(kArenaVa, 28) == d.fragment.tsd_va && m.word64(kArenaVa, 30) == 0x0000'0042'0000'2000ull);
    }
    FrameShaderDraw bad = d;
    bad.fragment.spd_va = 0;
    CHECK(encode_frame_shader_draw(arch, bad, ByteView(m.host.data(), 128)) == Status::InvalidArgument);
    bad = d;
    bad.blend = 0x40;
    CHECK(encode_frame_shader_draw(arch, bad, ByteView(m.host.data(), 128)) == Status::InvalidArgument);
    CHECK(encode_frame_shader_draw(arch, d, ByteView(m.host.data(), 127)) == Status::InvalidArgument);
  }
}

}  // namespace

int main() {
  test_blend_equations();
  test_blend_descriptors();
  test_depth_stencil();
  test_dcd_flags();
  test_primitive_flags();
  for (uint32_t arch = 10; arch <= 14; ++arch) {
    test_idvs(arch);
    test_tiling(arch);
  }
  test_frame_shader_draw();
  if (g_failed != 0) {
    printf("MaliCsfDrawTest: %d checks failed\n", g_failed);
    return 1;
  }
  printf("MaliCsfDrawTest: all checks passed\n");
  return 0;
}
