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

// Host test of the A2xx shader instruction set (docs/Hardware/Qualcomm/AdrenoA2xx.Isa.md): the generated tables, every encoder against dwords
// worked out by hand from the bit tables, the refusal of every field that does not fit or every reserved bit set, round trips, the program builder
// (EXEC grouping, wait bits, ALLOCs, the padding NOP, exec addresses, Mesa's vertex fetch hints, limits, memory failure at every allocation), the
// program decoder (every rule, every truncated prefix, every single-bit flip of a valid program: accepted flips encode back to the same bits), and the
// vertex fetch patching.
#include <stdio.h>
#include <vector>
#include "DmaArena.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

using namespace hardware::adreno_a2xx;
using namespace hardware::adreno_a2xx::isa;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

namespace fmt = reg::e::a2xx_sq_surfaceformat;

std::vector<uint32_t> words(const List<uint32_t>& list) {
  std::vector<uint32_t> out;
  for (uint32_t w : list.view()) out.push_back(w);
  return out;
}
ArrayView<const uint32_t> view(const std::vector<uint32_t>& v) { return ArrayView<const uint32_t>(v.data(), v.size()); }

AluSource reg_src(uint8_t r, uint8_t swizzle = kAluSwizzleIdentity) {
  AluSource s;
  s.index = r;
  s.swizzle = swizzle;
  return s;
}
AluSource const_src(uint8_t c) {
  AluSource s;
  s.is_register = false;
  s.index = c;
  return s;
}
// MAXv dest = src, src (a vector move).
AluInstruction mov(uint8_t dest, AluSource src, bool export_data = false) {
  AluInstruction a;
  a.vector_opcode = kVecMaxv;
  a.vector_dest = dest;
  a.vector_write_mask = 0xF;
  a.export_data = export_data;
  a.src[0] = src;
  a.src[1] = src;
  return a;
}
VertexFetch position_fetch(uint8_t dst) {
  VertexFetch f;
  f.dst_reg = dst;
  f.const_index = 26;
  f.format = fmt::kFmt32_32_32Float;
  f.stride = 12;
  f.dst_swizzle = fetch_dst_swizzle(kDstX, kDstY, kDstZ, kDstOne);
  return f;
}
TextureFetch sample(uint8_t dst, uint8_t src, uint8_t constant) {
  TextureFetch t;
  t.dst_reg = dst;
  t.src_reg = src;
  t.const_index = constant;
  t.dst_swizzle = fetch_dst_swizzle(kDstX, kDstY, kDstZ, kDstW);
  t.src_swizzle = tex_source_swizzle(0, 1, 2);
  t.mag_filter = kTexFilterPoint;
  t.min_filter = kTexFilterPoint;
  t.mip_filter = kTexFilterBasemap;
  return t;
}

void test_tables() {
  CHECK_EQ(kCfCount, 16);
  CHECK_EQ(kVecCount, 31);
  CHECK_EQ(kScaCount, 51);
  CHECK_EQ(kFetchCount, 10);
  CHECK_EQ(kCfCondExecPredCleanEnd, 14);
  CHECK_EQ(kVecMuladdv, 11);
  CHECK_EQ(vector_sources(kVecMuladdv), 3);
  CHECK_EQ(vector_sources(kVecDot4v), 2);
  CHECK_EQ(vector_sources(kVecFracv), 1);
  CHECK_EQ(vector_sources(kVecVectorNone), 0);
  CHECK_EQ(kScaRetainPrev, 50);
  CHECK_EQ(kFetchTexSetTexLod, 24);
  CHECK_EQ(alu::kSrc1Sel.low, 95);
  CHECK_EQ(vtx_fetch::kOffset.low, 72);
  CHECK_EQ(vtx_fetch::kOffset.bits, 22);
  CHECK(!vector_opcode_known(30));
  CHECK(vector_opcode_known(29) && vector_opcode_known(31));
  CHECK(!scalar_opcode_known(41) && !scalar_opcode_known(51) && !scalar_opcode_known(62));
  CHECK(scalar_opcode_known(40) && scalar_opcode_known(42) && scalar_opcode_known(63));
  CHECK(!fetch_opcode_known(kFetchTexReserved4) && !fetch_opcode_known(2) && fetch_opcode_known(kFetchTexGetWeights));
  CHECK(surface_format_known(fmt::kFmt32_32_32Float) && !surface_format_known(17) && !surface_format_known(63));
  // Swizzles: relative 2-bit fields.
  CHECK_EQ(alu_swizzle(0, 1, 2, 3), 0);
  CHECK_EQ(alu_swizzle(0, 0, 0, 0), 0x6C);
  CHECK_EQ(alu_swizzle(3, 3, 3, 3), 0x1B);
  for (uint8_t c = 0; c < 4; ++c) CHECK_EQ(alu_swizzle_component(alu_swizzle(3, 0, 1, 2), c), (c + 3) & 3);
  CHECK_EQ(tex_source_swizzle(0, 1, 2), 0);
  CHECK_EQ(tex_source_swizzle(1, 1, 1), 0x31);
  CHECK_EQ(fetch_dst_swizzle(kDstMasked, kDstMasked, kDstMasked, kDstMasked), kDstSwizzleAllMasked);
}

