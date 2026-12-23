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

// The SM 5.x / 6.x instruction encoder (Maxwell and Pascal): the NAK tables of docs/Hardware/Nvidia/ShaderIsa.Sm50Maxwell.md, 64-bit
// instructions with the guard at 19:16 (5.2). Every opcode and field position comes from the generated rows (NvIsaSm50Table.hpp) through
// compile-time lookups by the document's text.
//
// Operand forms. Most operations have one variable operand slot (the "B" slot: source 1, or the single source of a unary operation) that
// takes a register (27:20), a 19-bit immediate (38:20 with its sign at 56) or a constant-buffer word (38:20: offset / 4 in 13:0, buffer in
// 18:14), each with its own opcode. A float immediate keeps bits 31:12 of the value (its low 12 bits must be zero; for an F64 operand the
// immediate is the high word and the low word must be zero); an integer immediate must sign-extend from 20 bits. Where the table has a
// 32-bit immediate form (FADD, FMUL, IADD, IMUL, LOP, MOV) a value that does not fit 20 bits takes that form, with the fewer modifiers it
// carries; a modifier the chosen form cannot carry is refused (BadModifier), never dropped. The three-source operations (FFMA, DFMA, IMAD)
// also take a constant-buffer source 2, with source 1 then a register at 46:39.
//
// Operands are the SM 7.0 encoder's types (Sm70Src, Sm70Dst, Sm70Pred): GPRs R0-R254, RZ = 255, predicates P0-P6 and PT = 7. Uniform
// registers and bindless constant buffers do not exist before SM 7.5 and are refused (BadOperand).
//
// The control word of each bundle of three (6.4) is the scheduler's (NvIsaFraming.hpp maxwell_* helpers); branch offsets go through
// set_branch_offset. Every encode returns a status; on anything but Ok the output is untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm70Encoder.hpp"

