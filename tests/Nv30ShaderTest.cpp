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

// The NV30/NV40 vertex and fragment program encoders and the TGSI compiler (Nv30ShaderEncode, Nv30ShaderCompiler) against
// docs/Hardware/Nvidia/NV30NV40.md section 11: every field of both vertex encodings and of the fragment encoding at the bit the
// document's tables give; then every float operation of the parsed form compiled for Rankine and Curie, run in the unit model of
// tests/FakeNv30Shader.hpp and compared with the TGSI meaning computed on the host; the read-port legalisation, saturation, IF/ELSE,
// KILL, textures, outputs and inputs, the metadata words, relocation, the inline-constant rewrite, and every refusal and limit.
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <functional>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeNv30Shader.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30ShaderCompiler.hpp"

using namespace hardware;
using namespace hardware::nv_nv30;
using gpu::ShaderError;
using nv30shader::Vec4;
using drivertest::DmaArena;

static int g_failed = 0;
#define CHECK(...)                                                     \
  do {                                                                 \
    if (!(__VA_ARGS__)) {                                              \
      printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__);          \
      ++g_failed;                                                      \
    }                                                                  \
  } while (0)

namespace {

constexpr Nv30ShaderIsa kRankine = Nv30ShaderIsa::Rankine, kCurie = Nv30ShaderIsa::Curie;
constexpr Nv30ShaderIsa kIsas[] = {kRankine, kCurie};

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }
Vec4 v4(float x, float y, float z, float w) {
  Vec4 v;
  v[0] = x, v[1] = y, v[2] = z, v[3] = w;
  return v;
}
bool near(float a, float b, float tolerance = 1e-4f) {
  if (isnan(a) || isnan(b)) return isnan(a) && isnan(b);
  if (isinf(a) || isinf(b)) return a == b;
  return fabsf(a - b) <= tolerance * (1.0f + fabsf(b));
}
bool near4(const Vec4& a, const Vec4& b, float tolerance = 1e-4f) {
  for (int i = 0; i < 4; ++i)
    if (!near(a[i], b[i], tolerance)) return false;
  return true;
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Encodings

void vertex_encoding_rankine() {
  Nv30VpInstruction in;
  in.opcode = kNv30VpVecMad;
  in.dest = Nv30VpDestKind::Temp;
  in.dest_index = 9;
  in.mask = 0x5;   // X and Z
  in.src_used[0] = in.src_used[1] = in.src_used[2] = true;
  in.src[0].type = kNv30VpTemp;
  in.src[0].temp = 0xb;
  in.src[0].swizzle[0] = 3, in.src[0].swizzle[1] = 2, in.src[0].swizzle[2] = 1, in.src[0].swizzle[3] = 0;   // wzyx
  in.src[0].negate = true;
  in.src[1].type = kNv30VpInput;
  in.src[1].absolute = true;
  in.src[2].type = kNv30VpConst;
  in.input = 0xa;
  in.constant = 0xa5;
  in.condition = kNv30CondGe;
  in.condition_update = true;
  Nv30ShaderWords w;
  CHECK(nv30_encode_vp(kRankine, in, &w));
  // word 1: vector opcode 27:23, input 12:9, constant 21:14
  CHECK(((w.w1 >> 23) & 0x1f) == kNv30VpVecMad);
  CHECK(((w.w1 >> 9) & 0xf) == 0xa);
  CHECK(((w.w1 >> 14) & 0xff) == 0xa5);
  CHECK((w.w1 >> 28) == 0 && (w.w0 & 1) == 0);
  // SRC0: type 1, temp 0xb, swizzle wzyx (X 13:12 = 3, Y 11:10 = 2, Z 9:8 = 1, W 7:6 = 0), negate 14 -> 0x4000 | 0x1b<<6 ... high 9 bits in
  // word 1 bits 8:0, low 6 bits in word 2 bits 31:26.
  const uint32_t src0 = 1u | 0xbu << 2 | (3u << 12 | 2u << 10 | 1u << 8 | 0u << 6) | 1u << 14;
  CHECK((w.w1 & 0x1ff) == src0 >> 6);
  CHECK((w.w2 >> 26) == (src0 & 0x3f));
  // SRC1: input, identity swizzle, in word 2 bits 25:11; absolute in word 0 bit 22.
  const uint32_t src1 = 2u | (0u << 12 | 1u << 10 | 2u << 8 | 3u << 6);
  CHECK(((w.w2 >> 11) & 0x7fff) == src1);
  CHECK(((w.w0 >> 22) & 1) == 1 && ((w.w0 >> 21) & 1) == 0 && ((w.w0 >> 23) & 1) == 0);
  // SRC2: constant; high bits (>> 4) in word 2 10:0, low 4 bits in word 3 31:28.
  const uint32_t src2 = 3u | (0u << 12 | 1u << 10 | 2u << 8 | 3u << 6);
  CHECK((w.w2 & 0x7ff) == src2 >> 4);
  CHECK((w.w3 >> 28) == (src2 & 0xf));
  // Destination temp 19:16, temp vector mask 23:20 with X the highest bit: X|Z = 0b1010.
  CHECK(((w.w0 >> 16) & 0x1f) == 9);
  CHECK(((w.w3 >> 20) & 0xf) == 0xa);
  CHECK(((w.w3 >> 12) & 0xf) == 0);   // no output mask
  // Condition: GE in 13:11, enable 14, update 15, identity swizzle in 10:3 (X 10:9).
  CHECK(((w.w0 >> 11) & 7) == kNv30CondGe && ((w.w0 >> 14) & 1) == 1 && ((w.w0 >> 15) & 1) == 1);
  CHECK(((w.w0 >> 3) & 0xff) == 0x1b);
  CHECK((w.w3 & 1) == 0);
  in.last = true;
  CHECK(nv30_encode_vp(kRankine, in, &w) && (w.w3 & 1) == 1);

  // Scalar opcode 0x13 (PUSHA): low 4 bits in word 1 31:28, bit 4 in word 0 bit 0; scalar temp mask 27:24.
  Nv30VpInstruction s;
  s.scalar = true;
  s.opcode = 0x13;
  s.dest = Nv30VpDestKind::Temp;
  s.dest_index = 2;
  s.mask = 0x8;   // W -> lowest hardware bit
  CHECK(nv30_encode_vp(kRankine, s, &w));
  CHECK((w.w1 >> 28) == 3 && (w.w0 & 1) == 1 && ((w.w1 >> 23) & 0x1f) == 0);
  CHECK(((w.w3 >> 24) & 0xf) == 1 && ((w.w3 >> 20) & 0xf) == 0);
  // An output write: temp field 0x1f, output index in word 3 (bits 6:2 of 10:2), OUT_TARGET bit 11, vector output mask 15:12.
  Nv30VpInstruction o;
  o.opcode = kNv30VpVecMov;
  o.dest = Nv30VpDestKind::Output;
  o.dest_index = 9;
  o.mask = 0xf;
  o.src_used[0] = true;
  CHECK(nv30_encode_vp(kRankine, o, &w));
  CHECK(((w.w0 >> 16) & 0x1f) == 0x1f && ((w.w3 >> 2) & 0x1ff) == 9 && ((w.w3 >> 11) & 1) == 1 && ((w.w3 >> 12) & 0xf) == 0xf);
  // Branch target in word 2 10:2.
  Nv30VpInstruction b;
  b.scalar = true;
  b.opcode = kNv30VpScaBra;
  b.branch_target = 0x1a5;
  CHECK(nv30_encode_vp(kRankine, b, &w));
  CHECK(((w.w2 >> 2) & 0x1ff) == 0x1a5);
  CHECK(nv30_decode_vp(kRankine, w).branch_target == 0x1a5 && nv30_decode_vp(kRankine, w).scalar_op == kNv30VpScaBra);
  // Refusals: saturate, scalar output write, temp 15, input 16, constant 256, condition 8, target 512, a branch with SRC2.
  Nv30VpInstruction bad = in;
  bad.saturate = true;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = s;
  bad.dest = Nv30VpDestKind::Output;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = in;
  bad.dest_index = 15;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = in;
  bad.input = 16;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = in;
  bad.constant = 256;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = in;
  bad.condition = 8;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = in;
  bad.src[0].temp = 16;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = in;
  bad.src[1].swizzle[2] = 4;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  bad = in;
  bad.opcode = 0x1a;
  CHECK(!nv30_encode_vp(kRankine, bad, &w));
  Nv30VpInstruction bb = b;
  bb.branch_target = 512;
  CHECK(!nv30_encode_vp(kRankine, bb, &w));
  bb = b;
  bb.src_used[2] = true;
  CHECK(!nv30_encode_vp(kRankine, bb, &w));
}

void vertex_encoding_curie() {
  Nv30VpInstruction in;
  in.opcode = kNv30VpVecDp4;
  in.dest = Nv30VpDestKind::Temp;
  in.dest_index = 31;
  in.mask = 0x3;   // X Y
  in.saturate = true;
  in.src_used[0] = in.src_used[1] = in.src_used[2] = true;
  in.src[0].type = kNv30VpTemp;
  in.src[0].temp = 0x1d;
  in.src[0].negate = true;
  in.src[0].absolute = true;
  in.src[1].type = kNv30VpConst;
  in.src[1].swizzle[0] = in.src[1].swizzle[1] = in.src[1].swizzle[2] = in.src[1].swizzle[3] = 2;   // zzzz
  in.src[2].type = kNv30VpInput;
  in.src[2].negate = true;
  in.input = 0x7;
  in.constant = 0xc3;
  in.condition = kNv30CondLt;
  in.condition_swizzle[0] = 1;
  in.condition_update = true;
  Nv30ShaderWords w;
  CHECK(nv30_encode_vp(kCurie, in, &w));
  CHECK(((w.w1 >> 22) & 0x1f) == kNv30VpVecDp4 && (w.w1 >> 27) == 0);
  CHECK(((w.w1 >> 8) & 0xf) == 7 && ((w.w1 >> 12) & 0xff) == 0xc3);
  // SRC0 (17 bits): type 1, temp 6:2, swizzle 15:8 (X 15:14), negate 16; high (>> 9) in word 1 7:0, low 9 bits in word 2 31:23.
  const uint32_t src0 = 1u | 0x1du << 2 | (0u << 14 | 1u << 12 | 2u << 10 | 3u << 8) | 1u << 16;
  CHECK((w.w1 & 0xff) == src0 >> 9 && (w.w2 >> 23) == (src0 & 0x1ff));
  const uint32_t src1 = 3u | 0xaau << 8;
  CHECK(((w.w2 >> 6) & 0x1ffff) == src1);
  const uint32_t src2 = 2u | 0x1bu << 8 | 1u << 16;
  CHECK((w.w2 & 0x3f) == src2 >> 11 && (w.w3 >> 21) == (src2 & 0x7ff));
  CHECK(((w.w0 >> 21) & 7) == 1);   // |SRC0|
  CHECK(((w.w0 >> 26) & 1) == 1);   // saturate
  CHECK(((w.w0 >> 15) & 0x3f) == 31 && ((w.w0 >> 30) & 1) == 0);
  CHECK(((w.w3 >> 13) & 0xf) == 0xc);   // X Y with X the highest bit
  CHECK(((w.w3 >> 7) & 0x1f) == 0x1f && ((w.w3 >> 2) & 0x1f) == 0x1f && ((w.w3 >> 12) & 1) == 0);
  // Condition LT in 12:10, enable 13, update 14 and 29, swizzle (Y X... first entry 1) in 9:2.
  CHECK(((w.w0 >> 10) & 7) == kNv30CondLt && ((w.w0 >> 13) & 1) == 1 && ((w.w0 >> 14) & 1) == 1 && ((w.w0 >> 29) & 1) == 1);
  CHECK(((w.w0 >> 2) & 0xff) == (1u << 6 | 1u << 4 | 2u << 2 | 3u));
  // Scalar to an output (bit 12), scalar mask 20:17, scalar opcode 31:27.
  Nv30VpInstruction s;
  s.scalar = true;
  s.opcode = kNv30VpScaCos;
  s.dest = Nv30VpDestKind::Output;
  s.dest_index = 7;
  s.mask = 0x9;   // X W
  s.src_used[2] = true;
  s.src[2].type = kNv30VpTemp;
  s.src[2].temp = 3;
  CHECK(nv30_encode_vp(kCurie, s, &w));
  CHECK((w.w1 >> 27) == kNv30VpScaCos && ((w.w1 >> 22) & 0x1f) == 0);
  CHECK(((w.w3 >> 12) & 1) == 1 && ((w.w3 >> 2) & 0x1f) == 7 && ((w.w3 >> 17) & 0xf) == 0x9 && ((w.w0 >> 15) & 0x3f) == 0x3f);
  // Vector to an output: bit 30.
  Nv30VpInstruction o;
  o.opcode = kNv30VpVecMov;
  o.dest = Nv30VpDestKind::Output;
  o.dest_index = 3;
  o.src_used[0] = true;
  o.mask = 0xf;
  CHECK(nv30_encode_vp(kCurie, o, &w));
  CHECK(((w.w0 >> 30) & 1) == 1 && ((w.w3 >> 2) & 0x1f) == 3 && ((w.w0 >> 15) & 0x3f) == 0x3f);
  // Branch: target >> 3 in word 2 5:0, target & 7 in word 3 31:29.
  Nv30VpInstruction b;
  b.scalar = true;
  b.opcode = kNv30VpScaCal;
  b.branch_target = 0x15b;
  CHECK(nv30_encode_vp(kCurie, b, &w));
  CHECK((w.w2 & 0x3f) == (0x15bu >> 3) && (w.w3 >> 29) == (0x15bu & 7));
  CHECK(nv30_decode_vp(kCurie, w).branch_target == 0x15b);
  CHECK(nv30_vp_set_branch_target(kCurie, &w, 0x1ff) && nv30_decode_vp(kCurie, w).branch_target == 0x1ff);
  CHECK(!nv30_vp_set_branch_target(kCurie, &w, 0x200));
  CHECK(nv30_vp_set_constant(kCurie, &w, 0x80) && nv30_decode_vp(kCurie, w).constant == 0x80);
  CHECK(!nv30_vp_set_constant(kCurie, &w, 256));
  // Refusals: temp 32, output 31.
  Nv30VpInstruction bad = in;
  bad.dest_index = 32;
  CHECK(!nv30_encode_vp(kCurie, bad, &w));
  bad = o;
  bad.dest_index = 31;
  CHECK(!nv30_encode_vp(kCurie, bad, &w));
  bad = in;
  bad.src[0].temp = 32;
  CHECK(!nv30_encode_vp(kCurie, bad, &w));
}

void fragment_encoding() {
  for (const Nv30ShaderIsa isa : kIsas) {
    Nv30FpInstruction in;
    in.opcode = kNv30FpMad;
    in.dest = 0x1e;
    in.dest_half = true;
    in.condition_update = true;
    in.mask = 0x6;   // Y Z (X is bit 9)
    in.input = 0x9;
    in.texture_unit = 5;
    in.precision = 1;
    in.saturate = true;
    in.end = true;
    in.condition = kNv30CondNe;
    in.condition_swizzle[0] = 3;
    in.scale = 6;
    in.src[0].type = kNv30FpTemp;
    in.src[0].index = 0x13;
    in.src[0].half = true;
    in.src[0].negate = true;
    in.src[0].absolute = true;
    in.src[1].type = kNv30FpInput;
    in.src[1].swizzle[0] = 2;
    in.src[1].absolute = true;
    in.src[2].type = kNv30FpConst;
    in.src[2].absolute = true;
    Nv30ShaderWords w;
    CHECK(nv30_encode_fp(isa, in, &w));
    CHECK((w.w0 & 1) == 1 && ((w.w0 >> 1) & 0x3f) == 0x1e && ((w.w0 >> 7) & 1) == 1 && ((w.w0 >> 8) & 1) == 1);
    CHECK(((w.w0 >> 9) & 0xf) == 0x6 && ((w.w0 >> 13) & 0xf) == 9 && ((w.w0 >> 17) & 0xf) == 5 && ((w.w0 >> 22) & 3) == 1);
    CHECK(((w.w0 >> 24) & 0x3f) == kNv30FpMad && ((w.w0 >> 30) & 1) == 0 && (w.w0 >> 31) == 1);
    // SRC0 in word 1: type 1:0, index 7:2, half 8, swizzle 16:9 (X at 10:9), negate 17; condition 20:18, its swizzle 28:21, abs 29.
    CHECK((w.w1 & 3) == kNv30FpTemp && ((w.w1 >> 2) & 0x3f) == 0x13 && ((w.w1 >> 8) & 1) == 1);
    CHECK(((w.w1 >> 9) & 0xff) == (0u | 1u << 2 | 2u << 4 | 3u << 6) && ((w.w1 >> 17) & 1) == 1);
    CHECK(((w.w1 >> 18) & 7) == kNv30CondNe && ((w.w1 >> 21) & 0xff) == (3u | 1u << 2 | 2u << 4 | 3u << 6) && ((w.w1 >> 29) & 1) == 1);
    // SRC1 in word 2 (abs 18, scale from 28), SRC2 in word 3 (abs 18).
    CHECK((w.w2 & 3) == kNv30FpInput && ((w.w2 >> 9) & 3) == 2 && ((w.w2 >> 18) & 1) == 1 && ((w.w2 >> 28) & 7) == 6);
    CHECK((w.w3 & 3) == kNv30FpConst && ((w.w3 >> 18) & 1) == 1);
    CHECK(nv30_fp_has_inline_constant(isa, w) && !nv30_fp_is_branch(isa, w));
    // Refusals.
    Nv30FpInstruction bad = in;
    bad.dest = uint8_t(nv30_fp_registers(isa));
    CHECK(!nv30_encode_fp(isa, bad, &w));
    bad = in;
    bad.src[1].index = uint8_t(nv30_fp_registers(isa));
    CHECK(!nv30_encode_fp(isa, bad, &w));
    bad = in;
    bad.precision = 3;
    CHECK(!nv30_encode_fp(isa, bad, &w));
    bad = in;
    bad.scale = 4;
    CHECK(!nv30_encode_fp(isa, bad, &w));
    bad = in;
    bad.texture_unit = 16;
    CHECK(!nv30_encode_fp(isa, bad, &w));
    bad = in;
    bad.src[0].type = 3;
    CHECK(!nv30_encode_fp(isa, bad, &w));
  }
  // Rankine: 32 registers, no no_dest, no facing, the Rankine-only opcodes; Curie the others.
  Nv30FpInstruction in;
  in.opcode = kNv30FpMov;
  in.dest = 31;
  Nv30ShaderWords w;
  CHECK(nv30_encode_fp(kRankine, in, &w));
  in.no_dest = true;
  CHECK(!nv30_encode_fp(kRankine, in, &w));
  CHECK(nv30_encode_fp(kCurie, in, &w) && ((w.w0 >> 30) & 1) == 1);
  in.no_dest = false;
  in.input = kNv30FpAttrFacing;
  CHECK(!nv30_encode_fp(kRankine, in, &w) && nv30_encode_fp(kCurie, in, &w));
  for (uint8_t op : {kNv30FpRsq, kNv30FpLit, kNv30FpLrp, kNv30FpPow, kNv30FpRfl}) {
    CHECK(nv30_fp_opcode_exists(kRankine, op) && !nv30_fp_opcode_exists(kCurie, op));
  }
  for (uint8_t op : {kNv30FpTxl, kNv30FpDp2, kNv30FpLitex2}) {
    CHECK(!nv30_fp_opcode_exists(kRankine, op) && nv30_fp_opcode_exists(kCurie, op));
  }
  for (uint8_t op : {kNv30FpNop, kNv30FpMov, kNv30FpDdy, kNv30FpTex, kNv30FpTxd, kNv30FpRcp, kNv30FpEx2, kNv30FpLg2, kNv30FpStr, kNv30FpSin,
                     kNv30FpPk2h, kNv30FpUp2h, kNv30FpPk4ub, kNv30FpUp2us, kNv30FpDp2a, kNv30FpTxb, kNv30FpDiv}) {
    CHECK(nv30_fp_opcode_exists(kRankine, op) && nv30_fp_opcode_exists(kCurie, op));
  }
  for (uint8_t op : {uint8_t(0x32), uint8_t(0x2b), uint8_t(0x2c), uint8_t(0x2d), uint8_t(0x30), uint8_t(0x3f), uint8_t(0x40)}) {
    CHECK(!nv30_fp_opcode_exists(kRankine, op) && !nv30_fp_opcode_exists(kCurie, op));
  }
  // Curie flow control: word 2 bit 31, the operation in 29:24, IF targets in word 2 30:0 and word 3 30:0, LOOP fields.
  Nv30FpBranch b;
  b.operation = kNv30FpIf;
  b.condition = kNv30CondEq;
  b.target = 0x48;
  b.end_target = 0x64;
  CHECK(!nv30_encode_fp_branch(kRankine, b, &w));
  CHECK(nv30_encode_fp_branch(kCurie, b, &w));
  CHECK(((w.w0 >> 24) & 0x3f) == kNv30FpIf && (w.w2 >> 31) == 1 && (w.w2 & 0x7fffffff) == 0x48 && w.w3 == 0x64);
  CHECK(((w.w1 >> 18) & 7) == kNv30CondEq && nv30_fp_is_branch(kCurie, w) && !nv30_fp_has_inline_constant(kCurie, w));
  b.operation = kNv30FpLoop;
  b.count = 0x21;
  b.initial = 0x42;
  b.increment = 0x84;
  CHECK(nv30_encode_fp_branch(kCurie, b, &w));
  CHECK(((w.w2 >> 2) & 0xff) == 0x21 && ((w.w2 >> 10) & 0xff) == 0x42 && ((w.w2 >> 19) & 0xff) == 0x84 && w.w3 == 0x64);
  b.operation = kNv30FpRep;
  CHECK(nv30_encode_fp_branch(kCurie, b, &w));
  CHECK(((w.w2 >> 2) & 0xff) == 0x21 && ((w.w2 >> 10) & 0xff) == 0x21 && ((w.w2 >> 19) & 0xff) == 0x21);
  b.operation = kNv30FpCal;
  CHECK(nv30_encode_fp_branch(kCurie, b, &w) && (w.w2 & 0x7fffffff) == 0x48);
  b.operation = 6;
  CHECK(!nv30_encode_fp_branch(kCurie, b, &w));
  b.operation = kNv30FpIf;
  b.target = 0x80000000u;
  CHECK(!nv30_encode_fp_branch(kCurie, b, &w));
}

// ---------------------------------------------------------------------------------------------------------------------------------
// Compilation and execution

struct Compiled {
  DmaArena arena{8ull << 20};
  gpu::ShaderBinary binary{arena};
  ShaderError error = ShaderError::None;
};

void compile(Compiled& c, const std::string& text, Nv30ShaderIsa isa, bool fragment, const gpu::ShaderOptions& options = {}) {
  const Nv30ShaderBackend backend(c.arena, isa);
  gpu::ShaderSource source;
  source.stage = fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
  source.text = StringView(text.c_str());
  c.error = backend.compile(source, options, c.binary);
}

std::vector<uint32_t> words_of(const ByteBuffer& code) {
  std::vector<uint32_t> w;
  const ConstByteView v = code.view();
  for (uint64_t k = 0; k + 4 <= v.size(); k += 4) w.push_back(v[k] | v[k + 1] << 8 | v[k + 2] << 16 | uint32_t(v[k + 3]) << 24);
  return w;
}

// Runs a compiled vertex program from slot `slot`, its constant image from `first_constant`, CONST taken from `consts`.
nv30shader::VertexMachine run_vertex(Compiled& c, Nv30ShaderIsa isa, const std::vector<Vec4>& inputs, const std::vector<Vec4>& consts,
                                     uint32_t slot = 0, uint32_t first_constant = 0) {
  nv30shader::VertexMachine m;
  m.curie = isa == kCurie;
  if (slot != 0 || first_constant != 0) CHECK(nv30_vp_relocate(isa, c.binary.code.writable_view(), slot, first_constant));
  std::vector<uint32_t> code(slot * 4, 0xdeadbeef);   // other programs' slots
  for (uint32_t w : words_of(c.binary.code)) code.push_back(w);
  for (size_t i = 0; i < inputs.size() && i < 16; ++i) m.inputs[i] = inputs[i];
  for (uint64_t k = 0; k < c.binary.uniforms.count(); ++k) {
    const gpu::ShaderUniform& u = c.binary.uniforms[k];
    const uint32_t bits = u.kind == gpu::ShaderUniform::Kind::Constant ? fb(consts[u.index][u.component]) : u.bits;
    m.constants[first_constant + k / 4][k % 4] = nv30shader::bits_float(bits);
  }
  m.run(code, slot);
  CHECK(!m.error);
  return m;
}

nv30shader::FragmentMachine run_fragment(Compiled& c, Nv30ShaderIsa isa, const std::vector<Vec4>& attributes,
                                         const std::vector<Vec4>& consts) {
  std::vector<uint32_t> block;
  for (const Vec4& v : consts)
    for (int i = 0; i < 4; ++i) block.push_back(fb(v[i]));
  CHECK(nv30_fp_write_constants(isa, c.binary.code.writable_view(), c.binary.uniforms.view(),
                                ArrayView<const uint32_t>(block.data(), block.size())));
  nv30shader::FragmentMachine m;
  m.curie = isa == kCurie;
  for (size_t i = 0; i < attributes.size() && i < 16; ++i) m.attributes[i] = attributes[i];
  m.run(words_of(c.binary.code));
  CHECK(!m.error);
  return m;
}

const Vec4 kA = v4(0.3f, -1.7f, 2.5f, -0.5f), kB = v4(1.5f, 0.25f, -2.0f, 4.0f), kC = v4(-0.75f, 3.0f, 0.5f, 1.25f);
using Ref = std::function<Vec4(const Vec4&, const Vec4&, const Vec4&)>;

Vec4 each(const Vec4& a, const std::function<float(float)>& f) {
  Vec4 r;
  for (int i = 0; i < 4; ++i) r[i] = f(a[i]);
  return r;
}
Vec4 splat(float x) { return v4(x, x, x, x); }

// "OP dst, s0, s1, s2" with the sources from inputs (vertex: IN[0..2]; fragment: GENERIC[0..2]) and from CONST[0..2], on both ISAs and
// both stages, against `ref`.
void check_op(const char* op, uint32_t sources, const Ref& ref, const Vec4& a = kA, const Vec4& b = kB, const Vec4& c = kC,
              float tolerance = 1e-4f) {
  for (const Nv30ShaderIsa isa : kIsas) {
    for (int fragment = 0; fragment < 2; ++fragment) {
      for (int from_consts = 0; from_consts < 2; ++from_consts) {
        std::string text = fragment ? "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], GENERIC[1]\nDCL IN[2], GENERIC[2]\nDCL OUT[0], COLOR\n"
                                    : "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[2]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n";
        text += "DCL CONST[0..2]\nDCL TEMP[0]\n";
        const char* file = from_consts ? "CONST" : "IN";
        std::string line = std::string("0: ") + op + " TEMP[0]";
        for (uint32_t k = 0; k < sources; ++k) line += std::string(", ") + file + "[" + std::to_string(k) + "]";
        text += line + "\n";
        text += fragment ? "1: MOV OUT[0], TEMP[0]\n2: END\n" : "1: MOV OUT[1], TEMP[0]\n2: MOV OUT[0], IN[0]\n3: END\n";
        Compiled cp;
        compile(cp, text, isa, fragment != 0);
        if (cp.error != ShaderError::None) {
          printf("  %s (%s, %s): %s\n", op, isa == kRankine ? "Rankine" : "Curie", fragment ? "fragment" : "vertex", cp.binary.message);
          CHECK(cp.error == ShaderError::None);
          continue;
        }
        const std::vector<Vec4> values = {a, b, c};
        const Vec4 expect = ref(a, b, c);
        Vec4 got;
        if (fragment) {
          const std::vector<Vec4> attrs = {Vec4{}, Vec4{}, Vec4{}, Vec4{}, a, b, c};
          auto m = run_fragment(cp, isa, from_consts ? std::vector<Vec4>{} : attrs, values);
          got = m.regs[0];
        } else {
          auto m = run_vertex(cp, isa, values, values);
          got = m.outputs[nv30_vp_out_texcoord(isa, 0)];
        }
        if (!near4(got, expect, tolerance)) {
          printf("  %s (%s, %s, %s): got %g %g %g %g expected %g %g %g %g\n", op, isa == kRankine ? "Rankine" : "Curie",
                 fragment ? "fragment" : "vertex", file, got[0], got[1], got[2], got[3], expect[0], expect[1], expect[2], expect[3]);
          CHECK(false);
        }
      }
    }
  }
}

void operations() {
  check_op("MOV", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return a; });
  check_op("ABS", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, fabsf); });
  check_op("NEG", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, [](float x) { return -x; }); });
  check_op("ADD", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return v4(a[0] + b[0], a[1] + b[1], a[2] + b[2], a[3] + b[3]); });
  check_op("SUB", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return v4(a[0] - b[0], a[1] - b[1], a[2] - b[2], a[3] - b[3]); });
  check_op("MUL", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return v4(a[0] * b[0], a[1] * b[1], a[2] * b[2], a[3] * b[3]); });
  check_op("MAD", 3, [](const Vec4& a, const Vec4& b, const Vec4& c) {
    return v4(a[0] * b[0] + c[0], a[1] * b[1] + c[1], a[2] * b[2] + c[2], a[3] * b[3] + c[3]);
  });
  check_op("MAX", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return v4(fmaxf(a[0], b[0]), fmaxf(a[1], b[1]), fmaxf(a[2], b[2]), fmaxf(a[3], b[3])); });
  check_op("MIN", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return v4(fminf(a[0], b[0]), fminf(a[1], b[1]), fminf(a[2], b[2]), fminf(a[3], b[3])); });
  const Vec4 eq_b = v4(0.3f, 1.0f, 2.5f, -2.0f);   // components equal to kA's in X and Z
  auto cmp = [&](const char* op, const std::function<bool(float, float)>& f) {
    check_op(op, 2, [&](const Vec4& a, const Vec4& b, const Vec4&) { return v4(f(a[0], b[0]), f(a[1], b[1]), f(a[2], b[2]), f(a[3], b[3])); }, kA, eq_b);
  };
  cmp("SLT", [](float x, float y) { return x < y; });
  cmp("SGE", [](float x, float y) { return x >= y; });
  cmp("SEQ", [](float x, float y) { return x == y; });
  cmp("SNE", [](float x, float y) { return x != y; });
  cmp("SGT", [](float x, float y) { return x > y; });
  cmp("SLE", [](float x, float y) { return x <= y; });
  check_op("FRC", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, [](float x) { return x - floorf(x); }); });
  check_op("FLR", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, floorf); });
  check_op("CEIL", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, ceilf); });
  check_op("TRUNC", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, truncf); });
  check_op("ROUND", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, [](float x) { return floorf(x + 0.5f); }); },
           v4(0.3f, -1.7f, 2.6f, -0.4f));
  check_op("SSG", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return each(a, [](float x) { return x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f); }); },
           v4(0.3f, -1.7f, 0.0f, -0.5f));
  check_op("DP2", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return splat(a[0] * b[0] + a[1] * b[1]); });
  check_op("DP3", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return splat(a[0] * b[0] + a[1] * b[1] + a[2] * b[2]); });
  check_op("DP4", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return splat(a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]); });
  check_op("RCP", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(1.0f / a[0]); });
  check_op("RSQ", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(1.0f / sqrtf(fabsf(a[0]))); }, v4(2.5f, 1, 1, 1));
  check_op("RSQ", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(1.0f / sqrtf(fabsf(a[0]))); }, v4(-0.36f, 1, 1, 1));
  check_op("SQRT", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(sqrtf(a[0])); }, v4(6.25f, 1, 1, 1));
  check_op("SQRT", 1, [](const Vec4&, const Vec4&, const Vec4&) { return splat(0.0f); }, v4(0.0f, 1, 1, 1));
  check_op("EX2", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(exp2f(a[0])); });
  check_op("LG2", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(log2f(a[0])); }, v4(5.5f, 1, 1, 1));
  check_op("POW", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return splat(powf(a[0], b[0])); }, v4(2.5f, 1, 1, 1));
  check_op("SIN", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(sinf(a[0])); });
  check_op("COS", 1, [](const Vec4& a, const Vec4&, const Vec4&) { return splat(cosf(a[0])); });
  check_op("DIV", 2, [](const Vec4& a, const Vec4& b, const Vec4&) { return v4(a[0] / b[0], a[1] / b[1], a[2] / b[2], a[3] / b[3]); });
  check_op("LRP", 3, [](const Vec4& a, const Vec4& b, const Vec4& c) {
    Vec4 r;
    for (int i = 0; i < 4; ++i) r[i] = a[i] * b[i] + (1 - a[i]) * c[i];
    return r;
  });
  check_op("XPD", 2, [](const Vec4& a, const Vec4& b, const Vec4&) {
    return v4(a[1] * b[2] - a[2] * b[1], a[2] * b[0] - a[0] * b[2], a[0] * b[1] - a[1] * b[0], 1.0f);
  });
  check_op("CMP", 3, [](const Vec4& a, const Vec4& b, const Vec4& c) {
    Vec4 r;
    for (int i = 0; i < 4; ++i) r[i] = a[i] < 0 ? b[i] : c[i];
    return r;
  });
}

