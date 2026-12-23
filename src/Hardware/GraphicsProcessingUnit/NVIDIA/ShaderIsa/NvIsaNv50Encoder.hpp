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

// The NV50 (Tesla: G80, G84-G98, GT200, GT21x, MCP7x) instruction encoder: the codegen tables of docs/Hardware/Nvidia/ShaderIsa.Nv50Tesla.md
// with the framing of ShaderIsa.md 6.1, and the flow-control values of 6.1 that codegen does not emit (BAR with a thread count, TRAP, BRKPT,
// QUADON, QUADPOP, the indirect BRA) as envydis decodes them (ShaderIsa.Nv50Envydis.md). Every constant word and bit position comes from the
// generated rows (NvIsaNv50Table.hpp) through compile-time lookups.
//
// One encode gives the 64-bit long form of the instruction and, where the operation has one and its operands allow it, the 32-bit short form;
// nv50_layout (NvIsaNv50Layout.hpp) decides which one each instruction takes, and nv50_emit writes the program.
//
// Operands (6.1). The long form has the destination at 8:2 (bit 35 marks an output o[] or, with 127, the discard target), source slots at 9,
// 16 and 46 (7 bits), the source files in bits 24, 23 and 53 (setSrcFileBits): source 0 may be an attribute a[] (vertex and geometry
// programs; p[] with an address register in geometry programs) or shared memory s[] (compute programs), source 1 or source 2 (one of them) a
// constant c[0..15][], and source 1 a 32-bit immediate in the immediate form (bits 33:32 = 3, the value at 21:16 and 59:34), which has no guard,
// no condition-code write, a 6-bit destination and a 6-bit source 0. One memory operand may be indexed by an address register $a1-$a4 (27:26
// and 34; 27:26 only, $a1-$a3, in the 32-bit and immediate forms). The add form (FADD, DADD, UADD, QUADOP) puts source 1 in slot 2.
//
// The short form has no guard, no condition-code write and no exit or join bit, a 6-bit destination and 6-bit sources. The encoder offers it
// only when every operand is a GPR 0-63 (a short constant or attribute source keeps only 5 bits of offset and a 1-bit buffer; the long form is
// used for those), all lanes are written, and for the three-source forms the destination is source 2 (6.1).
//
// Registers are the field values: for the 16-bit operations (b16 MOV, UADD, logic and shift operations, IMUL, IMAD, ISAD and SET on U16 / S16)
// that is the 16-bit half register 2r + h; a 64-bit value is an even register pair; a texture vector is 1-4 consecutive registers. NV50 has
// no zero register; destination 127 discards. Every encode checks each value against its field and returns Ok or the reason; the output is
// written only on success.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Layout.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"

namespace hardware::nv_isa {

using Nv50Status = Sm70Status;

enum class Nv50ProgramType : uint8_t { Vertex, Geometry, Fragment, Compute };

// Which files an operand may live in. Input is a[] (vertex, geometry; v[] for INTERP), Shared s[] (compute), Const c[], Output o[] (a
// destination of vertex and geometry programs), Local l[], Global g[] (compute: `buffer` g0-g15 at the address in GPR `reg`), Flags a
// condition-code register $c0-$c3, Address an address register $a1-$a4.
enum class Nv50File : uint8_t { None, Gpr, Input, Shared, Const, Immediate, Output, Local, Global, Flags, Address };

// The element of a shared-memory source (setSrcFileBits: u8 0, u16 1, s16 2, 32-bit 3).
enum class Nv50SharedType : uint8_t { U8, U16, S16, B32 };

struct Nv50Operand {
  Nv50File file = Nv50File::None;
  uint8_t reg = 0;        // Gpr: the register field value; Global: the address GPR; Flags: $c0-$c3; Address: $a1-$a4
  uint8_t buffer = 0;     // Const: c0-c15; Global: g0-g15
  uint8_t index = 0;      // Input, Shared, Const, Output, Local: the address register $a1-$a4 added to the offset, 0 = none
  int32_t offset = 0;     // Input, Shared, Const, Output, Local: the byte offset
  uint32_t imm = 0;       // Immediate: the 32-bit value (a float as its bit pattern)
  Nv50SharedType shared_type = Nv50SharedType::B32;
  bool neg = false;
  bool abs = false;
  bool invert = false;    // NOT (logic operations; inverts an immediate source)