void test_cf() {
  uint64_t bits = 0;
  // EXEC_END at slot 2, one slot, serialize 0b11 (a fetch, waiting).
  CfInstruction exec;
  exec.opcode = kCfExecEnd;
  exec.address = 2;
  exec.count = 1;
  exec.serialize = 3;
  CHECK(encode_cf(exec, bits));
  CHECK_EQ(bits, 0x200000031002ull);
  // The Xenos 12-bit address (A225's store).
  exec.address = 0xFFF;
  CHECK(encode_cf(exec, bits));
  CHECK_EQ(bits & 0xFFF, 0xFFF);
  exec.address = 0x1000;
  CHECK(!encode_cf(exec, bits));
  exec.address = 2;
  exec.count = 7;
  CHECK(!encode_cf(exec, bits));
  exec.count = 1;
  exec.serialize = 4;   // a bit for slot 1 of a one-slot exec
  CHECK(!encode_cf(exec, bits));
  exec.serialize = 3;
  exec.bool_addr = 1;   // not a boolean exec
  CHECK(!encode_cf(exec, bits));
  exec.bool_addr = 0;
  exec.predicate_clean = true;
  CHECK(encode_cf(exec, bits));
  CHECK_EQ(bits >> 41 & 1, 1);
  CfInstruction back;
  CHECK(decode_cf(bits, back));
  CHECK(back.predicate_clean && back.address == 2 && back.count == 1 && back.serialize == 3 && back.opcode == kCfExecEnd);

  // COND_EXEC on boolean 0x85 with condition 1.
  CfInstruction cond;
  cond.opcode = kCfCondExec;
  cond.address = 4;
  cond.count = 6;
  cond.serialize = 0xFFF;
  cond.bool_addr = 0x85;
  cond.condition = true;
  cond.vc = 0x3F;
  CHECK(encode_cf(cond, bits));
  CHECK_EQ(bits, 0x3000ull << 32 | 0x85ull << 34 | 1ull << 42 | 0x3Full << 28 | 0xFFFull << 16 | 6ull << 12 | 4);
  CHECK(decode_cf(bits, back));
  CHECK(back.bool_addr == 0x85 && back.condition && back.vc == 0x3F && !back.predicate_clean);
  cond.predicate_clean = true;   // only for the non-boolean execs
  CHECK(!encode_cf(cond, bits));

  // ALLOC position, size 1.
  CfInstruction alloc;
  alloc.opcode = kCfAlloc;
  alloc.buffer_select = kBufferSqPosition;
  alloc.size = 1;
  CHECK(encode_cf(alloc, bits));
  CHECK_EQ(bits, 0xC00000000000ull | 1ull << 41 | 1);
  alloc.size = 16;
  CHECK(!encode_cf(alloc, bits));
  CHECK(!decode_cf(0xC00000000000ull | 1ull << 4, back));   // reserved0, low and high end (a field wider than 32 bits)
  CHECK(!decode_cf(0xC00000000000ull | 1ull << 39, back));
  CHECK(decode_cf(0xC00000000000ull | 3ull << 41 | 1ull << 40 | 1ull << 43, back));
  CHECK(back.buffer_select == kBufferSqMemory && back.no_serial && back.alloc_mode);

  // LOOP_START with is_repeat, LOOP_END with the predicated break.
  CfInstruction loop;
  loop.opcode = kCfLoopStart;
  loop.address = 0x1ABC;
  loop.loop_id = 31;
  loop.is_repeat = true;
  CHECK(encode_cf(loop, bits));
  CHECK_EQ(bits, 0x700000000000ull | 31ull << 16 | 1ull << 13 | 0x1ABC);
  loop.condition = true;   // LOOP_START has no condition
  CHECK(!encode_cf(loop, bits));
  loop.condition = false;
  loop.address = 0x2000;
  CHECK(!encode_cf(loop, bits));
  loop.opcode = kCfLoopEnd;
  loop.address = 5;
  loop.is_repeat = false;
  loop.predicated_break = true;
  loop.condition = true;
  CHECK(encode_cf(loop, bits));
  CHECK_EQ(bits, 0x800000000000ull | 1ull << 42 | 1ull << 21 | 31ull << 16 | 5);
  CHECK(decode_cf(bits, back) && back.predicated_break && back.condition && back.loop_id == 31);
  CHECK(!decode_cf(bits | 1ull << 14, back));   // reserved 15:14
  CHECK(!decode_cf(bits | 1ull << 30, back));   // reserved 41:22
  CHECK(!decode_cf(bits | 1ull << 13, back));   // is_repeat on LOOP_END

  // COND_JMP as Mesa writes it: predicated, condition, direction.
  CfInstruction jmp;
  jmp.opcode = kCfCondJmp;
  jmp.address = 9;
  jmp.predicated_jmp = true;
  jmp.condition = true;
  jmp.direction = true;
  CHECK(encode_cf(jmp, bits));
  CHECK_EQ(bits, 0xB00000000000ull | 1ull << 42 | 1ull << 33 | 1ull << 14 | 9);
  CHECK(!decode_cf(bits | 1ull << 20, back));   // reserved1
  jmp.opcode = kCfCondCall;   // direction exists only in COND_JMP
  CHECK(!encode_cf(jmp, bits));
  CHECK(!decode_cf(0x900000000000ull | 1ull << 33, back));

  // NOP and MARK_VS_FETCH_DONE: nothing but the opcode; 48 bits only.
  CfInstruction nop;
  CHECK(encode_cf(nop, bits) && bits == 0);
  CHECK(decode_cf(0, back) && back.opcode == kCfNop);
  CHECK(!decode_cf(1, back));
  CHECK(decode_cf(0xF00000000000ull, back) && back.opcode == kCfMarkVsFetchDone);
  CHECK(!decode_cf(0xF00000000001ull, back));
  CHECK(!decode_cf(1ull << 48, back));
  // Serialize bits beyond the count, a count of 7 and the unused bits of a plain EXEC are refused by the decoder.
  CHECK(!decode_cf(0x100000000000ull | 1ull << 12 | 1ull << 18, back));
  CHECK(!decode_cf(0x100000000000ull | 7ull << 12, back));
  CHECK(!decode_cf(0x100000000000ull | 1ull << 35, back));
  CHECK(decode_cf(0x300000000000ull | 1ull << 35, back) && back.bool_addr == 2);
}

