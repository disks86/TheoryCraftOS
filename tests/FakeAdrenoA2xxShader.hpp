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

// A model of the A2xx shader core for the compiler tests: it decodes a program with isa::decode_program and runs one thread of it as the Isa companion
// describes the operations (docs/Hardware/Qualcomm/AdrenoA2xx.Isa.md "ALU vector opcodes", "ALU scalar opcodes", field semantics): sources with the
// relative swizzle, register abs, negate, the constant file; vector and scalar results under their masks with clamping; exports (vector, scalar or
// the constant 1.0 per component); the predicate bit and pred_select; KILL; vertex fetches from per-constant attribute values; texture fetches
// logged and answered with their coordinates. Operations the compiler never emits are reported as unknown, so a stray opcode fails the test.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"

namespace a2xxtest {

using hardware::adreno_a2xx::isa::AluInstruction;
using hardware::adreno_a2xx::isa::AluSource;
using hardware::adreno_a2xx::isa::Instruction;
using hardware::adreno_a2xx::isa::Program;
using hardware::adreno_a2xx::isa::SlotKind;
namespace isa = hardware::adreno_a2xx::isa;

struct Vec4 {
  float v[4] = {0, 0, 0, 0};
  float& operator[](uint32_t i) { return v[i]; }
  float operator[](uint32_t i) const { return v[i]; }
};

struct TexLog {
  uint8_t opcode = 0, const_index = 0, dimension = 0, use_reg_lod = 0;
  bool use_comp_lod = false;
  float coord[3] = {0, 0, 0};
  float lod = 0;   // the last TEX_SET_TEX_LOD
};

class ShaderCore {
 public:
  Vec4 r[64];
  Vec4 c[256];
  Vec4 exports[64];
  bool exported[64] = {};
  Vec4 attributes[96];       // by vertex fetch constant (slot x 3 + sub-slot)
  std::vector<TexLog> fetches;
  bool predicate = false;
  bool killed = false;
  bool unknown = false;      // an operation the model does not have
  float lod = 0;

  // Runs the program; false when it does not decode or uses an operation the model lacks.
  bool run(allocators::IAllocator& allocator, ArrayView<const uint32_t> words) {
    Program p(allocator);
    if (isa::decode_program(words, p) != isa::ProgramError::None) return false;
    for (const isa::CfInstruction& cf : p.cf) {
      if (isa::cf_is_exec(cf.opcode)) {
        for (uint32_t k = 0; k < cf.count; ++k) step(p.slots[cf.address - p.cf_slots + k]);
        if (isa::cf_ends_program(cf.opcode)) break;
      }
    }
    return !unknown;
  }

  // The param input the hardware generates in R(n) when SQ_PROGRAM_CNTL.PARAM_GEN is set (11 "Shaders and program state"): |x|, |y| = the window
  // pixel (no centre offset), sign of x = back-facing, sign of y = point, |z|, |w| = the point-sprite coordinate (sign of z = line). The sign is
  // set even on a zero, as a sign bit is.
  void preload_param(uint32_t n, float x, float y, bool back_facing, bool point = false, float s = 0, float t = 0, bool line = false) {
    r[n][0] = copysignf(x, back_facing ? -1.0f : 1.0f);
    r[n][1] = copysignf(y, point ? -1.0f : 1.0f);
    r[n][2] = copysignf(s, line ? -1.0f : 1.0f);
    r[n][3] = t;
  }

 private:
  static float clamp01(float x) { return x < 0 ? 0 : (x > 1 ? 1 : x); }
  Vec4 read(const AluSource& s) const {
    const Vec4& base = s.is_register ? r[s.index] : c[s.index];
    Vec4 out;
    for (uint8_t i = 0; i < 4; ++i) {
      float x = base[isa::alu_swizzle_component(s.swizzle, i)];
      if (s.is_register && s.absolute) x = fabsf(x);
      if (s.negate) x = -x;
      out[i] = x;
    }
    return out;
  }
  static bool d3d_mul_zero(float a, float b) { return a == 0 || b == 0; }
  static float mul(float a, float b) { return d3d_mul_zero(a, b) ? 0.0f : a * b; }

