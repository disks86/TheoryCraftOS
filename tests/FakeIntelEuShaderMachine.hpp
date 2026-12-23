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

// A model of one SIMD8 EU thread of Gen8 to Gen12.5 that runs whole kernels, for the shader back end's host tests (checklist items K2
// and K3). It is written from docs/Hardware/Intel/ExecutionUnitIsa.md, not from the unit's code generator:
//   - the register file as bytes (128 registers of 32 bytes), regions and destination strides (6.1), source modifiers and saturation,
//     the types UB to F with the conversions of MOV (11.4: float to integer truncates toward zero), vector immediates V and UV (11.3);
//   - flags f0 and f1 as 32-bit registers of 16-bit subregisters, condition modifiers writing the bits of the enabled channels only,
//     predication (6.5); SEL with a predicate selects in every channel instead of disabling channels;
//   - the instructions 11.4 lists that compiled kernels use (MOV, ADD, MUL, MAD, SEL, CMP, the logic and shift instructions, FRC and the
//     roundings, PLN, MATH with the functions of 11.5, NOP, SYNC as a no-op) and the multiply rule of section 16 for parts without a
//     32x32 multiply (only the low 16 bits of source 1);
//   - structured control flow by the per-channel rules of 11.6: a channel that leaves the active set waits for an address (the IF's JIP,
//     the ELSE's UIP) and is re-enabled when execution reaches it; a branch whose level has no active channel jumps to its JIP;
//   - the messages a vertex or fragment kernel sends, decoded from the descriptor bits of 11.10.2, 11.11.2, 11.11.3 and 11.11.4: the
//     SIMD8 URB write (handles, data per slot, global offset), the render target write (binding table index, last-target bit, header
//     with the pixel mask, colours, computed depth, the null target), and a fake sampler that answers each channel with its first four
//     payload parameters, so a test sees the parameter order; EOT ends the thread whatever the predicate.
// Instructions arrive decoded (the unit's decoder and compaction expansion are tested against the document elsewhere); the model executes
// their meaning.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"

namespace fake_intel_eu_shader {

using namespace hardware::intel_eu;

struct Placed {
  uint32_t offset = 0, size = 16;
  Instruction inst;
};

struct UrbWrite {
  uint32_t handle = 0, slot = 0;
  float v[4] = {};
};
struct RtWrite {
  uint32_t bti = 0, channel = 0;
  uint32_t index = 0;   // the render target (blend state) index: header DW2 on Gen8 to Gen10, extended descriptor bits 15:12 from Gen11
  bool last = false, null_target = false;
  float rgba[4] = {}, depth = 0;
};
struct SamplerCall {
  uint32_t type = 0, bti = 0, sampler = 0, mlen = 0, simd = 0;
  bool header = false;
};

struct Machine {
  static constexpr uint32_t kRegs = 128, kRegBytes = 32, kChannels = 8, kActive = 0xFFFFFFFFu;

  explicit Machine(Generation generation, bool full_dword_multiply = true) : g(generation), full_multiply(full_dword_multiply) {
    memset(grf, 0, sizeof(grf));
  }

  Generation g;
  bool full_multiply;
  uint8_t grf[kRegs * kRegBytes];
  uint32_t flag[2] = {};
  uint32_t dispatch = 0xFF;           // the channels the thread was started with
  uint32_t wait[kChannels] = {};      // kActive, or the address a channel waits for
  bool rt_has_depth = false;          // the pipeline state says the payload carries computed depth (3DSTATE_PS)
  const char* error = nullptr;
  uint32_t executed = 0;
  bool ended = false;

  UrbWrite urb[512];
  uint32_t urb_count = 0;
  RtWrite rt[256];
  uint32_t rt_count = 0;
  uint32_t address[8] = {};   // a0 as dwords
  SamplerCall sampler[64];
  uint32_t sampler_count = 0;

