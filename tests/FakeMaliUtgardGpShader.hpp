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

// A model of the Mali Utgard GP (vertex shader) core for host tests: runs encoded GP programs for one vertex as docs/Hardware/Arm/MaliUtgard.md 11.3
// and MaliUtgard.ShaderIsa.md describe them, in float32 on the host, and stops with an error at anything 11.3 does not allow or the model does not
// know, instead of guessing:
//   - every unit reads its sources at the start of the instruction: the loads of this instruction (register load 0 / attribute, register load 1,
//     the memory load of a uniform row), the results of the previous instruction (16-20, 22 outside the ident positions, 28-31: its load 0) and
//     of the one before (23-27); a unit that did nothing has no result, and reading it is an error;
//   - a register store becomes visible three instructions later; reading a component whose store has not landed yet is an error (the model does
//     not guess what the hardware returns then);
//   - the transcendental sequence is checked step by step, with the values tagged: preexp2 marks its result as the only thing exp2 takes; the
//     complex unit's result may only be complex1's src0, complex2's only complex1's src1 (both multipliers' complex2 of the same x), complex1's
//     mul1 src0 must be that x; the complex1 result is readable only two instructions later through the two-back mul0 source and is not
//     storable; log2's result must pass through postlog2 before anything else uses it. The functions themselves are computed exactly (exp2f,
//     log2f, 1/sqrtf, 1/x): what the hardware's tables give is not known, only how the sequence is built;
//   - select's condition must be exactly 0.0 or 1.0 (what the compiler gives it; other values are not documented);
//   - temporaries, address registers, branches and complex ops other than 2-5 are not modelled and end the run.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardGpIsa.hpp"

