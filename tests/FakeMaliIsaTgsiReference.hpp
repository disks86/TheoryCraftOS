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

// The CPU reference the Mali back-end tests compare with: a TGSI interpreter written from the Gallium documentation of each operation, not from
// any back end. Texturing calls `sample` (set by the test), so that the reference and the instruction-level model see the same texels.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <functional>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"

namespace maliisatest {

inline uint32_t fbits(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
inline float bitsf(uint32_t u) {
  float f;
  memcpy(&f, &u, 4);
  return f;
}

using gcn::TgsiFile;
using gcn::TgsiOp;

// A texel lookup: SAMP index, the four coordinate components (as floats), the bias (TXB) or 0, the four results.
using SampleFunction = std::function<void(uint32_t sampler, const float* coords, float bias, float* rgba)>;


struct Reference {
  explicit Reference(const gcn::TgsiShader& s) : temps(s.temps * 4u + 4, 0), outs(s.outputs * 4u + 4, 0), s_(s) {}
  std::vector<uint32_t> temps, outs;
  std::vector<uint32_t> in;      // IN[k].c at 4k + c
  std::vector<uint32_t> consts;  // CONST[k].c at 4k + c
  bool discarded = false;
  SampleFunction sample;
  // MAD and the dot products as one rounding (a fused multiply-add) or two (a multiply, then an add): the machine's way, which the Gallium
  // documentation leaves open.
  bool fused = true;

  static bool integer_sources(TgsiOp op) {
    switch (op) {
      case TgsiOp::Useq: case TgsiOp::Usne: case TgsiOp::Uslt: case TgsiOp::Usge: case TgsiOp::Islt: case TgsiOp::Isge: case TgsiOp::Uadd:
      case TgsiOp::Umul: case TgsiOp::UmulHi: case TgsiOp::Umad: case TgsiOp::Ineg: case TgsiOp::Imax: case TgsiOp::Imin: case TgsiOp::Umax:
      case TgsiOp::Umin: case TgsiOp::And: case TgsiOp::Or: case TgsiOp::Xor: case TgsiOp::Not: case TgsiOp::Shl: case TgsiOp::Ushr:
      case TgsiOp::Ishr: case TgsiOp::I2f: case TgsiOp::U2f: case TgsiOp::Ucmp: case TgsiOp::Uif:
        return true;
      default:
        return false;
    }
  }

  uint32_t fetch(const gcn::TgsiSrc& src, uint32_t lane, bool integer) const {
    const uint32_t c = src.swizzle[lane] & 3u;
    uint32_t v = 0;
    switch (src.file) {
      case TgsiFile::Temp: v = temps[src.index * 4u + c]; break;
      case TgsiFile::In: v = in[src.index * 4u + c]; break;
      case TgsiFile::Const: v = consts[src.index * 4u + c]; break;
      case TgsiFile::Imm: v = fbits(s_.immediates[src.index].value[c]); break;
      default: break;
    }
    if (integer) {
      if (src.absolute && static_cast<int32_t>(v) < 0) v = 0u - v;
      if (src.negate) v = 0u - v;
    } else {
      float f = bitsf(v);
      if (src.absolute) f = fabsf(f);
      if (src.negate) f = -f;
      v = fbits(f);
    }
    return v;
  }

  void run() {
    // ELSE/ENDIF partners.
    const size_t n = s_.instructions.count();
    std::vector<size_t> partner(n, 0), stack;
    for (size_t k = 0; k < n; ++k) {
      const TgsiOp op = s_.instructions[k].op;
      if (op == TgsiOp::If || op == TgsiOp::Uif) stack.push_back(k);
      else if (op == TgsiOp::Else) { partner[stack.back()] = k; stack.back() = k; }
      else if (op == TgsiOp::EndIf) { partner[stack.back()] = k; stack.pop_back(); }
    }
    size_t pc = 0;
    while (pc < n) {
      const gcn::TgsiInst& i = s_.instructions[pc];
      size_t next = pc + 1;
      const bool integer = integer_sources(i.op);
      uint32_t a[4], b[4], c[4], res[4] = {};
      for (uint32_t l = 0; l < 4; ++l) {
        a[l] = i.src_count > 0 ? fetch(i.src[0], l, integer) : 0;
        b[l] = i.src_count > 1 ? fetch(i.src[1], l, integer) : 0;
        c[l] = i.src_count > 2 ? fetch(i.src[2], l, integer) : 0;
      }
      auto F = [](uint32_t u) { return bitsf(u); };
      bool write = true;
      switch (i.op) {
        case TgsiOp::End: return;
        case TgsiOp::If:
          if (F(a[0]) == 0.0f) next = partner[pc] + 1;
          write = false;
          break;
        case TgsiOp::Uif:
          if (a[0] == 0) next = partner[pc] + 1;
          write = false;
          break;
        case TgsiOp::Else: next = partner[pc] + 1; write = false; break;
        case TgsiOp::EndIf: write = false; break;
        case TgsiOp::Kill: discarded = true; write = false; break;
        case TgsiOp::KillIf:
          for (uint32_t l = 0; l < 4; ++l) discarded |= F(a[l]) < 0.0f;
          write = false;
          break;
        case TgsiOp::Dp2: case TgsiOp::Dp3: case TgsiOp::Dp4: {
          const uint32_t m = i.op == TgsiOp::Dp2 ? 2 : i.op == TgsiOp::Dp3 ? 3 : 4;
          float acc = -0.0f;
          for (uint32_t l = 0; l < m; ++l) acc = fused ? fmaf(F(a[l]), F(b[l]), acc) : F(a[l]) * F(b[l]) + acc;
          for (uint32_t& r : res) r = fbits(acc);
          break;
        }
        case TgsiOp::Xpd:
          res[0] = fbits(F(a[1]) * F(b[2]) - F(a[2]) * F(b[1]));
          res[1] = fbits(F(a[2]) * F(b[0]) - F(a[0]) * F(b[2]));
          res[2] = fbits(F(a[0]) * F(b[1]) - F(a[1]) * F(b[0]));
          res[3] = fbits(1.0f);
          break;
        case TgsiOp::Rcp: for (uint32_t& r : res) r = fbits(1.0f / F(a[0])); break;
        case TgsiOp::Rsq: for (uint32_t& r : res) r = fbits(1.0f / sqrtf(fabsf(F(a[0])))); break;
        case TgsiOp::Sqrt: for (uint32_t& r : res) r = fbits(sqrtf(F(a[0]))); break;
        case TgsiOp::Ex2: for (uint32_t& r : res) r = fbits(exp2f(F(a[0]))); break;
        case TgsiOp::Lg2: for (uint32_t& r : res) r = fbits(log2f(F(a[0]))); break;
        case TgsiOp::Pow: for (uint32_t& r : res) r = fbits(powf(F(a[0]), F(b[0]))); break;
        case TgsiOp::Sin: for (uint32_t& r : res) r = fbits(sinf(F(a[0]))); break;
        case TgsiOp::Cos: for (uint32_t& r : res) r = fbits(cosf(F(a[0]))); break;
        case TgsiOp::Tex: case TgsiOp::Txb: case TgsiOp::Txl: {
          const float coords[4] = {F(a[0]), F(a[1]), F(a[2]), F(a[3])};
          float rgba[4] = {0, 0, 0, 0};
          if (sample) sample(i.sampler, coords, i.op == TgsiOp::Tex ? 0.0f : coords[3], rgba);
          for (uint32_t l = 0; l < 4; ++l) res[l] = fbits(rgba[l]);
          break;
        }
        default:
          for (uint32_t l = 0; l < 4; ++l) res[l] = lane(i.op, a[l], b[l], c[l]);
          break;
      }
      if (write) {
        for (uint32_t l = 0; l < 4; ++l) {
          if (!(i.dst.mask >> l & 1)) continue;
          uint32_t v = res[l];
          if (i.dst.saturate) {
            const float f = bitsf(v);
            v = fbits(isnan(f) ? 0.0f : f < 0 ? 0.0f : f > 1 ? 1.0f : f);
          }
          (i.dst.file == TgsiFile::Out ? outs : temps)[i.dst.index * 4u + l] = v;
        }
      }
      pc = next;
    }
  }

  uint32_t lane(TgsiOp op, uint32_t ua, uint32_t ub, uint32_t uc) const {
    const float a = bitsf(ua), b = bitsf(ub), c = bitsf(uc);
    const int32_t sa = static_cast<int32_t>(ua), sb = static_cast<int32_t>(ub);
    switch (op) {
      case TgsiOp::Mov: return ua;
      case TgsiOp::Add: return fbits(a + b);
      case TgsiOp::Sub: return fbits(a - b);
      case TgsiOp::Mul: return fbits(a * b);
      case TgsiOp::Mad: return fbits(fused ? fmaf(a, b, c) : a * b + c);
      case TgsiOp::Div: return fbits(a / b);
      case TgsiOp::Lrp: return fbits(a * b + (1.0f - a) * c);
      case TgsiOp::Max: return fbits(fmaxf(a, b));
      case TgsiOp::Min: return fbits(fminf(a, b));
      case TgsiOp::Abs: return fbits(fabsf(a));
      case TgsiOp::Neg: return fbits(-a);
      case TgsiOp::Frc: return fbits(a - floorf(a));
      case TgsiOp::Flr: return fbits(floorf(a));
      case TgsiOp::Ceil: return fbits(ceilf(a));
      case TgsiOp::Trunc: return fbits(truncf(a));
      case TgsiOp::Round: return fbits(nearbyintf(a));
      case TgsiOp::Ssg: return fbits(a > 0 ? 1.0f : a < 0 ? -1.0f : 0.0f);
      case TgsiOp::Cmp: return a < 0 ? ub : uc;
      case TgsiOp::Seq: return fbits(a == b ? 1.0f : 0.0f);
      case TgsiOp::Sne: return fbits(a != b ? 1.0f : 0.0f);
      case TgsiOp::Sge: return fbits(a >= b ? 1.0f : 0.0f);
      case TgsiOp::Slt: return fbits(a < b ? 1.0f : 0.0f);
      case TgsiOp::Sgt: return fbits(a > b ? 1.0f : 0.0f);
      case TgsiOp::Sle: return fbits(a <= b ? 1.0f : 0.0f);
      case TgsiOp::Fseq: return a == b ? ~0u : 0;
      case TgsiOp::Fsne: return a != b ? ~0u : 0;
      case TgsiOp::Fslt: return a < b ? ~0u : 0;
      case TgsiOp::Fsge: return a >= b ? ~0u : 0;
      case TgsiOp::Useq: return ua == ub ? ~0u : 0;
      case TgsiOp::Usne: return ua != ub ? ~0u : 0;
      case TgsiOp::Uslt: return ua < ub ? ~0u : 0;
      case TgsiOp::Usge: return ua >= ub ? ~0u : 0;
      case TgsiOp::Islt: return sa < sb ? ~0u : 0;
      case TgsiOp::Isge: return sa >= sb ? ~0u : 0;
      case TgsiOp::Uadd: return ua + ub;
      case TgsiOp::Umul: return ua * ub;
      case TgsiOp::UmulHi: return static_cast<uint32_t>((uint64_t{ua} * ub) >> 32);
      case TgsiOp::Umad: return ua * ub + uc;
      case TgsiOp::Ineg: return 0u - ua;
      case TgsiOp::Imax: return sa > sb ? ua : ub;
      case TgsiOp::Imin: return sa < sb ? ua : ub;
      case TgsiOp::Umax: return ua > ub ? ua : ub;
      case TgsiOp::Umin: return ua < ub ? ua : ub;
      case TgsiOp::And: return ua & ub;
      case TgsiOp::Or: return ua | ub;
      case TgsiOp::Xor: return ua ^ ub;
      case TgsiOp::Not: return ~ua;
      case TgsiOp::Shl: return ua << (ub & 31);
      case TgsiOp::Ushr: return ua >> (ub & 31);
      case TgsiOp::Ishr: return static_cast<uint32_t>(sa >> (ub & 31));
      case TgsiOp::F2i: return static_cast<uint32_t>(static_cast<int32_t>(truncf(a)));
      case TgsiOp::F2u: return a <= 0 ? 0 : static_cast<uint32_t>(truncf(a));
      case TgsiOp::I2f: return fbits(static_cast<float>(sa));
      case TgsiOp::U2f: return fbits(static_cast<float>(ua));
      case TgsiOp::Ucmp: return ua != 0 ? ub : uc;
      default: return 0xBAD0BAD0;
    }
  }

  const gcn::TgsiShader& s_;
};

// Equal bits, both NaN, or floats within a relative 2e-5 (the exact-arithmetic model and the reference round differently in a few places: DIV as
// a multiply by the reciprocal, LRP and XPD fused, EX2 through 8:24 fixed point, SQRT as 1 / RSQ).
inline bool close(uint32_t got, uint32_t want) {
  if (got == want) return true;
  const float g = bitsf(got), w = bitsf(want);
  if (isnan(g) && isnan(w)) return true;
  if (isinf(g) || isinf(w) || isnan(g) || isnan(w)) return false;
  const float scale = fabsf(w) > 1.0f ? fabsf(w) : 1.0f;
  return fabsf(g - w) <= 2e-5f * scale;
}

}  // namespace maliisatest