  bool vector_op(uint8_t op, const Vec4& a, const Vec4& b, const Vec4& c3, Vec4& d) {
    switch (op) {
      case isa::kVecAddv: for (int i = 0; i < 4; ++i) d[i] = a[i] + b[i]; return true;
      case isa::kVecMulv: for (int i = 0; i < 4; ++i) d[i] = mul(a[i], b[i]); return true;
      case isa::kVecMaxv: for (int i = 0; i < 4; ++i) d[i] = a[i] >= b[i] ? a[i] : b[i]; return true;
      case isa::kVecMinv: for (int i = 0; i < 4; ++i) d[i] = a[i] < b[i] ? a[i] : b[i]; return true;
      case isa::kVecSetev: for (int i = 0; i < 4; ++i) d[i] = a[i] == b[i] ? 1.0f : 0.0f; return true;
      case isa::kVecSetgtv: for (int i = 0; i < 4; ++i) d[i] = a[i] > b[i] ? 1.0f : 0.0f; return true;
      case isa::kVecSetgtev: for (int i = 0; i < 4; ++i) d[i] = a[i] >= b[i] ? 1.0f : 0.0f; return true;
      case isa::kVecSetnev: for (int i = 0; i < 4; ++i) d[i] = a[i] != b[i] ? 1.0f : 0.0f; return true;
      case isa::kVecFracv: for (int i = 0; i < 4; ++i) d[i] = a[i] - floorf(a[i]); return true;
      case isa::kVecTruncv: for (int i = 0; i < 4; ++i) d[i] = truncf(a[i]); return true;
      case isa::kVecFloorv: for (int i = 0; i < 4; ++i) d[i] = floorf(a[i]); return true;
      case isa::kVecMuladdv: for (int i = 0; i < 4; ++i) d[i] = mul(a[i], b[i]) + c3[i]; return true;
      case isa::kVecCndev: for (int i = 0; i < 4; ++i) d[i] = a[i] == 0 ? b[i] : c3[i]; return true;
      case isa::kVecCndgtev: for (int i = 0; i < 4; ++i) d[i] = a[i] >= 0 ? b[i] : c3[i]; return true;
      case isa::kVecCndgtv: for (int i = 0; i < 4; ++i) d[i] = a[i] > 0 ? b[i] : c3[i]; return true;
      case isa::kVecDot4v: {
        const float s = mul(a[0], b[0]) + mul(a[1], b[1]) + mul(a[2], b[2]) + mul(a[3], b[3]);
        for (int i = 0; i < 4; ++i) d[i] = s;
        return true;
      }
      case isa::kVecDot3v: {
        const float s = mul(a[0], b[0]) + mul(a[1], b[1]) + mul(a[2], b[2]);
        for (int i = 0; i < 4; ++i) d[i] = s;
        return true;
      }
      case isa::kVecDot2addv: {
        const float s = mul(a[0], b[0]) + mul(a[1], b[1]) + c3[0];
        for (int i = 0; i < 4; ++i) d[i] = s;
        return true;
      }
      case isa::kVecCubev: {
        // src1 = coord.zzxy, src2 = coord.yxzz.
        const float x = a[2], y = b[0], z = a[0];
        float t, s, m, face;
        if (fabsf(z) >= fabsf(x) && fabsf(z) >= fabsf(y)) {
          t = -y; s = z < 0 ? -x : x; m = 2 * z; face = z < 0 ? 5.0f : 4.0f;
        } else if (fabsf(y) >= fabsf(x)) {
          t = y < 0 ? -z : z; s = x; m = 2 * y; face = y < 0 ? 3.0f : 2.0f;
        } else {
          t = -y; s = x < 0 ? z : -z; m = 2 * x; face = x < 0 ? 1.0f : 0.0f;
        }
        d[0] = t; d[1] = s; d[2] = m; d[3] = face;
        return true;
      }
      case isa::kVecKillgtv: {
        bool any = false;
        for (int i = 0; i < 4; ++i) any |= a[i] > b[i];
        killed |= any;
        for (int i = 0; i < 4; ++i) d[i] = any ? 1.0f : 0.0f;
        return true;
      }
      case isa::kVecVectorNone: return true;
      default: return false;
    }
  }