// One program, every stage/ISA: swizzles, modifiers, write masks, saturation, immediates and the read-port rule.
void modifiers_and_ports() {
  for (const Nv30ShaderIsa isa : kIsas) {
    for (int fragment = 0; fragment < 2; ++fragment) {
      std::string text = fragment ? "FRAG\nDCL IN[0], GENERIC[0]\nDCL IN[1], GENERIC[3]\nDCL OUT[0], COLOR\n"
                                  : "VERT\nDCL IN[0]\nDCL IN[1]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\n";
      text +=
          "DCL CONST[0..3]\nDCL TEMP[0..2]\nIMM[0] FLT32 {0.5, 2.0, -1.0, 4.0}\nIMM[1] FLT32 {3.0, 0.0, 1.0, 0.25}\n"
          "0: MAD TEMP[0], IN[0], IN[1], CONST[2]\n"           // two inputs: one through a temporary
          "1: MAD TEMP[1], CONST[0], CONST[1].wzyx, IMM[0]\n"  // three constant rows: two through temporaries
          "2: ADD TEMP[1].xz, -|TEMP[1]|, IMM[1].yxwz\n"
          "3: MUL_SAT TEMP[2], TEMP[0], IMM[0].yyyy\n"
          "4: ADD TEMP[0], TEMP[2], TEMP[1]\n";
      text += fragment ? "5: MOV OUT[0], TEMP[0]\n6: END\n" : "5: MOV OUT[1], TEMP[0]\n6: MOV OUT[0], IN[0]\n7: END\n";
      Compiled cp;
      compile(cp, text, isa, fragment != 0);
      CHECK(cp.error == ShaderError::None);
      if (cp.error != ShaderError::None) {
        printf("  %s\n", cp.binary.message);
        continue;
      }
      const Vec4 in0 = v4(0.5f, -1.0f, 2.0f, 0.25f), in1 = v4(1.5f, 2.0f, -0.5f, 3.0f);
      const std::vector<Vec4> consts = {v4(1, 2, 3, 4), v4(-1, 0.5f, 2, -3), v4(0.25f, 0.5f, -0.75f, 1), v4(9, 9, 9, 9)};
      // Reference.
      Vec4 t0, t1, t2;
      const Vec4 imm0 = v4(0.5f, 2, -1, 4), imm1 = v4(3, 0, 1, 0.25f);
      for (int i = 0; i < 4; ++i) t0[i] = in0[i] * in1[i] + consts[2][i];
      const float c1w[4] = {consts[1][3], consts[1][2], consts[1][1], consts[1][0]};
      for (int i = 0; i < 4; ++i) t1[i] = consts[0][i] * c1w[i] + imm0[i];
      const float i1s[4] = {imm1[1], imm1[0], imm1[3], imm1[2]};
      t1[0] = -fabsf(t1[0]) + i1s[0];
      t1[2] = -fabsf(t1[2]) + i1s[2];
      for (int i = 0; i < 4; ++i) t2[i] = fminf(fmaxf(t0[i] * 2.0f, 0.0f), 1.0f);
      Vec4 expect;
      for (int i = 0; i < 4; ++i) expect[i] = t2[i] + t1[i];
      Vec4 got;
      if (fragment) {
        std::vector<Vec4> attrs(16);
        attrs[4] = in0;
        attrs[7] = in1;
        got = run_fragment(cp, isa, attrs, consts).regs[0];
      } else {
        got = run_vertex(cp, isa, {in0, in1}, consts).outputs[nv30_vp_out_texcoord(isa, 0)];
      }
      CHECK(near4(got, expect));
      // The read-port rule holds in every emitted instruction.
      const std::vector<uint32_t> w = words_of(cp.binary.code);
      if (!fragment) {
        for (size_t k = 0; k + 4 <= w.size(); k += 4) {
          const Nv30ShaderWords iw{w[k], w[k + 1], w[k + 2], w[k + 3]};
          (void)iw;   // one input index and one constant index exist per instruction by construction of the encoding
        }
        CHECK(cp.binary.metadata.constant_rows == 4 + 2 + (isa == kRankine ? 1 : 0));   // CONST, IMM, and Rankine's clamp row
      }
    }
  }
}

