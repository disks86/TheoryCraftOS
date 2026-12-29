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

// A model of the NV30/NV40 vertex and fragment units for host tests: it decodes instruction words from the field tables of
// docs/Hardware/Nvidia/NV30NV40.md section 11 (written here independently of Nv30ShaderEncode) and executes them on host floats.
// Assumptions where the document is silent (the same the compiler makes, listed in the status file): scalar vertex operations read
// component X of SRC2 and write their result to every masked component; a condition update sets the codes of the masked components
// from the result's sign; a branch (vertex BRA, fragment KIL test) passes when the test passes on any of the four swizzled codes; a
// fragment IF runs its block when the test passes and continues at the end target when it reaches the else target.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>

namespace nv30shader {

struct Vec4 {
  float v[4] = {0, 0, 0, 0};
  float& operator[](int i) { return v[i]; }
  float operator[](int i) const { return v[i]; }
};

inline float bits_float(uint32_t b) {
  float f;
  memcpy(&f, &b, 4);
  return f;
}

// Condition code of a value: 1 LT, 2 EQ, 4 GT (so that code & mask tests a condition 0-7).
inline uint8_t code_of(float x) { return x < 0 ? 1 : (x == 0 ? 2 : 4); }
inline bool test(uint8_t cond, uint8_t code) { return (cond & code) != 0; }

inline void swizzle_xfirst(uint32_t s8, uint8_t out[4]) {   // X in bits 7:6 (vertex)
  out[0] = uint8_t((s8 >> 6) & 3);
  out[1] = uint8_t((s8 >> 4) & 3);
  out[2] = uint8_t((s8 >> 2) & 3);
  out[3] = uint8_t(s8 & 3);
}
inline void swizzle_xlow(uint32_t s8, uint8_t out[4]) {   // X in bits 1:0 (fragment)
  for (int i = 0; i < 4; ++i) out[i] = uint8_t((s8 >> (2 * i)) & 3);
}

inline Vec4 vector_op_common(int op, const Vec4& a, const Vec4& b, const Vec4& c, bool* ok) {
  Vec4 r;
  *ok = true;
  for (int i = 0; i < 4; ++i) {
    switch (op) {
      case 1: r[i] = a[i]; break;
      case 2: r[i] = a[i] * b[i]; break;
      case 3: r[i] = a[i] + b[i]; break;
      case 4: r[i] = a[i] * b[i] + c[i]; break;
      default: *ok = false; break;
    }
  }
  return r;
}

// ---------------------------------------------------------------------------------------------------------------------------------

struct VertexMachine {
  bool curie = false;
  Vec4 temps[32];
  Vec4 outputs[32];
  Vec4 inputs[16];
  Vec4 constants[512];
  uint8_t cc[4] = {2, 2, 2, 2};
  uint32_t executed = 0;
  bool error = false;

  struct Src {
    uint32_t type, temp, neg;
    uint8_t swz[4];
  };

  Src source(uint32_t field) const {
    Src s;
    s.type = field & 3;
    if (!curie) {
      s.temp = (field >> 2) & 0xf;
      swizzle_xfirst((field >> 6) & 0xff, s.swz);
      s.neg = (field >> 14) & 1;
    } else {
      s.temp = (field >> 2) & 0x1f;
      swizzle_xfirst((field >> 8) & 0xff, s.swz);
      s.neg = (field >> 16) & 1;
    }
    return s;
  }

  Vec4 read(const Src& s, bool abs, uint32_t input, uint32_t constant) {
    Vec4 base;
    if (s.type == 1) base = temps[s.temp];
    else if (s.type == 2) base = inputs[input & 15];
    else if (s.type == 3) base = constants[constant & 511];
    else error = true;
    Vec4 r;
    for (int i = 0; i < 4; ++i) {
      float x = base[s.swz[i]];
      if (abs) x = fabsf(x);
      if (s.neg) x = -x;
      r[i] = x;
    }
    return r;
  }

  static uint32_t hw_mask_to_tgsi(uint32_t m) { return ((m >> 3) & 1) | ((m >> 1) & 2) | ((m << 1) & 4) | ((m << 3) & 8); }

