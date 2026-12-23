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

// An instruction-level model of one Midgard thread (v4, v5), for the back-end tests: it runs a compiled vertex or fragment program from its bytes
// and records what it stores, writes out and discards. It is written from docs/Hardware/Arm/MaliShaderIsa.md sections 5.1, 7 and 11.2 and the
// Midgard companion, not from the back end:
//   - The program is read by decode_program (the unit's decoder, checked bit by bit by MaliIsaMidgardBundleTest); every field the model does not
//     know a meaning for must hold the value it assumes (32-bit register mode, no shrink, passthrough expansion, ...), else the run fails.
//   - ALU bundles: the stage 1 units (VMUL, SADD), then the stage 2 units (VADD, SMUL, VLUT), then the branch. A vector operation computes each
//     32-bit lane its mask enables (both mask bits of the lane), each source lane picked by the swizzle; r26 reads the embedded constants, r24 is
//     the unused source (reading it as an operand fails the run). Float sources take abs then negate; integer sources are sign- or
//     zero-extended to 64 bits, the operation is computed at 64 bits and the output modifier keeps the low half (2), the high half (3), or
//     saturates to signed (0) or unsigned (1) 32 bits; float results take none (0), [0, +inf) (1), [-1, 1] (2) or [0, 1] (3). Integer
//     comparisons and float comparisons give all ones or zero. Shifts by 32 or more fail the run (the hardware's behaviour there is not
//     documented). Inline immediates: binary16 for float sources, a sign-extended 16-bit integer otherwise.
//   - Transcendentals are exact (the hardware's precision is a property of the silicon the tests do not claim): FSINPI and FCOSPI take the
//     angle in units of pi.
//   - Branches: the condition is r31.w (all ones or zero, else the run fails); compact conditions 1 (false) and 2 (true), extended conditions
//     v * 0x5555. A taken branch must land on a bundle start whose tag the branch names. Discard ends the thread. A writeout records r0 as the
//     colour of render target r1.z >> 8 (r1.z = 0xFF: depth only) and r1.x as the depth, and continues after the bundle (the hardware loops on
//     it until it succeeds).
//   - Load/store: LD_ATTR returns attribute record <offset >> 9>, LD_VARY varying record <offset >> 9> (the record's flat flag must match the
//     interpolation parameters), ST_VARY stores into record <offset >> 9> under its mask, LD_UBO.128 reads 16 bytes of uniform buffer 0.
//   - Texture: the coordinates from r28 (r26 with INTERPIPE_REG_ALIASING) through the input swizzle, the bias from a register selector, the
//     result from the test's sample function into r29 (r1) under the mask and swizzle.
//   - The thread ends after the bundle whose next tag is the break tag.
#pragma once
#include <math.h>
#include <stdint.h>
#include <string.h>
#include <map>
#include <string>
#include <vector>
#include "DmaArena.hpp"
#include "FakeMaliIsaTgsiReference.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaGpuId.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBundle.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardTables.hpp"

namespace maliisatest {

class MidgardCore {
 public:
  struct Vec {
    uint32_t v[4] = {0, 0, 0, 0};
  };
  struct Varying {
    Vec value;
    bool flat = false;
  };
  struct Writeout {
    uint32_t argument = 0;
    Vec colour;
    uint32_t depth = 0;
  };

  explicit MidgardCore(drivertest::DmaArena& arena, uint32_t quirks) : arena_(arena), quirks_(quirks) {}

  uint32_t regs[32][4] = {};
  std::map<uint32_t, Vec> attributes;          // LD_ATTR records
  std::map<uint32_t, Varying> varyings_in;     // LD_VARY records
  std::map<uint32_t, Vec> stored;              // ST_VARY records
  std::map<uint32_t, uint32_t> stored_mask;    // the components ST_VARY wrote
  std::vector<uint32_t> ubo;                   // uniform buffer 0, 32-bit words
  SampleFunction sample;
  std::vector<Writeout> writeouts;
  bool discarded = false;
  uint32_t bundles_run = 0;
  std::string error;

