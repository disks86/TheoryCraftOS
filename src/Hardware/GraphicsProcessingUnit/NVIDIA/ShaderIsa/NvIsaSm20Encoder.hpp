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

// The SM 2.x / 3.0 instruction encoder (Fermi GF100-GF119 and Kepler A GK104-GK107): the NAK tables of
// docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md, 64-bit instructions with the functional unit at 2:0, the opcode at 63:58 and the guard at
// 13:10 (5.2). Every opcode and field position comes from the generated rows (NvIsaSm20Table.hpp) through compile-time lookups; where the
// NAK rows leave something out (the CCTL opcodes, the BAR forms beyond BAR.SYNC 0, the SM 2.x shared-memory lock forms) the NVC0 codegen
// rows of the same file give it.
//
// Operand forms (ShaderIsa.md 6.2). Destination 19:14, source 0 25:20 (always a register), source 2 54:49. Source 1 (the "variable slot")
// is a register at 31:26, a constant-buffer word (16-bit byte offset at 41:26, buffer 0-15 at 45:42) or a 20-bit immediate (44:26 with its
// sign at 45), the kind at 47:46 (0 register, 1 c[], 2 c[] in the source-1 slot with source 1 moved to 54:49, 3 immediate). A float
// immediate keeps bits 31:12 of the value (its low 12 bits must be zero; for a double the high word); an integer must sign-extend from 20
// bits. FADD, FFMA, FMUL, IADD, IMUL, LOP and MOV have a 32-bit immediate form on unit Imm32 (57:26) for a value that does not fit 20 bits.
// Form B (one source) puts it in the source-1 slot and leaves 25:20 zero, as NAK does. GPRs are R0-R62 and RZ = 63; predicates P0-P6, PT 7.
//
// The operations are the SM 5.x and SM 3.2 encoders' structures where they mean the same (the aliases below); a modifier the SM 2.x form
// cannot carry is refused (BadModifier), never dropped. SM 3.0 adds the Kepler scheduling words before every seven instructions (the
// scheduler's, NvIsaFraming.hpp kepler_* helpers). Every encode returns a status; on anything but Ok the output is untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaSm32Encoder.hpp"

