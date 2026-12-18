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

// RDNA 3 / 3.5 (graphics 11: gfx1100 .. gfx1151, Strix Halo) machine code: operands and an assembler for the subset of the instruction set the
// shader compiler produces and the emulator runs, in wave32. The opcode numbers are generated from LLVM's assembler (scripts/gen_rdna3_opcodes.py,
// Rdna3Opcodes.inc) and the encoder is tested against it (tests/Rdna3IsaTest.cpp, scripts/gen_rdna3_fixtures.py).
//
// What changed from GCN3 (Gcn/GcnIsa.hpp) that this encoder follows: SMEM, VOP3, MUBUF and MIMG moved to new encodings; M0 is code 125 (124 is
// NULL); s_waitcnt packs expcnt[2:0], lgkmcnt[9:4], vmcnt[15:10]; VOP3 takes a literal; interpolation is LDSDIR (lds_param_load) and VINTERP;
// exports lost the compressed and valid-mask bits and gained the primitive target; there is a GLOBAL (flat, segment 2) memory format.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace rdna3 {

#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Opcodes.inc"

// An instruction source: the 9 bit field (scalar register, special register, inline constant, literal marker or vector register) and the 32 bit
// literal that follows the instruction when the field says so.
struct Src {
  uint16_t code = 0;
  bool literal = false;
  uint32_t value = 0;
};

constexpr uint16_t kCodeVccLo = 106, kCodeVccHi = 107, kCodeNull = 124, kCodeM0 = 125, kCodeExecLo = 126, kCodeExecHi = 127, kCodeVccz = 251,
                   kCodeExecz = 252, kCodeScc = 253, kCodeLiteral = 255;

inline constexpr Src sgpr(uint32_t n) { return Src{static_cast<uint16_t>(n), false, 0}; }           // s0 .. s105 (a pair or quad: the first)
inline constexpr Src vgpr(uint32_t n) { return Src{static_cast<uint16_t>(256 + n), false, 0}; }    // v0 .. v255
inline constexpr Src vcc() { return Src{kCodeVccLo, false, 0}; }                                  // wave32: vcc_lo
inline constexpr Src exec() { return Src{kCodeExecLo, false, 0}; }                                // wave32: exec_lo
inline constexpr Src m0() { return Src{kCodeM0, false, 0}; }
inline constexpr Src null() { return Src{kCodeNull, false, 0}; }
inline constexpr Src scc() { return Src{kCodeScc, false, 0}; }
// An integer: an inline constant for -16 .. 64, else a literal.
Src imm_int(int32_t value);
// A 32 bit pattern: the inline constant of the same value if there is one (the integers -16 .. 64, the floats 0.5, 1, 2, 4 and their negatives,
// 1 / (2 pi); 0 is both), else a literal.
Src imm_bits(uint32_t bits);
Src imm_float(float value);

// The modifiers of a VOP3 or VINTERP instruction: negate (bit n for source n), absolute value (bit n), clamp and the output multiplier
// (0 none, 1 x2, 2 x4, 3 /2).
struct Mods {
  uint8_t neg = 0, abs = 0;
  bool clamp = false;
  uint8_t omod = 0;
};

// The export targets.
constexpr uint32_t kExpMrt0 = 0, kExpMrtz = 8, kExpPos0 = 12, kExpPrim = 20;
// The image dimensions (MIMG's DIM field).
enum class Dim : uint8_t { D1 = 0, D2 = 1, D3 = 2, Cube = 3, D1Array = 4, D2Array = 5 };

class Code {
 public:
  explicit Code(allocators::IAllocator& allocator) : words_(allocator) {}
  uint32_t size() const { return static_cast<uint32_t>(words_.count()); }   // in dwords
  // False once an instruction did not fit in memory or an operand was out of range.
  bool ok() const { return ok_; }
  ArrayView<const uint32_t> words() const { return words_.view(); }
  uint32_t word(uint32_t index) const { return index < words_.count() ? words_[index] : 0; }

