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

// The SM 3.2 / 3.5 / 3.7 instruction encoder (Kepler GK110, GK208, GK20A, GK210): the NAK tables of
// docs/Hardware/Nvidia/ShaderIsa.Sm32Kepler.md, 64-bit instructions with the opcode at 63:52, a unit / form selector at 1:0 and the guard at
// 21:18 (5.2). Every opcode and field position comes from the generated rows (NvIsaSm32Table.hpp) through compile-time lookups.
//
// Operand forms (ShaderIsa.md 6.3). Destination 9:2, source 0 17:10 (always a register). An ALU-form operation takes source 1 as a register
// (30:23), a 19-bit immediate (41:23 with its sign at 59) or a constant-buffer word (offset / 4 in 36:23, buffer in 41:37), and source 2 as a
// register at 49:42; with source 2 a constant buffer, source 1 is the register at 49:42. The register and constant-buffer forms share an
// opcode and set the operand order in 63:62 (1 reg / c[] / reg, 2 reg / reg / c[], 3 reg / reg / reg), with 1:0 = 2; the immediate form has
// its own opcode and 1:0 = 1. A float immediate keeps bits 31:12 of the value (its low 12 bits must be zero); an integer one must sign-extend
// from 20 bits. FADD, FMUL, IADD, IMUL and LOP also have a 32-bit immediate form (54:23) for a value that does not fit 20 bits. An immediate
// carries no modifiers: the caller folds them into the value.
//
// The operations are the SM 5.x encoder's structures where they mean the same (the aliases below); a modifier the SM 3.2 form cannot carry
// is refused (BadModifier), never dropped. The scheduling words before every seven instructions are the scheduler's (NvIsaFraming.hpp
// kepler_* helpers). Every encode returns a status; on anything but Ok the output is untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm50Encoder.hpp"