namespace hardware::nv_isa {

using Sm20Status = Sm70Status;

// --- arithmetic (E10a) -------------------------------------------------------------------------------------------------------------------
// The float modifiers (source 0 / 1 negate and abs at 9 / 8 / 7 / 6) apply to every source-1 kind, an immediate included. The 32-bit
// immediate forms: FADD keeps the negate and abs bits and FTZ but has no rounding or saturation; FMUL has no product sign or rounding (57 is
// the immediate's top bit); FFMA needs source 2 to be the destination register and takes no rounding or saturation (as NAK legalizes it).
using Sm20FAdd = Sm50FAdd;
using Sm20FFma = Sm50FFma;     // no abs; the product sign is src0.neg ^ src1.neg
using Sm20FMul = Sm50FMul;     // no abs
using Sm20FMnMx = Sm50FMnMx;
using Sm20Rro = Sm50Rro;
using Sm20MuFu = Sm50MuFu;     // register source; no Sqrt or Tanh
using Sm20FSet = Sm50FSet;
using Sm20FSetP = Sm50FSetP;
using Sm20FSwz = Sm32FSwz;     // registers only
using Sm20DAdd = Sm50DAdd;
using Sm20DFma = Sm50DFma;     // no abs
using Sm20DMnMx = Sm50DMnMx;
using Sm20DMul = Sm50DMul;     // no abs
using Sm20DSetP = Sm50DSetP;
using Sm20Bfe = Sm50Bfe;
using Sm20Flo = Sm50Flo;
using Sm20IAdd2 = Sm50IAdd2;
using Sm20IMad = Sm50IMad;
using Sm20IMul = Sm50IMul;
using Sm20IMnMx = Sm50IMnMx;
using Sm20ISetP = Sm50ISetP;
using Sm20Lop2 = Sm50Lop2;
using Sm20PopC = Sm50PopC;
using Sm20Shl = Sm50Shl;
using Sm20Shr = Sm50Shr;

// --- conversions and moves (E10b) --------------------------------------------------------------------------------------------------------
// F2F, F2I, I2F and I2I take a register, constant-buffer or 20-bit immediate source (form B). I2F has no source negate or abs. MOV takes a
// 20-bit immediate in form B and any other through its 32-bit form. PRMT: sel is the variable slot, src1 the register at 54:49. SHFL: lane a
// register or an immediate 0-31, c a register or a 13-bit immediate.
using Sm20F2F = Sm50F2F;
using Sm20F2I = Sm50F2I;
using Sm20I2F = Sm50I2F;
using Sm20I2I = Sm50I2I;
using Sm20Mov = Sm50Mov;
using Sm20Prmt = Sm50Prmt;
using Sm20Sel = Sm50Sel;
using Sm20Shfl = Sm50Shfl;
using Sm20PSetP = Sm50PSetP;

// --- memory, attributes and system values (E10c) ----------------------------------------------------------------------------------------
using Sm20LdCache = Sm32LdCache;   // CacheAll 0, CacheGlobal 1, CacheStreaming 2, CacheInvalidate 3
using Sm20StCache = Sm50StCache;   // WriteBack 0, CacheGlobal 1, CacheStreaming 2, WriteThrough 3
// An address: a GPR (a 64-bit register pair for global memory with addr_64) plus a signed byte offset (global LD / ST 32 bits, local and
// shared 24 bits, ATOM 20 bits and RED 32 bits; CCTL a multiple of 4).
using Sm20Address = Sm50Address;
// LD / ST on global, local or shared memory; dst and data hold 1, 2 or 4 registers aligned to their count; every space takes a cache
// operation (codegen writes it for all of them).
using Sm20Ld = Sm32Ld;
using Sm20St = Sm32St;
// The shared-memory lock pair (shared atomics are built from it): LDS.LOCK loads and sets `locked` when it took the lock; STS.UNLOCK stores
// and releases it. SM 3.0 uses NAK's forms (the predicate split over 9:8 and 58 on both); SM 2.x the NVC0 codegen forms, whose STS.UNLOCK
// writes no predicate (locked must be PT there).
using Sm20LdSharedLock = Sm32LdSharedLock;
using Sm20StSCheckUnlock = Sm32StSCheckUnlock;
// ATOM (with dst none: RED) on global memory only. Types U32 and I32 for every operation; U64 for Add, Exch and CmpExch on SM 2.x only (NAK:
// the 64-bit forms raise an illegal-instruction error on Kepler A). CmpExch takes the compare and new values packed in data and needs a
// destination, as does Exch.
using Sm20Atom = Sm50Atom;
// LDC: c[cb.cb_index][cb.cb_offset + offset register]; the 16-bit byte offset is a multiple of the type's size, the buffer below the
// generation's count (16 on Fermi, 32 on Kepler).
using Sm20Ldc = Sm50Ldc;
// CCTL on global (64-bit addresses allowed) or shared memory; the offset is a multiple of 4. The SM 2.x table also has WBAll and RSLB.
enum class Sm20CctlOp : uint8_t { Qry1 = 0, Pf1 = 1, Pf1_5 = 2, Pf2 = 3, Wb = 4, Iv = 5, IvAll = 6, Rs = 7, WbAll = 8, Rslb = 9 };
struct Sm20Cctl { Sm70Pred guard; Sm70MemSpace space = Sm70MemSpace::Global; Sm20CctlOp op = Sm20CctlOp::IvAll; Sm20Address address; };
using Sm20MemBar = Sm50MemBar;
// AL2P: the physical address of attribute `addr` (11 bits) for `comps` components (1-4; the field holds floor(log2 comps), as NAK writes
// it) plus the offset register. ALD / AST: 1-4 components of attribute `addr` (10 bits, a multiple of 4), dst and data aligned to the count.
struct Sm20AL2P { Sm70Pred guard; Sm70Dst dst; Sm70Src offset = Sm70Src::zero(); uint16_t addr = 0; uint8_t comps = 1; bool output = false; };
using Sm20ALd = Sm50ALd;
using Sm20ASt = Sm50ASt;
// IPA: attribute address 10 bits (a multiple of 4); the index register (25:20) and saturation (bit 5) are the codegen INTERP's.
using Sm20IpaFreq = Sm50IpaFreq;
using Sm20Ipa = Sm50Ipa;
using Sm20PixVal = Sm32PixVal;   // MsCount is not encodable on SM 2.x
using Sm20PixLd = Sm32PixLd;
using Sm20S2R = Sm50S2R;
using Sm20Out = Sm50Out;
// VILD: the vertex index of input vertex `index` (a register) plus the 16-bit offset (geometry shaders).
struct Sm20ViLd { Sm70Pred guard; Sm70Dst dst; Sm70Src index = Sm70Src::zero(); uint16_t offset = 0; };
// The surface address helpers (SUCLAMP, SUBFM, SUEAU, IMADSP) and the address-based surface accesses (SULDGA, SUSTGA), as on SM 3.2.
using Sm20SuClampMode = Sm32SuClampMode;
using Sm20SuClampRound = Sm32SuClampRound;
using Sm20SuClamp = Sm32SuClamp;
using Sm20SuBfm = Sm32SuBfm;
using Sm20SuEau = Sm32SuEau;
using Sm20MadSpType = Sm32MadSpType;
using Sm20IMadSp = Sm32IMadSp;
using Sm20SuGaOffset = Sm32SuGaOffset;
using Sm20SuLdGa = Sm32SuLdGa;
using Sm20SuStGa = Sm32SuStGa;

// --- textures (E10d) ---------------------------------------------------------------------------------------------------------------------
// The SM 5.x structures; a bound texture is an 8-bit index (39:32, the sampler at 44:40 left 0 as NAK writes it), a bindless one 0xff there
// with bit 50 set. The components channel_mask selects go to consecutive registers from dst.
using Sm20TexDim = Sm50TexDim;
using Sm20LodMode = Sm50LodMode;
using Sm20TexOffset = Sm50TexOffset;
using Sm20TexQuery = Sm50TexQuery;
using Sm20TexRef = Sm50TexRef;
using Sm20Tex = Sm50Tex;
using Sm20Tld = Sm50Tld;
using Sm20Tld4 = Sm50Tld4;
using Sm20Tmml = Sm50Tmml;
using Sm20Txd = Sm50Txd;
using Sm20Txq = Sm50Txq;

// --- control (E10e) ----------------------------------------------------------------------------------------------------------------------
// BRA (predicable) and the stack pushes SSY, PBK, PCNT (guard PT only); offset = target - (branch + 8), a multiple of 8 in 24 signed bits.
using Sm20BranchOp = Sm50BranchOp;
using Sm20Branch = Sm50Branch;
using Sm20FlowOp = Sm50FlowOp;
using Sm20Flow = Sm50Flow;
using Sm20Nop = Sm50Nop;
// BAR. With neither id nor count, and no result, NAK's BAR.SYNC 0. Otherwise the NVC0 codegen forms: the barrier id a register or an
// immediate (0-15), the thread count a register, a 12-bit immediate or absent (all threads), the reductions with a predicate source;
// BAR.RED.POPC returns its count in `dst` (a GPR), BAR.RED.AND / OR their result in `pdst` (a predicate).
using Sm20BarOp = Sm50BarOp;
struct Sm20Bar { Sm70Pred guard; Sm20BarOp op = Sm20BarOp::Sync; Sm70Src id, count; Sm70Pred pred; Sm70Dst dst; uint8_t pdst = kSm70True; };
// TEXDEPBAR (SM 3.0 only: Fermi's texture results are interlocked): waits until at most `textures_left` texture results are outstanding.
using Sm20TexDepBar = Sm32TexDepBar;
using Sm20Vote = Sm50Vote;

class Sm20Encoder {
 public:
  explicit Sm20Encoder(const Generation& generation) : generation_(generation) {}

