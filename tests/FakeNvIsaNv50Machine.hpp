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

// A model of one NV50 thread running a placed program (the Nv50Listed list of Nv50ProgramBuilder::finish): the GPRs (16-bit halves for the
// U16 multiplies), the four condition registers as the last result written to them, a[] / v[] inputs, o[] outputs, c[] constants, and
// flow through the resolved code addresses: BRA, CALL / RET with a return stack (so the PRERET emulation is exercised end to end), PRERET
// (a pushed return address), JOINAT and the join bit (no effect for one thread), DISCARD and the exit bit.
//
// Its semantics are the test's: TEX writes (first coordinate + texture, second coordinate (an integer layer as a float for an array
// texture), lod or bias, coordinate count) the way FakeNvIsaIrMachine.hpp does; a perspective INTERP gives v[] times v[position w]
// times source 1 (the hardware's interpolation of the attribute over w followed by the multiply); PRESIN and PREEX2 pass the value through
// and SIN / COS / EX2 take radians and the exponent.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Program.hpp"

namespace fakenvisa {

using namespace hardware::nv_isa;

struct Nv50Machine {
  const std::vector<Nv50Listed>& code;
  uint32_t regs[128] = {};
  uint32_t flags[4] = {};          // the value whose flags $c holds
  uint32_t inputs[128] = {};       // a[] / v[], by word
  uint32_t constants[16][256] = {};
  uint32_t outputs[128] = {};
  bool output_mask[128] = {};
  uint32_t position_w = 0;         // v[] byte address of the position w (fragment)
  uint32_t array_textures = 0;     // textures whose last coordinate is an integer layer
  bool killed = false;
  uint32_t executed = 0;
  uint32_t max_steps = 100000;
  const char* error = nullptr;
  std::vector<uint32_t> stack;     // return addresses (CALL, PRERET)

  explicit Nv50Machine(const std::vector<Nv50Listed>& c) : code(c) {}

  static float f(uint32_t b) { float v; memcpy(&v, &b, 4); return v; }
  static uint32_t u(float v) { uint32_t b; memcpy(&b, &v, 4); return b; }

  uint32_t half(uint8_t field) const { return (field & 1) != 0 ? regs[(field >> 1) & 127] >> 16 : regs[(field >> 1) & 127] & 0xffffu; }

  uint32_t source(const Nv50Operand& o, bool float_mods, bool integer_neg = false) const {
    uint32_t v = 0;
    switch (o.file) {
      case Nv50File::Gpr: v = regs[o.reg & 127]; break;
      case Nv50File::Immediate: v = o.imm; break;
      case Nv50File::Const: v = constants[o.buffer & 15][(static_cast<uint32_t>(o.offset) / 4) & 255]; break;
      case Nv50File::Input: v = inputs[(static_cast<uint32_t>(o.offset) / 4) & 127]; break;
      default: v = 0xdeadbeef; break;
    }
    if (o.invert) v = ~v;
    if (float_mods) {
      if (o.abs) v &= 0x7fffffffu;
      if (o.neg) v ^= 0x80000000u;
    } else {
      if (o.abs) v = static_cast<int32_t>(v) < 0 ? 0u - v : v;
      if (o.neg && integer_neg) v = 0u - v;
    }
    return v;
  }
  void write(const Nv50Operand& d, uint32_t v) {
    if (d.file == Nv50File::Gpr && d.reg < 127) regs[d.reg] = v;
    if (d.file == Nv50File::Output) {
      outputs[(static_cast<uint32_t>(d.offset) / 4) & 127] = v;
      output_mask[(static_cast<uint32_t>(d.offset) / 4) & 127] = true;
    }
  }
  bool holds(const Nv50Guard& g) const {
    const uint32_t v = flags[g.reg & 3];
    switch (g.cond) {
      case Nv50Condition::Tr: return true;
      case Nv50Condition::Fl: return false;
      case Nv50Condition::Eq: return v == 0;
      case Nv50Condition::Ne: return v != 0;
      default: return false;
    }
  }
  static bool is_float(Nv50Type t) { return t == Nv50Type::F32; }
  static bool compare(Nv50Condition c, Nv50Type t, uint32_t a, uint32_t b) {
    if (t == Nv50Type::F32) {
      const float x = f(a), y = f(b);
      const bool unordered = isnan(x) || isnan(y);
      switch (c) {
        case Nv50Condition::Lt: return x < y;
        case Nv50Condition::Eq: return x == y;
        case Nv50Condition::Le: return x <= y;
        case Nv50Condition::Gt: return x > y;
        case Nv50Condition::Ne: return !unordered && x != y;
        case Nv50Condition::Ge: return x >= y;
        case Nv50Condition::Neu: return unordered || x != y;
        default: return false;
      }
    }
    if (t == Nv50Type::S32) {
      const int32_t x = static_cast<int32_t>(a), y = static_cast<int32_t>(b);
      switch (c) {
        case Nv50Condition::Lt: return x < y;
        case Nv50Condition::Eq: return x == y;
        case Nv50Condition::Le: return x <= y;
        case Nv50Condition::Gt: return x > y;
        case Nv50Condition::Ne: return x != y;
        case Nv50Condition::Ge: return x >= y;
        default: return false;
      }
    }
    switch (c) {
      case Nv50Condition::Lt: return a < b;
      case Nv50Condition::Eq: return a == b;
      case Nv50Condition::Le: return a <= b;
      case Nv50Condition::Gt: return a > b;
      case Nv50Condition::Ne: return a != b;
      case Nv50Condition::Ge: return a >= b;
      default: return false;
    }
  }
  static uint32_t saturate(uint32_t bits) {
    const float v = f(bits);
    if (!(v > 0.0f)) return 0;
    if (v > 1.0f) return u(1.0f);
    return bits;
  }
  static uint32_t f2i(float v, bool is_signed) {
    if (isnan(v)) return 0;
    if (is_signed) {
      if (v >= 2147483648.0f) return 0x7fffffffu;
      if (v <= -2147483648.0f) return 0x80000000u;
      return static_cast<uint32_t>(static_cast<int32_t>(v));
    }
    if (v >= 4294967296.0f) return 0xffffffffu;
    if (v <= 0.0f) return 0;
    return static_cast<uint32_t>(v);
  }