namespace hardware::nv_isa {

using Sm50Status = Sm70Status;

// --- arithmetic --------------------------------------------------------------------------------------------------------------------------------

struct Sm50FAdd { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; bool saturate = false, ftz = false; Sm70Rounding rnd = Sm70Rounding::Rn; };
// FFMA / FMUL: the product's sign is src0.neg ^ src1.neg (abs is not encodable); FFMA's addend may be negated.
struct Sm50FFma { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; bool saturate = false, ftz = false, dnz = false; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm50FMul { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; bool saturate = false, ftz = false, dnz = false; Sm70Rounding rnd = Sm70Rounding::Rn; };
// min: the predicate selecting the minimum (PT = min, !PT = max).
struct Sm50FMnMx { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred min; bool ftz = false; };
enum class Sm50RroOp : uint8_t { SinCos = 0, Exp2 = 1 };
// RRO: the range reduction before MUFU.SIN/COS (SinCos) or MUFU.EX2 (Exp2).
struct Sm50Rro { Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm50RroOp op = Sm50RroOp::SinCos; };
// MUFU: Sqrt from SM 5.2; Tanh does not exist before SM 7.5.
struct Sm50MuFu { Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm70MuFuOp op = Sm70MuFuOp::Rcp; };
// FSET writes 1.0 / 0.0 (the BF form); accum is combined with the comparison by AND (the table's "True" predicate).
struct Sm50FSet { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq; Sm70Pred accum; bool ftz = false; };
struct Sm50FSetP {
  Sm70Pred guard; uint8_t dst = kSm70True; Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq; Sm70PredSetOp set_op = Sm70PredSetOp::And;
  Sm70Pred accum; bool ftz = false;
};
enum class Sm50SwzOp : uint8_t { Add = 0, SubLeft = 1, SubRight = 2, MoveLeft = 3 };
// FSWZADD: per lane of the quad, src0 op src1; non_divergent is the NDV bit.
struct Sm50FSwzAdd {
  Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm50SwzOp ops[4] = {}; Sm70Rounding rnd = Sm70Rounding::Rn; bool ftz = false, non_divergent = false;
};
struct Sm50DAdd { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm50DFma { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm50DMnMx { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred min; };
struct Sm50DMul { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Rounding rnd = Sm70Rounding::Rn; };
struct Sm50DSetP {
  Sm70Pred guard; uint8_t dst = kSm70True; Sm70Src src0, src1; Sm70FloatCmp cmp = Sm70FloatCmp::OrdEq; Sm70PredSetOp set_op = Sm70PredSetOp::And;
  Sm70Pred accum;
};

// BFE: extract from base the field range (bits 7:0 position, 15:8 width; an immediate range is at most 0xffff).
struct Sm50Bfe { Sm70Pred guard; Sm70Dst dst; Sm70Src base, range; bool is_signed = false, reverse = false; };
// FLO: src.neg is the bitwise not of the source.
struct Sm50Flo { Sm70Pred guard; Sm70Dst dst; Sm70Src src; bool is_signed = false, return_shift_amount = false; };
// IADD: dst = src0 + src1 (each may be negated; with `extended`, IADD.X: bitwise not, plus the carry flag); carry_out writes the carry flag.
struct Sm50IAdd2 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; bool extended = false, carry_out = false; };
// IMAD: dst = src0 * src1 + src2; the product is negated by src0.neg ^ src1.neg, the addend by src2.neg.
struct Sm50IMad { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; bool is_signed = false; };
// IMUL: the signedness of each source; high returns the high 32 bits.
struct Sm50IMul { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; bool src0_signed = false, src1_signed = false, high = false; };
struct Sm50IMnMx { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred min; bool is_signed = false; };
struct Sm50ISetP {
  Sm70Pred guard; uint8_t dst = kSm70True; Sm70Src src0, src1; Sm70IntCmp cmp = Sm70IntCmp::Eq; bool is_signed = false;
  Sm70PredSetOp set_op = Sm70PredSetOp::And; Sm70Pred accum; bool ex = false;
};
enum class Sm50LogicOp : uint8_t { And = 0, Or = 1, Xor = 2, PassB = 3 };
// LOP: src0 op src1, each source may be inverted (neg = bitwise not).
struct Sm50Lop2 { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm50LogicOp op = Sm50LogicOp::And; };
// POPC: src.neg is the bitwise not of the source.
struct Sm50PopC { Sm70Pred guard; Sm70Dst dst; Sm70Src src; };
// SHF: funnel shift of high:low by `shift` (a register or immediate). The right form returns the low word, or with dst_high (SHF.R.HI) the
// high word; the left form returns the high word.
struct Sm50Shf {
  Sm70Pred guard; Sm70Dst dst; Sm70Src low, high, shift; Sm70ShfType type = Sm70ShfType::U32; bool right = false, dst_high = false, wrap = false;
};
struct Sm50Shl { Sm70Pred guard; Sm70Dst dst; Sm70Src src, shift; bool wrap = false; };
struct Sm50Shr { Sm70Pred guard; Sm70Dst dst; Sm70Src src, shift; bool is_signed = false, wrap = false; };

// --- conversions and moves -----------------------------------------------------------------------------------------------------------------

enum class Sm50FloatType : uint8_t { F16 = 1, F32 = 2, F64 = 3 };   // value: log2 of the size in bytes (the 9:8 / 11:10 fields)
enum class Sm50IntType : uint8_t { U8, S8, U16, S16, U32, S32, U64, S64 };
// F2F: an F16 source takes its half by src.swizzle (H1 is the upper half); integer_rnd rounds to an integer in the float type (FRND).
struct Sm50F2F {
  Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm50FloatType dst_type = Sm50FloatType::F32, src_type = Sm50FloatType::F32;
  Sm70Rounding rnd = Sm70Rounding::Rn; bool integer_rnd = false, ftz = false;
};
struct Sm50F2I {
  Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm50IntType dst_type = Sm50IntType::S32; Sm50FloatType src_type = Sm50FloatType::F32;
  Sm70Rounding rnd = Sm70Rounding::Rz; bool ftz = false;
};
// I2F: src.neg is the integer negate of the source.
struct Sm50I2F {
  Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm50FloatType dst_type = Sm50FloatType::F32; Sm50IntType src_type = Sm50IntType::S32;
  Sm70Rounding rnd = Sm70Rounding::Rn;
};
// I2I: neg, abs and saturate are the operation's (the source carries no modifier).
struct Sm50I2I {
  Sm70Pred guard; Sm70Dst dst; Sm70Src src; Sm50IntType dst_type = Sm50IntType::S32, src_type = Sm50IntType::S32;
  bool neg = false, abs = false, saturate = false;
};
// MOV: quad_lanes selects the lanes of the quad written (0xf: all).
struct Sm50Mov { Sm70Pred guard; Sm70Dst dst; Sm70Src src; uint8_t quad_lanes = 0xf; };
enum class Sm50PrmtMode : uint8_t { Index = 0, Forward4Extract = 1, Backward4Extract = 2, Replicate8 = 3, EdgeClampLeft = 4, EdgeClampRight = 5, Replicate16 = 6 };
struct Sm50Prmt { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, sel; Sm50PrmtMode mode = Sm50PrmtMode::Index; };
struct Sm50Sel { Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm70Pred cond; };
enum class Sm50ShflOp : uint8_t { Idx = 0, Up = 1, Down = 2, Bfly = 3 };
// SHFL: lane (register or immediate 0-31) and c (register or 13-bit immediate: the clamp and segment mask); in_bounds is a predicate written.
struct Sm50Shfl { Sm70Pred guard; Sm70Dst dst; uint8_t in_bounds = kSm70True; Sm70Src src, lane, c; Sm50ShflOp op = Sm50ShflOp::Idx; };
// PSETP: dst0 = (src0 op0 src1) op1 src2; dst1 the same with the first comparison inverted (the hardware's second result).
struct Sm50PSetP {
  Sm70Pred guard; uint8_t dst0 = kSm70True, dst1 = kSm70True; Sm70Pred src0, src1, src2;
  Sm70PredSetOp op0 = Sm70PredSetOp::And, op1 = Sm70PredSetOp::And;
};

// --- control (E8e) ----------------------------------------------------------------------------------------------------------------------

// The relative branches: BRA (predicable), and the stack pushes SSY, PBK and PCNT (not predicable: the guard must be PT). `offset` is the
// target minus (the branch address + 8), a multiple of 8 within 24 signed bits (set_rel_offset; set_branch_offset can rewrite it later).
enum class Sm50BranchOp : uint8_t { Bra, Ssy, PBk, PCnt };
struct Sm50Branch { Sm70Pred guard; Sm50BranchOp op = Sm50BranchOp::Bra; int32_t offset = 0; };
// The stack pops and the other flow instructions without operands; each tests the condition code "always" (0xf).
enum class Sm50FlowOp : uint8_t { Sync, Brk, Cont, Exit, Kill };
struct Sm50Flow { Sm70Pred guard; Sm50FlowOp op = Sm50FlowOp::Exit; };
struct Sm50Nop { Sm70Pred guard; };
// BAR. With neither id nor count it is NAK's BAR.SYNC on barrier 0 (the id from RZ). Otherwise the GM107 codegen forms: the barrier id a
// register or an immediate (0-15), the thread count a register, an immediate (12 bits) or absent; the reductions take a predicate source.
enum class Sm50BarOp : uint8_t { Sync, Arrive, RedPopc, RedAnd, RedOr };
struct Sm50Bar { Sm70Pred guard; Sm50BarOp op = Sm50BarOp::Sync; Sm70Src id, count; Sm70Pred pred; };
enum class Sm50VoteOp : uint8_t { All = 0, Any = 1, Eq = 2 };
// VOTE: the ballot into a GPR (none: RZ) and the vote into a predicate (PT: none).
struct Sm50Vote { Sm70Pred guard; Sm70Dst ballot; uint8_t vote = kSm70True; Sm70Pred pred; Sm50VoteOp op = Sm50VoteOp::All; };

// --- memory, attributes and system values (E8c) ------------------------------------------------------------------------------------------
// The memory types and spaces are the SM 7.0 encoder's (the values of set_mem_type are the same on SM 5.x). Offsets are byte offsets in
// two's complement within their field (LD/ST 24 bits, global ATOM 20 bits; the shared ATOM and CCTL fields hold offset / 4).

// The cache operation of a load or store (the selector tables of set_ld_cache_op / set_st_cache_op). The backend chooses it: the document
// gives the values but not NAK's choice from the memory order. Local and shared accesses take only the default (CacheAll / WriteBack).
enum class Sm50LdCache : uint8_t { CacheAll = 0, CacheGlobal = 1, CacheIncoherent = 2, CacheInvalidate = 3 };
enum class Sm50StCache : uint8_t { WriteBack = 0, CacheGlobal = 1, CacheStreaming = 2, WriteThrough = 3 };
// An address: a GPR (a 64-bit register pair for global memory with addr_64) plus a signed byte offset.
struct Sm50Address { Sm70Src addr = Sm70Src::zero(); bool addr_64 = false; int32_t offset = 0; };
// LD / ST: dst and data hold 1, 2 or 4 registers (B64, B128) aligned to their size.
struct Sm50Ld { Sm70Pred guard; Sm70Dst dst; Sm70MemSpace space = Sm70MemSpace::Global; Sm70MemType type = Sm70MemType::B32; Sm50Address address; Sm50LdCache cache = Sm50LdCache::CacheAll; };
struct Sm50St { Sm70Pred guard; Sm70Src data; Sm70MemSpace space = Sm70MemSpace::Global; Sm70MemType type = Sm70MemType::B32; Sm50Address address; Sm50StCache cache = Sm50StCache::WriteBack; };
// ATOM (global; with dst none the reduction RED) and ATOMS (shared). Types U32, I32, U64, I64 and, for a global Add only, F32. CmpExch
// takes the compare value and the new value packed in data (data and data + 1 for 32 bits, data .. data + 3 for 64 bits) and needs a
// destination; Exch has no reduction form. Shared atomics take 32-bit addresses and a multiple-of-4 offset.
struct Sm50Atom {
  Sm70Pred guard; Sm70Dst dst; Sm70MemSpace space = Sm70MemSpace::Global; Sm70AtomOp op = Sm70AtomOp::Add; Sm70AtomType type = Sm70AtomType::U32;
  Sm50Address address; Sm70Src data;
};
// LDC: c[cb.cb_index][cb.cb_offset + offset register]; the byte offset is a multiple of the type's size (16 bits).
struct Sm50Ldc { Sm70Pred guard; Sm70Dst dst; Sm70Src cb; Sm70Src offset = Sm70Src::zero(); Sm70MemType type = Sm70MemType::B32; Sm70LdcMode mode = Sm70LdcMode::Indexed; };
enum class Sm50CctlOp : uint8_t { Qry1 = 0, Pf1 = 1, Pf1_5 = 2, Pf2 = 3, Wb = 4, Iv = 5, IvAll = 6, Rs = 7 };
// CCTL on global (64-bit addresses allowed) or shared memory; the offset is a multiple of 4.
struct Sm50Cctl { Sm70Pred guard; Sm70MemSpace space = Sm70MemSpace::Global; Sm50CctlOp op = Sm50CctlOp::IvAll; Sm50Address address; };
struct Sm50MemBar { Sm70Pred guard; Sm70MemScope scope = Sm70MemScope::Gpu; };
// AL2P: the physical address of attribute `addr` (11 bits) plus the offset register. ALD / AST: 1-4 components of attribute `addr`
// (10 bits, a multiple of 4) of vertex `vertex`, plus the offset register; dst and data aligned to the component count.
struct Sm50AL2P { Sm70Pred guard; Sm70Dst dst; Sm70Src offset = Sm70Src::zero(); uint16_t addr = 0; bool output = false; };
struct Sm50ALd { Sm70Pred guard; Sm70Dst dst; Sm70Src vertex = Sm70Src::zero(), offset = Sm70Src::zero(); uint16_t addr = 0; uint8_t comps = 1; bool patch = false, output = false; };
struct Sm50ASt { Sm70Pred guard; Sm70Src data, vertex = Sm70Src::zero(), offset = Sm70Src::zero(); uint16_t addr = 0; uint8_t comps = 1; bool patch = false; };
enum class Sm50IpaFreq : uint8_t { Pass = 0, PassMulW = 1, Constant = 2, State = 3 };
// IPA: interpolates attribute `addr` (10 bits, a multiple of 4; plus the index register, the codegen form with bit 38). PassMulW
// multiplies by inv_w (a GPR, RZ otherwise); the Offset location takes the offset register (RZ otherwise).
struct Sm50Ipa {
  Sm70Pred guard; Sm70Dst dst; uint16_t addr = 0; Sm70Src index = Sm70Src::zero(); Sm70IpaLoc loc = Sm70IpaLoc::Default;
  Sm50IpaFreq freq = Sm50IpaFreq::Pass; Sm70Src inv_w = Sm70Src::zero(), offset = Sm70Src::zero(); bool saturate = false;
};
struct Sm50Isberd { Sm70Pred guard; Sm70Dst dst; Sm70Src offset = Sm70Src::zero(); };
enum class Sm50PixVal : uint8_t { CovMask = 1, Covered = 2, Offset = 3, CentroidOffset = 4, MyIndex = 5 };
struct Sm50PixLd { Sm70Pred guard; Sm70Dst dst; Sm50PixVal val = Sm50PixVal::CovMask; };
// S2R and CS2R read system register `index` (5.3) into one GPR.
struct Sm50S2R { Sm70Pred guard; Sm70Dst dst; uint8_t index = 0; };
struct Sm50CS2R { Sm70Pred guard; Sm70Dst dst; uint8_t index = 0; };
// OUT (geometry): emits and/or cuts on `stream` (a register, 20-bit immediate or constant) with the handle of the previous OUT.
struct Sm50Out { Sm70Pred guard; Sm70Dst dst; Sm70Src handle = Sm70Src::zero(), stream = Sm70Src::zero(); Sm70OutType type = Sm70OutType::Emit; };

// --- textures and surfaces (E8d) --------------------------------------------------------------------------------------------------------
// Values as the helper tables of ShaderIsa.Sm50Maxwell.md give them (checked against the text at compile time).
enum class Sm50TexDim : uint8_t { D1 = 0, Array1D = 1, D2 = 2, Array2D = 3, D3 = 4, Cube = 6, ArrayCube = 7 };
enum class Sm50LodMode : uint8_t { Auto = 0, Zero = 1, Bias = 2, Lod = 3 };
// Texel offsets: none, an immediate offset (AddOffI) or per-pixel offsets (PerPx, TLD4 only).
enum class Sm50TexOffset : uint8_t { None = 0, AddOffI = 1, PerPx = 2 };
enum class Sm50TexQuery : uint8_t { Dimension = 1, TextureType = 2, SamplerPos = 5 };
// The texture: bound (a 13-bit index into the bound texture slots) or bindless (the handle travels in the source registers).
struct Sm50TexRef {
  bool bindless = true;
  uint16_t index = 0;
  static constexpr Sm50TexRef handle_in_register() { return Sm50TexRef{}; }
  static constexpr Sm50TexRef bound(uint16_t index) { return Sm50TexRef{false, index}; }
};
// The sampling operations write the components channel_mask selects (1-15) to consecutive registers from dst, aligned to their count;
// src0 and src1 are packed register vectors (either may be RZ).
struct Sm50Tex {
  Sm70Pred guard; Sm50TexRef tex; Sm70Dst dst; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero(); Sm50TexDim dim = Sm50TexDim::D2;
  uint8_t channel_mask = 0xf; Sm50LodMode lod = Sm50LodMode::Auto; Sm50TexOffset offset = Sm50TexOffset::None; bool non_divergent = false;
  bool z_cmpr = false, nodep = false;
};
// TLD: the level is zero (Zero) or given (Lod).
struct Sm50Tld {
  Sm70Pred guard; Sm50TexRef tex; Sm70Dst dst; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero(); Sm50TexDim dim = Sm50TexDim::D2;
  uint8_t channel_mask = 0xf; Sm50LodMode lod = Sm50LodMode::Zero; Sm50TexOffset offset = Sm50TexOffset::None; bool multisample = false, nodep = false;
};
// TLD4 (gather): component selects the channel gathered (0-3).
struct Sm50Tld4 {
  Sm70Pred guard; Sm50TexRef tex; Sm70Dst dst; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero(); Sm50TexDim dim = Sm50TexDim::D2;
  uint8_t channel_mask = 0xf; Sm50TexOffset offset = Sm50TexOffset::None; uint8_t component = 0; bool z_cmpr = false, nodep = false;
};
struct Sm50Tmml {
  Sm70Pred guard; Sm50TexRef tex; Sm70Dst dst; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero(); Sm50TexDim dim = Sm50TexDim::D2;
  uint8_t channel_mask = 0x3; bool non_divergent = false, nodep = false;
};
struct Sm50Txd {
  Sm70Pred guard; Sm50TexRef tex; Sm70Dst dst; Sm70Src src0 = Sm70Src::zero(), src1 = Sm70Src::zero(); Sm50TexDim dim = Sm50TexDim::D2;
  uint8_t channel_mask = 0xf; Sm50TexOffset offset = Sm50TexOffset::None; bool nodep = false;
};
struct Sm50Txq {
  Sm70Pred guard; Sm50TexRef tex; Sm70Dst dst; Sm70Src src = Sm70Src::zero(); Sm50TexQuery query = Sm50TexQuery::Dimension;
  uint8_t channel_mask = 0xf; bool nodep = false;
};
// SULD / SUST / SUATOM: the surface handle is a GPR (NAK) or a 13-bit immediate slot (the codegen form, bit 51); coordinates are a packed
// register vector. A surface access is formatted (channel_mask 0x1, 0x3 or 0xf) or binary (a memory type), as on SM 7.0.
struct Sm50SuLd {
  Sm70Pred guard; Sm70Dst dst; Sm70Src coord, handle; Sm70ImageDim dim = Sm70ImageDim::D2; Sm70ImageAccess access;
  Sm50LdCache cache = Sm50LdCache::CacheAll;
};
struct Sm50SuSt {
  Sm70Pred guard; Sm70Src coord, data, handle; Sm70ImageDim dim = Sm70ImageDim::D2; Sm70ImageAccess access; Sm50StCache cache = Sm50StCache::WriteBack;
};
// SUATOM (with dst none: the reduction form). Types U32, I32, U64, I64 and F32 (Add only); CmpExch takes the compare value and the new value
// packed in data.
struct Sm50SuAtom {
  Sm70Pred guard; Sm70Dst dst; Sm70Src coord, data, handle; Sm70ImageDim dim = Sm70ImageDim::D2; Sm70AtomOp op = Sm70AtomOp::Add;
  Sm70AtomType type = Sm70AtomType::U32;
};

class Sm50Encoder {
 public:
  explicit Sm50Encoder(const Generation& generation) : generation_(generation) {}

