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

// A model of one GC shader thread: it runs 128-bit instructions read straight from the bit positions of GCSeries.md section 11 "Shader
// instruction set" and GCSeries.Isa.md (it does not use the unit's encoder or decoder), so a test can run what the TGSI backend produced
// and compare the results with the host's arithmetic.
//
// Assumptions of this model (the document gives the encodings, not every behaviour; each is listed in the status file's open gaps):
//  - Registers: t0..t127 (vec4 of 32-bit values), internal i0 (the front-facing flag: non-zero for a front face; the test gives 1.0 in .x or 0), uniforms as vec4 rows. A temporary at or beyond
//    `register_max`, a uniform row beyond the file, an unused source slot read, and an instruction reading two different uniform rows on
//    a core with the one-uniform limit are recorded as violations.
//  - Immediates (RGROUP 7, HALTI2+): (AMODE bit 0) << 19 | ABS << 18 | NEG << 17 | SWIZ << 9 | REG, kind AMODE >> 1 (f20 value << 12,
//    s20 sign-extended, u20), the same value in every component, no modifiers. On a core without immediates they are a violation.
//  - Modifiers: float types flip / clear the sign bit, integer types negate / take the absolute value.
//  - ADD = src0 + src2, MUL = src0 * src1, MAD = src0 * src1 + src2, DP3/DP4 to every component written, MOV = src2.
//  - SELECT.cond: (src0 cond src1) ? src1 : src2; SET.cond: 1.0 or 0.0; CMP.cond: (src0 cond src1) ? src2 : 0. Unary conditions test src0.
//  - Scalar instructions (RCP, RSQ, EXP, LOG, SQRT, SIN, COS, IMULLO0, IMULHI0) read the .x of their swizzled source(s) and write the one
//    result to every component written. EXP/LOG are base 2. SIN/COS take units of pi/2; with `fast_transcendentals` they take units of pi
//    and, like LOG, give their result split as .x * .y (this model puts 2 f in .x and 0.5 in .y, so a program that does not multiply is
//    caught) and need RMODE 1 (else a violation).
//  - SIN/COS/SQRT need `sqrt_trig`, FLOOR/CEIL/SIGN `sign_floor_ceil`, the integer instructions `integers`; else a violation.
//  - BRANCH: no source in use: always; else the condition on the .x of the swizzled sources. TEXKILL: the same, then the thread is killed.
//  - TEXLD/TEXLDB/TEXLDL call `sample` with TEX_ID, the opcode and the swizzled src0; the result goes through TEX_SWIZ.
//  - F2I truncates toward zero; LSHIFT/RSHIFT with a count above 31 are a violation (the backend masks counts).
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <functional>
#include <string>
#include <vector>

namespace drivertest {

struct ShaderVec {
  uint32_t c[4] = {0, 0, 0, 0};
};

inline float vivgc_f(uint32_t bits) {
  float f;
  memcpy(&f, &bits, 4);
  return f;
}
inline uint32_t vivgc_u(float f) {
  uint32_t u;
  memcpy(&u, &f, 4);
  return u;
}
inline ShaderVec vivgc_vec(float x, float y, float z, float w) { return ShaderVec{{vivgc_u(x), vivgc_u(y), vivgc_u(z), vivgc_u(w)}}; }

class FakeVivGcShaderCore {
 public:
  struct Config {
    uint32_t register_max = 64;
    bool immediates = false;
    bool integers = false;
    bool one_const_limit = true;
    bool sqrt_trig = false;
    bool sign_floor_ceil = false;
    bool fast_transcendentals = false;
  };

  explicit FakeVivGcShaderCore(const Config& config) : config_(config) {}

  ShaderVec t[128];
  ShaderVec internal[4];
  std::vector<ShaderVec> uniforms;
  std::function<ShaderVec(uint32_t tex_id, uint32_t opcode, const ShaderVec& coord)> sample;
  bool killed = false;
  uint64_t steps = 0;
  std::vector<std::string> violations;