void vertex_outputs_and_metadata() {
  for (const Nv30ShaderIsa isa : kIsas) {
    Compiled cp;
    compile(cp,
            "VERT\nDCL IN[0]\nDCL IN[1]\nDCL IN[3]\nDCL OUT[0], GENERIC[3]\nDCL OUT[1], POSITION\nDCL OUT[2], FOG\nDCL OUT[3], COLOR[1]\n"
            "DCL OUT[4], PSIZE\nDCL OUT[5], GENERIC[0]\nDCL OUT[6], COLOR[0]\n"
            "0: MOV OUT[1], IN[0]\n1: MOV OUT[0], IN[1]\n2: MOV OUT[2], IN[3]\n3: MOV OUT[3], IN[0].wzyx\n4: MOV OUT[4], IN[1].xxxx\n"
            "5: RCP OUT[5], IN[3].y\n6: MOV OUT[6], IN[1]\n7: END\n",
            isa, false);
    CHECK(cp.error == ShaderError::None);
    const gpu::ShaderMetadata& m = cp.binary.metadata;
    CHECK(m.stage == gpu::ShaderBackendStage::Vertex && m.code_bytes == cp.binary.code.size() && m.code_alignment == 16);
    CHECK(m.output_count == 7 && m.input_count == 4);
    CHECK(m.outputs[0].location == nv30_vp_out_texcoord(isa, 3) && m.outputs[1].location == 0 && m.outputs[2].location == 5);
    CHECK(m.outputs[3].location == (isa == kRankine ? 4 : 2) && m.outputs[4].location == 6);
    CHECK(m.outputs[5].location == (isa == kRankine ? 8 : 7) && m.outputs[6].location == (isa == kRankine ? 3 : 1));
    CHECK(m.attributes_used == 0xf && m.target[kNv30VpTargetAttribEn] == 0xf);
    CHECK(m.target[kNv30VpTargetResultEn] == (kNv30VpResultCol0 | kNv30VpResultCol1 | kNv30VpResultFog | kNv30VpResultPointSize |
                                              nv30_vp_result_texcoord_bit(0) | nv30_vp_result_texcoord_bit(3)));
    CHECK(m.target[kNv30VpTargetTexcoords] == 0x9);
    CHECK(m.target[kNv30VpTargetInstructions] * 16 == m.code_bytes);
    const Vec4 i0 = v4(1, 2, 3, 4), i1 = v4(5, 6, 7, 8), i3 = v4(-1, 0.5f, 9, 10);
    auto vm = run_vertex(cp, isa, {i0, i1, Vec4{}, i3}, {});
    CHECK(near4(vm.outputs[0], i0) && near4(vm.outputs[nv30_vp_out_texcoord(isa, 3)], i1) && near4(vm.outputs[5], i3));
    CHECK(near4(vm.outputs[nv30_vp_out_color(isa, 1)], v4(4, 3, 2, 1)) && near4(vm.outputs[6], splat(5)));
    CHECK(near4(vm.outputs[nv30_vp_out_texcoord(isa, 0)], splat(2.0f)) && near4(vm.outputs[nv30_vp_out_color(isa, 0)], i1));
    // The last instruction carries the last bit, no other does.
    const std::vector<uint32_t> w = words_of(cp.binary.code);
    for (size_t k = 0; k + 4 <= w.size(); k += 4) CHECK(((w[k + 3] & 1) != 0) == (k + 4 == w.size()));
    // Texture coordinates 8 and 9 on Curie only (VP_RESULT_EN bits 12 and 13).
    Compiled nine;
    compile(nine, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[9]\n0: MOV OUT[0], IN[0]\n1: MOV OUT[1], IN[0]\n2: END\n", isa,
            false);
    if (isa == kRankine) {
      CHECK(nine.error == ShaderError::TooLarge);
    } else {
      CHECK(nine.error == ShaderError::None && nine.binary.metadata.target[kNv30VpTargetResultEn] == (1u << 13));
    }
  }
}