  bool scalar_op(uint8_t op, float a, float& d) {
    switch (op) {
      case isa::kScaRecipIeee: d = 1.0f / a; return true;
      case isa::kScaRecipsqIeee: d = 1.0f / sqrtf(a); return true;
      case isa::kScaSqrtIeee: d = sqrtf(a); return true;
      case isa::kScaExpIeee: d = exp2f(a); return true;
      case isa::kScaLogIeee: d = log2f(a); return true;
      case isa::kScaSin: d = sinf(a); return true;
      case isa::kScaCos: d = cosf(a); return true;
      case isa::kScaSetnes: d = a != 0 ? 1.0f : 0.0f; return true;
      case isa::kScaPredSetnes: predicate = a != 0; d = predicate ? 0.0f : 1.0f; return true;
      case isa::kScaKilles: if (a == 0) killed = true; d = a == 0 ? 1.0f : 0.0f; return true;
      case isa::kScaScalarNone: return true;
      default: return false;
    }
  }

  void step(const Instruction& ins) {
    if (ins.kind == SlotKind::VertexFetch) {
      const isa::VertexFetch& f = ins.vertex;
      if (f.predicated && f.pred_condition != predicate) return;
      const Vec4 value = attributes[isa::vertex_fetch_constant(f)];
      write_fetch(f.dst_reg, f.dst_swizzle, value);
      return;
    }
    if (ins.kind == SlotKind::TextureFetch) {
      const isa::TextureFetch& t = ins.texture;
      if (t.predicated && t.pred_condition != predicate) return;
      const Vec4& src = r[t.src_reg];
      float coord[3];
      for (uint8_t i = 0; i < 3; ++i) coord[i] = src[((t.src_swizzle >> (2 * i)) + i) & 3u];
      if (t.opcode == isa::kFetchTexSetTexLod) {
        lod = coord[0];
        return;
      }
      TexLog log;
      log.opcode = t.opcode;
      log.const_index = t.const_index;
      log.dimension = t.dimension;
      log.use_reg_lod = t.use_reg_lod;
      log.use_comp_lod = t.use_comp_lod;
      memcpy(log.coord, coord, sizeof(coord));
      log.lod = lod;
      fetches.push_back(log);
      Vec4 value;
      value[0] = coord[0];
      value[1] = coord[1];
      value[2] = coord[2];
      value[3] = static_cast<float>(t.const_index);
      write_fetch(t.dst_reg, t.dst_swizzle, value);
      return;
    }
    const AluInstruction& a = ins.alu;
    if (a.pred_select == 3 && !predicate) return;
    if (a.pred_select == 2 && predicate) return;
    const Vec4 s1 = read(a.src[0]), s2 = read(a.src[1]), s3 = read(a.src[2]);
    Vec4 vd;
    float sd = 0;
    if (!vector_op(a.vector_opcode, s1, s2, s3, vd)) unknown = true;
    // Scalar operand a: the W channel of src3's swizzle.
    if (!scalar_op(a.scalar_opcode, s3[3], sd)) unknown = true;
    if (a.vector_clamp) for (int i = 0; i < 4; ++i) vd[i] = clamp01(vd[i]);
    if (a.scalar_clamp) sd = clamp01(sd);
    if (a.export_data) {
      Vec4& e = exports[a.vector_dest];
      for (uint8_t i = 0; i < 4; ++i) {
        const bool vm = a.vector_write_mask >> i & 1u, sm = a.scalar_write_mask >> i & 1u;
        if (vm && sm) e[i] = 1.0f;
        else if (vm) e[i] = vd[i];
        else if (sm) e[i] = sd;
      }
      exported[a.vector_dest] = true;
      return;
    }
    for (uint8_t i = 0; i < 4; ++i) {
      if (a.vector_write_mask >> i & 1u) r[a.vector_dest][i] = vd[i];
      if (a.scalar_write_mask >> i & 1u) r[a.scalar_dest][i] = sd;
    }
  }

  void write_fetch(uint8_t reg, uint16_t swizzle, const Vec4& value) {
    for (uint8_t i = 0; i < 4; ++i) {
      const uint8_t s = swizzle >> (3 * i) & 7u;
      if (s == isa::kDstMasked) continue;
      r[reg][i] = s < 4 ? value[s] : (s == isa::kDstZero ? 0.0f : 1.0f);
    }
  }
};

}  // namespace a2xxtest