  // --- register file ---
  uint32_t dword(uint32_t reg, uint32_t index) const {
    uint32_t v;
    memcpy(&v, &grf[reg * kRegBytes + index * 4], 4);
    return v;
  }
  void set_dword(uint32_t reg, uint32_t index, uint32_t v) { memcpy(&grf[reg * kRegBytes + index * 4], &v, 4); }
  float fl(uint32_t reg, uint32_t index) const {
    const uint32_t b = dword(reg, index);
    float f;
    memcpy(&f, &b, 4);
    return f;
  }
  void set_fl(uint32_t reg, uint32_t index, float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    set_dword(reg, index, b);
  }
  void set_word(uint32_t reg, uint32_t index, uint16_t v) { memcpy(&grf[reg * kRegBytes + index * 2], &v, 2); }

  // A value of one channel: a float or an integer (64 bits hold every 32-bit integer of either sign exactly).
  struct Val {
    bool is_float = false;
    float f = 0;
    int64_t i = 0;
    uint32_t raw = 0;   // the bits as read (for raw moves and logic)
  };

  static uint32_t size_of(Type t) {
    switch (t) {
      case Type::UB: case Type::B: return 1;
      case Type::UW: case Type::W: case Type::V: case Type::UV: return 2;
      case Type::UD: case Type::D: case Type::F: return 4;
      default: return 0;
    }
  }
  static bool is_float_type(Type t) { return t == Type::F; }

  bool fail(const char* why) {
    if (!error) error = why;
    return false;
  }

  bool flag_bit(uint8_t nr, uint8_t subnr, uint32_t c) const { return (flag[nr & 1] >> (subnr * 16u + c)) & 1u; }
  void set_flag_bit(uint8_t nr, uint8_t subnr, uint32_t c, bool v) {
    const uint32_t bit = 1u << (subnr * 16u + c);
    flag[nr & 1] = v ? (flag[nr & 1] | bit) : (flag[nr & 1] & ~bit);
  }

  Val from_bits(Type t, uint32_t bits) const {
    Val v;
    v.raw = bits;
    switch (t) {
      case Type::F: v.is_float = true; memcpy(&v.f, &bits, 4); break;
      case Type::D: v.i = int32_t(bits); break;
      case Type::UD: v.i = bits; break;
      case Type::W: v.i = int16_t(bits); break;
      case Type::UW: v.i = uint16_t(bits); break;
      case Type::B: v.i = int8_t(bits); break;
      case Type::UB: v.i = uint8_t(bits); break;
      default: break;
    }
    return v;
  }

  bool read_bytes(uint32_t at, uint32_t size, uint32_t& bits) const {
    if (at + size > sizeof(grf)) return false;
    bits = 0;
    memcpy(&bits, &grf[at], size);
    return true;
  }

  // Source operand, channel c.
  bool read(const Operand& o, uint32_t c, Val& out) {
    uint32_t bits = 0;
    Type t = o.type;
    if (o.file == RegFile::Immediate) {
      if (t == Type::V || t == Type::UV) {
        const uint32_t nib = (uint32_t(o.imm) >> ((c % 8) * 4)) & 0xF;
        out = Val{};
        out.i = t == Type::V ? int64_t(int8_t(nib << 4) >> 4) : int64_t(nib);
        out.raw = uint32_t(out.i);
        return true;
      }
      bits = uint32_t(o.imm);
      if (size_of(t) == 2) bits &= 0xFFFF;
    } else if (o.file == RegFile::Arf) {
      if (o.nr == arf::kNull) bits = 0;
      else if ((o.nr & 0xF0) == arf::kFlag0) {
        const uint32_t f = flag[o.nr & 1];
        bits = size_of(t) == 2 ? ((f >> (o.subnr * 8u)) & 0xFFFFu) : f;
      } else return fail("an ARF source the model does not have");
    } else if (o.file == RegFile::Grf) {
      if (o.indirect) return fail("indirect source");
      const uint32_t size = size_of(t);
      const uint32_t w = o.region.width ? o.region.width : 1u;
      const uint32_t at = o.nr * kRegBytes + o.subnr + ((c / w) * o.region.vstride + (c % w) * o.region.hstride) * size;
      if (!size || !read_bytes(at, size, bits)) return fail("source outside the register file");
    } else {
      return fail("a register file the model does not have");
    }
    out = from_bits(t, bits);
    if (o.abs) {
      if (out.is_float) out.f = fabsf(out.f);
      else out.i = out.i < 0 ? -out.i : out.i;
    }
    if (o.negate) {
      if (out.is_float) out.f = -out.f;
      else out.i = -out.i;
    }
    if (o.abs || o.negate) out.raw = out.is_float ? bits_of(out.f) : uint32_t(out.i);
    return true;
  }
  static uint32_t bits_of(float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    return b;
  }