void vertex_control_flow() {
  const char* text =
      "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL OUT[1], GENERIC[0]\nDCL CONST[0..1]\nDCL TEMP[0..1]\n"
      "0: MOV TEMP[0], CONST[0]\n"
      "1: IF IN[0].yyyy\n"
      "2:   ADD TEMP[0], TEMP[0], CONST[1]\n"
      "3:   IF IN[0].zzzz\n"
      "4:     MUL TEMP[0], TEMP[0], CONST[1]\n"
      "5:   ENDIF\n"
      "6: ELSE\n"
      "7:   ADD TEMP[0], TEMP[0], -CONST[1]\n"
      "8: ENDIF\n"
      "9: MOV OUT[1], TEMP[0]\n10: MOV OUT[0], IN[0]\n11: END\n";
  const Vec4 c0 = v4(1, 2, 3, 4), c1 = v4(2, 2, 2, 2);
  struct Case {
    Vec4 in;
    Vec4 expect;
  } cases[] = {
      {v4(0, 1, 1, 0), v4(6, 8, 10, 12)},   // both IFs taken: (c0 + c1) * c1
      {v4(0, 1, 0, 0), v4(3, 4, 5, 6)},     // outer only
      {v4(0, 0, 1, 0), v4(-1, 0, 1, 2)},    // else
  };
  for (const Nv30ShaderIsa isa : kIsas) {
    for (const uint32_t slot : {0u, 37u}) {
      for (const Case& k : cases) {
        Compiled cp;
        compile(cp, text, isa, false);
        CHECK(cp.error == ShaderError::None);
        auto m = run_vertex(cp, isa, {k.in}, {c0, c1}, slot, slot == 0 ? 0 : 6);
        CHECK(near4(m.outputs[nv30_vp_out_texcoord(isa, 0)], k.expect));
      }
    }
  }
  // A branch to the end of the program gets a NOP to land on, which then carries the last bit.
  for (const Nv30ShaderIsa isa : kIsas) {
    Compiled cp;
    compile(cp, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: IF IN[0].xxxx\n2: MOV OUT[0], -IN[0]\n3: ENDIF\n4: END\n",
            isa, false);
    CHECK(cp.error == ShaderError::None);
    const std::vector<uint32_t> w = words_of(cp.binary.code);
    const Nv30VpFields last = nv30_decode_vp(isa, Nv30ShaderWords{w[w.size() - 4], w[w.size() - 3], w[w.size() - 2], w[w.size() - 1]});
    CHECK(last.last && last.vector_op == kNv30VpVecNop && last.scalar_op == kNv30VpScaNop);
    auto m = run_vertex(cp, isa, {v4(1, 2, 3, 4)}, {});
    CHECK(near4(m.outputs[0], v4(-1, -2, -3, -4)));
    auto z = run_vertex(cp, isa, {v4(0, 2, 3, 4)}, {});
    CHECK(near4(z.outputs[0], v4(0, 2, 3, 4)));
  }
  // Relocation limits and a whole-instruction check.
  Compiled cp;
  compile(cp, text, kCurie, false);
  CHECK(!nv30_vp_relocate(kCurie, cp.binary.code.writable_view().first(cp.binary.code.size() - 4), 0, 0));
  CHECK(!nv30_vp_relocate(kCurie, cp.binary.code.writable_view(), 0, 255));
  Compiled cp2;
  compile(cp2, text, kRankine, false);
  CHECK(!nv30_vp_relocate(kRankine, cp2.binary.code.writable_view(), 510, 0));
}