  // Runs the program from instruction 0 to its end. False when a violation was recorded or the step limit ran out.
  bool run(const std::vector<uint32_t>& words, uint64_t max_steps = 100000) {
    if (words.size() % 4) {
      violations.push_back("code not whole instructions");
      return false;
    }
    const uint32_t count = static_cast<uint32_t>(words.size() / 4);
    uint32_t pc = 0;
    while (pc < count && !killed) {
      if (++steps > max_steps) {
        violations.push_back("step limit");
        return false;
      }
      const uint32_t* w = &words[pc * 4];
      uint32_t next = pc + 1;
      execute(w, pc, &next);
      if (!violations.empty()) return false;
      pc = next;
    }
    return violations.empty();
  }

 private:
  static uint32_t bits(const uint32_t* w, uint32_t low, uint32_t width) {
    uint32_t v = 0;
    for (uint32_t i = 0; i < width; ++i) v |= ((w[(low + i) / 32] >> ((low + i) % 32)) & 1u) << i;
    return v;
  }

  struct Src {
    uint32_t use, reg, swiz, neg, abs, amode, group;
  };
  static Src src_fields(const uint32_t* w, uint32_t slot) {
    // SRC0: USE[43] REG[52:44] SWIZ[61:54] NEG[62] ABS[63] AMODE[66:64] RGROUP[69:67]
    // SRC1: USE[70] REG[79:71] SWIZ[88:81] NEG[89] ABS[90] AMODE[93:91] RGROUP[98:96]
    // SRC2: USE[99] REG[108:100] SWIZ[117:110] NEG[118] ABS[119] AMODE[123:121] RGROUP[126:124]
    static constexpr uint32_t kUse[3] = {43, 70, 99}, kReg[3] = {44, 71, 100}, kSub[3] = {54, 81, 110}, kAmode[3] = {64, 91, 121},
                              kGroup[3] = {67, 96, 124};
    return Src{bits(w, kUse[slot], 1), bits(w, kReg[slot], 9), bits(w, kSub[slot], 8), bits(w, kSub[slot] + 8, 1), bits(w, kSub[slot] + 9, 1),
               bits(w, kAmode[slot], 3), bits(w, kGroup[slot], 3)};
  }

  bool integer_type(uint32_t type) const { return type != 0 && type != 4; }

  ShaderVec read(const uint32_t* w, uint32_t slot, uint32_t type) {
    const Src s = src_fields(w, slot);
    ShaderVec r;
    if (!s.use) {
      violations.push_back("read of an unused source slot " + std::to_string(slot));
      return r;
    }
    if (s.group == 7) {
      if (!config_.immediates) violations.push_back("immediate on a core without immediates");
      const uint32_t v20 = ((s.amode & 1) << 19) | (s.abs << 18) | (s.neg << 17) | (s.swiz << 9) | s.reg;
      const uint32_t kind = s.amode >> 1;
      uint32_t v = v20;
      if (kind == 0) v = v20 << 12;
      else if (kind == 1) v = (v20 & 0x80000) ? (v20 | 0xFFF00000u) : v20;
      else if (kind == 2) v = v20;
      else violations.push_back("f16 immediate (not used by the backend)");
      for (uint32_t& c : r.c) c = v;
      return r;
    }
    ShaderVec base;
    if (s.group == 0) {
      if (s.reg >= config_.register_max || s.reg >= 128) {
        violations.push_back("temporary beyond register_max: t" + std::to_string(s.reg));
        return r;
      }
      base = t[s.reg];
    } else if (s.group == 1) {
      if (s.reg >= 4) {
        violations.push_back("internal register beyond i3");
        return r;
      }
      base = internal[s.reg];
    } else if (s.group == 2 || s.group == 3) {
      if (s.reg >= uniforms.size()) {
        violations.push_back("uniform beyond the file: u" + std::to_string(s.reg));
        return r;
      }
      base = uniforms[s.reg];
    } else {
      violations.push_back("register group " + std::to_string(s.group));
      return r;
    }
    if (s.amode != 0) violations.push_back("relative addressing (not used by the backend)");
    for (uint32_t c = 0; c < 4; ++c) {
      uint32_t v = base.c[(s.swiz >> (2 * c)) & 3];
      if (integer_type(type)) {
        if (s.abs && static_cast<int32_t>(v) < 0) v = 0u - v;
        if (s.neg) v = 0u - v;
      } else {
        if (s.abs) v &= 0x7FFFFFFFu;
        if (s.neg) v ^= 0x80000000u;
      }
      r.c[c] = v;
    }
    return r;
  }