  // Push row u into r(23 - u).
  void push_row(uint32_t row, const uint32_t* words) {
    for (uint32_t c = 0; c < 4; ++c) regs[23 - row][c] = words[c];
  }

  bool run(const uint8_t* bytes, size_t size) {
    using namespace hardware::mali_isa::midgard;
    List<Bundle> bundles(arena_);
    const MidgardProgramResult r = decode_program(ArrayView<const uint8_t>(bytes, size), bundles);
    if (r.status != MidgardProgramStatus::Ok) return fail("the program does not decode");
    std::vector<uint32_t> start(bundles.count() + 1, 0);
    for (uint64_t k = 0; k < bundles.count(); ++k) start[k + 1] = start[k] + quadwords(bundles[k]);
    uint64_t pc = 0;
    for (uint32_t steps = 0; steps < 200000; ++steps) {
      if (pc >= bundles.count()) return fail("ran past the last bundle");
      const Bundle& b = bundles[pc];
      ++bundles_run;
      uint64_t next = pc + 1;
      switch (b.kind) {
        case BundleKind::Alu: {
          bool end = false;
          if (!alu_bundle(b.alu, start, bundles, pc, &next, &end)) return false;
          if (end) return true;
          break;
        }
        case BundleKind::LoadStore:
          for (const LoadStoreWord& w : b.load_store.words)
            if (!load_store(w)) return false;
          break;
        case BundleKind::Texture:
          if (!texture(b.texture)) return false;
          break;
      }
      const uint8_t next_tag = b.kind == BundleKind::Alu ? b.alu.next_tag : b.kind == BundleKind::LoadStore ? b.load_store.next_tag : b.texture.next_tag;
      if (next == pc + 1 && next_tag == kBreakTag) return true;
      pc = next;
    }
    return fail("too many bundles (a loop?)");
  }

 private:
  bool fail(const std::string& why) {
    if (error.empty()) error = why;
    return false;
  }

  static uint32_t quadwords(const hardware::mali_isa::midgard::Bundle& b) {
    using namespace hardware::mali_isa::midgard;
    return b.kind == BundleKind::Alu ? alu_quadwords(b.alu).value_or(4) : 1;
  }

  static float half_to_float(uint16_t h) {
    const uint32_t sign = (h >> 15) & 1, exponent = (h >> 10) & 31, mantissa = h & 1023;
    float f;
    if (exponent == 0) f = ldexpf(static_cast<float>(mantissa), -24);
    else if (exponent == 31) f = mantissa ? NAN : INFINITY;
    else f = ldexpf(static_cast<float>(mantissa | 1024), static_cast<int>(exponent) - 25);
    return sign ? -f : f;
  }

  enum class OpKind { FloatBinary, FloatUnary, IntBinary, IntUnary, FloatCompare, IntCompare, FloatToInt, IntToFloat, Move, FloatMove, Unknown };

  static OpKind kind_of(uint8_t op) {
    switch (op) {
      case 0x10: case 0x14: case 0x28: case 0x2C: return OpKind::FloatBinary;
      case 0x34: case 0x35: case 0x36: case 0x37: case 0xF0: case 0xF2: case 0xF3: case 0xF4: case 0xF5: case 0xF6: case 0xF7: return OpKind::FloatUnary;
      case 0x30: return OpKind::FloatMove;
      case 0x7B: return OpKind::Move;
      case 0x40: case 0x46: case 0x58: case 0x60: case 0x61: case 0x62: case 0x63: case 0x68: case 0x69: case 0x6E: case 0x70: case 0x71: case 0x76:
        return OpKind::IntBinary;
      case 0x80: case 0x81: case 0x82: case 0x83: return OpKind::FloatCompare;
      case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5: return OpKind::IntCompare;
      case 0x99: case 0x9D: return OpKind::FloatToInt;
      case 0xB8: case 0xBC: return OpKind::IntToFloat;
      default: return OpKind::Unknown;
    }
  }