  int64_t index_of(uint32_t offset) const {
    for (size_t k = 0; k < code.size(); ++k)
      if (code[k].offset == offset) return static_cast<int64_t>(k);
    return -1;
  }

  bool run() {
    size_t k = 0;
    while (k < code.size()) {
      if (++executed > max_steps) return error = "too many steps", false;
      const Nv50Listed& l = code[k];
      const Nv50Instr& i = l.instr;
      size_t next = k + 1;
      bool jumped = false;
      if (holds(i.guard)) {
        uint32_t r = 0;
        bool has = true;
        const bool fl = is_float(i.dtype);
        switch (i.op) {
          case Nv50Op::Mov:
          case Nv50Op::Ld:
            r = source(i.src[0], false);
            break;
          case Nv50Op::Cvt: {
            if (i.stype == Nv50Type::F32 && i.dtype == Nv50Type::F32) {
              float v = f(source(i.src[0], true));
              switch (i.rnd) {
                case Nv50Round::NI: v = nearbyintf(v); break;
                case Nv50Round::MI: v = floorf(v); break;
                case Nv50Round::PI: v = ceilf(v); break;
                case Nv50Round::ZI: v = truncf(v); break;
                default: break;
              }
              r = u(v);
            } else if (i.stype == Nv50Type::F32) {
              r = f2i(f(source(i.src[0], true)), i.dtype == Nv50Type::S32);
            } else if (i.dtype == Nv50Type::F32) {
              const uint32_t v = source(i.src[0], false);
              r = i.stype == Nv50Type::S32 ? u(static_cast<float>(static_cast<int32_t>(v))) : u(static_cast<float>(v));
            } else {
              r = source(i.src[0], false, true);
            }
            if (i.sat) r = saturate(r);
            has = true;
            break;
          }
          case Nv50Op::Add:
            if (fl) r = u(f(source(i.src[0], true)) + f(source(i.src[1], true)));
            else r = source(i.src[0], false, true) + source(i.src[1], false, true);
            if (i.sat) r = saturate(r);
            break;
          case Nv50Op::Mul:
          case Nv50Op::Mad:
            if (i.stype == Nv50Type::U16) {
              r = half(i.src[0].reg) * half(i.src[1].reg) + (i.op == Nv50Op::Mad ? source(i.src[2], false) : 0u);
            } else {
              float v = f(source(i.src[0], true)) * f(source(i.src[1], true));
              if (i.op == Nv50Op::Mad) v += f(source(i.src[2], true));
              r = u(v);
              if (i.sat) r = saturate(r);
            }
            break;
          case Nv50Op::Min:
          case Nv50Op::Max: {
            const uint32_t a = source(i.src[0], fl), b = source(i.src[1], fl);
            const bool min = i.op == Nv50Op::Min;
            if (fl) r = u(min ? fminf(f(a), f(b)) : fmaxf(f(a), f(b)));
            else r = compare(Nv50Condition::Lt, i.dtype, a, b) == min ? a : b;
            break;
          }
          case Nv50Op::Set: {
            const bool sf = is_float(i.stype);
            r = compare(i.cond, i.stype, source(i.src[0], sf), source(i.src[1], sf)) ? 0xffffffffu : 0u;
            if (i.flags_write) flags[i.flags_reg & 3] = r;
            break;
          }
          case Nv50Op::PreSin:
          case Nv50Op::PreEx2:
            r = source(i.src[0], true);
            break;
          case Nv50Op::Sfn: {
            const float v = f(source(i.src[0], true));
            switch (i.sfn) {
              case Nv50Sfn::Rcp: r = u(1.0f / v); break;
              case Nv50Sfn::Rsq: r = u(1.0f / sqrtf(v)); break;
              case Nv50Sfn::Lg2: r = u(log2f(v)); break;
              case Nv50Sfn::Sin: r = u(sinf(v)); break;
              case Nv50Sfn::Cos: r = u(cosf(v)); break;
              case Nv50Sfn::Ex2: r = u(exp2f(v)); break;
            }
            if (i.sat) r = saturate(r);
            break;
          }
          case Nv50Op::Not: r = ~source(i.src[0], false); break;
          case Nv50Op::And: r = source(i.src[0], false) & source(i.src[1], false); break;
          case Nv50Op::Or: r = source(i.src[0], false) | source(i.src[1], false); break;
          case Nv50Op::Xor: r = source(i.src[0], false) ^ source(i.src[1], false); break;
          case Nv50Op::Shl:
          case Nv50Op::Shr: {
            const uint32_t a = source(i.src[0], false), n = source(i.src[1], false);
            if (n >= 32) r = i.op == Nv50Op::Shr && i.dtype == Nv50Type::S32 && static_cast<int32_t>(a) < 0 ? 0xffffffffu : 0u;
            else if (i.op == Nv50Op::Shl) r = a << n;
            else r = i.dtype == Nv50Type::S32 ? static_cast<uint32_t>(static_cast<int32_t>(a) >> n) : a >> n;
            break;
          }
          case Nv50Op::Interp:
            r = source(i.src[0], false);
            if (i.interp == Nv50InterpMode::Perspective) r = u(f(r) * f(inputs[(position_w / 4) & 127]) * f(source(i.src[1], true)));
            break;
          case Nv50Op::Tex: {
            const uint8_t d = i.dst.reg;
            const bool lod = i.tex_op != Nv50TexOp::Tex;
            const uint32_t n = i.coordinates - (lod ? 1u : 0u);
            float c1 = n > 1 ? f(regs[(d + 1) & 127]) : 0.0f;
            if (((array_textures >> (i.texture & 31)) & 1) != 0 && n == 2) c1 = static_cast<float>(regs[(d + 1) & 127]);
            const float level = lod ? f(regs[(d + n) & 127]) : 0.0f;
            const float c0 = f(regs[d & 127]);
            regs[d & 127] = u(c0 + static_cast<float>(i.texture));
            regs[(d + 1) & 127] = u(c1);
            regs[(d + 2) & 127] = u(level);
            regs[(d + 3) & 127] = u(static_cast<float>(n));
            has = false;
            break;
          }
          case Nv50Op::Discard:
            killed = true;
            return true;
          case Nv50Op::Bra:
          case Nv50Op::Call:
          case Nv50Op::PreRet: {
            const int64_t t = index_of(i.target);
            if (t < 0) return error = "a branch to no instruction", false;
            if (i.op == Nv50Op::PreRet) {
              stack.push_back(i.target);
            } else {
              if (i.op == Nv50Op::Call) stack.push_back(l.offset + (l.long_form ? 8u : 4u));
              next = static_cast<size_t>(t);
              jumped = true;
            }
            has = false;
            break;
          }
          case Nv50Op::Ret: {
            if (stack.empty()) return error = "RET with an empty stack", false;
            const int64_t t = index_of(stack.back());
            stack.pop_back();
            if (t < 0) return error = "a return to no instruction", false;
            next = static_cast<size_t>(t);
            jumped = true;
            has = false;
            break;
          }
          case Nv50Op::JoinAt:
          case Nv50Op::Nop:
          case Nv50Op::Exit:
            has = false;
            break;
          default:
            return error = "an operation the model does not run", false;
        }
        if (has) write(i.dst, r);
      }
      if ((l.exit_bit || i.op == Nv50Op::Exit) && !jumped) return true;
      k = next;
    }
    return error = "ran past the end", false;
  }
};

}  // namespace fakenvisa