  void check_uniforms(const uint32_t* w) {
    int32_t seen = -1;
    for (uint32_t slot = 0; slot < 3; ++slot) {
      const Src s = src_fields(w, slot);
      if (!s.use || (s.group != 2 && s.group != 3)) continue;
      if (seen >= 0 && static_cast<uint32_t>(seen) != s.reg && config_.one_const_limit) violations.push_back("two uniform rows in one instruction");
      seen = static_cast<int32_t>(s.reg);
    }
  }

  bool compare(uint32_t cond, uint32_t a, uint32_t b, uint32_t type) {
    const bool sint = type == 1 || type == 2 || type == 5, uint_ = type == 3 || type == 6 || type == 7;
    int cmp;
    if (sint) cmp = static_cast<int32_t>(a) < static_cast<int32_t>(b) ? -1 : (a == b ? 0 : 1);
    else if (uint_) cmp = a < b ? -1 : (a == b ? 0 : 1);
    else {
      const float fa = vivgc_f(a), fb = vivgc_f(b);
      cmp = fa < fb ? -1 : (fa == fb ? 0 : 1);
    }
    const bool zero = (sint || uint_) ? a == 0 : vivgc_f(a) == 0.0f;
    const bool negative = sint ? static_cast<int32_t>(a) < 0 : (uint_ ? false : vivgc_f(a) < 0.0f);
    const bool positive = !zero && !negative;
    switch (cond) {
      case 0: return true;
      case 1: return cmp > 0;
      case 2: return cmp < 0;
      case 3: return cmp >= 0;
      case 4: return cmp <= 0;
      case 5: return cmp == 0;
      case 6: return cmp != 0;
      case 10: return zero;      // not
      case 11: return !zero;     // nz
      case 12: return !negative; // gez
      case 13: return positive;  // gz
      case 14: return !positive; // lez
      case 15: return negative;  // lz
      default:
        violations.push_back("condition " + std::to_string(cond) + " (not used by the backend)");
        return false;
    }
  }

  void write(uint32_t reg, uint32_t mask, const ShaderVec& v, bool sat, uint32_t type) {
    if (reg >= config_.register_max || reg >= 128) {
      violations.push_back("write beyond register_max: t" + std::to_string(reg));
      return;
    }
    for (uint32_t c = 0; c < 4; ++c) {
      if (!((mask >> c) & 1)) continue;
      uint32_t x = v.c[c];
      if (sat && !integer_type(type)) {
        float f = vivgc_f(x);
        f = f < 0.0f ? 0.0f : (f > 1.0f ? 1.0f : f);
        x = vivgc_u(f);
      }
      t[reg].c[c] = x;
    }
  }

  static ShaderVec fvec(float x) { return vivgc_vec(x, x, x, x); }