  // Scalar ALU.
  void sop1(Sop1 op, uint32_t sdst, Src ssrc0);
  void sop2(Sop2 op, uint32_t sdst, Src ssrc0, Src ssrc1);
  void sopk(Sopk op, uint32_t sdst, int32_t simm16);
  void sopc(Sopc op, Src ssrc0, Src ssrc1);
  void sopp(Sopp op, int32_t simm16 = 0);
  // s_waitcnt with the counters (vmcnt 0..63, expcnt 0..7, lgkmcnt 0..63; the maximum for "do not wait").
  static constexpr uint32_t kNoVm = 63, kNoExp = 7, kNoLgkm = 63;
  void waitcnt(uint32_t vmcnt, uint32_t expcnt, uint32_t lgkmcnt);
  // A branch (any SOPP branch opcode) to a position found later: returns where to patch. patch_branch sets the offset to the instruction at
  // `target` (in dwords).
  uint32_t branch(Sopp op);
  void patch_branch(uint32_t at, uint32_t target);
  // Scalar memory: sbase is the first of a pair (s_load) or a quad (s_buffer_load); `offset_bytes` an immediate (21 bits, signed).
  void smem(Smem op, uint32_t sdata, uint32_t sbase, int32_t offset_bytes);
  // Vector ALU. A literal source puts its dword after the instruction (one literal an instruction).
  void vop1(Vop1 op, uint32_t vdst, Src src0);
  void vop2(Vop2 op, uint32_t vdst, Src src0, uint32_t vsrc1);
  // v_fmamk_f32 (vdst = src0 * literal + vsrc1) and v_fmaak_f32 (src0 * vsrc1 + literal).
  void vop2_literal(Vop2 op, uint32_t vdst, Src src0, uint32_t vsrc1, uint32_t literal);
  void vopc(Vopc op, Src src0, uint32_t vsrc1);   // writes VCC
  void vop3(Vop3 op, uint32_t vdst, Src src0, Src src1, Src src2 = Src{}, Mods mods = Mods());
  // VOP3 forms of the VOP1 / VOP2 / VOPC instructions (for modifiers, a scalar destination, or sources a 32 bit encoding cannot name).
  void vop3_of(Vop1 op, uint32_t vdst, Src src0, Mods mods = Mods());
  void vop3_of(Vop2 op, uint32_t vdst, Src src0, Src src1, Mods mods = Mods());
  void vop3_of(Vopc op, uint32_t sdst, Src src0, Src src1, Mods mods = Mods());   // the result mask goes to the SGPR `sdst`
  void vop3_of(Vop2 op, uint32_t vdst, Src src0, Src src1, Src select, Mods mods = Mods());   // v_cndmask_b32 with an SGPR as the select
  // The VOP3b form with a carry out to the SGPR `sdst` (v_add_co_u32, v_mad_u64_u32).
  void vop3b(Vop3 op, uint32_t vdst, uint32_t sdst, Src src0, Src src1, Src src2 = Src{});
  // Interpolation: lds_param_load of attribute `attr`, channel `chan` (M0 holds the primitive's parameter offset), then the two VINTERP steps.
  void lds_param_load(uint32_t vdst, uint32_t attr, uint32_t chan, uint32_t wait_vdst = 0);
  void vinterp(Vinterp op, uint32_t vdst, Src src0, Src src1, Src src2, Mods mods = Mods(), uint32_t wait_exp = 0);
  // Export: `enable` is a 4 bit mask of the sources.
  void exp(uint32_t target, uint32_t enable, uint32_t vsrc0, uint32_t vsrc1, uint32_t vsrc2, uint32_t vsrc3, bool done);
  // Buffer access: vdata (first of the registers), vaddr, srsrc (first SGPR of the quad), soffset (a scalar source), the 12 bit immediate
  // offset and the address modes.
  struct BufferMode {
    bool offen = false, idxen = false, glc = false, slc = false;
    uint32_t offset = 0;
  };
  void mubuf(Mubuf op, uint32_t vdata, uint32_t vaddr, uint32_t srsrc, Src soffset, BufferMode mode);
  // Global memory: a 64 bit address in vaddr (a pair) with saddr = NULL, or a 32 bit offset in vaddr from the SGPR pair `saddr`; a 13 bit
  // signed immediate.
  void global(Global op, uint32_t vdata, uint32_t vaddr, Src saddr, int32_t offset);
  // Image access: vdata, vaddr (the first of the coordinates), srsrc (first SGPR of the 8), ssamp (first SGPR of the 4), the component mask.
  void mimg(Mimg op, uint32_t vdata, uint32_t vaddr, uint32_t srsrc, uint32_t ssamp, uint32_t dmask, Dim dim, bool unorm = false);

 private:
  void put(uint32_t word);
  void bad() { ok_ = false; }
  void literal_of(const Src& a, const Src& b = Src{}, const Src& c = Src{});
  void vop3_raw(uint32_t op, uint32_t vdst, Src src0, Src src1, Src src2, Mods mods);
  List<uint32_t> words_;
  bool ok_ = true;
};

// Reading the code back (for the emulator and for tests): the length in dwords of the instruction starting at `words[0]`, 0 if it is not one
// this assembler makes or the words end inside it.
uint32_t instruction_length(ArrayView<const uint32_t> words);

}  // namespace rdna3