void test_alu() {
  uint32_t w[3] = {};
  const ArrayView<uint32_t> out(w, 3);
  // MAXv R1 = R0, R0 (move), no scalar op.
  CHECK(encode_alu(mov(1, reg_src(0)), out));
  CHECK_EQ(w[0], 0xFC0F0001u);
  CHECK_EQ(w[1], 0);
  CHECK_EQ(w[2], 0xE2000000u);
  // MULADDv R2.xy = -R3.wzyx * |C7| + R4 (relative register), clamp; scalar RECIP_IEEE R5.w = R4.w, predicated on true.
  AluInstruction a;
  a.vector_opcode = kVecMuladdv;
  a.vector_dest = 2;
  a.vector_write_mask = 0x3;
  a.vector_clamp = true;
  a.src[0] = reg_src(3, alu_swizzle(3, 2, 1, 0));
  a.src[0].negate = true;
  a.src[1] = const_src(7);
  a.src[2] = reg_src(4, alu_swizzle(3, 3, 3, 3));
  a.src[2].relative = true;
  a.scalar_opcode = kScaRecipIeee;
  a.scalar_dest = 5;
  a.scalar_write_mask = 0x8;
  a.pred_select = 3;
  a.const0_relative = true;
  CHECK(encode_alu(a, out));
  CHECK_EQ(w[0], 2u | 0x3u << 16 | 5u << 8 | 0x8u << 20 | 1u << 24 | 19u << 26);
  CHECK_EQ(w[1], 0x1Bu | 0u << 8 | uint32_t{alu_swizzle(3, 2, 1, 0)} << 16 | 1u << 26 | 3u << 27 | 1u << 31);
  CHECK_EQ(w[2], (4u | 0x40u) | 7u << 8 | 3u << 16 | 11u << 24 | 1u << 29 | 0u << 30 | 1u << 31);
  AluInstruction back;
  CHECK(decode_alu(ArrayView<const uint32_t>(w, 3), back));
  CHECK(back.vector_opcode == kVecMuladdv && back.scalar_opcode == kScaRecipIeee && back.src[0].negate && back.src[2].relative);
  CHECK(!back.src[1].is_register && back.src[1].index == 7 && back.pred_select == 3 && back.const0_relative && back.vector_clamp);
  uint32_t again[3] = {};
  CHECK(encode_alu(back, ArrayView<uint32_t>(again, 3)));
  CHECK(again[0] == w[0] && again[1] == w[1] && again[2] == w[2]);
  // A constant index of 255 fits; a register of 64 does not; a constant cannot be relative or absolute.
  AluInstruction c = mov(0, const_src(255));
  CHECK(encode_alu(c, out));
  c.src[0].relative = true;
  CHECK(!encode_alu(c, out));
  CHECK(!encode_alu(mov(0, reg_src(64)), out));
  AluInstruction bad = mov(64, reg_src(0));
  CHECK(!encode_alu(bad, out));
  bad = mov(0, reg_src(0));
  bad.vector_write_mask = 0x10;
  CHECK(!encode_alu(bad, out));
  bad.vector_write_mask = 1;
  bad.vector_opcode = kVecVectorNone;   // VECTOR_NONE writes nothing
  CHECK(!encode_alu(bad, out));
  bad.vector_opcode = 30;
  CHECK(!encode_alu(bad, out));
  bad = mov(0, reg_src(0));
  bad.scalar_opcode = 41;
  CHECK(!encode_alu(bad, out));
  bad.scalar_opcode = kScaScalarNone;
  bad.pred_select = 4;
  CHECK(!encode_alu(bad, out));
  CHECK(!encode_alu(mov(0, reg_src(0)), ArrayView<uint32_t>(w, 2)));
  // The decoder refuses unknown opcodes and a VECTOR_NONE with a write mask, and nothing else (every other bit is a field).
  CHECK(encode_alu(mov(1, reg_src(0)), out));
  uint32_t v[3] = {w[0], w[1], (w[2] & ~(0x1Fu << 24)) | 30u << 24};
  CHECK(!decode_alu(ArrayView<const uint32_t>(v, 3), back));
  v[2] = (w[2] & ~(0x1Fu << 24)) | 31u << 24;   // VECTOR_NONE, mask 0xf
  CHECK(!decode_alu(ArrayView<const uint32_t>(v, 3), back));
  v[0] = w[0] & ~(0xFu << 16);
  CHECK(decode_alu(ArrayView<const uint32_t>(v, 3), back));
  v[0] = (w[0] & ~(0x3Fu << 26)) | 41u << 26;
  CHECK(!decode_alu(ArrayView<const uint32_t>(v, 3), back));
  CHECK(!decode_alu(ArrayView<const uint32_t>(w, 2), back));
}