  void execute(const uint32_t* w, uint32_t pc, uint32_t* next) {
    const uint32_t opcode = bits(w, 0, 6) | (bits(w, 80, 1) << 6);
    const uint32_t cond = bits(w, 6, 5), sat = bits(w, 11, 1), dst_use = bits(w, 12, 1), dst_amode = bits(w, 13, 3), dst_reg = bits(w, 16, 7),
                   mask = bits(w, 23, 4), tex_id = bits(w, 27, 5), rmode = bits(w, 32, 2), tex_swiz = bits(w, 35, 8),
                   type = (bits(w, 53, 1) << 2) | bits(w, 94, 2);
    check_uniforms(w);
    if (dst_amode != 0) violations.push_back("relative destination (not used by the backend)");
    const auto needs = [&](bool feature, const char* what) {
      if (!feature) violations.push_back(std::string(what) + " on a core without it");
    };
    const auto f = [](const ShaderVec& v, uint32_t c) { return vivgc_f(v.c[c]); };
    const bool integer = integer_type(type);
    ShaderVec r;
    bool writes = true;
    switch (opcode) {
      case 0x00: writes = false; break;   // nop
      case 0x01: {                         // add: src0 + src2
        const ShaderVec a = read(w, 0, type), b = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = integer ? a.c[c] + b.c[c] : vivgc_u(f(a, c) + f(b, c));
        break;
      }
      case 0x02: {   // mad
        const ShaderVec a = read(w, 0, type), b = read(w, 1, type), d = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = vivgc_u(f(a, c) * f(b, c) + f(d, c));
        break;
      }
      case 0x03: {   // mul
        const ShaderVec a = read(w, 0, type), b = read(w, 1, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = vivgc_u(f(a, c) * f(b, c));
        break;
      }
      case 0x05:
      case 0x06: {   // dp3, dp4
        const ShaderVec a = read(w, 0, type), b = read(w, 1, type);
        float s = 0;
        for (uint32_t c = 0; c < (opcode == 0x05 ? 3u : 4u); ++c) s += f(a, c) * f(b, c);
        r = fvec(s);
        break;
      }
      case 0x09: r = read(w, 2, type); break;   // mov
      case 0x0C: r = fvec(1.0f / f(read(w, 2, type), 0)); break;
      case 0x0D: r = fvec(1.0f / sqrtf(f(read(w, 2, type), 0))); break;
      case 0x0F: {   // select
        const ShaderVec a = read(w, 0, type), b = read(w, 1, type), d = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = compare(cond, a.c[c], b.c[c], type) ? b.c[c] : d.c[c];
        break;
      }
      case 0x10: {   // set
        const ShaderVec a = read(w, 0, type), b = read(w, 1, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = vivgc_u(compare(cond, a.c[c], b.c[c], type) ? 1.0f : 0.0f);
        break;
      }
      case 0x11: r = fvec(exp2f(f(read(w, 2, type), 0))); break;
      case 0x12:
      case 0x22:
      case 0x23: {   // log, sin, cos
        if (opcode != 0x12) needs(config_.sqrt_trig, "sin/cos");
        const float x = f(read(w, 2, type), 0);
        float value;
        if (opcode == 0x12) value = log2f(x);
        else {
          const float angle = x * (config_.fast_transcendentals ? 3.14159265358979f : 1.57079632679490f);
          value = opcode == 0x22 ? sinf(angle) : cosf(angle);
        }
        if (config_.fast_transcendentals) {
          if (rmode != 1) violations.push_back("fast transcendental without RMODE 1");
          r = vivgc_vec(2.0f * value, 0.5f, 0.0f, 0.0f);
        } else {
          r = fvec(value);
        }
        break;
      }
      case 0x13: {   // frc
        const ShaderVec a = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = vivgc_u(f(a, c) - floorf(f(a, c)));
        break;
      }
      case 0x16: {   // branch
        writes = false;
        bool taken = true;
        if (bits(w, 43, 1)) {
          const ShaderVec a = read(w, 0, type);
          const ShaderVec b = bits(w, 70, 1) ? read(w, 1, type) : ShaderVec{};
          taken = compare(cond, a.c[0], b.c[0], type);
        }
        if (taken) *next = bits(w, 103, 15);
        (void)pc;
        break;
      }
      case 0x17: {   // texkill
        writes = false;
        bool kill = true;
        if (bits(w, 43, 1)) {
          const ShaderVec a = read(w, 0, type);
          const ShaderVec b = bits(w, 70, 1) ? read(w, 1, type) : ShaderVec{};
          kill = compare(cond, a.c[0], b.c[0], type);
        }
        killed = kill;
        break;
      }
      case 0x18:
      case 0x19:
      case 0x1B: {   // texld, texldb, texldl
        const ShaderVec coord = read(w, 0, 0);
        if (!sample) {
          violations.push_back("texture instruction without a sampler");
          break;
        }
        const ShaderVec s = sample(tex_id, opcode, coord);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = s.c[(tex_swiz >> (2 * c)) & 3];
        break;
      }
      case 0x21: needs(config_.sqrt_trig, "sqrt"); r = fvec(sqrtf(f(read(w, 2, type), 0))); break;
      case 0x25:
      case 0x26:
      case 0x27: {   // floor, ceil, sign
        needs(config_.sign_floor_ceil, "floor/ceil/sign");
        const ShaderVec a = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) {
          const float x = f(a, c);
          r.c[c] = vivgc_u(opcode == 0x25 ? floorf(x) : (opcode == 0x26 ? ceilf(x) : (x > 0 ? 1.0f : (x < 0 ? -1.0f : 0.0f))));
        }
        break;
      }
      case 0x2D: {   // i2f: type of the source
        needs(config_.integers, "i2f");
        const ShaderVec a = read(w, 0, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = vivgc_u(type == 1 ? static_cast<float>(static_cast<int32_t>(a.c[c])) : static_cast<float>(a.c[c]));
        break;
      }
      case 0x2E: {   // f2i: type of the result, truncating
        needs(config_.integers, "f2i");
        const ShaderVec a = read(w, 0, 0);
        for (uint32_t c = 0; c < 4; ++c) {
          const float x = f(a, c);
          r.c[c] = type == 1 ? static_cast<uint32_t>(static_cast<int32_t>(x)) : (x <= 0 ? 0u : static_cast<uint32_t>(x));
        }
        break;
      }
      case 0x31: {   // cmp
        needs(config_.integers, "cmp");
        const ShaderVec a = read(w, 0, type), b = read(w, 1, type), d = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = compare(cond, a.c[c], b.c[c], type) ? d.c[c] : 0;
        break;
      }
      case 0x3C:
      case 0x40: {   // imullo0, imulhi0 (scalar)
        needs(config_.integers, "integer multiply");
        const ShaderVec a = read(w, 0, type), b = read(w, 1, type);
        uint32_t v;
        if (opcode == 0x3C) v = a.c[0] * b.c[0];
        else if (type == 1) v = static_cast<uint32_t>((static_cast<int64_t>(static_cast<int32_t>(a.c[0])) * static_cast<int32_t>(b.c[0])) >> 32);
        else v = static_cast<uint32_t>((static_cast<uint64_t>(a.c[0]) * b.c[0]) >> 32);
        for (uint32_t& c : r.c) c = v;
        break;
      }
      case 0x57: {   // iabs
        needs(config_.integers, "iabs");
        const ShaderVec a = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = static_cast<int32_t>(a.c[c]) < 0 ? 0u - a.c[c] : a.c[c];
        break;
      }
      case 0x59:
      case 0x5A: {   // lshift, rshift: src0 by src2
        needs(config_.integers, "shift");
        const ShaderVec a = read(w, 0, type), b = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) {
          if (b.c[c] > 31) violations.push_back("shift count above 31");
          const uint32_t n = b.c[c] & 31;
          r.c[c] = opcode == 0x59 ? a.c[c] << n : (type == 1 ? static_cast<uint32_t>(static_cast<int32_t>(a.c[c]) >> n) : a.c[c] >> n);
        }
        break;
      }
      case 0x5C:
      case 0x5D:
      case 0x5E: {   // or, and, xor: src0, src2
        needs(config_.integers, "bitwise");
        const ShaderVec a = read(w, 0, type), b = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = opcode == 0x5C ? (a.c[c] | b.c[c]) : (opcode == 0x5D ? (a.c[c] & b.c[c]) : (a.c[c] ^ b.c[c]));
        break;
      }
      case 0x5F: {   // not
        needs(config_.integers, "not");
        const ShaderVec a = read(w, 2, type);
        for (uint32_t c = 0; c < 4; ++c) r.c[c] = ~a.c[c];
        break;
      }
      default:
        violations.push_back("opcode not modelled: " + std::to_string(opcode));
        return;
    }
    if (writes) {
      if (!dst_use) violations.push_back("result without DST_USE");
      write(dst_reg, mask, r, sat != 0, type);
    }
  }

  Config config_;
};

}  // namespace drivertest