  [[nodiscard]] Sm50Status encode(const Sm50FAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50FFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50FMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50FMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Rro& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50MuFu& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50FSet& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50FSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50FSwzAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50DAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50DFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50DMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50DMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50DSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Bfe& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Flo& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50IAdd2& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50IMad& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50IMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50IMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50ISetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Lop2& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50PopC& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Shf& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Shl& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Shr& op, InstructionBits* out) const;

  [[nodiscard]] Sm50Status encode(const Sm50F2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50F2I& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50I2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50I2I& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Mov& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Prmt& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Sel& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Shfl& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50PSetP& op, InstructionBits* out) const;

  [[nodiscard]] Sm50Status encode(const Sm50Branch& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Flow& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Nop& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Bar& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Vote& op, InstructionBits* out) const;

  [[nodiscard]] Sm50Status encode(const Sm50Ld& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50St& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Atom& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Ldc& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Cctl& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50MemBar& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50AL2P& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50ALd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50ASt& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Ipa& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Isberd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50PixLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50S2R& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50CS2R& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Out& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Tex& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Tld& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Tld4& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Tmml& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Txd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50Txq& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50SuLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50SuSt& op, InstructionBits* out) const;
  [[nodiscard]] Sm50Status encode(const Sm50SuAtom& op, InstructionBits* out) const;

 private:
  Generation generation_;
};

// Whether an immediate fits the 20-bit B-slot form: a float keeps bits 31:12 (its low 12 bits must be zero), an integer must sign-extend
// from 20 bits.
inline constexpr bool sm50_float_imm_fits(uint32_t value) { return (value & 0xfffu) == 0; }
inline constexpr bool sm50_int_imm_fits(uint32_t value) {
  const uint32_t top = value & 0xfff80000u;
  return top == 0 || top == 0xfff80000u;
}

}  // namespace hardware::nv_isa