  static bool float_source(OpKind k) {
    return k == OpKind::FloatBinary || k == OpKind::FloatUnary || k == OpKind::FloatCompare || k == OpKind::FloatToInt || k == OpKind::FloatMove;
  }

  // A register or constant lane as a source of a vector operation.
  bool vector_operand(const hardware::mali_isa::midgard::AluBundle& a, uint8_t reg, uint16_t field, uint32_t lane, bool is_float, uint32_t* bits,
                      bool* zext) {
    using namespace hardware::mali_isa::midgard;
    const VectorSource s = unpack_vector_source(field);
    if (s.expand != expand::kPassthrough) return fail("a source expand mode the model does not run");
    const uint32_t selector = (s.swizzle >> (2 * lane)) & 3;
    if (reg == kPipelineRegister0 || reg == kPipelineRegister1) return fail("r24/r25 read as an operand");
    uint32_t v = 0;
    if (reg == 26) {
      if (!a.has_constants) return fail("r26 read without constants");
      v = a.constants[selector];
    } else {
      v = regs[reg][selector];
    }
    *zext = false;
    if (is_float) {
      float f = bitsf(v);
      if (s.mod & 1) f = fabsf(f);
      if (s.mod & 2) f = -f;
      if (s.mod != 0) v = fbits(f);
    } else {
      if (s.mod > 1) return fail("an integer source modifier the model does not run");
      *zext = s.mod == 1;
    }
    *bits = v;
    return true;
  }