  // Runs the program from slot `start` of `code` (16 bytes per slot) until the instruction with the last bit.
  void run(const std::vector<uint32_t>& code, uint32_t start, uint32_t limit = 10000) {
    uint32_t pc = start;
    while (executed < limit) {
      if ((pc + 1) * 4 > code.size()) {
        error = true;
        return;
      }
      const uint32_t w0 = code[pc * 4], w1 = code[pc * 4 + 1], w2 = code[pc * 4 + 2], w3 = code[pc * 4 + 3];
      ++executed;
      uint32_t vop, sop, input, constant, s0, s1, s2, csw, cond, cen, cup, sat = 0, target;
      if (!curie) {
        vop = (w1 >> 23) & 0x1f;
        sop = ((w1 >> 28) & 0xf) | (w0 & 1) << 4;
        input = (w1 >> 9) & 0xf;
        constant = (w1 >> 14) & 0xff;
        s0 = (w1 & 0x1ff) << 6 | w2 >> 26;
        s1 = (w2 >> 11) & 0x7fff;
        s2 = (w2 & 0x7ff) << 4 | w3 >> 28;
        csw = (w0 >> 3) & 0xff;
        cond = (w0 >> 11) & 7;
        cen = (w0 >> 14) & 1;
        cup = (w0 >> 15) & 1;
        target = (w2 >> 2) & 0x1ff;
      } else {
        vop = (w1 >> 22) & 0x1f;
        sop = (w1 >> 27) & 0x1f;
        input = (w1 >> 8) & 0xf;
        constant = (w1 >> 12) & 0xff;
        s0 = (w1 & 0xff) << 9 | w2 >> 23;
        s1 = (w2 >> 6) & 0x1ffff;
        s2 = (w2 & 0x3f) << 11 | w3 >> 21;
        csw = (w0 >> 2) & 0xff;
        cond = (w0 >> 10) & 7;
        cen = (w0 >> 13) & 1;
        cup = (w0 >> 14) & 1;
        sat = (w0 >> 26) & 1;
        target = (w2 & 0x3f) << 3 | w3 >> 29;
      }
      uint8_t cswz[4];
      swizzle_xfirst(csw, cswz);
      bool pass[4];
      for (int i = 0; i < 4; ++i) pass[i] = !cen || test(uint8_t(cond), cc[cswz[i]]);
      const bool last = (w3 & 1) != 0;

      if (vop == 0 && (sop == 9)) {   // BRA
        if (pass[0] || pass[1] || pass[2] || pass[3]) {
          pc = target;
          continue;
        }
        if (last) return;
        ++pc;
        continue;
      }
      Vec4 result;
      bool scalar = false;
      if (vop != 0) {
        const Vec4 a = read(source(s0), (w0 >> 21) & 1, input, constant);
        const Vec4 b = read(source(s1), (w0 >> 22) & 1, input, constant);
        const Vec4 c = read(source(s2), (w0 >> 23) & 1, input, constant);
        bool ok = true;
        result = vector_op_common(int(vop), a, b, c, &ok);
        if (!ok) {
          ok = true;
          for (int i = 0; i < 4; ++i) {
            switch (vop) {
              case 0x05: result[i] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; break;
              case 0x07: result[i] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; break;
              case 0x09: result[i] = fminf(a[i], b[i]); break;
              case 0x0a: result[i] = fmaxf(a[i], b[i]); break;
              case 0x0b: result[i] = a[i] < b[i]; break;
              case 0x0c: result[i] = a[i] >= b[i]; break;
              case 0x0e: result[i] = a[i] - floorf(a[i]); break;
              case 0x0f: result[i] = floorf(a[i]); break;
              case 0x10: result[i] = a[i] == b[i]; break;
              case 0x12: result[i] = a[i] > b[i]; break;
              case 0x13: result[i] = a[i] <= b[i]; break;
              case 0x14: result[i] = a[i] != b[i]; break;
              case 0x16: result[i] = a[i] > 0 ? 1.0f : (a[i] < 0 ? -1.0f : 0.0f); break;
              default: ok = false; break;
            }
          }
        }
        if (!ok) error = true;
      } else if (sop != 0) {
        scalar = true;
        const float x = read(source(s2), (w0 >> 23) & 1, input, constant)[0];
        float r = 0;
        switch (sop) {
          case 0x01: r = x; break;
          case 0x02: r = 1.0f / x; break;
          case 0x04: r = 1.0f / sqrtf(x); break;
          case 0x0d: r = log2f(x); break;
          case 0x0e: r = exp2f(x); break;
          case 0x0f: r = sinf(x); break;
          case 0x10: r = cosf(x); break;
          default: error = true; break;
        }
        for (int i = 0; i < 4; ++i) result[i] = r;
      }
      if (sat) {
        for (int i = 0; i < 4; ++i) result[i] = fminf(fmaxf(result[i], 0.0f), 1.0f);
      }
      // Destinations.
      uint32_t cc_mask = 0;
      if (!curie) {
        const uint32_t dst = (w0 >> 16) & 0x1f;
        const uint32_t out_mask = hw_mask_to_tgsi((w3 >> (scalar ? 16 : 12)) & 0xf);
        const uint32_t temp_mask = hw_mask_to_tgsi((w3 >> (scalar ? 24 : 20)) & 0xf);
        const uint32_t out_index = (w3 >> 2) & 0x1ff;
        if (dst == 0x1f) {
          if (!((w3 >> 11) & 1)) error = true;
          for (int i = 0; i < 4; ++i)
            if (((out_mask >> i) & 1) && pass[i]) outputs[out_index & 31][i] = result[i];
          cc_mask = out_mask;
        } else {
          if (dst != 0xf)
            for (int i = 0; i < 4; ++i)
              if (((temp_mask >> i) & 1) && pass[i]) temps[dst][i] = result[i];
          cc_mask = temp_mask;
        }
      } else {
        const uint32_t mask = hw_mask_to_tgsi((w3 >> (scalar ? 17 : 13)) & 0xf);
        cc_mask = mask;
        const bool to_output = scalar ? ((w3 >> 12) & 1) : ((w0 >> 30) & 1);
        const uint32_t temp = scalar ? ((w3 >> 7) & 0x1f) : ((w0 >> 15) & 0x3f);
        const uint32_t out_index = (w3 >> 2) & 0x1f;
        if (to_output) {
          for (int i = 0; i < 4; ++i)
            if (((mask >> i) & 1) && pass[i]) outputs[out_index][i] = result[i];
        } else if (temp != (scalar ? 0x1fu : 0x3fu)) {
          for (int i = 0; i < 4; ++i)
            if (((mask >> i) & 1) && pass[i]) temps[temp & 31][i] = result[i];
        }
      }
      if (cup) {
        for (int i = 0; i < 4; ++i)
          if ((cc_mask >> i) & 1) cc[i] = code_of(result[i]);
      }
      if (last) return;
      ++pc;
    }
    error = true;   // no end
  }
};

// ---------------------------------------------------------------------------------------------------------------------------------

struct FragmentMachine {
  bool curie = false;
  Vec4 regs[64];
  Vec4 attributes[16];
  uint8_t cc[4] = {2, 2, 2, 2};
  bool killed = false;
  bool error = false;
  uint32_t executed = 0;
  uint32_t texture_units_used = 0;