void test_fetches() {
  uint32_t w[3] = {};
  const ArrayView<uint32_t> out(w, 3);
  // Mesa's clear/blit position fetch: 32_32_32_FLOAT, stride 12, XYZ1, slot 26, the program's first fetch (prefetch 3).
  VertexFetch v = position_fetch(1);
  v.prefetch_count = 3;
  CHECK(encode_vertex_fetch(v, out));
  CHECK_EQ(w[0], 0x19A81000u);
  CHECK_EQ(w[1], 0x00390A88u);
  CHECK_EQ(w[2], 0x0000000Cu);
  VertexFetch vb;
  CHECK(decode_vertex_fetch(ArrayView<const uint32_t>(w, 3), vb));
  CHECK(vb.dst_reg == 1 && vb.const_index == 26 && vb.format == fmt::kFmt32_32_32Float && vb.stride == 12 && vb.prefetch_count == 3);
  CHECK_EQ(vertex_fetch_constant(vb), 78);
  // Signed, integer, exp_adjust -16 (16.16 fixed), sub-slot 2, the full 22-bit offset, mini fetch, predication.
  v.is_signed = true;
  v.integer = true;
  v.exp_adjust = -16;
  v.const_index_sel = 2;
  v.offset = 0x3FFFFF;
  v.mini_fetch = true;
  v.predicated = true;
  v.pred_condition = true;
  v.round_index = true;
  CHECK(encode_vertex_fetch(v, out));
  CHECK_EQ(w[1] >> 24 & 0x3F, 0x30);   // -16 in 6 bits
  CHECK(w[1] >> 30 & 1);               // mini fetch (bit 62)
  CHECK(w[1] >> 31 & 1);               // pred_select (bit 63)
  CHECK(w[1] >> 15 & 1);               // index rounding (bit 47)
  CHECK_EQ(w[2], 12u | 0x3FFFFFu << 8 | 1u << 31);
  CHECK(decode_vertex_fetch(ArrayView<const uint32_t>(w, 3), vb));
  CHECK(vb.exp_adjust == -16 && vb.is_signed && vb.integer && vb.const_index_sel == 2 && vb.offset == 0x3FFFFF && vb.mini_fetch && vb.round_index);
  v.exp_adjust = 31;
  CHECK(encode_vertex_fetch(v, out) && decode_vertex_fetch(ArrayView<const uint32_t>(w, 3), vb) && vb.exp_adjust == 31);
  v.exp_adjust = -32;
  CHECK(encode_vertex_fetch(v, out) && decode_vertex_fetch(ArrayView<const uint32_t>(w, 3), vb) && vb.exp_adjust == -32);
  // Refusals.
  VertexFetch bad = position_fetch(1);
  bad.exp_adjust = 32;
  CHECK(!encode_vertex_fetch(bad, out));
  bad = position_fetch(1);
  bad.const_index_sel = 3;
  CHECK(!encode_vertex_fetch(bad, out));
  bad = position_fetch(1);
  bad.format = 17;
  CHECK(!encode_vertex_fetch(bad, out));
  bad = position_fetch(1);
  bad.offset = 0x400000;
  CHECK(!encode_vertex_fetch(bad, out));
  bad = position_fetch(1);
  bad.const_index = 32;
  CHECK(!encode_vertex_fetch(bad, out));
  CHECK(encode_vertex_fetch(position_fetch(1), out));
  uint32_t m[3] = {w[0] & ~(1u << 19), w[1], w[2]};   // must_be_one
  CHECK(!decode_vertex_fetch(ArrayView<const uint32_t>(m, 3), vb));
  m[0] = w[0];
  m[1] = w[1] | 1u << 22;   // reserved2
  CHECK(!decode_vertex_fetch(ArrayView<const uint32_t>(m, 3), vb));
  m[1] = w[1];
  m[2] = w[2] | 1u << 30;   // reserved4
  CHECK(!decode_vertex_fetch(ArrayView<const uint32_t>(m, 3), vb));
  m[2] = w[2];
  m[0] = w[0] | 1;          // a texture opcode
  CHECK(!decode_vertex_fetch(ArrayView<const uint32_t>(m, 3), vb));
  m[0] = w[0] | 3u << 25;   // sub-slot 3
  CHECK(!decode_vertex_fetch(ArrayView<const uint32_t>(m, 3), vb));
  m[0] = w[0];
  m[1] = (w[1] & ~(0x3Fu << 16)) | 17u << 16;   // an undefined format
  CHECK(!decode_vertex_fetch(ArrayView<const uint32_t>(m, 3), vb));

  // Texture fetch: TEX_FETCH R2 = tex[5](R1.xyz), point filters, BASEMAP mip, 2D.
  TextureFetch t = sample(2, 1, 5);
  CHECK(encode_texture_fetch(t, out));
  CHECK_EQ(w[0], 1u | 1u << 5 | 2u << 12 | 5u << 20);
  CHECK_EQ(w[1], 0x688u | 0u << 12 | 0u << 14 | 2u << 16 | 7u << 18 | 7u << 21 | 3u << 24 | 3u << 26);
  CHECK_EQ(w[2], 1u << 1 | 1u << 14);   // sample location centre, dimension 2D
  TextureFetch tb;
  CHECK(decode_texture_fetch(ArrayView<const uint32_t>(w, 3), tb));
  CHECK(tb.dst_reg == 2 && tb.src_reg == 1 && tb.const_index == 5 && tb.mip_filter == kTexFilterBasemap && tb.dimension == kDimension2d);
  // TEX_SET_TEX_LOD with a masked destination, the LOD from the register; the remaining fields at their limits.
  t.opcode = kFetchTexSetTexLod;
  t.dst_swizzle = kDstSwizzleAllMasked;
  t.use_reg_lod = 3;
  t.lod_bias = 0x7F;
  t.offset_x = 31;
  t.offset_y = 31;
  t.offset_z = 31;
  t.unnormalized = true;
  t.predicated = true;
  t.pred_condition = true;
  t.dimension = kDimensionCube;
  CHECK(encode_texture_fetch(t, out));
  CHECK(decode_texture_fetch(ArrayView<const uint32_t>(w, 3), tb));
  CHECK(tb.opcode == kFetchTexSetTexLod && tb.lod_bias == 0x7F && tb.offset_z == 31 && tb.unnormalized && tb.dimension == kDimensionCube);
  TextureFetch tbad = sample(0, 0, 0);
  tbad.opcode = kFetchTexReserved4;
  CHECK(!encode_texture_fetch(tbad, out));
  tbad.opcode = kFetchVtxFetch;
  CHECK(!encode_texture_fetch(tbad, out));
  tbad = sample(0, 0, 0);
  tbad.aniso_filter = 6;
  CHECK(!encode_texture_fetch(tbad, out));
  tbad = sample(0, 0, 0);
  tbad.arbitrary_filter = 6;
  CHECK(!encode_texture_fetch(tbad, out));
  tbad = sample(0, 0, 0);
  tbad.lod_bias = 0x80;
  CHECK(!encode_texture_fetch(tbad, out));
  tbad = sample(0, 0, 0);
  tbad.const_index = 32;
  CHECK(!encode_texture_fetch(tbad, out));
  CHECK(encode_texture_fetch(sample(2, 1, 5), out));
  uint32_t u[3] = {w[0], w[1], w[2] | 1u << 9};   // unused 77:73
  CHECK(!decode_texture_fetch(ArrayView<const uint32_t>(u, 3), tb));
  u[2] = w[2];
  u[0] = (w[0] & ~0x1Fu) | kFetchTexReserved4;
  CHECK(!decode_texture_fetch(ArrayView<const uint32_t>(u, 3), tb));
  u[0] = (w[0] & ~0x1Fu) | 2;
  CHECK(!decode_texture_fetch(ArrayView<const uint32_t>(u, 3), tb));
  u[0] = w[0];
  u[1] = (w[1] & ~(7u << 18)) | 6u << 18;   // aniso 6
  CHECK(!decode_texture_fetch(ArrayView<const uint32_t>(u, 3), tb));
}