  // The value converted to the destination type (11.4: float to integer truncates toward zero), with saturation of floats.
  bool write(const Operand& d, uint32_t c, Val v, bool saturate) {
    if (d.file == RegFile::Arf && d.nr == arf::kNull) return true;
    const Type t = d.type;
    uint32_t bits;
    if (is_float_type(t)) {
      float f = v.is_float ? v.f : float(v.i);
      if (saturate) f = (f > 0.0f) ? (f < 1.0f ? f : 1.0f) : 0.0f;
      bits = bits_of(f);
    } else {
      int64_t i = v.is_float ? int64_t(truncf(v.f)) : v.i;
      bits = uint32_t(i);
    }
    if (d.file == RegFile::Arf && (d.nr & 0xF0) == arf::kFlag0) {
      if (size_of(t) != 2 || c != 0) return fail("flag destination other than one word");
      uint32_t& f = flag[d.nr & 1];
      const uint32_t shift = d.subnr * 8u;
      f = (f & ~(0xFFFFu << shift)) | ((bits & 0xFFFFu) << shift);
      return true;
    }
    if (d.file == RegFile::Arf && d.nr == arf::kAddress) {
      // a0: dword subregisters only (the register extended descriptor of a SENDS).
      if (size_of(t) != 4 || (d.subnr & 3u) != 0 || c != 0) return fail("an address register write other than one dword");
      address[(d.subnr / 4u) & 7u] = bits;
      return true;
    }
    if (d.file != RegFile::Grf || d.indirect) return fail("a destination the model does not have");
    const uint32_t size = size_of(t);
    const uint32_t at = d.nr * kRegBytes + d.subnr + c * (d.hstride ? d.hstride : 1u) * size;
    if (!size || at + size > sizeof(grf)) return fail("destination outside the register file");
    memcpy(&grf[at], &bits, size);
    return true;
  }

  static bool test(uint8_t cond, const Val& v) {
    const bool z = v.is_float ? v.f == 0.0f : v.i == 0;
    const bool neg = v.is_float ? v.f < 0.0f : v.i < 0;
    const bool nan = v.is_float && v.f != v.f;
    switch (cond) {
      case 1: return z;
      case 2: return !z;
      case 3: return !z && !neg && !nan;
      case 4: return !neg && !nan;
      case 5: return neg;
      case 6: return neg || z;
      default: return false;
    }
  }
  static bool compare(uint8_t cond, const Val& a, const Val& b) {
    if (a.is_float || b.is_float) {
      const float x = a.is_float ? a.f : float(a.i), y = b.is_float ? b.f : float(b.i);
      switch (cond) {
        case 1: return x == y;
        case 2: return x != y;
        case 3: return x > y;
        case 4: return x >= y;
        case 5: return x < y;
        case 6: return x <= y;
        default: return false;
      }
    }
    switch (cond) {
      case 1: return a.i == b.i;
      case 2: return a.i != b.i;
      case 3: return a.i > b.i;
      case 4: return a.i >= b.i;
      case 5: return a.i < b.i;
      case 6: return a.i <= b.i;
      default: return false;
    }
  }
  static Val fval(float f) {
    Val v;
    v.is_float = true;
    v.f = f;
    v.raw = bits_of(f);
    return v;
  }
  static Val ival(int64_t i) {
    Val v;
    v.i = i;
    v.raw = uint32_t(i);
    return v;
  }

