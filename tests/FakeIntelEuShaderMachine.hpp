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

// A model of one SIMD8, SIMD16 or SIMD32 EU thread of Gen4 to Xe3P that runs whole kernels, for the shader back end's host tests
// (checklist items K2 and K3). It is written from docs/Hardware/Intel/ExecutionUnitIsa.md, not from the unit's code generator:
//   - Gen6 to Gen9 Align16 operands (6.2): a vector of four elements per 4 channels, the source swizzle and vertical stride (0 replicates one
//     vector, 4 steps to the next), 16-byte subregisters, the destination write mask; the dot products DP2, DP3 and DP4 (11.4) over each
//     vector; the message registers m0 to m15 of Gen6 (3.2) as SEND payloads and MOV destinations; Gen6 compression control (5.5:
//     "second half" is the instruction's channels 8 to 15) and Gen6 jump counts (11.6.1: the ELSE's single count is both its jump and
//     the join point);
//   - Gen4, G45 and Gen5 (K2d): the message registers as payloads, named by the SEND's base MRF, with the implied move of a GRF source 0
//     into m(base) (11.10.1); the descriptor lengths in bits 23:20 / 19:16 on Gen4 and G45 (Encoding companion) with the header implied;
//     the mask stacks of 11.6.2 (IF pushes, IFF pops again when no channel passes, ELSE inverts against the top or pops and jumps past
//     the ENDIF, ENDIF pops; all three must have mask control disabled); the math shared function (SFID 1, 11.5); SEL without a condition
//     modifier; RNDZ and RNDE as the round-down result with the "R" condition (6.5) flagging the channels that need the follow-up
//     ADD of 1.0 (the document gives the increment, not the pre-increment value: the model assumes round-down, a gap in the status file);
//     the URB block write without the even-count rule and with a header that must be a copy of r0; the scratch OWord blocks of the data
//     port (read SFID 4, write SFID 5, offset in bytes, the write commit); the Gen4 sampler, whose width is the SEND's execution size
//     (its message type field has no SIMD mode: an assumption of the model);
//   - every channel reads its sources before any channel writes (an instruction reads the whole source region first), so a swizzle that
//     reads a component the same instruction writes sees the old value;
//   - the register file as bytes (128 registers of 32 bytes; 64 bytes from Xe2, 256 registers from Xe3), regions and destination strides (6.1), with the rule that an
//     operand spans at most two registers (6.1 rule 6), source modifiers and saturation, the types UB to F with the conversions of MOV
//     (11.4: float to integer truncates toward zero), vector immediates V and UV (11.3);
//   - up to 32 channels, the instruction's channel offset selecting the execution mask, predicate and condition bits (6.3, 6.5);
//   - flags f0 to f3 as 32-bit registers of 16-bit subregisters, condition modifiers writing the bits of the enabled channels only,
//     predication (6.5); SEL with a predicate selects in every channel instead of disabling channels; the address register a0 as dwords;
//   - the instructions 11.4 lists that compiled kernels use (MOV, ADD, MUL, MAD, SEL, CMP, the logic and shift instructions, FRC and the
//     roundings, PLN, MATH with the functions of 11.5, NOP, SYNC as a no-op) and the multiply rule of section 16 for parts without a
//     32x32 multiply (only the low 16 bits of source 1);
//   - structured control flow by the per-channel rules of 11.6: a channel that leaves the active set waits for an address (the IF's JIP,
//     the ELSE's UIP) and is re-enabled when execution reaches it; a branch whose level has no active channel jumps to its JIP;
//   - the messages a vertex or fragment kernel sends, decoded from the descriptor bits of 11.10.2, 11.10.3 and 11.11: the SIMD8 URB
//     write (handles, data per slot, global offset) and from Xe2 the LSC URB store (handle address, base offset, four D32 vectors); the
//     render target write (SIMD8 and SIMD16 subtypes, the Xe2 SIMD32 subtype, slot groups, binding table index, last-target bit, header
//     with the pixel mask, colours, computed depth, the null target); a fake sampler that answers each channel with its first four
//     payload parameters, so a test sees the parameter order; scratch space through the Gen8 scratch block messages (header r0), the
//     OWord block messages to binding table index 253 (Gen9 to Gen12.0) and transposed LSC loads and stores to the scratch surface
//     (Gen12.5 and later, its offset from r0.5 in a0.2), with an UGM fence as a no-op; EOT ends the thread whatever the predicate.
// Instructions arrive decoded (the unit's decoder and compaction expansion are tested against the document elsewhere); the model executes
// their meaning.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <vector>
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
  uint32_t index = 0;   // the render target (blend state) index: header DW2 on Gen8 to Gen10, extended descriptor bits from Gen11
  uint32_t simd = 0;    // the message width
  bool last = false, null_target = false;
  float rgba[4] = {}, depth = 0;
  uint32_t aa = 0;          // Gen4/5: dword (channel / 8) of the AA alpha / destination stencil register, when the write carries it
  float dest_depth = 0;     // Gen4/5: the destination depth the write passed back
};
struct SamplerCall {
  uint32_t type = 0, bti = 0, sampler = 0, mlen = 0, simd = 0;   // simd: the message width in channels
  bool header = false;
};

struct Machine {
  static constexpr uint32_t kRegs = 256, kMaxRegBytes = 64, kChannels = 32, kActive = 0xFFFFFFFFu;
  static constexpr uint32_t kScratchBytes = 256 * 1024;

  explicit Machine(Generation generation, bool full_dword_multiply = true)
      : g(generation), full_multiply(full_dword_multiply), rb(generation >= Generation::Xe2 ? 64u : 32u),
        regs(generation >= Generation::Xe3 ? 256u : 128u), scratch(kScratchBytes, 0) {
    memset(grf, 0, sizeof(grf));
  }

  Generation g;
  bool full_multiply;
  uint32_t rb;                        // register bytes
  uint32_t regs;                      // registers per thread
  uint8_t grf[kRegs * kMaxRegBytes];
  uint8_t mrf[16 * 32] = {};          // Gen4 to Gen6 message registers m0 to m15
  std::vector<uint32_t> mask_stack;   // Gen4 and Gen5: the IF mask stack (11.6.2)
  static constexpr uint32_t kMasked = 0xFFFFFFFEu;   // Gen4 and Gen5: a channel the flow mask disables (never an address)
  uint32_t flag[4] = {};
  uint32_t dispatch = 0xFF;           // the channels the thread was started with
  uint32_t wait[kChannels] = {};      // kActive, or the address a channel waits for
  bool rt_has_depth = false;          // the pipeline state says the payload carries computed depth (3DSTATE_PS)
  // Gen4 and Gen5 render target writes (11.11.3): whether this thread's write must carry the AA alpha / destination stencil register and
  // the destination depth (the windower's state, 11.12.9; rt_has_depth: the source depth).
  bool gen4_aa = false, gen4_dest_depth = false;
  float acc[kChannels] = {};          // acc0/acc1 as floats per channel (LINE, MAC)
  uint32_t jumps = 0;                 // JMPIs taken
  const char* error = nullptr;
  uint32_t executed = 0;
  const Instruction* fault = nullptr;   // the instruction that failed
  bool ended = false;

  UrbWrite urb[1024];
  uint32_t urb_count = 0;
  RtWrite rt[512];
  uint32_t rt_count = 0;
  uint32_t address[8] = {};   // a0 as dwords
  SamplerCall sampler[64];
  uint32_t sampler_count = 0;
  std::vector<uint8_t> scratch;   // the thread's scratch space
  uint32_t scratch_reads = 0, scratch_writes = 0, scratch_high = 0;