namespace drivertest {

struct GpVec4 {
  float v[4] = {0, 0, 0, 0};
  float& operator[](uint32_t i) { return v[i & 3]; }
  float operator[](uint32_t i) const { return v[i & 3]; }
};

struct GpVertexInputs {
  std::vector<GpVec4> attributes;   // by stream
  std::vector<GpVec4> uniforms;     // by row
};

struct GpVertexResult {
  bool ok = false;
  const char* error = "";
  uint32_t at = 0;                  // the instruction of the error
  GpVec4 varyings[16];
  uint8_t written[16] = {};         // bit per component stored
};

class GpShaderModel {
 public:
  static GpVertexResult run(const std::vector<uint32_t>& words, const GpVertexInputs& in) {
    using namespace hardware::mali_utgard;
    using namespace hardware::mali_utgard::gp_isa;
    GpVertexResult r;
    if (words.empty() || words.size() % 4 != 0) return fail(r, "not whole instructions", 0);
    const uint32_t count = static_cast<uint32_t>(words.size() / 4);
    Units prev, prev2;
    V prev_load0[4];
    V regs[16][4];
    struct Write {
      uint32_t visible;
      uint32_t reg, comp;
      V value;
    };
    std::vector<Write> writes;
    for (uint32_t i = 0; i < count; ++i) {
      const GpInstruction ins = GpInstruction::decode(&words[i * 4]);
      // Stores that have landed.
      for (size_t w = 0; w < writes.size();) {
        if (writes[w].visible <= i) {
          regs[writes[w].reg][writes[w].comp] = writes[w].value;
          writes.erase(writes.begin() + static_cast<long>(w));
        } else {
          ++w;
        }
      }
      auto pending = [&](uint32_t reg, uint32_t comp) {
        for (const Write& w : writes)
          if (w.reg == reg && w.comp == comp) return true;
        return false;
      };
      if (ins.get(Field::Branch)) return fail(r, "branches are not modelled", i);
      if (ins.get(Field::Store0Temporary) || ins.get(Field::Store1Temporary)) return fail(r, "temporaries are not modelled", i);
      // Loads.
      V load0[4], load1[4], mem[4];
      const uint32_t a0 = ins.get(Field::Register0Addr);
      for (uint32_t c = 0; c < 4; ++c) {
        if (ins.get(Field::Register0Attribute)) {
          if (a0 < in.attributes.size()) load0[c] = normal(in.attributes[a0][c]);
          else load0[c].error = "an attribute that is not given";
        } else {
          load0[c] = regs[a0][c];
          if (pending(a0, c)) load0[c].error = "a register read before its store is visible";
        }
        const uint32_t a1 = ins.get(Field::Register1Addr);
        load1[c] = regs[a1][c];
        if (pending(a1, c)) load1[c].error = "a register read before its store is visible";
        const uint32_t row = ins.get(Field::LoadAddr);
        if (ins.get(Field::LoadOffset) != load_off::kNone) mem[c].error = "address registers are not modelled";
        else if (row < in.uniforms.size()) mem[c] = normal(in.uniforms[row][c]);
        else mem[c].error = "a uniform row that is not given";
      }
      const char* error = nullptr;
      auto get = [&](Field field, bool ident_position, float ident) -> V {
        const uint32_t s = ins.get(field);
        V v;
        if (s <= src::kAttribW) v = load0[s];
        else if (s <= src::kRegisterW) v = load1[s - src::kRegisterX];
        else if (s <= src::kUnknown3) v.error = "an unknown source";
        else if (s <= src::kLoadW) v = mem[s - src::kLoadX];
        else if (s <= src::kP1Pass) {
          static constexpr uint32_t kUnit[] = {kAcc0, kAcc1, kMul0, kMul1, kPass};
          v = prev.result[kUnit[s - src::kP1Acc0]];
          if (v.valid && v.delayed) v.error = "the complex1 result read one instruction later";
        } else if (s == src::kUnused) v.error = "an unused source read";
        else if (s == src::kIdent) v = ident_position ? normal(ident) : prev.result[kComplex];
        else if (s <= src::kP2Mul1) {
          static constexpr uint32_t kUnit[] = {kPass, kAcc0, kAcc1, kMul0, kMul1};
          v = prev2.result[kUnit[s - src::kP2Pass]];
          v.delayed = false;
        } else v = prev_load0[s - src::kP1AttribX];
        if (!v.error && !v.valid) v.error = "the result of a unit that did nothing";
        if (v.error && !error) error = v.error;
        return v;
      };
      auto need = [&](const V& v, uint8_t tag) {
        if (!error && v.tag != tag) error = "a value used where its kind is not allowed (the transcendental sequence)";
        return v.f;
      };
      Units now;
      // Accumulators.
      const uint32_t acc = ins.get(Field::AccOp);
      for (uint32_t u = 0; u < 2; ++u) {
        const Field s0 = u ? Field::Acc1Src0 : Field::Acc0Src0, s1 = u ? Field::Acc1Src1 : Field::Acc0Src1;
        if (ins.get(s0) == src::kUnused) continue;
        const float n0 = ins.get(u ? Field::Acc1Src0Neg : Field::Acc0Src0Neg) ? -1.0f : 1.0f;
        const float n1 = ins.get(u ? Field::Acc1Src1Neg : Field::Acc0Src1Neg) ? -1.0f : 1.0f;
        const float a = n0 * need(get(s0, false, 0), kNormal);
        const bool unary = acc == acc_op::kFloor || acc == acc_op::kSign;
        float b = 0;
        if (!unary || ins.get(s1) != src::kUnused) b = n1 * need(get(s1, true, 0.0f), kNormal);
        float x = 0;
        switch (acc) {
          case acc_op::kAdd: x = a + b; break;
          case acc_op::kFloor: x = floorf(a); break;
          case acc_op::kSign: x = a > 0 ? 1.0f : a < 0 ? -1.0f : 0.0f; break;
          case acc_op::kGe: x = a >= b ? 1.0f : 0.0f; break;
          case acc_op::kLt: x = a < b ? 1.0f : 0.0f; break;
          case acc_op::kMin: x = a < b ? a : b; break;
          case acc_op::kMax: x = a > b ? a : b; break;
          default: if (!error) error = "an unknown acc_op"; break;
        }
        now.result[u ? kAcc1 : kAcc0] = normal(x);
      }
      // Multipliers.
      const uint32_t mop = ins.get(Field::MulOp);
      const bool m0 = ins.get(Field::Mul0Src0) != src::kUnused, m1 = ins.get(Field::Mul1Src0) != src::kUnused;
      if (mop == mul_op::kMul) {
        for (uint32_t u = 0; u < 2; ++u) {
          if (!(u ? m1 : m0)) continue;
          const float a = need(get(u ? Field::Mul1Src0 : Field::Mul0Src0, false, 1), kNormal);
          const float b = need(get(u ? Field::Mul1Src1 : Field::Mul0Src1, true, 1.0f), kNormal);
          now.result[u ? kMul1 : kMul0] = normal((ins.get(u ? Field::Mul1Neg : Field::Mul0Neg) ? -1.0f : 1.0f) * (a * b));
        }
      } else if (mop == mul_op::kComplex2) {
        for (uint32_t u = 0; u < 2; ++u) {
          if (!(u ? m1 : m0)) continue;
          const V a = get(u ? Field::Mul1Src0 : Field::Mul0Src0, false, 1), b = get(u ? Field::Mul1Src1 : Field::Mul0Src1, false, 1);
          if (!error && !same(a, b)) error = "complex2 with two different sources";
          V c2 = a;
          c2.tag = kComplex2;
          c2.x = bits(a.f), c2.x_tag = a.tag;
          now.result[u ? kMul1 : kMul0] = c2;
        }
      } else if (mop == mul_op::kComplex1) {
        if (m0) {
          const V raw = get(Field::Mul0Src0, false, 1), c2 = get(Field::Mul0Src1, false, 1);
          const V x = get(Field::Mul1Src0, false, 1), c2b = get(Field::Mul1Src1, false, 1);
          if (!error) {
            if (raw.tag != kRaw || c2.tag != kComplex2 || c2b.tag != kComplex2) error = "complex1 without the complex and complex2 results";
            else if (raw.x != c2.x || raw.x != c2b.x || raw.x_tag != c2.x_tag || bits(x.f) != raw.x || x.tag != raw.x_tag)
              error = "complex1 of values from different operands";
          }
          V v = normal(raw.f);
          v.tag = raw.fn == complex_op::kLog2 ? kLog2Raw : kNormal;
          v.delayed = true;
          now.result[kMul0] = v;
        }
      } else if (mop == mul_op::kSelect) {
        if (m0) {
          const float f = need(get(Field::Mul0Src0, false, 1), kNormal);
          const float c = need(get(Field::Mul0Src1, false, 1), kNormal);
          const float t = need(get(Field::Mul1Src0, false, 1), kNormal);
          if (!error && c != 0.0f && c != 1.0f) error = "a select condition that is not 0.0 or 1.0";
          now.result[kMul0] = normal(c != 0.0f ? t : f);
        }
      } else if (!error && (m0 || m1)) {
        error = "an unknown mul_op";
      }
      // Pass unit.
      if (ins.get(Field::PassSrc) != src::kUnused) {
        const V v = get(Field::PassSrc, false, 0);
        switch (ins.get(Field::PassOp)) {
          case pass_op::kPass: now.result[kPass] = normal(need(v, kNormal)); break;
          case pass_op::kPreexp2: {
            V p = normal(need(v, kNormal));
            p.tag = kPreExp2;
            now.result[kPass] = p;
            break;
          }
          case pass_op::kPostlog2: now.result[kPass] = normal(need(v, kLog2Raw)); break;
          case pass_op::kClamp: {
            const float x = need(v, kNormal), lo = need(mem[0], kNormal), hi = need(mem[1], kNormal);
            if (!error && (mem[0].error || mem[1].error)) error = "clamp without its bounds loaded";
            now.result[kPass] = normal(x < lo ? lo : x > hi ? hi : x);
            break;
          }
          default: if (!error) error = "an unknown pass_op"; break;
        }
      }
      // Complex unit.
      const uint32_t cop = ins.get(Field::ComplexOp);
      if (cop != complex_op::kNop && ins.get(Field::ComplexSrc) != src::kUnused) {
        const V v = get(Field::ComplexSrc, false, 0);
        V raw;
        raw.valid = true;
        raw.tag = kRaw;
        raw.fn = static_cast<uint8_t>(cop);
        raw.x = bits(v.f), raw.x_tag = v.tag;
        switch (cop) {
          case complex_op::kExp2: raw.f = exp2f(need(v, kPreExp2)); break;
          case complex_op::kLog2: raw.f = log2f(need(v, kNormal)); break;
          case complex_op::kRsqrt: raw.f = 1.0f / sqrtf(need(v, kNormal)); break;
          case complex_op::kRcp: raw.f = 1.0f / need(v, kNormal); break;
          default: if (!error) error = "a complex op the model does not know"; break;
        }
        now.result[kComplex] = raw;
      }
      if (error) return fail(r, error, i);
      // Stores.
      static constexpr Field kStore[4] = {Field::Store0SrcX, Field::Store0SrcY, Field::Store1SrcZ, Field::Store1SrcW};
      static constexpr uint32_t kFromStore[8] = {kAcc0, kAcc1, kMul0, kMul1, kPass, 99, kComplex, 99};
      for (uint32_t c = 0; c < 4; ++c) {
        const uint32_t s = ins.get(kStore[c]);
        if (s == store_src::kNone) continue;
        if (kFromStore[s] == 99) return fail(r, "an unknown store source", i);
        const V v = now.result[kFromStore[s]];
        if (!v.valid) return fail(r, "a store of a unit that did nothing", i);
        if (v.delayed) return fail(r, "the complex1 result stored directly", i);
        const bool lane1 = c >= 2;
        const uint32_t addr = ins.get(lane1 ? Field::Store1Addr : Field::Store0Addr);
        if (ins.get(lane1 ? Field::Store1Varying : Field::Store0Varying)) {
          if (v.tag != kNormal) return fail(r, "a varying stored from inside the transcendental sequence", i);
          r.varyings[addr][c] = v.f;
          r.written[addr] |= static_cast<uint8_t>(1u << c);
        } else {
          Write w{i + 3, addr, c, v};
          w.value.delayed = false;
          writes.push_back(w);
        }
      }
      prev2 = prev;
      prev = now;
      for (uint32_t c = 0; c < 4; ++c) prev_load0[c] = load0[c];
    }
    r.ok = true;
    return r;
  }

 private:
  enum : uint8_t { kAcc0, kAcc1, kMul0, kMul1, kPass, kComplex };
  enum : uint8_t { kNormal, kPreExp2, kRaw, kComplex2, kLog2Raw };
  struct V {
    float f = 0;
    bool valid = false;
    bool delayed = false;    // the complex1 result: two instructions to appear
    uint8_t tag = kNormal;
    uint8_t fn = 0;          // kRaw: the complex op
    uint32_t x = 0;          // kRaw / kComplex2: the operand's bits
    uint8_t x_tag = kNormal;
    const char* error = nullptr;
  };
  struct Units {
    V result[6];
  };
  static uint32_t bits(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
  }
  static V normal(float f) {
    V v;
    v.f = f;
    v.valid = true;
    return v;
  }
  static bool same(const V& a, const V& b) { return bits(a.f) == bits(b.f) && a.tag == b.tag; }
  static GpVertexResult& fail(GpVertexResult& r, const char* error, uint32_t at) {
    r.ok = false;
    r.error = error;
    r.at = at;
    return r;
  }
};

}  // namespace drivertest