  bool active(uint32_t c) const { return ((dispatch >> c) & 1u) && wait[c] == kActive; }

  // Align1 three-source operands (Gen11 on) carry a vertical and a horizontal stride but no width (source 2 only a horizontal stride).
  // The model takes the width they imply: vstride / hstride rows, a scalar per row when hstride is 0, one row of the execution size
  // when vstride is 0 or absent. (An assumption of this model, recorded in the status file.)
  Operand three_source_region(const Operand& o, uint32_t index, uint32_t n) const {
    if (g < Generation::Gen11 || o.file != RegFile::Grf) return o;
    Operand r = o;
    if (index == 2 || r.region.vstride == 0) r.region.width = static_cast<uint8_t>(r.region.hstride ? n : 1);
    else r.region.width = static_cast<uint8_t>(r.region.hstride ? r.region.vstride / r.region.hstride : 1);
    if (index == 2) r.region.vstride = static_cast<uint8_t>(r.region.hstride * n);
    if (r.region.width == 0) r.region.width = 1;
    return r;
  }

  // --- one ALU instruction ---
  bool alu(const Instruction& in) {
    const uint32_t n = in.exec_size;
    if (n != 1 && n != 8) return fail("an execution size other than 1 or 8");
    for (uint32_t c = 0; c < n; ++c) {
      bool en = in.no_mask || active(c);
      const bool pred = in.pred_control ? (flag_bit(in.flag_nr, in.flag_subnr, c) != in.pred_inv) : true;
      if (in.op != Mnemonic::Sel) en = en && pred;
      if (!en) continue;
      Val a, b, x, r;
      if (!read(in.op == Mnemonic::Mad ? three_source_region(in.src[0], 0, n) : in.src[0], c, a)) return false;
      const bool two = in.op != Mnemonic::Mov && in.op != Mnemonic::Not && in.op != Mnemonic::Frc && in.op != Mnemonic::Rndd &&
                       in.op != Mnemonic::Rndu && in.op != Mnemonic::Rnde && in.op != Mnemonic::Rndz &&
                       !(in.op == Mnemonic::Math && in.src[1].file == RegFile::Arf && in.src[1].nr == arf::kNull);
      if (two && in.op != Mnemonic::Pln && !read(in.op == Mnemonic::Mad ? three_source_region(in.src[1], 1, n) : in.src[1], c, b)) return false;
      if (in.op == Mnemonic::Mad && !read(three_source_region(in.src[2], 2, n), c, x)) return false;
      const bool fl_exec = a.is_float || (two && b.is_float) || (in.op == Mnemonic::Mad && x.is_float) || in.op == Mnemonic::Pln;
      const auto F = [](const Val& v) { return v.is_float ? v.f : float(v.i); };
      bool cond_result = false, cond_set = false;
      switch (in.op) {
        case Mnemonic::Mov: r = a; break;
        case Mnemonic::Add: r = fl_exec ? fval(F(a) + F(b)) : ival(a.i + b.i); break;
        case Mnemonic::Mul:
          if (fl_exec) r = fval(F(a) * F(b));
          else {
            int64_t bb = b.i;
            if (!full_multiply && size_of(in.src[0].type) == 4 && size_of(in.src[1].type) == 4)
              bb = (in.src[1].type == Type::D) ? int64_t(int16_t(b.raw)) : int64_t(uint16_t(b.raw));
            r = ival(int64_t(uint64_t(a.i) * uint64_t(bb)));
          }
          break;
        case Mnemonic::Mad: r = fval(F(a) + F(b) * F(x)); break;
        case Mnemonic::Sel:
          if (in.pred_control) r = pred ? a : b;
          else r = compare(in.cond_modifier, a, b) ? a : b;
          break;
        case Mnemonic::Cmp:
          cond_result = compare(in.cond_modifier, a, b);
          cond_set = true;
          r = ival(cond_result ? 0xFFFFFFFFll : 0);
          if (in.dst.type == Type::D) r = ival(cond_result ? -1 : 0);
          break;
        case Mnemonic::And: r = ival(a.raw & b.raw); break;
        case Mnemonic::Or: r = ival(a.raw | b.raw); break;
        case Mnemonic::Xor: r = ival(a.raw ^ b.raw); break;
        case Mnemonic::Not: r = ival(~a.raw); break;
        case Mnemonic::Shl: r = ival(uint32_t(a.raw << (b.raw & 31u))); break;
        case Mnemonic::Shr: r = ival(uint32_t(a.raw >> (b.raw & 31u))); break;
        case Mnemonic::Asr: r = ival(int32_t(a.raw) >> (b.raw & 31u)); break;
        case Mnemonic::Frc: r = fval(F(a) - floorf(F(a))); break;
        case Mnemonic::Rndd: r = fval(floorf(F(a))); break;
        case Mnemonic::Rndu: r = fval(ceilf(F(a))); break;
        case Mnemonic::Rnde: r = fval(rintf(F(a))); break;
        case Mnemonic::Rndz: r = fval(truncf(F(a))); break;
        case Mnemonic::Pln: {
          // p, q, r = components 0, 1, 3 of the scalar source 0; u, v from registers n and n + 1 of source 1.
          const uint32_t base = in.src[0].nr * kRegBytes + in.src[0].subnr;
          float p, q, k;
          memcpy(&p, &grf[base], 4);
          memcpy(&q, &grf[base + 4], 4);
          memcpy(&k, &grf[base + 12], 4);
          const float u = fl(in.src[1].nr, c), v = fl(in.src[1].nr + 1, c);
          r = fval(p * u + q * v + k);
          break;
        }
        case Mnemonic::Math: {
          const float s = F(a), t = two ? F(b) : 0.0f;
          switch (in.math_function) {
            case 1: r = fval(1.0f / s); break;
            case 2: r = fval(log2f(s)); break;
            case 3: r = fval(exp2f(s)); break;
            case 4: r = fval(sqrtf(s)); break;
            case 5: r = fval(1.0f / sqrtf(s)); break;
            case 6: r = fval(sinf(s)); break;
            case 7: r = fval(cosf(s)); break;
            case 9: r = fval(s / t); break;
            case 10: r = fval(powf(s, t)); break;
            default: return fail("a MATH function the model does not have");
          }
          break;
        }
        default: return fail("an instruction the model does not have");
      }
      if (!write(in.dst, c, r, in.saturate)) return false;
      if (in.cond_modifier && in.op != Mnemonic::Sel && in.op != Mnemonic::Math) {
        if (!cond_set) {
          // The result as converted to the destination type is tested (6.5).
          Val t = r;
          if (!is_float_type(in.dst.type) && r.is_float) t = ival(int64_t(truncf(r.f)));
          if (in.dst.file == RegFile::Arf && in.dst.nr == arf::kNull && !is_float_type(in.dst.type) && !r.is_float) t = ival(int64_t(int32_t(r.raw)));
          cond_result = test(in.cond_modifier, t);
        }
        set_flag_bit(in.flag_nr, in.flag_subnr, c, cond_result);
      }
    }
    return true;
  }