// A vertex shader: fetch the position, export it, export one parameter.
ProgramError build_simple_vs(DmaArena& arena, List<uint32_t>& out, ProgramInfo* info = nullptr) {
  ProgramBuilder b(arena);
  b.vertex_fetch(position_fetch(1));
  b.alloc(kBufferSqPosition, 0);
  b.alu(mov(kExportVsPosition, reg_src(1), true));
  b.alloc(kBufferSqParameterPixel, 0);
  b.alu(mov(0, reg_src(1), true));
  return b.finish(out, info);
}

void test_builder(DmaArena& arena) {
  List<uint32_t> out(arena);
  ProgramInfo info;
  CHECK(build_simple_vs(arena, out, &info) == ProgramError::None);
  // CF: EXEC(fetch), ALLOC position, EXEC(ALU, wait), ALLOC parameters, EXEC_END(ALU), NOP: three CF slots, then three instruction slots.
  CHECK_EQ(info.cf_slots, 3);
  CHECK_EQ(info.slots, 3);
  CHECK_EQ(info.execs, 3);
  CHECK_EQ(info.highest_register, 1);
  CHECK_EQ(out.count(), 18);
  const uint64_t exec0 = 0x100000000000ull | 1ull << 16 | 1ull << 12 | 3;   // EXEC at 3, count 1, serialize fetch
  const uint64_t alloc0 = 0xC00000000000ull | 1ull << 41;
  CHECK_EQ(out[0], static_cast<uint32_t>(exec0));
  CHECK_EQ(out[1], static_cast<uint32_t>(exec0 >> 32) | static_cast<uint32_t>(alloc0 << 16));
  CHECK_EQ(out[2], static_cast<uint32_t>(alloc0 >> 16));
  Program program(arena);
  CHECK(decode_program(out.view(), program) == ProgramError::None);
  CHECK_EQ(program.cf.count(), 6);
  CHECK_EQ(program.cf_slots, 3);
  CHECK(program.cf[0].opcode == kCfExec && program.cf[0].address == 3 && program.cf[0].count == 1 && program.cf[0].serialize == 1);
  CHECK(program.cf[1].opcode == kCfAlloc && program.cf[1].buffer_select == kBufferSqPosition);
  CHECK(program.cf[2].opcode == kCfExec && program.cf[2].address == 4 && program.cf[2].serialize == 2);   // wait after the fetch
  CHECK(program.cf[3].opcode == kCfAlloc && program.cf[3].buffer_select == kBufferSqParameterPixel);
  CHECK(program.cf[4].opcode == kCfExecEnd && program.cf[4].address == 5 && program.cf[4].serialize == 0);  // ALU after ALU: no wait
  CHECK(program.cf[5].opcode == kCfNop);
  CHECK(program.slots[0].kind == SlotKind::VertexFetch && program.slots[0].vertex.prefetch_count == 3 && !program.slots[0].vertex.mini_fetch);
  CHECK(program.slots[1].kind == SlotKind::Alu && program.slots[1].alu.export_data && program.slots[1].alu.vector_dest == kExportVsPosition);
  // Encoding the decoded program gives the same words.
  List<uint32_t> again(arena);
  CHECK(encode_program(program, again) == ProgramError::None);
  CHECK(words(again) == words(out));

  // Seven ALU slots: an EXEC of six and an EXEC_END of one, no wait between them; with two vertex fetches the second gets Mesa's 2 / mini fetch.
  {
    ProgramBuilder b(arena);
    b.vertex_fetch(position_fetch(1));
    b.vertex_fetch(position_fetch(2));
    for (uint8_t i = 0; i < 7; ++i) b.alu(mov(3, reg_src(i)));
    b.texture_fetch(sample(4, 3, 0));
    b.alu(mov(0, reg_src(4), true));
    CHECK(b.finish(out, &info) == ProgramError::None);
    CHECK(decode_program(out.view(), program) == ProgramError::None);
    // EXEC(2 fetches), EXEC(6 ALU, wait), EXEC(1 ALU), EXEC(tex, wait), EXEC_END(ALU, wait): five CF + NOP.
    CHECK_EQ(program.cf.count(), 6);
    CHECK_EQ(info.execs, 5);
    CHECK_EQ(info.highest_register, 6);
    CHECK(program.cf[0].count == 2 && program.cf[0].serialize == 0x5);
    CHECK(program.cf[1].count == 6 && program.cf[1].serialize == 0x2 && program.cf[1].address == 5);
    CHECK(program.cf[2].count == 1 && program.cf[2].serialize == 0 && program.cf[2].address == 11);
    CHECK(program.cf[3].count == 1 && program.cf[3].serialize == 0x3 && program.slots[9].kind == SlotKind::TextureFetch);
    CHECK(program.cf[4].opcode == kCfExecEnd && program.cf[4].serialize == 0x2);
    CHECK(program.slots[1].vertex.prefetch_count == 2 && program.slots[1].vertex.mini_fetch);
  }
  // A change between vertex and texture fetch starts a new exec too.
  {
    ProgramBuilder b(arena);
    b.vertex_fetch(position_fetch(1));
    b.texture_fetch(sample(2, 1, 0));
    CHECK(b.finish(out, &info) == ProgramError::None);
    CHECK(decode_program(out.view(), program) == ProgramError::None);
    CHECK(program.cf[0].count == 1 && program.cf[1].opcode == kCfExecEnd && program.cf[1].serialize == 0x3);
    CHECK_EQ(info.cf_slots, 1);
  }
  // Refusals: nothing built, an ALLOC at the end, a bad ALLOC, a bad instruction (the error stays), the slot limit counting the CF slots.
  {
    ProgramBuilder b(arena);
    CHECK(b.finish(out) == ProgramError::BadArgument);
    CHECK_EQ(out.count(), 0);
  }
  {
    ProgramBuilder b(arena);
    b.alu(mov(0, reg_src(0)));
    b.alloc(kBufferSqPosition, 0);
    CHECK(b.finish(out) == ProgramError::BadArgument);
  }
  {
    ProgramBuilder b(arena);
    b.alloc(kBufferSqNoAlloc, 0);
    CHECK(b.error() == ProgramError::BadArgument);
    ProgramBuilder c(arena);
    c.alloc(kBufferSqPosition, 16);
    CHECK(c.error() == ProgramError::BadArgument);
  }
  {
    ProgramBuilder b(arena);
    CHECK_EQ(b.alu(mov(0, reg_src(0))), 0);
    CHECK_EQ(b.alu(mov(64, reg_src(0))), UINT32_MAX);
    CHECK(b.error() == ProgramError::BadAlu);
    CHECK_EQ(b.alu(mov(1, reg_src(0))), UINT32_MAX);
    CHECK(b.finish(out) == ProgramError::BadAlu);
    ProgramBuilder c(arena);
    VertexFetch f = position_fetch(0);
    f.format = 17;
    CHECK_EQ(c.vertex_fetch(f), UINT32_MAX);
    CHECK(c.error() == ProgramError::BadFetch);
  }
  {
    ProgramBuilder b(arena, 4);
    for (uint8_t i = 0; i < 4; ++i) CHECK_EQ(b.alu(mov(0, reg_src(i))), i);
    CHECK(b.finish(out) == ProgramError::TooLarge);   // 4 slots + 1 CF slot
    ProgramBuilder c(arena, 4);
    for (uint8_t i = 0; i < 3; ++i) c.alu(mov(0, reg_src(i)));
    CHECK(c.finish(out) == ProgramError::None);
    CHECK_EQ(out.count(), 12);
    ProgramBuilder d(arena, 2);
    d.alu(mov(0, reg_src(0)));
    d.alu(mov(0, reg_src(0)));
    CHECK_EQ(d.alu(mov(0, reg_src(0))), UINT32_MAX);
    CHECK(d.error() == ProgramError::TooLarge);
  }
  // Memory running out at every allocation: an error and nothing left allocated.
  const uint64_t heap = arena.live_heap_allocations();
  bool succeeded = false;
  for (uint32_t n = 0; n < 64 && !succeeded; ++n) {
    List<uint32_t> list(arena);
    arena.fail_after(n);
    const ProgramError error = build_simple_vs(arena, list);
    arena.clear_failures();
    succeeded = error == ProgramError::None;
    CHECK(succeeded || error == ProgramError::OutOfMemory);
    CHECK(succeeded || list.count() == 0);
  }
  CHECK(succeeded);
  CHECK_EQ(arena.live_heap_allocations(), heap);
}