  bool compute(uint8_t op, OpKind k, uint32_t a, bool az, uint32_t b, bool bz, uint8_t outmod, uint32_t* result) {
    const float fa = bitsf(a), fb = bitsf(b);
    auto fout = [&](float f) {
      switch (outmod) {
        case 1: f = isnan(f) ? 0.0f : (f < 0 ? 0.0f : f); break;
        case 2: f = isnan(f) ? 0.0f : (f < -1 ? -1.0f : f > 1 ? 1.0f : f); break;
        case 3: f = isnan(f) ? 0.0f : (f < 0 ? 0.0f : f > 1 ? 1.0f : f); break;
        default: break;
      }
      *result = fbits(f);
      return true;
    };
    auto iout = [&](int64_t wide, bool allow_high) {
      switch (outmod) {
        case 0: *result = static_cast<uint32_t>(wide < INT32_MIN ? INT32_MIN : wide > INT32_MAX ? INT32_MAX : wide); return true;
        case 1: *result = static_cast<uint32_t>(wide < 0 ? 0 : wide > 0xFFFFFFFFll ? 0xFFFFFFFFll : wide); return true;
        case 2: *result = static_cast<uint32_t>(wide); return true;
        default:
          if (!allow_high) return fail("keep-high output on an operation the model computes at 32 bits");
          *result = static_cast<uint32_t>(static_cast<uint64_t>(wide) >> 32);
          return true;
      }
    };
    const int64_t ea = az ? int64_t{a} : int64_t{static_cast<int32_t>(a)};
    const int64_t eb = bz ? int64_t{b} : int64_t{static_cast<int32_t>(b)};
    switch (op) {
      case 0x10: return fout(fa + fb);
      case 0x14: return fout(fa * fb);
      case 0x28: return fout(fminf(fa, fb));
      case 0x2C: return fout(fmaxf(fa, fb));
      case 0x30: return fout(fb);   // FMOV: the operand is source 2
      case 0x34: return fout(nearbyintf(fa));
      case 0x35: return fout(truncf(fa));
      case 0x36: return fout(floorf(fa));
      case 0x37: return fout(ceilf(fa));
      case 0xF0: return fout(1.0f / fa);
      case 0xF2: return fout(static_cast<float>(1.0 / sqrt(static_cast<double>(fa))));
      case 0xF3: return fout(sqrtf(fa));
      case 0xF4: return fout(static_cast<float>(exp2(static_cast<double>(fa))));
      case 0xF5: return fout(static_cast<float>(log2(static_cast<double>(fa))));
      case 0xF6: return fout(static_cast<float>(sin(M_PI * static_cast<double>(fa))));
      case 0xF7: return fout(static_cast<float>(cos(M_PI * static_cast<double>(fa))));
      case 0x7B: if (outmod != 2) return fail("MOV without keep-low"); *result = b; return true;
      case 0x40: return iout(ea + eb, true);
      case 0x46: return iout(ea - eb, true);
      case 0x58: return iout(static_cast<int64_t>(static_cast<uint64_t>(ea) * static_cast<uint64_t>(eb)), true);
      case 0x60: return iout(static_cast<int32_t>(a) < static_cast<int32_t>(b) ? int64_t{a} : int64_t{b}, false);
      case 0x61: return iout(a < b ? int64_t{a} : int64_t{b}, false);
      case 0x62: return iout(static_cast<int32_t>(a) > static_cast<int32_t>(b) ? int64_t{a} : int64_t{b}, false);
      case 0x63: return iout(a > b ? int64_t{a} : int64_t{b}, false);
      case 0x68: case 0x69: case 0x6E: {
        if (b >= 32) return fail("a shift by 32 or more");
        if (outmod != 2) return fail("a shift without keep-low");
        *result = op == 0x6E ? a << b : op == 0x69 ? a >> b : static_cast<uint32_t>(static_cast<int32_t>(a) >> b);
        return true;
      }
      case 0x70: case 0x71: case 0x76:
        if (outmod != 2) return fail("a bitwise operation without keep-low");
        *result = op == 0x70 ? a & b : op == 0x71 ? a | b : a ^ b;
        return true;
      case 0x80: case 0x81: case 0x82: case 0x83: {
        if (outmod != 2) return fail("a comparison without keep-low");
        const bool t = op == 0x80 ? fa == fb : op == 0x81 ? fa != fb : op == 0x82 ? fa < fb : fa <= fb;
        *result = t ? 0xFFFFFFFFu : 0;
        return true;
      }
      case 0xA0: case 0xA1: case 0xA2: case 0xA3: case 0xA4: case 0xA5: {
        if (outmod != 2) return fail("a comparison without keep-low");
        const int32_t sa = static_cast<int32_t>(a), sb = static_cast<int32_t>(b);
        const bool t = op == 0xA0 ? a == b : op == 0xA1 ? a != b : op == 0xA2 ? a < b : op == 0xA3 ? a <= b : op == 0xA4 ? sa < sb : sa <= sb;
        *result = t ? 0xFFFFFFFFu : 0;
        return true;
      }
      case 0x99: {   // F2I.rtz, saturating
        if (outmod != 2) return fail("F2I without keep-low");
        const float t = truncf(fa);
        *result = static_cast<uint32_t>(isnan(t) ? 0 : t <= -2147483648.0f ? INT32_MIN : t >= 2147483648.0f ? INT32_MAX : static_cast<int32_t>(t));
        return true;
      }
      case 0x9D: {   // F2U.rtz, saturating
        if (outmod != 2) return fail("F2U without keep-low");
        const float t = truncf(fa);
        *result = isnan(t) || t <= 0 ? 0u : t >= 4294967296.0f ? 0xFFFFFFFFu : static_cast<uint32_t>(t);
        return true;
      }
      case 0xB8: return fout(static_cast<float>(static_cast<int32_t>(a)));
      case 0xBC: return fout(static_cast<float>(a));
      default: break;
    }
    (void)k;
    return fail("opcode " + std::to_string(op) + " is not modelled");
  }