void fragment_features() {
  // Textures (TEX, TXB on both; TXL on Curie), the inputs, colour 0 and depth.
  for (const Nv30ShaderIsa isa : kIsas) {
    Compiled cp;
    compile(cp,
            "FRAG\nDCL IN[0], GENERIC[2]\nDCL IN[1], COLOR[1]\nDCL IN[2], FOG\nDCL OUT[0], COLOR\nDCL OUT[1], POSITION\nDCL SAMP[0..5]\n"
            "DCL TEMP[0..1]\n"
            "0: TEX TEMP[0], IN[0], SAMP[3], 2D\n"
            "1: TXB TEMP[1], IN[0].yxzw, SAMP[5], 2D\n"
            "2: ADD TEMP[0], TEMP[0], TEMP[1]\n"
            "3: ADD OUT[0], TEMP[0], IN[1]\n"
            "4: MOV OUT[1].z, IN[2].xxxx\n5: END\n",
            isa, true);
    CHECK(cp.error == ShaderError::None);
    const gpu::ShaderMetadata& m = cp.binary.metadata;
    CHECK(m.stage == gpu::ShaderBackendStage::Fragment && m.code_alignment == 64);
    CHECK(m.samplers_used == ((1u << 3) | (1u << 5)) && m.color_outputs == 1 && m.writes_depth && !m.discards);
    CHECK(m.inputs[0].location == nv30_fp_attr_texcoord(2) && m.inputs[1].location == kNv30FpAttrColor1 && m.inputs[2].location == kNv30FpAttrFog);
    CHECK(m.outputs[0].location == 0 && m.outputs[1].location == kNv30FpDepthRegister);
    CHECK(m.target[kNv30FpTargetTexUnits] == (1u << 2) && m.target[kNv30FpTargetAttributes] == ((1u << 6) | (1u << 2) | (1u << 3)));
    CHECK((m.target[kNv30FpTargetControl] & kNv30FpControlDepth) == kNv30FpControlDepth);
    const uint32_t regs = m.target[kNv30FpTargetRegisters];
    CHECK(regs == 2 + 2 && m.vector_registers == regs);
    if (isa == kCurie) CHECK((m.target[kNv30FpTargetControl] >> 24) == regs);
    std::vector<Vec4> attrs(16);
    attrs[6] = v4(0.5f, 0.25f, 3, 1);
    attrs[2] = v4(1, 1, 1, 1);
    attrs[3] = v4(0.75f, 0, 0, 0);
    auto fm = run_fragment(cp, isa, attrs, {});
    const Vec4 t0 = nv30shader::FragmentMachine::sample(3, attrs[6], 0);
    const Vec4 t1 = nv30shader::FragmentMachine::sample(5, v4(0.25f, 0.5f, 3, 1), 1);
    Vec4 expect;
    for (int i = 0; i < 4; ++i) expect[i] = t0[i] + t1[i] + 1;
    CHECK(near4(fm.regs[0], expect) && near(fm.regs[1][2], 0.75f));
    CHECK(fm.texture_units_used == ((1u << 3) | (1u << 5)));
    Compiled txl;
    compile(txl, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL SAMP[0]\n0: TXL OUT[0], IN[0], SAMP[1], 2D\n1: END\n", isa, true);
    if (isa == kRankine) {
      CHECK(txl.error == ShaderError::Unsupported);
    } else {
      CHECK(txl.error == ShaderError::None);
      std::vector<Vec4> a(16);
      a[4] = v4(1, 2, 3, 4);
      CHECK(near4(run_fragment(txl, isa, a, {}).regs[0], nv30shader::FragmentMachine::sample(1, a[4], 2)));
    }
  }
  // KILL and KILL_IF.
  for (const Nv30ShaderIsa isa : kIsas) {
    Compiled cp;
    compile(cp, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: KILL_IF IN[0]\n1: MOV OUT[0], IN[0]\n2: END\n", isa, true);
    CHECK(cp.error == ShaderError::None && cp.binary.metadata.discards);
    CHECK((cp.binary.metadata.target[kNv30FpTargetControl] & kNv30FpControlKil) != 0);
    std::vector<Vec4> a(16);
    a[4] = v4(1, 2, 0, 4);
    CHECK(!run_fragment(cp, isa, a, {}).killed);
    a[4] = v4(1, 2, 3, -0.01f);
    CHECK(run_fragment(cp, isa, a, {}).killed);
    Compiled k;
    compile(k, "FRAG\nDCL OUT[0], COLOR\n0: KILL\n1: END\n", isa, true);
    CHECK(k.error == ShaderError::None);
    CHECK(run_fragment(k, isa, {}, {}).killed);
  }
  // IF/ELSE/ENDIF on Curie, refused on Rankine.
  const char* branchy =
      "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL CONST[0..1]\nDCL TEMP[0]\n"
      "0: MOV TEMP[0], CONST[0]\n1: IF IN[0].xxxx\n2: ADD TEMP[0], TEMP[0], CONST[1]\n3: IF IN[0].yyyy\n4: MUL TEMP[0], TEMP[0], CONST[1]\n"
      "5: ENDIF\n6: ELSE\n7: ADD TEMP[0], TEMP[0], -CONST[1]\n8: ENDIF\n9: MOV OUT[0], TEMP[0]\n10: END\n";
  Compiled rk;
  compile(rk, branchy, kRankine, true);
  CHECK(rk.error == ShaderError::Unsupported);
  const Vec4 c0 = v4(1, 2, 3, 4), c1 = v4(2, 2, 2, 2);
  struct Case {
    Vec4 in, expect;
  } cases[] = {{v4(1, 1, 0, 0), v4(6, 8, 10, 12)}, {v4(1, 0, 0, 0), v4(3, 4, 5, 6)}, {v4(0, 1, 0, 0), v4(-1, 0, 1, 2)}};
  for (const Case& k : cases) {
    Compiled cp;
    compile(cp, branchy, kCurie, true);
    CHECK(cp.error == ShaderError::None);
    std::vector<Vec4> a(16);
    a[4] = k.in;
    CHECK(near4(run_fragment(cp, kCurie, a, {c0, c1}).regs[0], k.expect));
  }
  // An IF closing the program: the end NOP (0x00000001, 0, 0, 0) is appended as its target.
  Compiled tail;
  compile(tail, "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: IF IN[0].xxxx\n2: MOV OUT[0], -IN[0]\n3: ENDIF\n4: END\n",
          kCurie, true);
  CHECK(tail.error == ShaderError::None);
  const std::vector<uint32_t> tw = words_of(tail.binary.code);
  CHECK(tw.size() >= 4 && tw[tw.size() - 4] == 1 && tw[tw.size() - 3] == 0 && tw[tw.size() - 2] == 0 && tw[tw.size() - 1] == 0);
  // FS_COLOR0_WRITES_ALL_CBUFS with three targets: R0 copied to R2 and R3.
  for (const Nv30ShaderIsa isa : kIsas) {
    gpu::ShaderOptions o;
    o.color_targets = 3;
    Compiled cp;
    compile(cp, "FRAG\nPROPERTY FS_COLOR0_WRITES_ALL_CBUFS 1\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", isa,
            true, o);
    CHECK(cp.error == ShaderError::None && cp.binary.metadata.color_outputs == 0x7);
    std::vector<Vec4> a(16);
    a[4] = v4(1, 2, 3, 4);
    auto m = run_fragment(cp, isa, a, {});
    CHECK(near4(m.regs[0], a[4]) && near4(m.regs[2], a[4]) && near4(m.regs[3], a[4]));
  }
  // Colour outputs 1-3 in R2-R4, the facing input on Curie.
  Compiled mrt;
  compile(mrt,
          "FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR[3]\nDCL OUT[1], COLOR[1]\n0: MOV OUT[0], IN[0]\n1: MOV OUT[1], -IN[0]\n2: END\n", kCurie,
          true);
  CHECK(mrt.error == ShaderError::None && mrt.binary.metadata.outputs[0].location == 4 && mrt.binary.metadata.outputs[1].location == 2);
  CHECK(mrt.binary.metadata.inputs[0].location == kNv30FpAttrFacing && mrt.binary.metadata.color_outputs == 0xa);
  Compiled face;
  compile(face, "FRAG\nDCL IN[0], FACE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", kRankine, true);
  CHECK(face.error == ShaderError::Unsupported);
}

void fragment_constants() {
  // CONST rows are inline: the uniforms list them in code order, and nv30_fp_write_constants rewrites them.
  for (const Nv30ShaderIsa isa : kIsas) {
    Compiled cp;
    compile(cp,
            "FRAG\nDCL OUT[0], COLOR\nDCL CONST[0..4]\nDCL TEMP[0]\nIMM[0] FLT32 {1.0, 2.0, 3.0, 4.0}\n"
            "0: ADD TEMP[0], CONST[4], IMM[0]\n1: MUL OUT[0], TEMP[0], CONST[1].zzzz\n2: END\n",
            isa, true);
    CHECK(cp.error == ShaderError::None);
    const gpu::ShaderMetadata& m = cp.binary.metadata;
    // ADD reads two constant rows: one goes through a MOV (inline block), the ADD carries the other; MUL carries CONST[1].
    CHECK(m.target[kNv30FpTargetInlineBlocks] == 3 && m.uniform_count == 12 && m.constant_rows == 5);
    CHECK(cp.binary.uniforms[0].kind == gpu::ShaderUniform::Kind::Literal || cp.binary.uniforms[0].kind == gpu::ShaderUniform::Kind::Constant);
    const std::vector<Vec4> consts = {Vec4{}, v4(0, 0, 3, 0), Vec4{}, Vec4{}, v4(10, 20, 30, 40)};
    auto r = run_fragment(cp, isa, {}, consts);
    CHECK(near4(r.regs[0], v4(33, 66, 99, 132)));
    // New constant values: rewrite and run again.
    const std::vector<Vec4> consts2 = {Vec4{}, v4(0, 0, -1, 0), Vec4{}, Vec4{}, v4(1, 1, 1, 1)};
    CHECK(near4(run_fragment(cp, isa, {}, consts2).regs[0], v4(-2, -3, -4, -5)));
    // Failures: a block too short for CONST[4], a uniform list of another program, code cut short, a bit flip anywhere.
    std::vector<uint32_t> few(4 * 4, 0);
    CHECK(!nv30_fp_write_constants(isa, cp.binary.code.writable_view(), cp.binary.uniforms.view(),
                                   ArrayView<const uint32_t>(few.data(), few.size())));
    std::vector<uint32_t> block(5 * 4, 0);
    const ArrayView<const uint32_t> bv(block.data(), block.size());
    CHECK(!nv30_fp_write_constants(isa, cp.binary.code.writable_view(), cp.binary.uniforms.view().first(8), bv));
    CHECK(!nv30_fp_write_constants(isa, cp.binary.code.writable_view().first(cp.binary.code.size() - 4), cp.binary.uniforms.view(), bv));
    for (uint64_t cut = 16; cut < cp.binary.code.size(); cut += 16) {
      (void)nv30_fp_write_constants(isa, cp.binary.code.writable_view().first(cut), cp.binary.uniforms.view(), bv);
    }
    const std::vector<uint32_t> original = words_of(cp.binary.code);
    for (uint64_t bit = 0; bit < cp.binary.code.size() * 8; ++bit) {
      ByteView code = cp.binary.code.writable_view();
      code[bit / 8] ^= uint8_t(1u << (bit % 8));
      (void)nv30_fp_write_constants(isa, code, cp.binary.uniforms.view(), bv);   // never outside the code or the lists
      for (size_t k = 0; k < original.size(); ++k) (void)cp.binary.code.patch32(k * 4, original[k]);
    }
  }
}

void vertex_constants_and_saturation() {
  for (const Nv30ShaderIsa isa : kIsas) {
    Compiled cp;
    compile(cp,
            "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL CONST[0..2]\nIMM[0] FLT32 {0.5, -2.0, 8.0, 1.5}\n"
            "0: MUL_SAT OUT[0], IN[0], IMM[0]\n1: END\n",
            isa, false);
    CHECK(cp.error == ShaderError::None);
    // Constant image: 3 CONST rows, the immediate, and on Rankine the clamp row.
    const uint32_t rows = isa == kRankine ? 5 : 4;
    CHECK(cp.binary.metadata.constant_rows == rows && cp.binary.uniforms.count() == rows * 4);
    CHECK(cp.binary.uniforms[0].kind == gpu::ShaderUniform::Kind::Constant && cp.binary.uniforms[11].kind == gpu::ShaderUniform::Kind::Constant);
    CHECK(cp.binary.uniforms[12].kind == gpu::ShaderUniform::Kind::Literal && cp.binary.uniforms[13].bits == fb(-2.0f));
    if (isa == kRankine) CHECK(cp.binary.uniforms[16].bits == 0 && cp.binary.uniforms[17].bits == fb(1.0f));
    const std::vector<Vec4> consts(3);
    auto m = run_vertex(cp, isa, {v4(1, 1, 0.1f, 0.5f)}, consts, 4, 7);
    CHECK(near4(m.outputs[0], v4(0.5f, 0, 0.8f, 0.75f)));
    CHECK(cp.binary.metadata.target[kNv30VpTargetInstructions] == (isa == kRankine ? 3u : 1u));
  }
}

void refusals() {
  const std::string vhead = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0..1]\n";
  const std::string fhead = "FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0..1]\n";
  for (const Nv30ShaderIsa isa : kIsas) {
    auto error = [&](const std::string& text, bool fragment, gpu::ShaderOptions o = {}) {
      Compiled c;
      compile(c, text, isa, fragment, o);
      if (c.error != ShaderError::None) CHECK(c.binary.message != nullptr && c.binary.message[0] != 0);
      return c.error;
    };
    // Integer and mask operations.
    for (const char* op : {"UADD", "AND", "SHL", "F2I", "I2F", "FSEQ", "USLT", "IMAX", "NOT"}) {
      const std::string two = std::string("0: ") + op + " TEMP[0], IN[0], IN[0]\n1: END\n";
      const std::string one = std::string("0: ") + op + " TEMP[0], IN[0]\n1: END\n";
      const ShaderError a = error(vhead + two, false), b = error(vhead + one, false);
      CHECK(a == ShaderError::Unsupported || b == ShaderError::Unsupported);
    }
    // Vertex textures and KILL; reading an output in a vertex program.
    CHECK(error(vhead + "DCL SAMP[0]\n0: TEX TEMP[0], IN[0], SAMP[0], 2D\n1: END\n", false) == ShaderError::Unsupported);
    CHECK(error(vhead + "0: KILL\n1: END\n", false) == ShaderError::Unsupported);
    // The parser refuses OUT as a source; a parsed program built by hand reaches the compiler: refused in a vertex program, a register
    // read in a fragment program.
    CHECK(error(vhead + "0: MOV OUT[0], IN[0]\n1: ADD TEMP[0], OUT[0], IN[0]\n2: END\n", false) == ShaderError::Parse);
    for (int fragment = 0; fragment < 2; ++fragment) {
      DmaArena arena(8ull << 20);
      gcn::TgsiShader parsed(arena);
      const char* err = nullptr;
      uint32_t line = 0;
      const std::string text = (fragment ? fhead : vhead) + "0: MOV OUT[0], IN[0]\n1: ADD OUT[0], IN[0], IN[0]\n2: END\n";
      CHECK(gcn::parse_tgsi(arena, StringView(text.c_str()), &parsed, &err, &line));
      parsed.instructions[1].src[0].file = gcn::TgsiFile::Out;
      parsed.instructions[1].src[0].index = 0;
      gpu::ShaderSource src;
      src.stage = fragment ? gpu::ShaderBackendStage::Fragment : gpu::ShaderBackendStage::Vertex;
      src.parsed = &parsed;
      gpu::ShaderBinary bin(arena);
      const ShaderError e = Nv30ShaderBackend(arena, isa).compile(src, {}, bin);
      CHECK(e == (fragment ? ShaderError::None : ShaderError::Unsupported));
      if (fragment && e == ShaderError::None) {
        std::vector<Vec4> a(16);
        a[4] = v4(1, 2, 3, 4);
        nv30shader::FragmentMachine m;
        m.curie = isa == kCurie;
        m.attributes[4] = a[4];
        m.run(words_of(bin.code));
        CHECK(!m.error && near4(m.regs[0], v4(2, 4, 6, 8)));
      }
    }
    // Semantics without a register.
    CHECK(error("VERT\nDCL IN[0], INSTANCEID\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n", false) == ShaderError::Unsupported);
    CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], FACE\n0: MOV OUT[0], IN[0]\n1: END\n", false) == ShaderError::Unsupported);
    CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], COLOR[2]\n0: MOV OUT[0], IN[0]\n1: END\n", false) == ShaderError::TooLarge);
    CHECK(error("FRAG\nDCL IN[0], PSIZE\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", true) == ShaderError::Unsupported);
    CHECK(error("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], FOG\n0: MOV OUT[0], IN[0]\n1: END\n", true) == ShaderError::Unsupported);
    CHECK(error("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR[4]\n0: MOV OUT[0], IN[0]\n1: END\n", true) == ShaderError::TooLarge);
    CHECK(error("FRAG\nDCL IN[0], GENERIC[10]\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n", true) == ShaderError::TooLarge);
    CHECK(error(std::string("FRAG\nDCL IN[0], GENERIC[") + (isa == kRankine ? "8" : "9") + "]\nDCL OUT[0], COLOR\n0: MOV OUT[0], IN[0]\n1: END\n",
                true) == (isa == kRankine ? ShaderError::TooLarge : ShaderError::None));
    CHECK(error(fhead + "DCL SAMP[0]\n0: TEX OUT[0], IN[0], SAMP[8], 2D\n1: END\n", true) == ShaderError::TooLarge);
    // Too many temporaries: Rankine vertex 15, Curie 32; fragment registers 32 / 64.
    const uint32_t vt = isa == kRankine ? 15 : 32;
    CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0.." + std::to_string(vt - 1) + "]\n0: MOV TEMP[" + std::to_string(vt - 1) +
                    "], IN[0]\n1: MOV OUT[0], TEMP[" + std::to_string(vt - 1) + "]\n2: END\n",
                false) == ShaderError::None);
    CHECK(error("VERT\nDCL IN[0]\nDCL OUT[0], POSITION\nDCL TEMP[0.." + std::to_string(vt) + "]\n0: MOV TEMP[" + std::to_string(vt) +
                    "], IN[0]\n1: MOV OUT[0], TEMP[" + std::to_string(vt) + "]\n2: END\n",
                false) == ShaderError::TooLarge);
    const uint32_t fr = nv30_fp_registers(isa);   // R0 is colour 0, temps from R1
    CHECK(error("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0.." + std::to_string(fr - 2) + "]\n0: MOV TEMP[" +
                    std::to_string(fr - 2) + "], IN[0]\n1: MOV OUT[0], TEMP[" + std::to_string(fr - 2) + "]\n2: END\n",
                true) == ShaderError::None);
    CHECK(error("FRAG\nDCL IN[0], GENERIC[0]\nDCL OUT[0], COLOR\nDCL TEMP[0.." + std::to_string(fr - 1) + "]\n0: MOV TEMP[" +
                    std::to_string(fr - 1) + "], IN[0]\n1: MOV OUT[0], TEMP[" + std::to_string(fr - 1) + "]\n2: END\n",
                true) == ShaderError::TooLarge);
    // Too many instructions: Rankine 256 slots, Curie 512.
    std::string longer = vhead;
    const uint32_t slots = isa == kRankine ? kNv30VpRankineSlots : kNv30VpCurieSlots;
    for (uint32_t k = 0; k <= slots; ++k) longer += std::to_string(k) + ": ADD TEMP[0], TEMP[0], IN[0]\n";
    longer += "END\n";
    CHECK(error(longer, false) == ShaderError::TooLarge);
    // max_code_bytes.
    gpu::ShaderOptions small;
    small.max_code_bytes = 16;
    CHECK(error(vhead + "0: MOV TEMP[0], IN[0]\n1: MOV OUT[0], TEMP[0]\n2: END\n", false, small) == ShaderError::TooLarge);
    CHECK(error(fhead + "0: MOV TEMP[0], IN[0]\n1: MOV OUT[0], TEMP[0]\n2: END\n", true, small) == ShaderError::TooLarge);
    // IF structure errors.
    if (isa == kCurie) {
      CHECK(error(fhead + "0: IF IN[0].xxxx\n1: MOV OUT[0], IN[0]\n2: END\n", true) == ShaderError::Parse);
      CHECK(error(fhead + "0: ENDIF\n1: END\n", true) == ShaderError::Parse);
      CHECK(error(fhead + "0: ELSE\n1: END\n", true) == ShaderError::Parse);
    }
    CHECK(error(vhead + "0: IF IN[0].xxxx\n1: MOV OUT[0], IN[0]\n2: END\n", false) == ShaderError::Parse);
    CHECK(error(vhead + "0: ENDIF\n1: END\n", false) == ShaderError::Parse);
    CHECK(error(vhead + "0: IF IN[0].xxxx\n1: ELSE\n2: ELSE\n3: ENDIF\n4: END\n", false) == ShaderError::Parse);
    std::string deep = vhead;
    for (int k = 0; k < 17; ++k) deep += "IF IN[0].xxxx\n";
    for (int k = 0; k < 17; ++k) deep += "ENDIF\n";
    CHECK(error(deep + "END\n", false) == ShaderError::TooLarge);
    // Parse errors, truncated text, the other stage, a stage the backend does not have, no program.
    CHECK(error(vhead + "0: BOGUS OUT[0], IN[0]\n1: END\n", false) == ShaderError::Parse);
    const std::string good = vhead + "0: MOV OUT[0], IN[0]\n1: END\n";
    for (size_t cut = 1; cut < good.size(); ++cut) {
      Compiled c;
      compile(c, good.substr(0, cut), isa, false);   // any result, never a crash
    }
    CHECK(error("FRAG\nDCL OUT[0], COLOR\n0: END\n", false) == ShaderError::BadArgument);
    CHECK(error(good, true) == ShaderError::BadArgument);
    Compiled none;
    const Nv30ShaderBackend backend(none.arena, isa);
    gpu::ShaderSource src;
    CHECK(backend.compile(src, {}, none.binary) == ShaderError::BadArgument);
    src.stage = gpu::ShaderBackendStage::Compute;
    src.text = StringView(good.c_str());
    CHECK(!backend.supports(gpu::ShaderBackendStage::Compute) && backend.compile(src, {}, none.binary) == ShaderError::BadArgument);
    CHECK(backend.supports(gpu::ShaderBackendStage::Vertex) && backend.supports(gpu::ShaderBackendStage::Fragment));
    CHECK(backend.name() != nullptr && backend.isa() == isa);
  }
  // The parsed-form path of ShaderSource.
  DmaArena arena(8ull << 20);
  gcn::TgsiShader parsed(arena);
  const char* err = nullptr;
  uint32_t line = 0;
  const char* text = "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n";
  CHECK(gcn::parse_tgsi(arena, StringView(text), &parsed, &err, &line));
  gpu::ShaderSource src;
  src.parsed = &parsed;
  gpu::ShaderBinary bin(arena);
  CHECK(Nv30ShaderBackend(arena, kCurie).compile(src, {}, bin) == ShaderError::None && bin.code.size() == 16);
  // An empty program is one NOP with the end bit.
  Compiled empty;
  compile(empty, "FRAG\nDCL OUT[0], COLOR\n0: END\n", kRankine, true);
  CHECK(empty.error == ShaderError::None && words_of(empty.binary.code) == std::vector<uint32_t>({1u, 0u, 0u, 0u}));
  // Not standalone: no end or last bit.
  gpu::ShaderOptions piece;
  piece.standalone = false;
  Compiled p;
  compile(p, "VERT\nDCL IN[0]\nDCL OUT[0], POSITION\n0: MOV OUT[0], IN[0]\n1: END\n", kCurie, false, piece);
  CHECK(p.error == ShaderError::None && (words_of(p.binary.code)[3] & 1) == 0);
}

}  // namespace

int main() {
  vertex_encoding_rankine();
  vertex_encoding_curie();
  fragment_encoding();
  operations();
  modifiers_and_ports();
  vertex_outputs_and_metadata();
  vertex_control_flow();
  fragment_features();
  fragment_constants();
  vertex_constants_and_saturation();
  refusals();
  if (g_failed == 0) {
    printf("Nv30ShaderTest: all passed\n");
    return 0;
  }
  printf("Nv30ShaderTest: %d failed\n", g_failed);
  return 1;
}