void test_decoder(DmaArena& arena) {
  List<uint32_t> built(arena);
  CHECK(build_simple_vs(arena, built) == ProgramError::None);
  const std::vector<uint32_t> good = words(built);
  Program program(arena);
  CHECK(decode_program(view(good), program) == ProgramError::None);

  // Shapes.
  CHECK(decode_program(ArrayView<const uint32_t>(), program) == ProgramError::Truncated);
  CHECK(decode_program(view(good).first(17), program) == ProgramError::Truncated);
  CHECK(program.cf.count() == 0 && program.slots.count() == 0);
  {
    std::vector<uint32_t> big((kMaxProgramSlots + 1) * 3, 0);
    CHECK(decode_program(view(big), program) == ProgramError::TooLarge);
  }
  // Every truncated prefix is refused (the execs then point past the end, or the words are not whole slots).
  for (uint64_t n = 0; n < good.size(); ++n) CHECK(decode_program(view(good).first(n), program) != ProgramError::None);

  // Each rule, by editing the CF program.
  const auto with_cf = [&](uint32_t index, const CfInstruction& cf) {
    std::vector<uint32_t> w = good;
    uint64_t bits = 0;
    CHECK(encode_cf(cf, bits));
    const uint32_t s = index / 2 * 3;
    if (index % 2 == 0) {
      w[s] = static_cast<uint32_t>(bits);
      w[s + 1] = (w[s + 1] & 0xFFFF0000u) | static_cast<uint32_t>(bits >> 32);
    } else {
      w[s + 1] = (w[s + 1] & 0xFFFFu) | static_cast<uint32_t>(bits << 16);
      w[s + 2] = static_cast<uint32_t>(bits >> 16);
    }
    return w;
  };
  CHECK(decode_program(view(good), program) == ProgramError::None);
  const CfInstruction exec = program.cf[4];   // the EXEC_END running slot 5
  {
    CfInstruction e = exec;
    e.opcode = kCfExec;   // no end left
    CHECK(decode_program(view(with_cf(4, e)), program) == ProgramError::NoEnd);
  }
  {
    CfInstruction e = exec;
    e.address = 2;   // into the CF program
    CHECK(decode_program(view(with_cf(4, e)), program) == ProgramError::BadExecAddress);
    e.address = 5;
    e.count = 2;     // past the end
    e.serialize = 0;
    CHECK(decode_program(view(with_cf(4, e)), program) == ProgramError::BadExecAddress);
    e.address = 4;   // slot 4 is ALU here as well: allowed; slot 5 is then not run
    e.count = 1;
    CHECK(decode_program(view(with_cf(4, e)), program) == ProgramError::UnusedSlot);
    e.serialize = 1;  // slot 4 as a fetch while the other exec says ALU
    CHECK(decode_program(view(with_cf(4, e)), program) == ProgramError::SlotConflict);
    e.count = 0;      // an empty exec: its address is not checked against the slots
    e.serialize = 0;
    e.address = 6;
    CHECK(decode_program(view(with_cf(4, e)), program) == ProgramError::UnusedSlot);
    e.address = 7;
    CHECK(decode_program(view(with_cf(4, e)), program) == ProgramError::BadExecAddress);
  }
  {
    CfInstruction j;
    j.opcode = kCfCondJmp;
    j.force_call = true;
    j.address = 6;   // CF index 6 does not exist (six CF instructions)
    CHECK(decode_program(view(with_cf(5, j)), program) == ProgramError::BadTarget);
    j.address = 5;
    CHECK(decode_program(view(with_cf(5, j)), program) == ProgramError::None);
    CfInstruction loop;
    loop.opcode = kCfLoopEnd;
    loop.address = 9;
    CHECK(decode_program(view(with_cf(5, loop)), program) == ProgramError::BadTarget);
  }
  {
    std::vector<uint32_t> w = good;
    w[2] |= 1u << 12;   // ALLOC reserved0 bit
    CHECK(decode_program(view(w), program) == ProgramError::BadCf);
    w = good;
    w[12] = 1;          // the ALU slot 4 becomes a dest change only: still valid
    w[14] = 0xF0000000u | 30u << 24;   // vector opcode 30
    CHECK(decode_program(view(w), program) == ProgramError::BadAlu);
    w = good;
    w[9] &= ~(1u << 19);   // the vertex fetch's must_be_one
    CHECK(decode_program(view(w), program) == ProgramError::BadFetch);
  }

  // Every single-bit flip: never a crash; a flip the decoder accepts encodes back to exactly the flipped words.
  uint32_t accepted = 0, refused = 0;
  List<uint32_t> again(arena);
  for (uint64_t bit = 0; bit < good.size() * 32; ++bit) {
    std::vector<uint32_t> w = good;
    w[bit / 32] ^= 1u << (bit % 32);
    if (decode_program(view(w), program) == ProgramError::None) {
      ++accepted;
      CHECK(encode_program(program, again) == ProgramError::None);
      const bool same = words(again) == w;
      if (!same) printf("bit %llu does not encode back\n", (unsigned long long)bit);
      CHECK(same);
    } else {
      ++refused;
      CHECK(program.cf.count() == 0 && program.slots.count() == 0);
    }
  }
  CHECK(accepted > 0 && refused > 0);
  CHECK_EQ(accepted + refused, good.size() * 32);

  // Memory failure while decoding.
  const uint64_t heap = arena.live_heap_allocations();
  bool decoded = false;
  for (uint32_t n = 0; n < 32 && !decoded; ++n) {
    Program p(arena);
    arena.fail_after(n);
    const ProgramError error = decode_program(view(good), p);
    arena.clear_failures();
    decoded = error == ProgramError::None;
    CHECK(decoded || error == ProgramError::OutOfMemory);
  }
  CHECK(decoded);
  CHECK_EQ(arena.live_heap_allocations(), heap);

  // encode_program refuses a CF slot count that does not match and an instruction it cannot write.
  CHECK(decode_program(view(good), program) == ProgramError::None);
  program.cf_slots = 2;
  CHECK(encode_program(program, again) == ProgramError::BadArgument);
  program.cf_slots = 3;
  program.slots[1].alu.vector_dest = 64;
  CHECK(encode_program(program, again) == ProgramError::BadAlu);
  CHECK_EQ(again.count(), 0);
  program.slots[1].alu.vector_dest = kExportVsPosition;
  program.slots[0].vertex.format = 17;
  CHECK(encode_program(program, again) == ProgramError::BadFetch);
  program.slots[0].vertex.format = fmt::kFmt32_32_32Float;
  program.cf[1].size = 16;
  CHECK(encode_program(program, again) == ProgramError::BadCf);
  // An odd CF list is padded with a NOP.
  Program odd(arena);
  CfInstruction end;
  end.opcode = kCfExecEnd;
  end.address = 1;
  end.count = 1;
  CHECK(odd.cf.push_back(end));
  odd.cf_slots = 1;
  Instruction alu;
  alu.alu = mov(0, reg_src(0));
  CHECK(odd.slots.push_back(alu));
  CHECK(encode_program(odd, again) == ProgramError::None);
  CHECK_EQ(again.count(), 6);
  CHECK_EQ(again[1] >> 16, 0);
  CHECK_EQ(again[2], 0);
  CHECK(decode_program(again.view(), program) == ProgramError::None && program.cf.count() == 2 && program.cf[1].opcode == kCfNop);
}