  bool vector_unit(const hardware::mali_isa::midgard::AluBundle& a, uint32_t u, std::vector<std::pair<uint32_t, uint32_t>>& writes) {
    using namespace hardware::mali_isa::midgard;
    const VectorAlu& v = a.vector[u];
    const RegisterWord& w = a.regs[u];
    if (v.reg_mode != reg_mode::k32) return fail("a register mode other than 32-bit");
    if (v.shrink_mode != shrink::kNone) return fail("a shrink mode");
    const OpKind k = kind_of(v.op);
    if (k == OpKind::Unknown) return fail("opcode " + std::to_string(v.op) + " is not modelled");
    const bool is_float = float_source(k);
    const bool move = k == OpKind::Move || k == OpKind::FloatMove;
    const bool unary = k == OpKind::FloatUnary || k == OpKind::FloatToInt || k == OpKind::IntToFloat;
    if (move && w.src1_reg != kPipelineRegister0) return fail("a move whose source 1 is not r24");
    if (unary && !w.src2_imm && w.src2_reg != kPipelineRegister0) return fail("a one-operand operation whose source 2 is not r24");
    for (uint32_t lane = 0; lane < 4; ++lane) {
      const uint32_t m = (v.mask >> (2 * lane)) & 3;
      if (m == 0) continue;
      if (m != 3) return fail("half a 32-bit lane in the mask");
      uint32_t x = 0, y = 0;
      bool xz = false, yz = false;
      if (!move && !vector_operand(a, w.src1_reg, v.src1, lane, is_float, &x, &xz)) return false;
      if (!unary) {
        if (w.src2_imm) {
          const uint16_t imm = vector_immediate(w.src2_reg, v.src2);
          y = is_float ? fbits(half_to_float(imm)) : static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(imm)));
          const VectorSource s = unpack_vector_source(v.src2);
          (void)s;
        } else if (!vector_operand(a, w.src2_reg, v.src2, lane, is_float, &y, &yz)) {
          return false;
        }
      }
      uint32_t r = 0;
      if (!compute(v.op, k, x, xz, y, yz, v.outmod, &r)) return false;
      writes.push_back({w.out_reg * 4u + lane, r});
    }
    return true;
  }

  bool scalar_unit(const hardware::mali_isa::midgard::AluBundle& a, uint32_t u, std::vector<std::pair<uint32_t, uint32_t>>& writes) {
    using namespace hardware::mali_isa::midgard;
    const ScalarAlu& s = a.scalar[u];
    const RegisterWord& w = a.regs[u];
    if (!s.output_full) return fail("a 16-bit scalar result");
    const OpKind k = kind_of(s.op);
    if (k != OpKind::Move) return fail("a scalar opcode the model does not run");
    if (w.src1_reg != kPipelineRegister0) return fail("a scalar move whose source 1 is not r24");
    uint32_t value = 0;
    if (w.src2_imm) {
      value = static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(scalar_immediate(w.src2_reg, s.src2))));
    } else {
      const Optional<ScalarSource> src = unpack_scalar_source(static_cast<uint8_t>(s.src2));
      if (!src.has_value() || !src.value().full || src.value().mod > 1) return fail("a scalar source the model does not run");
      value = regs[w.src2_reg][src.value().component >> 1];
    }
    uint32_t r = 0;
    if (!compute(s.op, k, 0, false, value, false, s.outmod, &r)) return false;
    writes.push_back({w.out_reg * 4u + (s.output_component >> 1), r});
    return true;
  }

  bool condition(bool* value) {
    const uint32_t c = regs[31][3];
    if (c != 0 && c != 0xFFFFFFFFu) return fail("r31.w is not a boolean");
    *value = c != 0;
    return true;
  }

  bool alu_bundle(const hardware::mali_isa::midgard::AluBundle& a, const std::vector<uint32_t>& start, const List<hardware::mali_isa::midgard::Bundle>& bundles,
                  uint64_t pc, uint64_t* next, bool* end) {
    using namespace hardware::mali_isa::midgard;
    static constexpr uint32_t kStage1[2] = {kVmul, kSadd}, kStage2[3] = {kVadd, kSmul, kVlut};
    for (const auto& stage : {std::vector<uint32_t>(kStage1, kStage1 + 2), std::vector<uint32_t>(kStage2, kStage2 + 3)}) {
      std::vector<std::pair<uint32_t, uint32_t>> writes;
      for (const uint32_t u : stage) {
        if (!a.present[u]) continue;
        if (!(is_vector_unit(u) ? vector_unit(a, u, writes) : scalar_unit(a, u, writes))) return false;
      }
      for (const auto& w : writes) regs[w.first / 4][w.first % 4] = w.second;
    }
    if (!a.has_branch) return true;
    const Branch& br = a.branch;
    const uint32_t own = start[pc], following = start[pc + 1];
    bool take = false;
    switch (br.op) {
      case branch_op::kWriteout: {
        if (static_cast<int64_t>(following) + br.offset != own) return fail("a writeout that does not loop on its bundle");
        Writeout w;
        w.argument = regs[1][2];
        for (uint32_t c = 0; c < 4; ++c) w.colour.v[c] = regs[0][c];
        w.depth = regs[1][0];
        writeouts.push_back(w);
        return true;
      }
      case branch_op::kDiscard: {
        bool c = false;
        if (br.extended || (br.cond != cond::kTrue && br.cond != cond::kFalse && br.cond != cond::kAlways)) return fail("a discard condition the model does not run");
        if (br.cond == cond::kAlways) take = true;
        else if (!condition(&c)) return false;
        else take = br.cond == cond::kTrue ? c : !c;
        if (take) {
          discarded = true;
          *end = true;
        }
        return true;
      }
      case branch_op::kUnconditional:
        if (br.extended) return fail("an extended unconditional branch (unreliable)");
        take = true;
        break;
      case branch_op::kConditional: {
        uint32_t table = br.cond;
        if (br.extended) {
          if (table % 0x5555 != 0) return fail("an extended condition other than v * 0x5555");
          table /= 0x5555;
        }
        if (table == 3) {
          take = true;
        } else if (table == 0) {
          take = false;
        } else {
          bool c = false;
          if (!condition(&c)) return false;
          take = ((table >> (c ? 1 : 0)) & 1) != 0;
        }
        break;
      }
      default:
        return fail("a branch the model does not run");
    }
    if (!take) return true;
    const int64_t target = static_cast<int64_t>(following) + br.offset;
    for (uint64_t k = 0; k < bundles.count(); ++k) {
      if (start[k] != target) continue;
      const Optional<uint8_t> found_tag = bundle_tag(bundles[k]);
      if (!found_tag.has_value() || found_tag.value() != br.dest_tag) return fail("a branch whose tag is not its target's");
      *next = k;
      return true;
    }
    return fail("a branch that does not land on a bundle");
  }

  bool load_store(const hardware::mali_isa::midgard::LoadStoreWord& w) {
    using namespace hardware::mali_isa::midgard;
    if (w.op == kLoadStoreNop) return true;
    if (w.swizzle != kIdentitySwizzle) return fail("a load/store swizzle the model does not run");
    const uint32_t record = static_cast<uint32_t>(w.signed_offset) >> 9 & 0x1FF;
    switch (w.op) {
      case 0x94: case 0x96: {   // LD_ATTR.f32, LD_ATTR.u32
        if (w.index_format != 1 || w.arg_reg != arg_reg::kZero || w.index_reg != arg_reg::kZero || w.bitsize_toggle) return fail("LD_ATTR fields");
        if ((w.signed_offset & 0x1FF) != 0) return fail("LD_ATTR low offset bits");
        const auto it = attributes.find(record);
        if (it == attributes.end()) return fail("LD_ATTR of a record the test did not provide: " + std::to_string(record));
        for (uint32_t c = 0; c < 4; ++c)
          if (w.mask >> c & 1) regs[w.reg][c] = it->second.v[c];
        return true;
      }
      case 0x98: case 0x9B: {   // LD_VARY.f32, LD_VARY.s32
        if (w.index_format != 3 || w.arg_reg != arg_reg::kZero || w.index_reg != arg_reg::kZero || w.bitsize_toggle) return fail("LD_VARY fields");
        const auto it = varyings_in.find(record);
        if (it == varyings_in.end()) return fail("LD_VARY of a record the test did not provide: " + std::to_string(record));
        const Optional<VaryingParameters> p = unpack_varying_parameters(static_cast<uint32_t>(w.signed_offset) & 0x1FF);
        if (!p.has_value() || p.value().flat != it->second.flat || p.value().modifier != 0 || p.value().centroid || p.value().sample) {
          return fail("LD_VARY interpolation parameters");
        }
        for (uint32_t c = 0; c < 4; ++c)
          if (w.mask >> c & 1) regs[w.reg][c] = it->second.value.v[c];
        return true;
      }
      case 0xD4: {   // ST_VARY.f32
        if (w.index_format != 3 || w.arg_reg != arg_reg::kZero || w.index_reg != arg_reg::kZero || w.bitsize_toggle) return fail("ST_VARY fields");
        if ((w.signed_offset & 0x1FF) != 0) return fail("ST_VARY low offset bits");
        Vec& v = stored[record];
        for (uint32_t c = 0; c < 4; ++c)
          if (w.mask >> c & 1) v.v[c] = regs[w.reg][c];
        stored_mask[record] |= w.mask;
        return true;
      }
      case 0xB0: {   // LD_UBO.128
        const UboAddress a = ubo_address(w);
        if (!a.immediate_index || a.index != 0 || w.index_reg != arg_reg::kZero || (a.byte_offset & 15) != 0) return fail("LD_UBO fields");
        for (uint32_t c = 0; c < 4; ++c) {
          const uint32_t word = a.byte_offset / 4 + c;
          if (word >= ubo.size()) return fail("LD_UBO past the buffer");
          if (w.mask >> c & 1) regs[w.reg][c] = ubo[word];
        }
        return true;
      }
      default:
        return fail("load/store opcode " + std::to_string(w.op) + " is not modelled");
    }
  }

  bool texture(const hardware::mali_isa::midgard::TextureWord& t) {
    using namespace hardware::mali_isa::midgard;
    if (t.op != tex_op::kNormal || t.mode != 1 || t.sampler_register || t.texture_register || t.offset_register || t.offset != 0) return fail("a texture form the model does not run");
    if (!t.in_reg_full || t.in_reg_upper || !t.out_full || t.out_upper || t.sampler_type != 1 || t.outmod != 0) return fail("texture register fields");
    if (t.sampler_handle != t.texture_handle) return fail("a sampler and texture of different indices");
    const bool aliasing = (quirks_ & hardware::mali_isa::quirk::kInterpipeRegAliasing) != 0;
    const uint32_t in = (aliasing ? 26u : 28u) + (t.in_reg_select ? 1u : 0u);
    const uint32_t out = (aliasing ? 0u : 28u) + (t.out_reg_select ? 1u : 0u);
    const uint32_t count = t.format == 1 ? 1 : t.format == 2 ? 2 : t.format == 3 ? 3 : 0;
    if (count == 0) return fail("a cube texture");
    float coords[4] = {0, 0, 0, 0};
    for (uint32_t c = 0; c < 4; ++c) coords[c] = bitsf(regs[in][(t.in_reg_swizzle >> (2 * c)) & 3]);
    for (uint32_t c = count; c < 4; ++c) coords[c] = 0;
    float bias = 0;
    if (t.lod_register) {
      const Optional<RegisterSelector> s = unpack_register_selector(t.bias);
      if (!s.has_value() || !s.value().full || s.value().upper || t.bias_int != 0) return fail("a bias selector the model does not run");
      bias = bitsf(regs[(aliasing ? 26u : 28u) + (s.value().select ? 1u : 0u)][s.value().component]);
    } else {
      bias = static_cast<float>(t.bias_int) + static_cast<float>(t.bias) / 256.0f;
    }
    if (!sample) return fail("a texture operation without a sample function");
    float rgba[4];
    sample(t.sampler_handle, coords, bias, rgba);
    uint32_t result[4];
    for (uint32_t c = 0; c < 4; ++c) result[c] = fbits(rgba[(t.swizzle >> (2 * c)) & 3]);
    for (uint32_t c = 0; c < 4; ++c)
      if (t.mask >> c & 1) regs[out][c] = result[c];
    return true;
  }

  drivertest::DmaArena& arena_;
  uint32_t quirks_;
};

}  // namespace maliisatest