  static constexpr Nv50Operand gpr(uint8_t r) { Nv50Operand o; o.file = Nv50File::Gpr; o.reg = r; return o; }
  static constexpr Nv50Operand none() { return Nv50Operand{}; }
  static constexpr Nv50Operand immediate(uint32_t v) { Nv50Operand o; o.file = Nv50File::Immediate; o.imm = v; return o; }
  static constexpr Nv50Operand cbuf(uint8_t b, int32_t byte_offset, uint8_t a = 0) {
    Nv50Operand o; o.file = Nv50File::Const; o.buffer = b; o.offset = byte_offset; o.index = a; return o;
  }
  static constexpr Nv50Operand input(int32_t byte_offset, uint8_t a = 0) {
    Nv50Operand o; o.file = Nv50File::Input; o.offset = byte_offset; o.index = a; return o;
  }
  static constexpr Nv50Operand shared(int32_t byte_offset, Nv50SharedType t = Nv50SharedType::B32, uint8_t a = 0) {
    Nv50Operand o; o.file = Nv50File::Shared; o.offset = byte_offset; o.shared_type = t; o.index = a; return o;
  }
  static constexpr Nv50Operand output(int32_t byte_offset, uint8_t a = 0) {
    Nv50Operand o; o.file = Nv50File::Output; o.offset = byte_offset; o.index = a; return o;
  }
  static constexpr Nv50Operand local(int32_t byte_offset, uint8_t a = 0) {
    Nv50Operand o; o.file = Nv50File::Local; o.offset = byte_offset; o.index = a; return o;
  }
  static constexpr Nv50Operand global(uint8_t g, uint8_t address_gpr) {
    Nv50Operand o; o.file = Nv50File::Global; o.buffer = g; o.reg = address_gpr; return o;
  }
  static constexpr Nv50Operand flags(uint8_t c) { Nv50Operand o; o.file = Nv50File::Flags; o.reg = c; return o; }
  static constexpr Nv50Operand address(uint8_t a) { Nv50Operand o; o.file = Nv50File::Address; o.reg = a; return o; }
  constexpr Nv50Operand negated() const { Nv50Operand o = *this; o.neg = !o.neg; return o; }
  constexpr Nv50Operand absolute() const { Nv50Operand o = *this; o.abs = true; return o; }
  constexpr Nv50Operand inverted() const { Nv50Operand o = *this; o.invert = !o.invert; return o; }
};

// The guard of a long instruction: execute when condition `cond` holds on $c`reg` (FlagsRd, 43:39 and 45:44). Always: Tr on $c0.
struct Nv50Guard {
  Nv50Condition cond = Nv50Condition::Tr;
  uint8_t reg = 0;
  static constexpr Nv50Guard always() { return Nv50Guard{}; }
  static constexpr Nv50Guard when(Nv50Condition c, uint8_t r) { return Nv50Guard{c, r}; }
  constexpr bool is_always() const { return cond == Nv50Condition::Tr && reg == 0; }
};

enum class Nv50Type : uint8_t { None, U8, S8, U16, S16, U32, S32, U64, S64, F16, F32, F64, B128 };
// Rounding: to nearest, minus, plus, zero; the I variants round to an integral value in a float-to-float conversion (roundMode_CVT).
enum class Nv50Round : uint8_t { N, M, P, Z, NI, MI, PI, ZI };

enum class Nv50Op : uint8_t {
  // ALU
  Mov,       // GPR or output <- GPR or immediate; $c <-> GPR (FlagsRd / FlagsWr forms); GPR <- $a
  Add,       // FADD (F32), DADD (F64), UADD (U16 / U32 / S16 / S32: integer add; neg on a source makes it sub or subr, carry_in makes it addc)
  Sub,       // the same with source 1 negated
  Mul,       // FMUL (F32), DMUL (F64), IMUL (stype U16 / S16: 16 x 16 -> 32)
  Mad,       // FMAD (F32), DMAD (F64), IMAD (stype U16 / S16, sat with S16)
  Min, Max,  // F32, F64, U16, S16, U32, S32 (dtype)
  Sad,       // ISAD: |src0 - src1| + src2 (stype U16, S16, U32, S32)
  Set,       // SET: dst (and/or $c) <- src0 `cond` src1, stype F32, F64, U16, S16, U32, S32
  Cvt,       // CVT: dtype <- stype with rnd, neg, abs, sat
  PreSin, PreEx2,
  Sfn,       // the special function `sfn` of a 32-bit float
  Not, And, Or, Xor,   // b16 or b32 (dtype size)
  Shl, Shr,  // b16 or b32; Shr signed with an S type; source 1 a GPR, c[] or an immediate 0-127
  // address registers
  Arl,       // $a <- src0 << shift (shift 0-15)
  AAdd,      // $a <- $a(src0, or none) + 16-bit immediate offset
  // memory, attributes, system values
  Ld,        // dst <- src0 of dtype: Input (a[]; p[] when indexed in geometry programs), Shared (compute), Const, Local, Global (compute)
  St,        // dst <- src0 (the data register) of dtype: dst Output, Local, Global (compute) or Shared (compute)
  RdSv,      // dst <- $sr[sreg]
  PFetch,    // dst (GPR or $a) <- vertex `prim` of the input primitive (geometry)
  Interp,    // INTERP: dst <- v[src0] (mode flat, linear or perspective with 1/w in src1; centroid)
  QuadOp,    // QUADOP (fragment): per-lane add / subr / sub / mov2 of src0 and src1 (quad_ops), src0 of lane quad_lane
  Atom,      // global atomics on src0 (Global) with data src1 (CAS: compare src1, value src2), compute, G84 and later; dst none and an
             // operation other than Exch / Cas: RED
  Tex, Txq, TexPrep,
  Emit, Restart,   // geometry output
  Nop,
  Exit,      // a long NOP that takes the exit bit (layout: an explicit EXIT; folded into the instruction before it where 6.1 allows)
  Vote,      // VOTE.ANY / VOTE.ALL of the guard condition into $c (SM 1.2 and later)
  // flow control (6.1)
  Bra, BraIndirect, Call, Ret, PreBreak, Break, QuadOn, QuadPop, Bar, Trap, JoinAt, Brkpt, PreRet, Discard,
};

enum class Nv50Sfn : uint8_t { Rcp, Rsq, Lg2, Sin, Cos, Ex2 };
enum class Nv50InterpMode : uint8_t { Linear, Perspective, Flat };
enum class Nv50TexOp : uint8_t { Tex, Txb, Txl, Txf, Txg, Txlq };
enum class Nv50AtomOp : uint8_t { Add, Exch, Cas, Inc, Dec, Max, Min, And, Or, Xor };

// One instruction. Fields an operation does not use must keep their defaults (the encoder refuses what it would drop).
struct Nv50Instr {
  Nv50Op op = Nv50Op::Nop;
  Nv50Type dtype = Nv50Type::U32;
  Nv50Type stype = Nv50Type::U32;
  Nv50Round rnd = Nv50Round::N;
  bool sat = false;
  bool source_full_register = false;   // CVT from U8 / S8: the byte is the low byte of a 32-bit register (bit 46), not of a 16-bit half
  Nv50Operand dst;
  Nv50Operand src[3];
  Nv50Guard guard;
  bool flags_write = false;   // also write the condition flags of the result to $c`flags_reg` (FlagsWr, 38 and 37:36)
  uint8_t flags_reg = 0;
  bool carry_in = false;      // integer add / multiply-add with carry from $c`carry_reg` (the guard must be always)
  uint8_t carry_reg = 0;
  bool join = false;          // the join bit (33): the warp reconverges here
  uint8_t lanes = 0xf;        // MOV / LD from a[] or s[]: the quad lanes that write
  Nv50Condition cond = Nv50Condition::Tr;   // SET
  Nv50Sfn sfn = Nv50Sfn::Rcp;
  uint8_t shift = 0;          // ARL
  int32_t aadd_offset = 0;    // AADD: -0x8000 to 0xffff
  bool locked = false;        // LD shared .LOCK (writes $c flags_reg) / ST shared .UNLOCK (SM 1.2 and later)
  uint8_t sreg = 0;           // RDSV
  uint8_t prim = 0;           // PFETCH: vertex index 0-127
  Nv50InterpMode interp = Nv50InterpMode::Linear;
  bool centroid = false;
  uint8_t quad_ops = 0;       // QUADOP: two bits per lane (lane 0 at 7:6 ... lane 3 at 1:0): 0 add, 1 subr, 2 sub, 3 mov2
  uint8_t quad_lane = 0;      // QUADOP: the lane source 0 is read from, 0-3, or 4 (dx), 5 (dy)
  Nv50TexOp tex_op = Nv50TexOp::Tex;
  uint8_t texture = 0;        // 0-255
  uint8_t sampler = 0;        // 0-31
  uint8_t coordinates = 1;    // coordinate registers (with bias, lod and depth compare value): 1-4, from dst.reg
  uint8_t tex_mask = 0xf;     // components written, to consecutive registers from dst.reg
  bool cube = false;
  bool use_offsets = false;
  int8_t offsets[3] = {0, 0, 0};   // -8 to 7
  bool live_only = false;
  bool deriv_all = false;
  Nv50AtomOp atom = Nv50AtomOp::Add;
  uint32_t target = 0;        // flow: the absolute code address (a multiple of 4; patched with nv50_patch_target after layout)
  bool limit = false;         // CALL, PRERET, the indirect BRA: the "lim" flag (38)
  uint8_t barrier = 0;        // BAR: 0-15
  uint16_t thread_count = 0;  // BAR: 1-4095, 0 = all threads
  bool arrive = true;         // BAR: the inc modifier (25)
  bool wait = true;           // BAR: the wait modifier (26)
  bool vote_all = false;      // VOTE.ALL instead of VOTE.ANY
};

struct Nv50Encoded {
  uint64_t long_word = 0;
  uint32_t short_word = 0;   // valid when layout.short_form
  Nv50LayoutInstr layout;     // for nv50_layout
  bool has_target = false;   // the long word holds a code address (BRA, CALL, PREBREAK, JOINAT, PRERET) for nv50_patch_target
};

class Nv50Encoder {
 public:
  Nv50Encoder(const Generation& generation, Nv50ProgramType type) : generation_(generation), type_(type) {}
  [[nodiscard]] Nv50Status encode(const Nv50Instr& instr, Nv50Encoded* out) const;