  // --- register file ---
  uint32_t dword(uint32_t reg, uint32_t index) const {
    uint32_t v;
    memcpy(&v, &grf[reg * rb + index * 4], 4);
    return v;
  }
  void set_dword(uint32_t reg, uint32_t index, uint32_t v) { memcpy(&grf[reg * rb + index * 4], &v, 4); }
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
  void set_word(uint32_t reg, uint32_t index, uint16_t v) { memcpy(&grf[reg * rb + index * 2], &v, 2); }
  // Element `e` of a vector of dwords starting at register `reg` (rb / 4 elements per register).
  uint32_t vdword(uint32_t reg, uint32_t e) const { return dword(reg + e / (rb / 4), e % (rb / 4)); }
  void set_vdword(uint32_t reg, uint32_t e, uint32_t v) { set_dword(reg + e / (rb / 4), e % (rb / 4), v); }
  void set_vfl(uint32_t reg, uint32_t e, float f) {
    uint32_t b;
    memcpy(&b, &f, 4);
    set_vdword(reg, e, b);
  }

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

  bool flag_bit(uint8_t nr, uint8_t subnr, uint32_t c) const { return (flag[nr & 3] >> (subnr * 16u + c)) & 1u; }
  void set_flag_bit(uint8_t nr, uint8_t subnr, uint32_t c, bool v) {
    const uint32_t bit = 1u << (subnr * 16u + c);
    flag[nr & 3] = v ? (flag[nr & 3] | bit) : (flag[nr & 3] & ~bit);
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
    if (at + size > regs * rb) return false;
    bits = 0;
    memcpy(&bits, &grf[at], size);
    return true;
  }

  // The bytes a GRF source of `n` elements touches lie in at most two registers (6.1 rule 6).
  bool source_span_ok(const Operand& o, uint32_t n) const {
    if (o.file != RegFile::Grf || n <= 1) return true;
    const uint32_t size = size_of(o.type), w = o.region.width ? o.region.width : 1u;
    const uint32_t first = o.nr * rb + o.subnr;
    const uint32_t c = n - 1;
    const uint32_t last = first + ((c / w) * o.region.vstride + (c % w) * o.region.hstride) * size + size - 1;
    return last / rb - first / rb < 2;
  }
  bool destination_span_ok(const Operand& d, uint32_t n) const {
    if (d.file != RegFile::Grf || n <= 1) return true;
    const uint32_t size = size_of(d.type), first = d.nr * rb + d.subnr;
    const uint32_t last = first + (n - 1) * (d.hstride ? d.hstride : 1u) * size + size - 1;
    return last / rb - first / rb < 2;
  }