  // A texture lookup of the model: unit u at coordinate c gives (c.x + u, 2 c.y, c.z, c.w + 10 * kind) with kind 0 TEX, 1 TXB, 2 TXL.
  static Vec4 sample(uint32_t unit, const Vec4& c, int kind) {
    Vec4 r;
    r[0] = c[0] + float(unit);
    r[1] = 2 * c[1];
    r[2] = c[2];
    r[3] = c[3] + 10.0f * float(kind);
    return r;
  }

  Vec4 read(uint32_t field, bool abs, uint32_t input, const Vec4& inline_constant) {
    const uint32_t type = field & 3;
    const uint32_t index = (field >> 2) & (curie ? 0x3f : 0x1f);
    Vec4 base;
    if (type == 0) base = regs[index];
    else if (type == 1) base = attributes[input & 15];
    else if (type == 2) base = inline_constant;
    else error = true;
    uint8_t swz[4];
    swizzle_xlow((field >> 9) & 0xff, swz);
    Vec4 r;
    for (int i = 0; i < 4; ++i) {
      float x = base[swz[i]];
      if (abs) x = fabsf(x);
      if ((field >> 17) & 1) x = -x;
      r[i] = x;
    }
    return r;
  }

  void run(const std::vector<uint32_t>& code, uint32_t limit = 10000) {
    struct Frame {
      uint32_t else_word, end_word;
    };
    std::vector<Frame> stack;
    uint32_t pc = 0;
    while (executed < limit) {
      while (!stack.empty() && (stack.back().else_word == pc || stack.back().end_word == pc)) {
        const Frame f = stack.back();
        stack.pop_back();
        if (f.else_word == pc && f.else_word != f.end_word) pc = f.end_word;
      }
      if (pc + 4 > code.size()) {
        error = true;
        return;
      }
      const uint32_t w0 = code[pc], w1 = code[pc + 1], w2 = code[pc + 2], w3 = code[pc + 3];
      ++executed;
      uint8_t cswz[4];
      swizzle_xlow((w1 >> 21) & 0xff, cswz);
      const uint8_t cond = uint8_t((w1 >> 18) & 7);
      bool pass[4];
      for (int i = 0; i < 4; ++i) pass[i] = test(cond, cc[cswz[i]]);
      const uint32_t op = (w0 >> 24) & 0x3f;
      if (curie && (w2 >> 31)) {
        if (op != 2) {
          error = true;
          return;
        }
        const uint32_t else_word = w2 & 0x7fffffff, end_word = w3 & 0x7fffffff;
        if (pass[0] || pass[1] || pass[2] || pass[3]) {
          stack.push_back({else_word, end_word});
          pc += 4;
        } else {
          pc = else_word;
          if (else_word != end_word) stack.push_back({end_word, end_word});
        }
        continue;
      }
      const bool has_const = (w1 & 3) == 2 || (w2 & 3) == 2 || (w3 & 3) == 2;
      Vec4 k;
      if (has_const) {
        if (pc + 8 > code.size()) {
          error = true;
          return;
        }
        for (int i = 0; i < 4; ++i) k[i] = bits_float(code[pc + 4 + i]);
      }
      const uint32_t input = (w0 >> 13) & 0xf;
      const Vec4 a = read(w1, (w1 >> 29) & 1, input, k);
      const Vec4 b = read(w2, (w2 >> 18) & 1, input, k);
      const Vec4 c = read(w3, (w3 >> 18) & 1, input, k);
      Vec4 r;
      bool ok = true;
      r = vector_op_common(int(op), a, b, c, &ok);
      bool write = true;
      if (!ok) {
        ok = true;
        const uint32_t unit = (w0 >> 17) & 0xf;
        switch (op) {
          case 0x00: write = false; break;
          case 0x05: for (int i = 0; i < 4; ++i) r[i] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2]; break;
          case 0x06: for (int i = 0; i < 4; ++i) r[i] = a[0] * b[0] + a[1] * b[1] + a[2] * b[2] + a[3] * b[3]; break;
          case 0x08: for (int i = 0; i < 4; ++i) r[i] = fminf(a[i], b[i]); break;
          case 0x09: for (int i = 0; i < 4; ++i) r[i] = fmaxf(a[i], b[i]); break;
          case 0x0a: for (int i = 0; i < 4; ++i) r[i] = a[i] < b[i]; break;
          case 0x0b: for (int i = 0; i < 4; ++i) r[i] = a[i] >= b[i]; break;
          case 0x0c: for (int i = 0; i < 4; ++i) r[i] = a[i] <= b[i]; break;
          case 0x0d: for (int i = 0; i < 4; ++i) r[i] = a[i] > b[i]; break;
          case 0x0e: for (int i = 0; i < 4; ++i) r[i] = a[i] != b[i]; break;
          case 0x0f: for (int i = 0; i < 4; ++i) r[i] = a[i] == b[i]; break;
          case 0x10: for (int i = 0; i < 4; ++i) r[i] = a[i] - floorf(a[i]); break;
          case 0x11: for (int i = 0; i < 4; ++i) r[i] = floorf(a[i]); break;
          case 0x12:   // KIL
            if (pass[0] || pass[1] || pass[2] || pass[3]) killed = true;
            write = false;
            break;
          case 0x17: r = sample(unit, a, 0); texture_units_used |= 1u << unit; break;
          case 0x31: r = sample(unit, a, 1); texture_units_used |= 1u << unit; break;
          case 0x2f: r = sample(unit, a, 2); texture_units_used |= 1u << unit; break;
          case 0x1a: for (int i = 0; i < 4; ++i) r[i] = 1.0f / a[0]; break;
          case 0x1b: for (int i = 0; i < 4; ++i) r[i] = 1.0f / sqrtf(a[0]); break;
          case 0x1c: for (int i = 0; i < 4; ++i) r[i] = exp2f(a[0]); break;
          case 0x1d: for (int i = 0; i < 4; ++i) r[i] = log2f(a[0]); break;
          case 0x1f: for (int i = 0; i < 4; ++i) r[i] = a[i] * b[i] + (1 - a[i]) * c[i]; break;
          case 0x22: for (int i = 0; i < 4; ++i) r[i] = cosf(a[0]); break;
          case 0x23: for (int i = 0; i < 4; ++i) r[i] = sinf(a[0]); break;
          case 0x26: for (int i = 0; i < 4; ++i) r[i] = powf(a[0], b[0]); break;
          case 0x38: for (int i = 0; i < 4; ++i) r[i] = a[0] * b[0] + a[1] * b[1]; break;
          default: ok = false; break;
        }
      }
      if (!ok) error = true;
      if ((w0 >> 31) & 1)
        for (int i = 0; i < 4; ++i) r[i] = fminf(fmaxf(r[i], 0.0f), 1.0f);
      const uint32_t mask = (w0 >> 9) & 0xf;
      const bool no_dest = curie && ((w0 >> 30) & 1);
      const uint32_t dest = (w0 >> 1) & (curie ? 0x3f : 0x1f);
      if (write && !no_dest) {
        for (int i = 0; i < 4; ++i)
          if (((mask >> i) & 1) && pass[i]) regs[dest][i] = r[i];
      }
      if ((w0 >> 8) & 1)
        for (int i = 0; i < 4; ++i)
          if ((mask >> i) & 1) cc[i] = code_of(r[i]);
      pc += has_const ? 8 : 4;
      if (w0 & 1) return;
    }
    error = true;
  }
};

}  // namespace nv30shader
