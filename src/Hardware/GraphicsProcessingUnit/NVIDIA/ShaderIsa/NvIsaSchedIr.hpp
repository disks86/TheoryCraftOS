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

// The instruction description the scheduler works on (docs/Hardware/Nvidia/ShaderIsa.md 6.3, 6.6, ShaderIsa.Latencies.md): what an
// instruction is (NAK's operation names, which the latency tables key on), which registers it writes and reads in which operand slot, its
// guard, and the few details the latency categories depend on (a CS2R pair, HADD2.F32, the matrix shape of HMMA/IMMA, a bindless
// constant-buffer handle in a uniform register). The back ends fill one SchedInstr per encoded instruction; the encodings themselves are not
// looked at.
#pragma once
#include <stdint.h>

namespace hardware::nv_isa {

// NAK's operation names (the `op = Name(_)` keys of the latency tables) and the pre-Volta flow-control and texture-queue operations.
enum class SchedOp : uint8_t {
  // Float ALU.
  FAdd, FFma, FMul, FMnMx, FSet, FSetP, FSwzAdd, MuFu, DAdd, DFma, DMul, DMnMx, DSetP,
  HAdd2, HFma2, HMul2, HSet2, HSetP2, HMnMx2, Hmma, Imma,
  // Integer ALU.
  IAbs, IAdd2, IAdd2X, IAdd3, IAdd3X, IDp4, IMad, IMad64, IMul, IMnMx, ISetP, Lea, LeaX, Lop2, Lop3, PLop3, PSetP, PopC, Flo, BRev,
  BMsk, Bfe, Bfi, Shf, Shl, Shr, Sgxt, Xmad,
  // Conversions and moves.
  I2I, F2F, F2FP, F2I, I2F, FRnd, Mov, Movm, Prmt, Sel, Shfl, R2UR, Redux, Vote, Match, S2R, CS2R, P2R, R2P,
  // Attributes, memory, textures, surfaces.
  Ipa, AL2P, ALd, ASt, Out, OutFinal, Ld, St, Atom, Ldc, Ldcg, CCtl, MemBar, SuLd, SuSt, SuAtom, PixLd, Isberd, Isbewr, LdTram, Ldsm,
  Tex, Tld, Tld4, Tmml, Txd, Txq, TexDepBar,
  // Control.
  Bra, BSSy, BSync, Break, BMov, BClear, WarpSync, Exit, Kill, Bar, Nop, Nanosleep, Ssy, Sync, Brk, Pbk, Cont, Pcnt,
  // Ray tracing.
  TtuOpen, TtuGo, TtuLd, TtuSt, TtuMacroFuse,
  Count,
};

enum class SchedFile : uint8_t { None, Gpr, UGpr, Pred, UPred, Carry, Barrier };

// A run of `count` registers of one file starting at `first` (a 64-bit value is two GPRs). count 0: the slot is unused. The zero registers
// (RZ, URZ, PT, UPT) carry no dependency and are skipped by the scheduler.
struct SchedReg {
  SchedFile file = SchedFile::None;
  uint8_t first = 0;
  uint8_t count = 0;
  static constexpr SchedReg gpr(uint8_t first, uint8_t count = 1) { return {SchedFile::Gpr, first, count}; }
  static constexpr SchedReg ugpr(uint8_t first, uint8_t count = 1) { return {SchedFile::UGpr, first, count}; }
  static constexpr SchedReg pred(uint8_t index) { return {SchedFile::Pred, index, 1}; }
  static constexpr SchedReg upred(uint8_t index) { return {SchedFile::UPred, index, 1}; }
  static constexpr SchedReg carry() { return {SchedFile::Carry, 0, 1}; }
  static constexpr SchedReg barrier(uint8_t index) { return {SchedFile::Barrier, index, 1}; }
};

enum class MmaShape : uint8_t { None, M8N8K4, M8N8K16, M8N8K32, M16N8K8, M16N8K16, M16N8K32, M16N8K64 };
enum class MmaType : uint8_t { None, F16, F32, BF16, TF32, F64, I8, U8, I4, U4, I32 };

inline constexpr uint8_t kSchedDsts = 2, kSchedSrcs = 5;
inline constexpr uint8_t kNoGuard = 0xff;

struct SchedInstr {
  SchedOp op = SchedOp::Nop;
  bool uniform = false;                 // runs on the uniform datapath (U* forms, S2UR, LDC to a UGPR ...)
  SchedReg dst[kSchedDsts];             // destination slots in operand order (dst_idx)
  SchedReg src[kSchedSrcs];             // source slots in operand order (src_idx; the order the latency tables count)
  uint8_t bindless_sources = 0;         // bit i: source i is a uniform register used as a bindless constant-buffer handle
  uint8_t guard = kNoGuard;             // guard predicate (kNoGuard or the true predicate: none)
  bool guard_uniform = false;
  // Details the latency categories look at.
  bool f32 = false;                     // HADD2.F32
  bool fp64 = false;                    // a double-precision operation of an op name that is not one (Kepler/Maxwell classification)
  bool fp16 = false;
  bool carry_out = false;               // IADD writing the carry (Kepler: 13 cycles)
  MmaShape mma_shape = MmaShape::None;
  MmaType mma_dst = MmaType::None;
  MmaType mma_src = MmaType::None;

  constexpr bool has_guard() const { return guard != kNoGuard && guard != 7; }
};

}  // namespace hardware::nv_isa