  // Source operand, element c (Align16: element `swizzle[c % 4]` of vector c / 4, 6.2).
  bool read(const Operand& o, uint32_t c, Val& out, bool a16 = false) {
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
        const uint32_t f = flag[o.nr & 3];
        bits = size_of(t) == 2 ? ((f >> (o.subnr * 8u)) & 0xFFFFu) : f;
      } else if (o.nr == arf::kAddress) {
        if (size_of(t) != 4 || (o.subnr & 3u) != 0) return fail("an address register source other than a dword");
        bits = address[(o.subnr / 4u) & 7u];
      } else return fail("an ARF source the model does not have");
    } else if (o.file == RegFile::Grf) {
      if (o.indirect) return fail("indirect source");
      const uint32_t size = size_of(t);
      const uint32_t w = o.region.width ? o.region.width : 1u;
      uint32_t at = o.nr * rb + o.subnr + ((c / w) * o.region.vstride + (c % w) * o.region.hstride) * size;
      if (a16) {
        if (o.subnr % 16 != 0 || (o.region.vstride != 0 && o.region.vstride != 4) || size != 4) return fail("an Align16 source the model does not have");
        at = o.nr * rb + o.subnr + ((c / 4) * o.region.vstride + ((o.swizzle >> (2 * (c % 4))) & 3u)) * size;
      }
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

  // The value converted to the destination type (11.4: float to integer truncates toward zero), with saturation of floats. Align16: only
  // the components of the write mask (6.2).
  bool write(const Operand& d, uint32_t c, Val v, bool saturate, bool a16 = false) {
    if (d.file == RegFile::Arf && d.nr == arf::kNull) return true;
    if (a16 && !((d.writemask >> (c % 4)) & 1u)) return true;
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
      if (size_of(t) == 4 && c == 0 && d.subnr == 0) {   // the whole flag register (SIMD32 masks)
        flag[d.nr & 3] = bits;
        return true;
      }
      if (size_of(t) != 2 || c != 0) return fail("flag destination other than one word");
      uint32_t& f = flag[d.nr & 3];
      const uint32_t shift = d.subnr * 8u;
      f = (f & ~(0xFFFFu << shift)) | ((bits & 0xFFFFu) << shift);
      return true;
    }
    if (d.file == RegFile::Arf && d.nr == arf::kAddress) {
      // a0: dword subregisters only (the register extended descriptor of a SEND).
      if (size_of(t) != 4 || (d.subnr & 3u) != 0 || c != 0) return fail("an address register write other than one dword");
      address[(d.subnr / 4u) & 7u] = bits;
      return true;
    }
    if (d.file == RegFile::Mrf && g <= Generation::Gen6 && !d.indirect) {
      // Gen4 to Gen6 message registers: 16 of 32 bytes (3.2).
      const uint32_t size = size_of(t);
      const uint32_t at = d.nr * 32u + d.subnr + c * (d.hstride ? d.hstride : 1u) * size;
      if (!size || at + size > sizeof(mrf)) return fail("destination outside the message registers");
      memcpy(&mrf[at], &bits, size);
      return true;
    }
    if (d.file != RegFile::Grf || d.indirect) return fail("a destination the model does not have");
    const uint32_t size = size_of(t);
    const uint32_t at = d.nr * rb + d.subnr + c * (d.hstride ? d.hstride : 1u) * size;
    if (!size || at + size > regs * rb) return fail("destination outside the register file");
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

  // The first channel of an instruction: its channel offset (Gen7 and later), or on Gen6 compression control 1, "second half", channels 8 to
  // 15 (5.5).
  uint32_t first_channel(const Instruction& in) const {
    if (g <= Generation::Gen6) return in.compression == 1 ? 8u : 0u;
    return in.channel_offset;
  }

  // --- one ALU instruction ---
  bool alu(const Instruction& in) {
    const uint32_t n = in.exec_size;
    const bool a16 = in.align16;
    if (n != 1 && n != 2 && n != 4 && n != 8 && n != 16 && n != 32) return fail("an execution size the model does not have");
    if (a16 && (g > Generation::Gen9 || n != 8)) return fail("an Align16 instruction the model does not have (SIMD8, Gen6 to Gen9)");
    const uint32_t base = first_channel(in);
    if (base + n > kChannels) return fail("channels beyond 32");
    const bool mad = in.op == Mnemonic::Mad;
    if (mad && a16) return fail("an Align16 three-source instruction");
    if (!a16) {
      if (!destination_span_ok(in.dst, n)) return fail("a destination that spans more than two registers");
      for (uint32_t k = 0; k < 3; ++k) {
        const Operand o = mad ? three_source_region(in.src[k], k, n) : in.src[k];
        if (!source_span_ok(o, n)) return fail("a source that spans more than two registers");
      }
    }
    const bool dot = in.op == Mnemonic::Dp2 || in.op == Mnemonic::Dp3 || in.op == Mnemonic::Dp4;
    if (dot && !a16) return fail("a dot product outside Align16");
    // Every channel's result first, then the writes (an instruction reads its whole source region before it writes).
    struct Result {
      bool write = false, cond_set = false, cond = false;
      Val v;
    };
    Result res[kChannels];
    for (uint32_t c = 0; c < n; ++c) {
      const uint32_t ch = base + c;
      bool en = in.no_mask || active(ch);
      const bool pred = in.pred_control ? (flag_bit(in.flag_nr, in.flag_subnr, ch) != in.pred_inv) : true;
      if (in.pred_control > 1) return fail("a predicate other than normal");
      if (in.op != Mnemonic::Sel) en = en && pred;
      if (!en) continue;
      Val a, b, x, r;
      if (!read(mad ? three_source_region(in.src[0], 0, n) : in.src[0], c, a, a16)) return false;
      const bool two = in.op != Mnemonic::Mov && in.op != Mnemonic::Not && in.op != Mnemonic::Frc && in.op != Mnemonic::Rndd &&
                       in.op != Mnemonic::Rndu && in.op != Mnemonic::Rnde && in.op != Mnemonic::Rndz &&
                       !(in.op == Mnemonic::Math && in.src[1].file == RegFile::Arf && in.src[1].nr == arf::kNull);
      if (two && in.op != Mnemonic::Pln && !dot && !read(mad ? three_source_region(in.src[1], 1, n) : in.src[1], c, b, a16)) return false;
      if (mad && !read(three_source_region(in.src[2], 2, n), c, x)) return false;
      const bool fl_exec = a.is_float || (two && b.is_float) || (mad && x.is_float) || in.op == Mnemonic::Pln;
      const auto F = [](const Val& v) { return v.is_float ? v.f : float(v.i); };
      bool cond_result = false, cond_set = false;
      switch (in.op) {
        case Mnemonic::Mov: r = a; break;
        case Mnemonic::Add: r = fl_exec ? fval(F(a) + F(b)) : ival(a.i + b.i); break;
        case Mnemonic::Mul:
          if (fl_exec) r = fval(F(a) * F(b));
          else {
            int64_t bb = b.i;
            int64_t aa = a.i;
            // Without a 32x32 multiply (section 16) MUL reads 16 bits of source 0 on Gen4 to Gen6 and of source 1 from Gen7.
            if (!full_multiply && size_of(in.src[0].type) == 4 && size_of(in.src[1].type) == 4) {
              if (g <= Generation::Gen6) aa = (in.src[0].type == Type::D) ? int64_t(int16_t(a.raw)) : int64_t(uint16_t(a.raw));
              else bb = (in.src[1].type == Type::D) ? int64_t(int16_t(b.raw)) : int64_t(uint16_t(b.raw));
            }
            r = ival(int64_t(uint64_t(aa) * uint64_t(bb)));
          }
          break;
        case Mnemonic::Mad: r = fval(F(a) + F(b) * F(x)); break;
        case Mnemonic::Dp2: case Mnemonic::Dp3: case Mnemonic::Dp4: {
          // The sum of the products of the first 2, 3 or 4 components of this channel's vector, in every channel of the vector (11.4).
          const uint32_t terms = in.op == Mnemonic::Dp2 ? 2u : (in.op == Mnemonic::Dp3 ? 3u : 4u);
          float sum = 0.0f;
          for (uint32_t k = 0; k < terms; ++k) {
            Val p, q;
            if (!read(in.src[0], (c & ~3u) + k, p, true) || !read(in.src[1], (c & ~3u) + k, q, true)) return false;
            sum = k == 0 ? F(p) * F(q) : sum + F(p) * F(q);
          }
          r = fval(sum);
          break;
        }
        case Mnemonic::Sel:
          if (in.cond_modifier && g <= Generation::Gen5) return fail("SEL with a condition modifier before Gen6 (6.5)");
          if (in.pred_control) r = pred ? a : b;
          else r = compare(in.cond_modifier, a, b) ? a : b;
          break;
        case Mnemonic::Cmp:
          cond_result = compare(in.cond_modifier, a, b);
          cond_set = true;
          // All ones or zero whatever the destination type (11.4: the bits, not a converted value).
          r = ival(cond_result ? 0xFFFFFFFFll : 0);
          if (in.dst.type == Type::D) r = ival(cond_result ? -1 : 0);
          if (is_float_type(in.dst.type)) r = from_bits(Type::F, cond_result ? 0xFFFFFFFFu : 0u);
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
        case Mnemonic::Rnde: case Mnemonic::Rndz:
          if (g <= Generation::Gen5) {
            // Gen4 and Gen5 (11.4, 6.5): the result is rounded down; with the condition R the flag says where the exact rounding is one
            // more. Without R the kernel would compute floor, which the model refuses as a likely mistake.
            if (in.cond_modifier != 7) return fail("RNDE or RNDZ without the round-increment condition before Gen6");
            const float x = F(a), down = floorf(x);
            const float exact = in.op == Mnemonic::Rnde ? rintf(x) : truncf(x);
            r = fval(down);
            cond_result = exact != down;
            cond_set = true;
          } else {
            r = fval(in.op == Mnemonic::Rnde ? rintf(F(a)) : truncf(F(a)));
          }
          break;
        case Mnemonic::Line: case Mnemonic::Mac: {
          // LINE: d = p * s1 + q with p, q components 0 and 3 of the 4-float source 0 (11.4); MAC: d = acc + s0 * s1. Both write the
          // accumulator: implicitly on Gen4 and Gen5 (no accumulator write control there), with the control bit from Gen6 (6.6).
          if (g > Generation::Gen5 && !in.acc_wr_control) return fail("LINE or MAC without accumulator write control from Gen6");
          if (in.op == Mnemonic::Line) {
            const uint32_t at = in.src[0].nr * rb + in.src[0].subnr;
            if (in.src[0].file != RegFile::Grf || at + 16 > regs * rb) return fail("a LINE source 0 outside the register file");
            float pp, qq;
            memcpy(&pp, &grf[at], 4);
            memcpy(&qq, &grf[at + 12], 4);
            r = fval(pp * F(b) + qq);
          } else {
            r = fval(acc[ch] + F(a) * F(b));
          }
          acc[ch] = r.f;
          break;
        }
        case Mnemonic::Pln: {
          // p, q, r = components 0, 1, 3 of the scalar source 0; u, v from registers n and n + 1 of source 1 (8 channels).
          if (n != 8) return fail("PLN other than SIMD8");
          const uint32_t at = in.src[0].nr * rb + in.src[0].subnr;
          float p, q, k;
          memcpy(&p, &grf[at], 4);
          memcpy(&q, &grf[at + 4], 4);
          memcpy(&k, &grf[at + 12], 4);
          const float u = fl(in.src[1].nr, c), v = fl(in.src[1].nr + 1, c);
          r = fval(p * u + q * v + k);
          break;
        }
        case Mnemonic::Math: {
          // Gen6 and Gen7: at most 8 wide; Gen6: GRF operands of stride 1 without modifiers (11.5 rule 3).
          if (g <= Generation::Gen5) return fail("MATH before Gen6 (the math shared function instead, 11.5)");
          if (g <= Generation::Gen7_5 && n > 8) return fail("a MATH wider than 8 channels on Gen6 or Gen7");
          if (g == Generation::Gen6) {
            const uint32_t sources = two ? 2u : 1u;
            if (in.dst.file != RegFile::Grf || in.dst.hstride != 1 || a16) return fail("a Gen6 MATH destination other than a GRF of stride 1");
            for (uint32_t k = 0; k < sources; ++k) {
              const Operand& o = in.src[k];
              if (o.file != RegFile::Grf || o.negate || o.abs || (n > 1 && o.region.hstride != 1))
                return fail("a Gen6 MATH source other than a GRF of stride 1 without modifiers");
            }
          }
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
      if (in.cond_modifier == 7 && (g > Generation::Gen5 || (in.op != Mnemonic::Rnde && in.op != Mnemonic::Rndz)))
        return fail("the round-increment condition outside RNDE and RNDZ of Gen4 and Gen5");
      if (in.cond_modifier && in.op != Mnemonic::Sel && in.op != Mnemonic::Math && !cond_set) {
        // The result as converted to the destination type is tested (6.5).
        Val t = r;
        if (!is_float_type(in.dst.type) && r.is_float) t = ival(int64_t(truncf(r.f)));
        if (in.dst.file == RegFile::Arf && in.dst.nr == arf::kNull && !is_float_type(in.dst.type) && !r.is_float) t = ival(int64_t(int32_t(r.raw)));
        cond_result = test(in.cond_modifier, t);
        cond_set = true;
      }
      res[c].write = true;
      res[c].v = r;
      res[c].cond_set = cond_set && in.cond_modifier && in.op != Mnemonic::Sel && in.op != Mnemonic::Math;
      res[c].cond = cond_result;
    }
    for (uint32_t c = 0; c < n; ++c) {
      if (!res[c].write) continue;
      if (!write(in.dst, c, res[c].v, in.saturate, a16)) return false;
      if (res[c].cond_set) set_flag_bit(in.flag_nr, in.flag_subnr, base + c, res[c].cond);
    }
    return true;
  }

  // --- messages ---
  // The payload as one row of registers: source 0's `mlen` registers, then source 1's.
  struct Payload {
    const Machine* m;
    uint32_t src0 = 0, src1 = 0, mlen = 0, ex_mlen = 0;
    bool has_src1 = false;
    bool mrf = false;   // Gen4 to Gen6: the payload is in the message registers from `src0` (11.10.1)
    bool reg(uint32_t index, uint32_t& r) const {
      if (index < mlen) {
        r = src0 + index;
        return true;
      }
      if (index < mlen + ex_mlen && has_src1) {
        r = src1 + (index - mlen);
        return true;
      }
      return false;
    }
    // Dword `dw` of payload register `index`.
    bool dword(uint32_t index, uint32_t dw, uint32_t& out) const {
      uint32_t r;
      if (!reg(index, r) || dw >= m->rb / 4) return false;
      if (mrf) {
        if (r >= 16) return false;
        memcpy(&out, &m->mrf[r * 32u + dw * 4u], 4);
        return true;
      }
      out = m->dword(r, dw);
      return true;
    }
    // Element `e` of the vector of dwords starting at payload register `index`.
    bool element(uint32_t index, uint32_t e, uint32_t& out) const { return dword(index + e / (m->rb / 4), e % (m->rb / 4), out); }
  };

  bool scratch_access(bool write, uint32_t offset, uint32_t bytes) {
    if (offset > kScratchBytes || bytes > kScratchBytes - offset) return fail("a scratch access outside the scratch space");
    if (write) ++scratch_writes;
    else ++scratch_reads;
    scratch_high = offset + bytes > scratch_high ? offset + bytes : scratch_high;
    return true;
  }
  // Registers to scratch (or back), whole registers from register `reg` (a payload index for writes).
  bool scratch_store(const Payload& p, uint32_t first, uint32_t offset, uint32_t bytes) {
    if (!scratch_access(true, offset, bytes)) return false;
    for (uint32_t i = 0; i < bytes / 4; ++i) {
      uint32_t v;
      if (!p.element(first, i, v)) return fail("scratch write payload");
      memcpy(&scratch[offset + 4 * i], &v, 4);
    }
    return true;
  }
  bool scratch_load(const Instruction& in, uint32_t rlen, uint32_t offset, uint32_t bytes) {
    if (!scratch_access(false, offset, bytes)) return false;
    if (in.dst.file != RegFile::Grf || rlen * rb < bytes) return fail("scratch read response");
    for (uint32_t i = 0; i < bytes / 4; ++i) {
      uint32_t v;
      memcpy(&v, &scratch[offset + 4 * i], 4);
      set_vdword(in.dst.nr, i, v);
    }
    return true;
  }

  // Gen4 and Gen5 scratch (11.11.10): an OWord block write (data port write, type 0) or read (data port read, type 0, data cache) of 2 or
  // 4 OWords to the stateless surface 255, header a copy of r0 with the offset in bytes in DW2, NoMask; a write may ask for the commit,
  // one response register.
  bool legacy_scratch(const Instruction& in, const Payload& p, uint32_t mlen, uint32_t rlen, bool header, bool write, uint32_t r0_5) {
    const uint32_t desc = in.send.desc;
    const bool gen4 = g == Generation::Gen4;
    const uint32_t type = write ? (desc >> 12) & 7u : (gen4 ? (desc >> 12) & 3u : (desc >> 11) & 7u);
    const uint32_t control = write ? (desc >> 8) & 0xFu : (gen4 ? (desc >> 8) & 0xFu : (desc >> 8) & 7u);
    if (type != 0 || (desc & 0xFFu) != 255 || !header || !in.no_mask) return fail("a Gen4/5 data port message other than scratch");
    if (!write && ((desc >> 14) & 3u) != 0) return fail("a Gen4/5 scratch read through a cache other than the data cache");
    uint32_t h5 = 0, dw2 = 0;
    if (!p.dword(0, 5, h5) || !p.dword(0, 2, dw2) || h5 != r0_5) return fail("a Gen4/5 scratch header that is not a copy of r0");
    const uint32_t bytes = control == 2 ? 32u : (control == 3 ? 64u : 0u);
    if (!bytes) return fail("a Gen4/5 scratch block size other than 2 or 4 OWords");
    if (write) {
      const bool commit = (desc >> 15) & 1u;
      if (mlen != 1 + bytes / 32u || rlen != (commit ? 1u : 0u)) return fail("Gen4/5 scratch write lengths");
      if (!scratch_store(p, 1, dw2, bytes)) return false;
      if (commit) {
        if (in.dst.file != RegFile::Grf) return fail("a write commit without a response register");
        for (uint32_t i = 0; i < 8; ++i) set_dword(in.dst.nr, i, 0);
      }
      return true;
    }
    if (rlen != bytes / 32u || !scratch_load(in, rlen, dw2, bytes)) return fail("Gen4/5 scratch read");
    return true;
  }

  // Gen4 and Gen5 render target write (11.11.3): SEND (not SENDC), message control bits 11:8 (subtype 10:8, 0 SIMD16 or 4 SIMD8; bit 11
  // last render target); payload header (r0 with the pixel mask in DW0's low word, r1), [the AA register], the colours (SIMD16
  // interleaved: R, G, B, A of channels 0 to 7, then of 8 to 15), [source depth], [destination depth], one register per 8 channels.
  bool gen4_render_target_write(const Instruction& in, const Payload& p, uint32_t mlen, uint32_t rlen, uint32_t n, uint32_t base,
                                uint32_t enabled) {
    const uint32_t desc = in.send.desc;
    if (in.op != Mnemonic::Send) return fail("a Gen4/5 render target write other than SEND");
    const uint32_t subtype = (desc >> 8) & 7u;
    const uint32_t width = subtype == 4 ? 8u : (subtype == 0 ? 16u : 0u);
    if (!width || width != n || base != 0) return fail("a Gen4/5 render target write subtype or width the model does not have");
    if (rlen != 0 || ((desc >> 15) & 1u)) return fail("a Gen4/5 render target write with a response");
    if (in.src[0].file != RegFile::Grf || in.src[0].nr != 0) return fail("a Gen4/5 render target write whose header is not r0");
    uint32_t h0 = 0, h1_7 = 0;
    if (!p.dword(0, 0, h0) || !p.dword(1, 7, h1_7) || h1_7 != dword(1, 7)) return fail("a Gen4/5 render target header without r1");
    const uint32_t quarters = width / 8u;
    const uint32_t at_color = 2u + (gen4_aa ? 1u : 0u);
    const uint32_t at_depth = at_color + 4u * quarters;
    const uint32_t at_dest = at_depth + (rt_has_depth ? quarters : 0u);
    if (mlen != at_dest + (gen4_dest_depth ? quarters : 0u)) return fail("Gen4/5 render target message length");
    const uint32_t pixels = enabled & (h0 & 0xFFFFu);
    for (uint32_t c = 0; c < n; ++c) {
      if (!((pixels >> c) & 1u)) continue;
      if (rt_count >= 512) return fail("too many render target writes");
      RtWrite& w = rt[rt_count++];
      w.bti = desc & 0xFFu;
      w.index = w.bti;   // no render target index before Gen6: the binding table entry selects the target and its blend state
      w.channel = c;
      w.last = (desc >> 11) & 1u;
      w.simd = width;
      const uint32_t q = c / 8u, e = c % 8u;
      uint32_t bits = 0;
      for (uint32_t k = 0; k < 4; ++k) {
        if (!p.dword(at_color + 4u * q + k, e, bits)) return fail("render target payload");
        memcpy(&w.rgba[k], &bits, 4);
      }
      if (gen4_aa) {
        if (!p.dword(2, q, bits)) return fail("render target AA register");
        w.aa = bits;
      }
      if (rt_has_depth) {
        if (!p.dword(at_depth + q, e, bits)) return fail("render target depth");
        memcpy(&w.depth, &bits, 4);
      }
      if (gen4_dest_depth) {
        if (!p.dword(at_dest + q, e, bits)) return fail("render target destination depth");
        memcpy(&w.dest_depth, &bits, 4);
      }
    }
    return true;
  }

  bool send(const Instruction& in) {
    const uint32_t desc = in.send.desc;
    const bool xe2 = g >= Generation::Xe2;
    // A register extended descriptor (SENDS on Gen9 to Gen11, 11.10.3): the SFID is its bits 3:0 there.
    const uint32_t ex_desc = in.send.ex_desc_is_reg ? address[(in.send.ex_desc_subnr / 4u) & 7u] : in.send.ex_desc;
    const uint32_t sfid = in.send.ex_desc_is_reg && g < Generation::Gen12 ? (ex_desc & 0xFu) : in.send.sfid;
    // Gen4 and G45: mlen bits 23:20, rlen 19:16, no header bit (the header of a sampler, URB or data port message is always there).
    const bool g4 = g <= Generation::G45;
    const uint32_t mlen = g4 ? (desc >> 20) & 0xF : (desc >> 25) & 0xF, rlen = g4 ? (desc >> 16) & 0xF : (desc >> 20) & 0x1F;
    const bool header = g4 || ((desc >> 19) & 1u) != 0;
    const bool split = in.op == Mnemonic::Sends || in.op == Mnemonic::Sendsc || in.src[1].file == RegFile::Grf;
    uint32_t ex_mlen = 0;
    if (split) {
      if (in.send.ex_bso || in.send.src1_len) ex_mlen = in.send.src1_len;
      else ex_mlen = (ex_desc >> 6) & (xe2 ? 0x1Fu : 0xFu);
    }
    Payload p{this, in.src[0].nr, in.src[1].nr, mlen, ex_mlen, in.src[1].file == RegFile::Grf, in.src[0].file == RegFile::Mrf};
    if (g <= Generation::Gen5) {
      // Gen4 and Gen5 (11.10.1): the payload starts at the base MRF; a GRF source 0 is first copied there (the implied move), a null
      // source 0 leaves the message registers as they are.
      const bool null0 = in.src[0].file == RegFile::Arf && in.src[0].nr == arf::kNull;
      if (!null0 && in.src[0].file != RegFile::Grf) return fail("a Gen4/5 SEND whose source 0 is neither null nor a GRF");
      if (in.send.base_mrf + mlen > 16) return fail("a Gen4/5 payload beyond m15");
      if (!null0) {
        if (in.src[0].nr >= regs) return fail("implied move source outside the register file");
        memcpy(&mrf[in.send.base_mrf * 32u], &grf[in.src[0].nr * rb], 32);
      }
      p.src0 = in.send.base_mrf;
      p.mrf = true;
    } else if (p.mrf != (g == Generation::Gen6)) {
      return fail("a SEND payload in the wrong register file (MRF on Gen6 only, 11.10.1)");
    }
    const uint32_t n = in.exec_size, base = first_channel(in);
    if (base + n > kChannels) return fail("message channels beyond 32");
    uint32_t enabled = 0;
    for (uint32_t c = base; c < base + n; ++c) {
      bool en = in.no_mask || active(c);
      if (in.pred_control) en = en && (flag_bit(in.flag_nr, in.flag_subnr, c) != in.pred_inv);
      if (en) enabled |= 1u << c;
    }
    const uint32_t r0_5 = dword(0, 5);
    switch (sfid) {
      case 6: {
        if (g < Generation::Gen8) {
          // Gen6 to Gen7.5: the block write of a 4x2 thread (11.11.4): header, then data registers with one vec4 slot of each of the two
          // vertices (DW0 to DW3 vertex 0, DW4 to DW7 vertex 1, interleaved), register n at slot 2 x global offset + n. The vertex's URB
          // entry is identified by its half of the thread (the r0 handle fields are not in the document).
          const bool gen7 = g >= Generation::Gen7;
          const uint32_t opcode = gen7 ? (desc & 7u) : (desc & 0xFu);
          const uint32_t offset = gen7 ? ((desc >> 3) & 0x7FFu) : ((desc >> 4) & 0x3Fu);
          const bool interleave = gen7 ? ((desc >> 14) & 1u) != 0 : ((desc >> 10) & 3u) == 1;
          const bool complete = (desc >> 15) & 1u;
          if (opcode != 0 || !interleave) return fail("a URB message other than the interleaved block write");
          if (!gen7 && ((desc >> 13) & 3u)) return fail("a URB write with allocate or used");
          if (gen7 && ((desc >> 16) & 1u)) return fail("a URB write with per-slot offsets");
          // The even data count is a rule from Gen6 (11.11.4 rule 2).
          if (!header || mlen < 2 || (g >= Generation::Gen6 && ((mlen - 1) & 1u))) return fail("a URB block write without header or with an odd data count");
          if (g <= Generation::Gen5) {
            // The header carries the FFTID and must be a copy of r0 (11.12.10).
            uint32_t h5 = 0;
            if (!p.dword(0, 5, h5) || h5 != r0_5) return fail("a Gen4/5 URB write header that is not a copy of r0");
          }
          if (in.send.eot && !complete) return fail("an EOT URB write without the complete bit");
          if (n != 8) return fail("a URB block write other than 8 channels");
          if (gen7) {
            // Without channel masks the header's DW5 bits 15:8 must enable every channel (11.11.4).
            uint32_t h5 = 0;
            if (!p.dword(0, 5, h5) || ((h5 >> 8) & 0xFFu) != 0xFFu) return fail("a Gen7 URB write header without DW5 bits 15:8 set");
          }
          for (uint32_t v = 0; v < 2; ++v) {
            if (!((enabled >> (base + 4 * v)) & 0xFu)) continue;
            for (uint32_t r = 1; r < mlen; ++r) {
              if (urb_count >= 1024) return fail("too many URB slots");
              UrbWrite& w = urb[urb_count++];
              w.handle = 0x100 + v;
              w.slot = 2 * offset + (r - 1);
              for (uint32_t k = 0; k < 4; ++k) {
                uint32_t bits = 0;
                if (!p.dword(r, 4 * v + k, bits)) return fail("URB payload");
                memcpy(&w.v[k], &bits, 4);
              }
            }
          }
          break;
        }
        if (!xe2) {   // URB, SIMD8 write
          if ((desc & 0xF) != 7) return fail("a URB message other than the SIMD8 write");
          if ((desc >> 15) & 5u) return fail("URB channel masks or per-slot offsets");
          if (n != 8) return fail("a URB SIMD8 write of another width");
          const uint32_t offset = (desc >> 4) & 0x7FF;
          const uint32_t slots = (mlen + ex_mlen - 1) / 4;
          for (uint32_t c = base; c < base + n; ++c) {
            if (!((enabled >> c) & 1u)) continue;
            for (uint32_t s = 0; s < slots; ++s) {
              if (urb_count >= 1024) return fail("too many URB slots");
              UrbWrite& w = urb[urb_count++];
              uint32_t h = 0;
              if (!p.dword(0, c - base, h)) return fail("URB payload");
              w.handle = h;
              w.slot = offset + s;
              for (uint32_t k = 0; k < 4; ++k) {
                uint32_t bits = 0;
                if (!p.dword(1 + 4 * s + k, c - base, bits)) return fail("URB payload");
                memcpy(&w.v[k], &bits, 4);
              }
            }
          }
          break;
        }
        // Xe2: an LSC store (11.11.4, 11.11.5): A32 flat addresses = the handles, D32, vector size 4, the slot in the base offset.
        if ((desc & 0x3F) != 4) return fail("a URB message other than the LSC store");
        if (((desc >> 7) & 3u) != 2 || ((desc >> 9) & 7u) != 2 || ((desc >> 12) & 7u) != 3 || ((desc >> 15) & 1u) || ((desc >> 29) & 3u) != 0)
          return fail("a URB store other than A32 flat D32 V4");
        if (in.send.ex_desc_is_reg) return fail("a URB store with a register extended descriptor");
        const int32_t offset = int32_t(ex_desc) >> 12;
        if (offset < 0 || (offset & 15) != 0) return fail("a URB store offset that is not a whole slot");
        const uint32_t per_vector = (n * 4 + rb - 1) / rb;
        if (ex_mlen != 4 * per_vector || mlen != per_vector) return fail("URB store lengths");
        for (uint32_t c = base; c < base + n; ++c) {
          if (!((enabled >> c) & 1u)) continue;
          if (urb_count >= 1024) return fail("too many URB slots");
          UrbWrite& w = urb[urb_count++];
          uint32_t h = 0;
          if (!p.element(0, c - base, h)) return fail("URB payload");
          w.handle = h;
          w.slot = uint32_t(offset) / 16u;
          for (uint32_t k = 0; k < 4; ++k) {
            uint32_t bits = 0;
            if (!p.element(mlen + k * per_vector, c - base, bits)) return fail("URB payload");
            memcpy(&w.v[k], &bits, 4);
          }
        }
        break;
      }
      case 1: {   // Gen4 and Gen5: the math shared function (11.5)
        if (g > Generation::Gen5) return fail("the math SFID from Gen6");
        const uint32_t fn = desc & 0xFu;
        const bool two_operands = fn == 10;
        if ((desc >> 4) & 0xFu) return fail("a math message with the signed, precision, saturate or scalar bit");
        if (mlen != (two_operands ? 2u : 1u) || rlen != 1 || n != 8 || in.dst.file != RegFile::Grf) return fail("math message lengths");
        for (uint32_t c = base; c < base + n; ++c) {
          if (!((enabled >> c) & 1u)) continue;
          uint32_t sb = 0, tb = 0;
          if (!p.dword(0, c - base, sb) || (two_operands && !p.dword(1, c - base, tb))) return fail("math payload");
          float s, t, r;
          memcpy(&s, &sb, 4);
          memcpy(&t, &tb, 4);
          switch (fn) {
            case 1: r = 1.0f / s; break;
            case 2: r = log2f(s); break;
            case 3: r = exp2f(s); break;
            case 4: r = sqrtf(s); break;
            case 5: r = 1.0f / sqrtf(s); break;
            case 6: r = sinf(s); break;
            case 7: r = cosf(s); break;
            case 10: r = powf(s, t); break;
            default: return fail("a math function the model does not have");
          }
          set_fl(in.dst.nr, c - base, r);
        }
        break;
      }
      case 4:     // Gen4 and Gen5: data port read (scratch only)
        if (g > Generation::Gen5) return fail("the sampler cache data port the model does not have");
        if (!legacy_scratch(in, p, mlen, rlen, header, false, r0_5)) return false;
        break;
      case 5: {   // render target write (Gen6: also the scratch OWord blocks)
        if (g <= Generation::Gen5) {
          // The data port write: message type bits 14:12 (Encoding companion, dp_write_msg_type): 4 the render target write.
          if (((desc >> 12) & 7u) == 4) {
            if (!gen4_render_target_write(in, p, mlen, rlen, n, base, enabled)) return false;
            break;
          }
          if (!legacy_scratch(in, p, mlen, rlen, header, true, r0_5)) return false;
          break;
        }
        // The message type: bits 17:14 from Gen7, bits 16:13 on Gen6 (Encoding companion, dp_msg_type).
        const uint32_t dp_type = g == Generation::Gen6 ? (desc >> 13) & 0xFu : (desc >> 14) & 0xFu;
        if (g == Generation::Gen6 && (dp_type == 0 || dp_type == 8)) {
          // Scratch on Gen6 (11.11.10): an OWord block read (0) or write (8) to the stateless surface 255; header a copy of r0 (the scratch
          // pointer in DW5) with the offset in OWords in DW2; block size 2 or 4 OWords (one or two registers).
          if ((desc & 0xFF) != 255 || !header || !in.no_mask) return fail("a Gen6 render cache block message other than scratch");
          uint32_t h5 = 0, dw2 = 0;
          if (!p.dword(0, 5, h5) || !p.dword(0, 2, dw2) || h5 != r0_5) return fail("a Gen6 scratch header that is not a copy of r0");
          const uint32_t control = (desc >> 8) & 0x1Fu;
          const uint32_t bytes = control == 2 ? 32u : (control == 3 ? 64u : 0u);
          if (!bytes) return fail("a Gen6 scratch block size other than 2 or 4 OWords");
          if (dp_type == 8) {
            if (mlen != 1 + bytes / 32u) return fail("Gen6 scratch write length");
            if (!scratch_store(p, 1, dw2 * 16u, bytes)) return false;
          } else if (rlen != bytes / 32u || !scratch_load(in, rlen, dw2 * 16u, bytes)) {
            return fail("Gen6 scratch read");
          }
          break;
        }
        if (dp_type != 12) return fail("a render cache message other than the render target write");
        const uint32_t subtype = (desc >> 8) & 7u;
        uint32_t width = 0;
        if (!xe2) width = subtype == 4 ? 8 : (subtype == 0 ? 16 : 0);
        else width = subtype == 0 ? 16 : (subtype == 1 ? 32 : 0);
        if (!width) return fail("a render target write subtype the model does not have");
        if (width != n) return fail("a render target write whose execution size is not its width");
        const uint32_t group = (desc >> 11) & 1u;
        if (base != group * 16u) return fail("a render target write whose slot group is not its channel offset");
        const uint32_t per_vector = (width * 4 + rb - 1) / rb;
        const uint32_t bti = desc & 0xFF;
        const bool last = (desc >> 12) & 1u;
        // The null render target: extended descriptor bit 20 from Gen9, instruction bit 80 (source 0's region <8;8,1>) on Gen8.
        // Before Gen8 there is no null render target bit (the binding table entry names a null surface instead).
        const bool null_target = g >= Generation::Gen9 ? ((ex_desc >> 20) & 1u) != 0
                                 : g == Generation::Gen8 ? (in.src[0].region.hstride == 1 && in.src[0].region.width == 8)
                                                         : false;
        uint32_t pixels = enabled;
        uint32_t at = 0;
        uint32_t index = xe2 ? (ex_desc >> 21) & 0xFFu : (g >= Generation::Gen11 ? (ex_desc >> 12) & 0xFu : 0u);
        if (xe2 && (((ex_desc >> 13) & 1u) != 0) != rt_has_depth) return fail("the source depth bit disagrees with the pipeline state");
        if (header) {
          if (g >= Generation::Gen11) return fail("a render target write header from Gen11");
          uint32_t dw15 = 0, dw2 = 0;
          if (!p.dword(1, 7, dw15) || !p.dword(0, 2, dw2)) return fail("render target header");
          pixels &= (dw15 & 0xFFFFu) << base;
          index = dw2;
          at = 2;
        }
        for (uint32_t c = base; c < base + n; ++c) {
          if (!((pixels >> c) & 1u)) continue;
          if (rt_count >= 512) return fail("too many render target writes");
          RtWrite& w = rt[rt_count++];
          w.bti = bti;
          w.index = index;
          w.channel = c;
          w.last = last;
          w.simd = width;
          w.null_target = null_target;
          for (uint32_t k = 0; k < 4; ++k) {
            uint32_t bits = 0;
            if (!p.element(at + k * per_vector, c - base, bits)) return fail("render target payload");
            memcpy(&w.rgba[k], &bits, 4);
          }
          if (rt_has_depth) {
            uint32_t bits = 0;
            if (!p.element(at + 4 * per_vector, c - base, bits)) return fail("render target depth");
            memcpy(&w.depth, &bits, 4);
          }
        }
        if (mlen + ex_mlen != at + (4 + (rt_has_depth ? 1u : 0u)) * per_vector) return fail("render target message length");
        break;
      }
      case 2: {   // sampler: the fake answers R, G, B, A = the first four parameters
        if (sampler_count >= 64) return fail("too many sampler messages");
        SamplerCall& call = sampler[sampler_count++];
        call.bti = desc & 0xFF;
        call.sampler = (desc >> 8) & 0xF;
        // Gen5 and Gen6: type bits 15:12, SIMD mode bits 17:16 (Encoding companion); Gen7 and later: type bits 16:12, SIMD mode bits 18:17
        // (11.11.2). Gen4: type bits 15:14, return format 13:12; G45: type bits 15:12; neither has a SIMD mode: the width is the execution
        // size, and the type is translated to the Gen5 numbering through the Gen4 table (SIMD8: 0 sample, 3 ld; SIMD16: 0 sample, 1
        // sample_l, 3 ld).
        uint32_t width = 0;
        if (g4) {
          if (g == Generation::Gen4 && ((desc >> 12) & 3u)) return fail("a Gen4 sampler return format other than float32");
          const uint32_t t = g == Generation::Gen4 ? (desc >> 14) & 3u : (desc >> 12) & 0xFu;
          width = n;
          // SIMD16 type 0 is sample or sample_b: the bias message has u, v, r and the bias (header + 4 x 2 registers).
          if (t == 0) call.type = n == 16 && mlen == 9 ? 1 : 0;
          else if (t == 3) call.type = 7;
          else if (t == 1 && n == 16) call.type = 2;
          else return fail("a Gen4 sampler message the model does not have");
        } else {
          call.type = g <= Generation::Gen6 ? (desc >> 12) & 0xF : (desc >> 12) & 0x1F;
          const uint32_t mode = g <= Generation::Gen6 ? (desc >> 16) & 3u : ((desc >> 17) & 3u) | (((desc >> 29) & 1u) << 2);
          if (!xe2) width = mode == 1 ? 8 : (mode == 2 ? 16 : 0);
          else width = mode == 1 ? 16 : (mode == 2 ? 32 : 0);
        }
        call.simd = width;
        call.header = header;
        call.mlen = mlen + ex_mlen;
        const uint32_t per_vector = (width * 4 + rb - 1) / rb;
        if (!width || width != n || rlen != 4 * per_vector) return fail("a sampler message other than 32-bit SIMD8/16/32 with four vectors");
        if (in.dst.file != RegFile::Grf) return fail("sampler response");
        const uint32_t first = header ? 1u : 0u;
        for (uint32_t c = base; c < base + n; ++c) {
          if (!((enabled >> c) & 1u)) continue;
          for (uint32_t k = 0; k < 4; ++k) {
            uint32_t bits = 0;
            if (!p.element(first + k * per_vector, c - base, bits)) bits = 0;
            set_vdword(in.dst.nr + k * per_vector, c - base, bits);
          }
        }
        break;
      }
      case 10: {   // data cache before LSC: scratch only
        if (g >= Generation::Gen12_5 || g < Generation::Gen7) return fail("the data cache SFID on an LSC part or before Gen7");
        if (!in.no_mask) return fail("a block scratch message without NoMask");
        uint32_t h5 = 0;
        if (!header || !p.dword(0, 5, h5)) return fail("a scratch message without header");
        if (g >= Generation::Gen7 && g <= Generation::Gen8) {
          // Scratch block read / write (11.11.6, Gen7 to Gen8): bit 18 scratch, bit 17 write, bits 13:12 block size, bits 11:0 offset in 32 bytes.
          if (!((desc >> 18) & 1u)) return fail("a Gen8 data cache message other than scratch");
          if (h5 != r0_5) return fail("a scratch header that is not a copy of r0");
          const bool write = (desc >> 17) & 1u;
          const uint32_t regs = 1u << ((desc >> 12) & 3u);
          const uint32_t offset = (desc & 0xFFFu) * 32u;
          if (write) {
            if (mlen + ex_mlen != 1 + regs) return fail("scratch write length");
            if (!scratch_store(p, 1, offset, regs * rb)) return false;
          } else if (rlen != regs || !scratch_load(in, rlen, offset, regs * rb)) {
            return fail("scratch read");
          }
          break;
        }
        // OWord block read (type 0) / write (type 8) to binding table index 253 (stateless non-coherent), offset in OWords in DW2.
        const uint32_t type = (desc >> 14) & 0x1F;
        if ((type != 0 && type != 8) || (desc & 0xFF) != 253) return fail("a data cache message other than the scratch OWord block");
        if ((h5 & 0xFFFFFC00u) != (r0_5 & 0xFFFFFC00u)) return fail("a scratch header without the scratch pointer");
        static constexpr uint32_t kOwords[8] = {1, 1, 2, 4, 8, 0, 0, 0};
        const uint32_t bytes = kOwords[(desc >> 8) & 7u] * 16u;
        uint32_t dw2 = 0;
        if (!p.dword(0, 2, dw2) || bytes < rb) return fail("scratch block header");
        const uint32_t offset = dw2 * 16u;
        if (type == 8) {
          if (mlen + ex_mlen != 1 + bytes / rb) return fail("scratch write length");
          if (!scratch_store(p, 1, offset, bytes)) return false;
        } else if (rlen != bytes / rb || !scratch_load(in, rlen, offset, bytes)) {
          return fail("scratch read");
        }
        break;
      }
      case 15: {   // LSC UGM: transposed scratch loads and stores, fences
        const uint32_t op = desc & 0x3F;
        if (op == 31) break;   // fence: nothing is outstanding in the model
        if (op != 0 && op != 4) return fail("an UGM message other than load, store and fence");
        static constexpr uint32_t kVector[8] = {1, 2, 3, 4, 8, 16, 32, 64};
        if (((desc >> 7) & 3u) != 2 || ((desc >> 9) & 7u) != 2 || !((desc >> 15) & 1u) || ((desc >> 29) & 3u) != 2)
          return fail("an UGM access other than a transposed A32 D32 scratch-surface block");
        if (!in.send.ex_desc_is_reg || n != 1 || !in.no_mask) return fail("a scratch block without a0 surface, exec 1 or NoMask");
        const uint32_t a = address[(in.send.ex_desc_subnr / 4u) & 7u];
        if (!xe2) {
          if ((a & 0xFFFFFC00u) != (r0_5 & 0xFFFFFC00u)) return fail("a scratch surface offset other than r0.5");
          if (!in.send.ex_bso && op == 4) ex_mlen = (a >> 6) & 0xF;
        } else {
          if (!in.send.ex_bso || a != (r0_5 & 0xFFFFFC00u) >> 4) return fail("an Xe2 scratch surface offset other than r0.5 >> 4");
        }
        p.ex_mlen = ex_mlen;
        const uint32_t bytes = kVector[(desc >> 12) & 7u] * 4u;
        uint32_t offset = 0;
        if (!p.dword(0, 0, offset)) return fail("scratch address");
        offset += in.send.ex_desc_extra;
        if (op == 4) {
          if (ex_mlen * rb < bytes || rlen != 0) return fail("scratch store lengths");
          if (!scratch_store(p, mlen, offset, bytes)) return false;
        } else if (rlen * rb < bytes || !scratch_load(in, rlen, offset, bytes)) {
          return fail("scratch load");
        }
        break;
      }
      default:
        return fail("a shared function the model does not have");
    }
    if (in.send.eot) ended = true;
    return true;
  }

  // --- Gen4 and Gen5 mask stacks (11.6.2) ---
  uint32_t flow_mask() const {
    uint32_t m = 0;
    for (uint32_t c = 0; c < kChannels; ++c) m |= (wait[c] == kActive ? 1u : 0u) << c;
    return m;
  }
  void set_flow_mask(uint32_t m) {
    for (uint32_t c = 0; c < kChannels; ++c) wait[c] = ((m >> c) & 1u) ? kActive : kMasked;
  }
  bool gen4_flow(const Instruction& in, uint32_t ip, uint32_t& next) {
    if (!in.no_mask || in.thread_control != 2) return fail("a Gen4/5 IF, ELSE or ENDIF without mask control disabled and thread switch");
    const uint32_t current = flow_mask();
    switch (in.op) {
      case Mnemonic::If: case Mnemonic::Iff: {
        if (in.pop_count != 0) return fail("an IF with a pop count");
        uint32_t taken = 0;
        for (uint32_t c = 0; c < kChannels; ++c) {
          const bool pred = in.pred_control ? (flag_bit(in.flag_nr, in.flag_subnr, c) != in.pred_inv) : true;
          taken |= (((current >> c) & 1u) && pred ? 1u : 0u) << c;
        }
        if ((taken & dispatch) == 0 && in.op == Mnemonic::Iff) {
          next = ip + uint32_t(in.jip);   // past the ENDIF, nothing pushed
          return true;
        }
        mask_stack.push_back(current);
        set_flow_mask(taken);
        if ((taken & dispatch) == 0) next = ip + uint32_t(in.jip);   // to the ELSE
        return true;
      }
      case Mnemonic::Else: {
        if (mask_stack.empty() || in.pop_count != 1) return fail("an ELSE without its IF or with a pop count other than 1");
        const uint32_t top = mask_stack.back();
        const uint32_t other = top & ~current;
        if ((other & dispatch) == 0) {
          mask_stack.pop_back();
          set_flow_mask(top);
          next = ip + uint32_t(in.jip);   // past the ENDIF
          return true;
        }
        set_flow_mask(other);
        return true;
      }
      default: {   // ENDIF
        if (mask_stack.empty() || in.pop_count != 1) return fail("an ENDIF without its IF or with a pop count other than 1");
        set_flow_mask(mask_stack.back());
        mask_stack.pop_back();
        return true;
      }
    }
  }

  // --- the thread ---
  bool run(const Placed* program, uint32_t count, uint32_t limit = 400000) {
    for (uint32_t& w : wait) w = kActive;
    mask_stack.clear();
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
      fault = &in;
      uint32_t next = ip + p->size;
      bool any = false;
      if (g <= Generation::Gen5 && (in.op == Mnemonic::If || in.op == Mnemonic::Iff || in.op == Mnemonic::Else || in.op == Mnemonic::Endif)) {
        if (!gen4_flow(in, ip, next)) return false;
        ip = next;
        continue;
      }
      switch (in.op) {
        case Mnemonic::Nop: case Mnemonic::Nenop: case Mnemonic::Sync: break;   // NENOP: the G45 compaction filler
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
          // the ELSE, become active there. With none of them the ELSE jumps to its JIP. Gen6 has one jump count, to the ENDIF (11.6.1).
          const uint32_t join = g == Generation::Gen6 ? uint32_t(in.jip) : uint32_t(in.uip);
          for (uint32_t c = 0; c < kChannels; ++c)
            if (active(c)) wait[c] = ip + join;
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
        case Mnemonic::Jmpi: {
          // A thread-wide jump (11.6) of jip bytes from the JMPI, on the scalar predicate of the first channel.
          if (in.exec_size != 1 || in.pred_control > 1) return fail("a JMPI other than one channel with a normal predicate");
          const bool pred = in.pred_control ? (flag_bit(in.flag_nr, in.flag_subnr, first_channel(in)) != in.pred_inv) : true;
          if (pred) {
            next = ip + uint32_t(in.jip);
            ++jumps;
          }
          break;
        }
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