void test_patch(DmaArena& arena) {
  List<uint32_t> built(arena);
  ProgramInfo info;
  CHECK(build_simple_vs(arena, built, &info) == ProgramError::None);
  const std::vector<uint32_t> before = words(built);
  const uint32_t fetch_slot = info.cf_slots + 0;
  VertexFetchFormat f;
  f.format = fmt::kFmt8_8_8_8;
  f.is_signed = true;
  f.integer = false;
  f.exp_adjust = 0;
  f.dst_swizzle = fetch_dst_swizzle(kDstZ, kDstY, kDstX, kDstW);
  f.stride = 4;
  f.offset = 8;
  f.const_index = 20;
  f.const_index_sel = 1;
  CHECK(patch_vertex_fetch(built.view(), fetch_slot, f));
  Program program(arena);
  CHECK(decode_program(built.view(), program) == ProgramError::None);
  const VertexFetch& v = program.slots[0].vertex;
  CHECK(v.format == fmt::kFmt8_8_8_8 && v.is_signed && v.stride == 4 && v.offset == 8 && v.const_index == 20 && v.const_index_sel == 1);
  CHECK(v.dst_swizzle == fetch_dst_swizzle(kDstZ, kDstY, kDstX, kDstW));
  CHECK(v.dst_reg == 1 && v.prefetch_count == 3 && !v.mini_fetch);   // kept
  // Refusals change nothing: an ALU slot, a CF slot, past the end, a value that does not fit.
  const std::vector<uint32_t> patched = words(built);
  CHECK(!patch_vertex_fetch(built.view(), fetch_slot + 1, f));
  CHECK(!patch_vertex_fetch(built.view(), 0, f));
  CHECK(!patch_vertex_fetch(built.view(), 6, f));
  CHECK(!patch_vertex_fetch(built.view(), UINT32_MAX, f));
  VertexFetchFormat bad = f;
  bad.format = 17;
  CHECK(!patch_vertex_fetch(built.view(), fetch_slot, bad));
  bad = f;
  bad.offset = 0x400000;
  CHECK(!patch_vertex_fetch(built.view(), fetch_slot, bad));
  bad = f;
  bad.const_index_sel = 3;
  CHECK(!patch_vertex_fetch(built.view(), fetch_slot, bad));
  CHECK(words(built) == patched);
  CHECK(words(built) != before);
}