  // --- messages ---
  bool payload_dword(const Instruction& in, uint32_t mlen, uint32_t ex_mlen, uint32_t index, uint32_t ch, uint32_t& out) const {
    if (index < mlen) {
      out = dword(in.src[0].nr + index, ch);
      return true;
    }
    if (index < mlen + ex_mlen && in.src[1].file == RegFile::Grf) {
      out = dword(in.src[1].nr + (index - mlen), ch);
      return true;
    }
    return false;
  }
  bool send(const Instruction& in) {
    const uint32_t desc = in.send.desc;
    // A register extended descriptor (SENDS on Gen9 to Gen11, 11.10.3): the SFID is its bits 3:0 there.
    const uint32_t ex_desc = in.send.ex_desc_is_reg ? address[(in.send.ex_desc_subnr / 4u) & 7u] : in.send.ex_desc;
    const uint32_t sfid = in.send.ex_desc_is_reg && g < Generation::Gen12 ? (ex_desc & 0xFu) : in.send.sfid;
    const uint32_t mlen = (desc >> 25) & 0xF, rlen = (desc >> 20) & 0x1F;
    const bool header = (desc >> 19) & 1u;
    const uint32_t ex_mlen = (in.op == Mnemonic::Sends || in.op == Mnemonic::Sendsc || (in.src[1].file == RegFile::Grf)) ? ((ex_desc >> 6) & 0xF) : 0u;
    uint32_t enabled = 0;
    for (uint32_t c = 0; c < kChannels; ++c) {
      bool en = in.no_mask || active(c);
      if (in.pred_control) en = en && (flag_bit(in.flag_nr, in.flag_subnr, c) != in.pred_inv);
      if (en) enabled |= 1u << c;
    }
    switch (sfid) {
      case 6: {   // URB, SIMD8 write
        if ((desc & 0xF) != 7) return fail("a URB message other than the SIMD8 write");
        if ((desc >> 15) & 5u) return fail("URB channel masks or per-slot offsets");
        const uint32_t offset = (desc >> 4) & 0x7FF;
        const uint32_t slots = (mlen + ex_mlen - 1) / 4;
        for (uint32_t c = 0; c < kChannels; ++c) {
          if (!((enabled >> c) & 1u)) continue;
          for (uint32_t s = 0; s < slots; ++s) {
            if (urb_count >= 512) return fail("too many URB slots");
            UrbWrite& w = urb[urb_count++];
            uint32_t h = 0;
            if (!payload_dword(in, mlen, ex_mlen, 0, c, h)) return fail("URB payload");
            w.handle = h;
            w.slot = offset + s;
            for (uint32_t k = 0; k < 4; ++k) {
              uint32_t bits = 0;
              if (!payload_dword(in, mlen, ex_mlen, 1 + 4 * s + k, c, bits)) return fail("URB payload");
              memcpy(&w.v[k], &bits, 4);
            }
          }
        }
        break;
      }
      case 5: {   // render target write
        if (((desc >> 14) & 0xF) != 12) return fail("a render cache message other than the render target write");
        if (((desc >> 8) & 7u) != 4) return fail("a render target write other than SIMD8 single source");
        const uint32_t bti = desc & 0xFF;
        const bool last = (desc >> 12) & 1u;
        // The null render target: extended descriptor bit 20 from Gen9, instruction bit 80 (source 0's region <8;8,1>) on Gen8.
        const bool null_target = g >= Generation::Gen9 ? ((ex_desc >> 20) & 1u) != 0
                                                       : (in.src[0].region.hstride == 1 && in.src[0].region.width == 8);
        uint32_t pixels = enabled;
        uint32_t at = 0;
        uint32_t index = g >= Generation::Gen11 ? (ex_desc >> 12) & 0xFu : 0u;
        if (header) {
          if (g >= Generation::Gen11) return fail("a render target write header from Gen11");
          uint32_t dw15 = 0, dw2 = 0;
          if (!payload_dword(in, mlen, ex_mlen, 1, 7, dw15) || !payload_dword(in, mlen, ex_mlen, 0, 2, dw2)) return fail("render target header");
          pixels &= dw15 & 0xFFFFu;
          index = dw2;
          at = 2;
        }
        for (uint32_t c = 0; c < kChannels; ++c) {
          if (!((pixels >> c) & 1u)) continue;
          if (rt_count >= 256) return fail("too many render target writes");
          RtWrite& w = rt[rt_count++];
          w.bti = bti;
          w.index = index;
          w.channel = c;
          w.last = last;
          w.null_target = null_target;
          for (uint32_t k = 0; k < 4; ++k) {
            uint32_t bits = 0;
            if (!payload_dword(in, mlen, ex_mlen, at + k, c, bits)) return fail("render target payload");
            memcpy(&w.rgba[k], &bits, 4);
          }
          if (rt_has_depth) {
            uint32_t bits = 0;
            if (!payload_dword(in, mlen, ex_mlen, at + 4, c, bits)) return fail("render target depth");
            memcpy(&w.depth, &bits, 4);
          }
        }
        if (mlen + ex_mlen != at + 4 + (rt_has_depth ? 1u : 0u)) return fail("render target message length");
        break;
      }
      case 2: {   // sampler: the fake answers R, G, B, A = the first four parameters
        if (sampler_count >= 64) return fail("too many sampler messages");
        SamplerCall& call = sampler[sampler_count++];
        call.bti = desc & 0xFF;
        call.sampler = (desc >> 8) & 0xF;
        call.type = (desc >> 12) & 0x1F;
        call.simd = (desc >> 17) & 3u;
        call.header = header;
        call.mlen = mlen + ex_mlen;
        if (call.simd != 1 || rlen != 4) return fail("a sampler message other than SIMD8 with four vectors");
        if (in.dst.file != RegFile::Grf) return fail("sampler response");
        const uint32_t first = header ? 1u : 0u;
        for (uint32_t c = 0; c < kChannels; ++c) {
          if (!((enabled >> c) & 1u)) continue;
          for (uint32_t k = 0; k < 4; ++k) {
            uint32_t bits = 0;
            if (!payload_dword(in, mlen, ex_mlen, first + k, c, bits)) bits = 0;
            set_dword(in.dst.nr + k, c, bits);
          }
        }
        break;
      }
      default:
        return fail("a shared function the model does not have");
    }
    if (in.send.eot) ended = true;
    return true;
  }