namespace hardware::nv_isa {

using Sm32Status = Sm70Status;

// --- arithmetic (E9a) --------------------------------------------------------------------------------------------------------------------
using Sm32FAdd = Sm50FAdd;     // the 32-bit immediate form keeps source 1's negate and abs bits, and has no rounding or saturation
using Sm32FFma = Sm50FFma;
using Sm32FMul = Sm50FMul;
using Sm32FMnMx = Sm50FMnMx;
using Sm32Rro = Sm50Rro;       // register or constant-buffer source only
using Sm32MuFu = Sm50MuFu;     // no Sqrt or Tanh before SM 5.2 / 7.5
using Sm32FSet = Sm50FSet;
using Sm32FSetP = Sm50FSetP;
using Sm32DAdd = Sm50DAdd;
using Sm32DFma = Sm50DFma;
using Sm32DMnMx = Sm50DMnMx;
using Sm32DMul = Sm50DMul;
using Sm32DSetP = Sm50DSetP;
using Sm32Bfe = Sm50Bfe;
using Sm32Flo = Sm50Flo;       // register or constant-buffer source only
using Sm32IAdd2 = Sm50IAdd2;
using Sm32IMad = Sm50IMad;
using Sm32IMul = Sm50IMul;
using Sm32IMnMx = Sm50IMnMx;
using Sm32ISetP = Sm50ISetP;
using Sm32Lop2 = Sm50Lop2;
using Sm32PopC = Sm50PopC;
using Sm32Shf = Sm50Shf;
using Sm32Shl = Sm50Shl;
using Sm32Shr = Sm50Shr;

// FSWZ: per lane of the quad src0 op src1, with the quad shuffle of the second operand.
enum class Sm32SwzShuffle : uint8_t { Quad0 = 0, Quad1 = 1, Quad2 = 2, Quad3 = 3, SwapHorizontal = 4, SwapVertical = 5 };
struct Sm32FSwz {
  Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1; Sm50SwzOp ops[4] = {}; Sm32SwzShuffle shuffle = Sm32SwzShuffle::Quad0;
  Sm70Rounding rnd = Sm70Rounding::Rn; bool ftz = false, non_divergent = false;
};

// --- conversions and moves (E9b) ---------------------------------------------------------------------------------------------------------
// F2F, F2I, I2F and I2I take a register or a constant-buffer source (no immediate form on SM 3.2); I2F cannot take abs. MOV takes every
// immediate through its 32-bit form. PRMT: sel is the ALU slot (register, 20-bit immediate or c[]), src1 the register at 49:42. SHFL: lane is a
// register or an immediate 0-31, c a register or a 13-bit immediate.
using Sm32F2F = Sm50F2F;
using Sm32F2I = Sm50F2I;
using Sm32I2F = Sm50I2F;
using Sm32I2I = Sm50I2I;
using Sm32Mov = Sm50Mov;
using Sm32Prmt = Sm50Prmt;
using Sm32Sel = Sm50Sel;
using Sm32Shfl = Sm50Shfl;
using Sm32PSetP = Sm50PSetP;

// --- memory, attributes and system values (E9c) ----------------------------------------------------------------------------------------
// The cache operation of a load (the selector table of the SM32 set_ld_cache_op: the third value is CacheStreaming here) and of a store.
enum class Sm32LdCache : uint8_t { CacheAll = 0, CacheGlobal = 1, CacheStreaming = 2, CacheInvalidate = 3 };
using Sm32StCache = Sm50StCache;
// An address: a GPR (a 64-bit register pair for global memory with addr_64) plus a signed byte offset (global LD / ST 32 bits, local and
// shared 24 bits, ATOM 20 bits; CCTL holds offset / 4).
using Sm32Address = Sm50Address;
// LD / ST on global, local or shared memory; dst and data hold 1, 2 or 4 registers aligned to their count. Shared accesses take the default
// cache operation only (codegen writes none there).
struct Sm32Ld { Sm70Pred guard; Sm70Dst dst; Sm70MemSpace space = Sm70MemSpace::Global; Sm70MemType type = Sm70MemType::B32; Sm32Address address; Sm32LdCache cache = Sm32LdCache::CacheAll; };
struct Sm32St { Sm70Pred guard; Sm70Src data; Sm70MemSpace space = Sm70MemSpace::Global; Sm70MemType type = Sm70MemType::B32; Sm32Address address; Sm32StCache cache = Sm32StCache::WriteBack; };
// The shared-memory lock pair Kepler builds its shared atomics from: LDS.LOCK loads and sets `locked` when it took the lock; STS.UNLOCK
// stores, releases it and sets `locked` when the store happened. 32-bit addresses.
struct Sm32LdSharedLock { Sm70Pred guard; Sm70Dst dst; uint8_t locked = kSm70True; Sm70MemType type = Sm70MemType::B32; Sm32Address address; };
struct Sm32StSCheckUnlock { Sm70Pred guard; Sm70Src data; uint8_t locked = kSm70True; Sm70MemType type = Sm70MemType::B32; Sm32Address address; };
// ATOM on global memory only (Kepler has no shared atomics: LdSharedLock / StSCheckUnlock). Types U32, I32, U64, I64 and F32 (Add only);
// with dst none the result is discarded (RZ), which Exch may not do. CmpExch takes the compare and new values packed in data (two
// registers for U32, four for U64) and needs a destination.
using Sm32Atom = Sm50Atom;
// LDC: c[cb.cb_index][cb.cb_offset + offset register]; the byte offset (16 bits) is a multiple of the type's size.
using Sm32Ldc = Sm50Ldc;
using Sm32CctlOp = Sm50CctlOp;
using Sm32Cctl = Sm50Cctl;
using Sm32MemBar = Sm50MemBar;
// AL2P / ALD / AST: attribute address 11 bits (a multiple of 4).
using Sm32AL2P = Sm50AL2P;
using Sm32ALd = Sm50ALd;
using Sm32ASt = Sm50ASt;
// IPA: attribute address 11 bits (a multiple of 4); the index register and saturation are codegen's (17:10, bit 50).
using Sm32IpaFreq = Sm50IpaFreq;
using Sm32Ipa = Sm50Ipa;
enum class Sm32PixVal : uint8_t { MsCount = 0, CovMask = 1, Covered = 2, Offset = 3, CentroidOffset = 4, MyIndex = 5 };
struct Sm32PixLd { Sm70Pred guard; Sm70Dst dst; Sm32PixVal val = Sm32PixVal::CovMask; };
using Sm32S2R = Sm50S2R;
using Sm32Out = Sm50Out;
// VILD: the vertex index of input vertex `index` (a register) plus the 8-bit offset (geometry shaders).
struct Sm32ViLd { Sm70Pred guard; Sm70Dst dst; Sm70Src index = Sm70Src::zero(); uint8_t offset = 0; };

// The surface address helpers Kepler uses instead of SM 5.x surface instructions.
// SUCLAMP: clamps coords against the bounds packed in params (the ALU slot), plus the 6-bit immediate; out_of_bounds is a predicate written.
// The mode selects pitch-linear, block-linear or the layout stored in the descriptor; round rounds the bound down to 1-16 bytes.
enum class Sm32SuClampMode : uint8_t { StoredInDescriptor, PitchLinear, BlockLinear };
enum class Sm32SuClampRound : uint8_t { R1 = 0, R2 = 1, R4 = 2, R8 = 3, R16 = 4 };
struct Sm32SuClamp {
  Sm70Pred guard; Sm70Dst dst; uint8_t out_of_bounds = kSm70True; Sm70Src coords, params; uint8_t imm = 0;
  Sm32SuClampMode mode = Sm32SuClampMode::BlockLinear; Sm32SuClampRound round = Sm32SuClampRound::R1; bool is_s32 = false, is_2d = false;
};
// SUBFM: the bit field of x, y, z (src0, the ALU slot src1, the register src2); pdst a predicate written.
struct Sm32SuBfm { Sm70Pred guard; Sm70Dst dst; uint8_t pdst = kSm70True; Sm70Src src0, src1, src2; bool is_3d = false; };
// SUEAU: the effective address from off (a register), bit_field (the ALU slot) and addr (a register).
struct Sm32SuEau { Sm70Pred guard; Sm70Dst dst; Sm70Src off, bit_field, addr; };
// IMADSP: dst = src0 * src1 + src2 on the parts the types select; with from_src1 the types come from src1 itself.
enum class Sm32MadSpType : uint8_t { U32, U24, U16Hi, U16Lo, S32, S24, S16Hi, S16Lo };
struct Sm32IMadSp {
  Sm70Pred guard; Sm70Dst dst; Sm70Src src0, src1, src2; bool from_src1 = false;
  Sm32MadSpType type0 = Sm32MadSpType::U32, type1 = Sm32MadSpType::U24, type2 = Sm32MadSpType::U32;
};
// SULDGA / SUSTGA: a surface access through the address pair from SUEAU and the format from the descriptor (a register or c[]); out_of_bounds
// suppresses the access. SULDGA is binary (a memory type); SUSTGA binary or formatted (channel mask 0x1, 0x3 or 0xf).
enum class Sm32SuGaOffset : uint8_t { U32 = 0, S32 = 1, U8 = 2, S8 = 3 };
struct Sm32SuLdGa {
  Sm70Pred guard; Sm70Dst dst; Sm70MemType type = Sm70MemType::B32; Sm32SuGaOffset offset_mode = Sm32SuGaOffset::U32;
  Sm32LdCache cache = Sm32LdCache::CacheAll; Sm70Src format, addr; Sm70Pred out_of_bounds = Sm70Pred::never();
};
struct Sm32SuStGa {
  Sm70Pred guard; Sm70ImageAccess access; Sm32SuGaOffset offset_mode = Sm32SuGaOffset::U32; Sm32StCache cache = Sm32StCache::WriteBack;
  Sm70Src format, addr, data; Sm70Pred out_of_bounds = Sm70Pred::never();
};

// --- textures (E9d) ----------------------------------------------------------------------------------------------------------------------
// The SM 5.x structures: a bound texture is a 13-bit index; the components channel_mask selects go to consecutive registers from dst.
using Sm32TexDim = Sm50TexDim;
using Sm32LodMode = Sm50LodMode;
using Sm32TexOffset = Sm50TexOffset;
using Sm32TexQuery = Sm50TexQuery;
using Sm32TexRef = Sm50TexRef;
using Sm32Tex = Sm50Tex;
using Sm32Tld = Sm50Tld;
using Sm32Tld4 = Sm50Tld4;
using Sm32Tmml = Sm50Tmml;
using Sm32Txd = Sm50Txd;
using Sm32Txq = Sm50Txq;

// --- control (E9e) -----------------------------------------------------------------------------------------------------------------------
// BRA (predicable) and the stack pushes SSY, PBK, PCNT (guard PT only); offset = target - (branch + 8), a multiple of 8 in 24 signed bits.
using Sm32BranchOp = Sm50BranchOp;
using Sm32Branch = Sm50Branch;
using Sm32FlowOp = Sm50FlowOp;
using Sm32Flow = Sm50Flow;
using Sm32Nop = Sm50Nop;
// BAR: with neither id nor count NAK's BAR.SYNC 0; otherwise the GK110 codegen forms (id a register or an immediate 0-15, count a register, a
// 12-bit immediate or absent, the reductions with a predicate source).
using Sm32BarOp = Sm50BarOp;
using Sm32Bar = Sm50Bar;
// TEXDEPBAR: waits until at most `textures_left` texture results are outstanding (0-63; the scheduler keeps it at most 62).
struct Sm32TexDepBar { Sm70Pred guard; uint8_t textures_left = 0; };
using Sm32Vote = Sm50Vote;

class Sm32Encoder {
 public:
  explicit Sm32Encoder(const Generation& generation) : generation_(generation) {}