void test_highest_register() {
  Instruction i;
  i.alu = mov(kExportVsPosition, reg_src(7), true);
  CHECK_EQ(highest_register(i), 7);
  i.alu = mov(3, const_src(200));
  CHECK_EQ(highest_register(i), 3);
  i.alu.vector_write_mask = 0;
  CHECK_EQ(highest_register(i), -1);
  i.alu.scalar_opcode = kScaRecipIeee;
  i.alu.src[2] = reg_src(9);
  CHECK_EQ(highest_register(i), 9);
  i.alu.scalar_write_mask = 1;
  i.alu.scalar_dest = 12;
  CHECK_EQ(highest_register(i), 12);
  // MUL_CONST_1: the register is opcode bit 0 | src3_sel << 1 | swizzle bits 5:2 << 2.
  AluInstruction k;
  k.scalar_opcode = kScaMulConst1;
  k.src[2] = const_src(4);
  k.src[2].swizzle = 0x3C;   // bits 5:2 = 0xf
  Instruction ki;
  ki.alu = k;
  CHECK_EQ(highest_register(ki), 1 | 0xF << 2);
  Instruction t;
  t.kind = SlotKind::TextureFetch;
  t.texture = sample(5, 2, 0);
  CHECK_EQ(highest_register(t), 5);
  t.texture.dst_swizzle = kDstSwizzleAllMasked;
  CHECK_EQ(highest_register(t), 2);
}

}  // namespace

int main() {
  DmaArena arena;
  const uint64_t heap = arena.live_heap_allocations();
  test_tables();
  test_cf();
  test_alu();
  test_fetches();
  test_builder(arena);
  test_decoder(arena);
  test_patch(arena);
  test_highest_register();
  CHECK_EQ(arena.live_heap_allocations(), heap);
  if (g_failed) {
    printf("AdrenoA2xxIsaTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AdrenoA2xxIsaTest: all passed\n");
  return 0;
}