  // --- the thread ---
  bool run(const Placed* program, uint32_t count, uint32_t limit = 100000) {
    for (uint32_t& w : wait) w = kActive;
    uint32_t ip = 0;
    while (!ended) {
      if (++executed > limit) return fail("the kernel does not end");
      const Placed* p = nullptr;
      for (uint32_t i = 0; i < count; ++i)
        if (program[i].offset == ip) p = &program[i];
      if (!p) return fail("execution left the kernel");
      for (uint32_t c = 0; c < kChannels; ++c)
        if (wait[c] == ip) wait[c] = kActive;
      const Instruction& in = p->inst;
      uint32_t next = ip + p->size;
      bool any = false;
      switch (in.op) {
        case Mnemonic::Nop: case Mnemonic::Sync: break;
        case Mnemonic::If:
          for (uint32_t c = 0; c < kChannels; ++c) {
            if (!active(c)) continue;
            const bool pred = in.pred_control ? (flag_bit(in.flag_nr, in.flag_subnr, c) != in.pred_inv) : true;
            if (!pred) wait[c] = ip + uint32_t(in.jip);
            else any = true;
          }
          if (!any) next = ip + uint32_t(in.jip);
          break;
        case Mnemonic::Else: {
          // The channels of the then-block wait for the UIP (the ENDIF); the IF's failing channels, waiting for the instruction after
          // the ELSE, become active there. With none of them the ELSE jumps to its JIP.
          for (uint32_t c = 0; c < kChannels; ++c)
            if (active(c)) wait[c] = ip + uint32_t(in.uip);
          for (uint32_t c = 0; c < kChannels; ++c) any = any || (((dispatch >> c) & 1u) && wait[c] == next);
          if (!any) next = ip + uint32_t(in.jip);
          break;
        }
        case Mnemonic::Endif:
          for (uint32_t c = 0; c < kChannels; ++c) any = any || active(c);
          if (!any) next = ip + uint32_t(in.jip);
          break;
        case Mnemonic::Send: case Mnemonic::Sendc: case Mnemonic::Sends: case Mnemonic::Sendsc:
          if (!send(in)) return false;
          break;
        default:
          if (!alu(in)) return false;
          break;
      }
      if (error) return false;
      ip = next;
    }
    for (uint32_t c = 0; c < kChannels; ++c)
      if (((dispatch >> c) & 1u) && wait[c] != kActive) return fail("a channel was still disabled at the end of the thread");
    return true;
  }
};

}  // namespace fake_intel_eu_shader