  [[nodiscard]] Sm32Status encode(const Sm32FAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32FFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32FMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32FMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Rro& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32MuFu& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32FSet& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32FSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32FSwz& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32DAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32DFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32DMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32DMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32DSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Bfe& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Flo& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32IAdd2& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32IMad& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32IMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32IMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32ISetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Lop2& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32PopC& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Shf& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Shl& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Shr& op, InstructionBits* out) const;

  [[nodiscard]] Sm32Status encode(const Sm32F2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32F2I& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32I2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32I2I& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Mov& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Prmt& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Sel& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Shfl& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32PSetP& op, InstructionBits* out) const;

  [[nodiscard]] Sm32Status encode(const Sm32Ld& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32St& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32LdSharedLock& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32StSCheckUnlock& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Atom& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Ldc& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Cctl& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32MemBar& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32AL2P& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32ALd& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32ASt& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Ipa& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32PixLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32S2R& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Out& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32ViLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32SuClamp& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32SuBfm& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32SuEau& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32IMadSp& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32SuLdGa& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32SuStGa& op, InstructionBits* out) const;

  [[nodiscard]] Sm32Status encode(const Sm32Tex& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Tld& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Tld4& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Tmml& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Txd& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Txq& op, InstructionBits* out) const;

  [[nodiscard]] Sm32Status encode(const Sm32Branch& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Flow& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Nop& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Bar& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32TexDepBar& op, InstructionBits* out) const;
  [[nodiscard]] Sm32Status encode(const Sm32Vote& op, InstructionBits* out) const;

 private:
  Generation generation_;
};

}  // namespace hardware::nv_isa