  bool fp64() const { return generation_.sm == 13; }            // GT200: the envydis FP64 group
  bool sm11() const { return generation_.chipset >= 0x84; }    // G84 and later
  bool sm12() const { return generation_.sm >= 12; }           // GT200, GT21x, MCP7x
  bool d3d10_1() const { return generation_.sm == 12; }         // GT21x (chipset 0xa3-0xaf)

 private:
  [[nodiscard]] Nv50Status encode_alu(const Nv50Instr& instr, Nv50Encoded* out) const;
  [[nodiscard]] Nv50Status encode_memory(const Nv50Instr& instr, Nv50Encoded* out) const;
  [[nodiscard]] Nv50Status encode_control(const Nv50Instr& instr, Nv50Encoded* out) const;

  Generation generation_;
  Nv50ProgramType type_;
};

// Rewrites the code address of a flow instruction after layout (26:11 and 51:46 in 4-byte units). False for a target not a multiple of 4,
// beyond 22 bits of units, or a word that is not a long flow instruction.
[[nodiscard]] bool nv50_patch_target(uint64_t& long_word, uint32_t target);

// Writes the laid-out program (nv50_layout over the encoded instructions' layout fields) as 32-bit words: each placed instruction in its form,
// the exit bit on those that carry it, an appended EXIT as a long NOP with the exit bit. False (words left empty) when a placed instruction
// asks for a short form the encoding does not have, or an exit bit the long form cannot take.
[[nodiscard]] bool nv50_emit(ArrayView<const Nv50Encoded> program, ArrayView<const Nv50Placed> placed, List<uint32_t>& words);

}  // namespace hardware::nv_isa