  [[nodiscard]] Sm20Status encode(const Sm20FAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20FFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20FMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20FMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Rro& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20MuFu& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20FSet& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20FSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20FSwz& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20DAdd& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20DFma& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20DMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20DMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20DSetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Bfe& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Flo& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20IAdd2& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20IMad& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20IMul& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20IMnMx& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20ISetP& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Lop2& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20PopC& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Shl& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Shr& op, InstructionBits* out) const;

  [[nodiscard]] Sm20Status encode(const Sm20F2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20F2I& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20I2F& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20I2I& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Mov& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Prmt& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Sel& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Shfl& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20PSetP& op, InstructionBits* out) const;

  [[nodiscard]] Sm20Status encode(const Sm20Ld& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20St& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20LdSharedLock& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20StSCheckUnlock& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Atom& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Ldc& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Cctl& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20MemBar& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20AL2P& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20ALd& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20ASt& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Ipa& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20PixLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20S2R& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Out& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20ViLd& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20SuClamp& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20SuBfm& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20SuEau& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20IMadSp& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20SuLdGa& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20SuStGa& op, InstructionBits* out) const;

  [[nodiscard]] Sm20Status encode(const Sm20Tex& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Tld& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Tld4& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Tmml& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Txd& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Txq& op, InstructionBits* out) const;

  [[nodiscard]] Sm20Status encode(const Sm20Branch& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Flow& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Nop& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Bar& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20TexDepBar& op, InstructionBits* out) const;
  [[nodiscard]] Sm20Status encode(const Sm20Vote& op, InstructionBits* out) const;

 private:
  Generation generation_;
};

}  // namespace hardware::nv_isa
