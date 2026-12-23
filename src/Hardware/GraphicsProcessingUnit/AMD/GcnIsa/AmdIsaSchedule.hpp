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

// The rules around code that the hardware does not enforce (docs/Hardware/AMD/GcnShaderIsa.md 3.3, 5.8, 5.9.5, 5.9.8, 6.2, section 16):
//
//   - compute_waits(): the wait-counter tracker. It knows which instruction increments which counter on each level (3.3), and finds the
//     s_waitcnt / s_wait_* counts needed before each instruction so that no memory result is read (or overwritten, or a GFX6 store's or
//     an export's data VGPR reused) before it has arrived (6.2), and so that GFX12.5 flat/global atomics start with xcnt = 0 (5.9.8).
//   - compute_hazards(): the hazard pass with the tables of section 16 (GFX6-9, GFX10/10.3, GFX11/12) and of 5.8 (CDNA matrix cores),
//     and the GFX12.5 rule of 5.9.5 (s_nop between an s_setreg of MODE and s_set_vgpr_msb). It returns, per instruction, what must be
//     inserted in front of it: wait states (s_nop), an s_waitcnt_depctr, v_nop, v_mov_b32 v0, v0, s_mov_b32 null, 0 or
//     s_waitcnt_vscnt null, 0.
//   - fix_branch_offset_bug(): the GFX10 branch whose encoded offset is 0x3F (section 16), on assembled code.
//
// Both passes work on a description of the program (SchedInstr) that a compiler fills from its own instruction list: the class of each
// instruction, the registers it reads and writes, and the few properties the rules key on. They are compiler passes, run once per shader
// on the CPU; nothing here touches hardware.
//
// Control flow: an instruction may branch to another (branch_target). The hazard pass follows the flow: the state at a branch target
// is the union of what may be pending on every path to it (a loop is iterated until nothing changes). The wait tracker is simpler: it
// drains every counter with events outstanding before a branch, at a branch target and before an indirect jump, so every block starts
// with nothing outstanding; that is correct on any control flow and costs waits only where a load crosses a block boundary.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaControl.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_isa {

// The scalar register numbers the model uses (level-independent: they are not operand encodings). s0-s105 are SGPRs.
namespace sched_reg {
inline constexpr uint16_t kVcc = 106;    // VCC_LO, VCC_HI = 107
inline constexpr uint16_t kTtmp0 = 108;  // ttmp0-ttmp15: 108-123
inline constexpr uint16_t kM0 = 124;
inline constexpr uint16_t kExec = 126;   // EXEC_LO, EXEC_HI = 127
inline constexpr uint16_t kScalarCount = 128;
inline constexpr uint16_t kVectorCount = 1024;   // VGPRs (1024 with the GFX12.5 MSBs); AGPRs use 0-255
}  // namespace sched_reg

enum class RegFile : uint8_t { Sgpr, Vgpr, Agpr };

// What a register operand is to the instruction, where a rule depends on it.
enum class RegRole : uint8_t {
  Plain,
  Address,     // SMEM base / buffer descriptor (GFX6 SMRD hazards); for VMEM any SGPR it reads may be plain
  Data,        // store, atomic or export data
  LaneSelect,  // the SGPR lane select of v_readlane / v_writelane
  LaneMask,    // an SGPR read as a lane mask by a VALU (VCC of v_cndmask / v_addc / v_div_fmas, a carry-in)
  SrcA,        // matrix A of an MFMA / WMMA
  SrcB,        // matrix B
  SrcC,        // the accumulator of an MFMA (C), or the sparse index / third matrix source of WMMA
};

struct RegRange {
  uint16_t first = 0;
  uint8_t count = 0;   // 0: no register
  RegFile file = RegFile::Sgpr;
  RegRole role = RegRole::Plain;
};

enum class InstrClass : uint8_t {
  Salu,     // SOP1, SOP2, SOPC, SOPK (s_getreg / s_setreg with the hwreg field), s_sendmsg_rtn (flag kSendmsg)
  Sopp,     // other SOPP instructions (s_endpgm, s_sendmsg, branches with kCondBranch / kJump, s_setprio ...)
  Nop,      // s_nop: nop_states wait states (n + 1)
  Wait,     // s_waitcnt / s_wait_* with `wait`
  DepCtr,   // s_waitcnt_depctr / s_wait_alu with `depctr`
  Smem,
  Valu,     // VOP1/VOP2/VOPC/VOP3/VOP3P/VOPD/DPP/SDWA, v_readlane / v_writelane, v_accvgpr_read / write
  Vintrp,   // GFX6-10.3 interpolation
  Vinterp,  // GFX11+ interpolation (a VALU)
  Ldsdir,   // GFX11+ LDS direct / parameter load
  Ds,
  Vmem,     // MUBUF, MTBUF, MIMG; GFX12+ VBUFFER, VIMAGE, VSAMPLE
  Flat,     // FLAT segment (may reach LDS)
  Global,
  Scratch,
  Export,
  Mfma,     // CDNA matrix instruction (mfma_* fields)
  Wmma,     // GFX11+ WMMA / SWMMAC (a VALU)
};

namespace sched_flag {
inline constexpr uint32_t kLoad = 1u << 0;          // memory: returns data (loads; with kAtomic: atomic with return)
inline constexpr uint32_t kStore = 1u << 1;         // memory: writes memory (stores; atomics carry kAtomic as well)
inline constexpr uint32_t kAtomic = 1u << 2;
inline constexpr uint32_t kSample = 1u << 3;        // image sample / gather (GFX12 samplecnt)
inline constexpr uint32_t kBvh = 1u << 4;           // BVH intersect (GFX12 bvhcnt)
inline constexpr uint32_t kLdsDma = 1u << 5;        // load to LDS (buffer ..._lds, global/scratch load lds)
inline constexpr uint32_t kGds = 1u << 6;           // DS on GDS
inline constexpr uint32_t kTrans = 1u << 7;         // transcendental VALU
inline constexpr uint32_t kDpp = 1u << 8;           // VALU with DPP
inline constexpr uint32_t kVcmpx = 1u << 9;         // VOPC writing EXEC (v_cmpx)
inline constexpr uint32_t kPermlane = 1u << 10;     // v_permlane16 / x16 / 64
inline constexpr uint32_t kDivFmas = 1u << 11;      // v_div_fmas
inline constexpr uint32_t kReadlane = 1u << 12;     // v_readlane / v_readfirstlane
inline constexpr uint32_t kWritelane = 1u << 13;    // v_writelane
inline constexpr uint32_t kSendmsg = 1u << 14;      // s_sendmsg / s_sendmsghalt / s_sendmsg_rtn
inline constexpr uint32_t kTtrace = 1u << 15;       // s_ttracedata
inline constexpr uint32_t kMovrel = 1u << 16;       // s_movrels / s_movreld
inline constexpr uint32_t kAddtid = 1u << 17;       // ds_*_addtid
inline constexpr uint32_t kSetreg = 1u << 18;       // s_setreg_b32 / s_setreg_imm32_b32 (`hwreg`)
inline constexpr uint32_t kGetreg = 1u << 19;       // s_getreg_b32 (`hwreg`)
inline constexpr uint32_t kDenormMode = 1u << 20;   // s_denorm_mode (an s_setreg of MODE's denormal bits is recognised from `hwreg`)
inline constexpr uint32_t kFpAtomic = 1u << 21;     // floating-point atomic
inline constexpr uint32_t kFma64 = 1u << 22;        // v_fma_f64 / v_fmac_f64
inline constexpr uint32_t kAccRead = 1u << 23;      // v_accvgpr_read_b32
inline constexpr uint32_t kAccWrite = 1u << 24;     // v_accvgpr_write_b32
inline constexpr uint32_t kSetVgprMsb = 1u << 25;   // s_set_vgpr_msb (GFX12.5)
inline constexpr uint32_t kCondBranch = 1u << 26;   // conditional branch to branch_target (falls through as well)
inline constexpr uint32_t kJump = 1u << 27;         // unconditional branch to branch_target (s_branch)
inline constexpr uint32_t kIndirect = 1u << 28;     // leaves to an unknown place (s_setpc, s_swappc, s_call, s_rfe)
inline constexpr uint32_t kEndpgm = 1u << 29;       // s_endpgm (no successor)
inline constexpr uint32_t kDeallocVgprs = 1u << 30; // s_sendmsg DEALLOC_VGPRS (GFX11+)
inline constexpr uint32_t kEntry = 1u << 31;        // reached from outside the program (a function entry other than the first instruction)
}  // namespace sched_flag

// One instruction of the program, as the passes see it.
struct SchedInstr {
  InstrClass cls = InstrClass::Salu;
  uint8_t def_count = 0, use_count = 0;
  RegRange defs[4];
  RegRange uses[6];
  uint32_t flags = 0;
  uint32_t branch_target = 0;  // the instruction index a kCondBranch / kJump goes to
  uint32_t offset = 0;         // MUBUF / MTBUF immediate offset (GFX10 NSA-to-VMEM bug)
  HwregField hwreg{0, 0, 0};   // s_setreg / s_getreg target
  uint8_t nop_states = 1;      // Nop: wait states it provides (s_nop n: n + 1)
  uint8_t nsa_dwords = 0;      // MIMG NSA address dwords (GFX10/10.3)
  MatrixKind mfma_kind = MatrixKind::None;   // Mfma: LLVM's variant (CdnaMatrix.md); None: unknown (treated as XDL, 16 passes)
  uint8_t mfma_passes = 0;     // Mfma: pass count N (0: unknown)
  WaitCounts wait;             // Wait: the counts it waits for
  uint16_t depctr = 0xFFFF;    // DepCtr: the immediate

  [[nodiscard]] bool add_def(RegFile file, uint16_t first, uint8_t count, RegRole role = RegRole::Plain) {
    if (def_count >= 4) [[unlikely]] return false;
    defs[def_count++] = RegRange{first, count, file, role};
    return true;
  }
  [[nodiscard]] bool add_use(RegFile file, uint16_t first, uint8_t count, RegRole role = RegRole::Plain) {
    if (use_count >= 6) [[unlikely]] return false;
    uses[use_count++] = RegRange{first, count, file, role};
    return true;
  }
};

// The scheduling facts of a CDNA matrix opcode on the target (kind and passes from GcnShaderIsa.CdnaMatrix.md). False when the target
// has no such opcode.
[[nodiscard]] bool mfma_sched_info(const IsaTarget& target, uint8_t opcode, bool scaled, SchedInstr* out);

enum class SchedStatus : uint8_t {
  Ok,
  OutOfMemory,
  BadInstruction,   // a register beyond the model (s128, v1024, a256), a range of 0 registers, a branch target outside the program
  NotOnTarget,      // an instruction class the level does not have (Mfma off CDNA, Ldsdir / Vinterp / Wmma before GFX11, Vintrp after GFX10.3)
  SizeMismatch,     // the output view does not have one entry per instruction
  NotConverged,     // the hazard pass did not reach a fixed point on the loops (does not happen on well-formed flow)
  PcRelative,       // fix_branch_offset_bug: code that reads its own PC (s_getpc) cannot be moved
  BadCode,          // fix_branch_offset_bug: code that does not decode, or a branch that leaves the code
};
const char* sched_status_name(SchedStatus status);

// ---------------------------------------------------------------- the wait-counter tracker (C31)

// For each instruction, the waits to insert in front of it (all kNoWait: none). Counters by level (3.3): GFX6-9 vm (loads and stores),
// exp, lgkm; GFX10-11.x vm (loads), vs (stores), exp, lgkm; GFX12 load, store, sample, bvh, exp, ds, km; GFX12.5 load, store, ds, km, x;
// GFX13 GFX12's set. A count is n when the result's event is in order with the n events issued after it on its counter, 0 when the
// counter has events of several kinds outstanding or the event is an SMEM (out of order, 6.2).
[[nodiscard]] SchedStatus compute_waits(allocators::IAllocator& allocator, const IsaTarget& target, ArrayView<const SchedInstr> code,
                                        ArrayView<WaitCounts> before);

// ---------------------------------------------------------------- the hazard pass (C32-C36)

struct HazardOptions {
  bool wave64 = true;        // GFX10+: the program runs in wave64 (VALUMaskWriteHazard, partial forwarding)
};

// What to insert in front of an instruction, in this order: s_nop wait states, s_waitcnt_depctr (0xFFFF: none), v_nop, v_mov_b32 v0, v0,
// s_mov_b32 null, 0, s_waitcnt_vscnt null, 0. `ldsdir_wait_vsrc` asks GFX12 code to set the LDSDIR instruction's own wait_vsrc bit.
struct HazardFix {
  uint8_t nops = 0;
  uint16_t depctr = 0xFFFF;
  uint8_t v_nops = 0;
  bool v_mov_v0 = false;
  bool s_mov_null = false;
  bool vscnt0 = false;
  bool ldsdir_wait_vsrc = false;
  bool empty() const { return nops == 0 && depctr == 0xFFFF && v_nops == 0 && !v_mov_v0 && !s_mov_null && !vscnt0 && !ldsdir_wait_vsrc; }
};

[[nodiscard]] SchedStatus compute_hazards(allocators::IAllocator& allocator, const IsaTarget& target, const HazardOptions& options,
                                          ArrayView<const SchedInstr> code, ArrayView<HazardFix> before);

// Emits a fix (not ldsdir_wait_vsrc, which is a field of the LDSDIR instruction). Fails the assembler with NotOnTarget for an instruction
// the level lacks (depctr before GFX10, v_nop..., which the pass never asks for there).
void emit_hazard_fix(AmdIsaAssembler& code, const HazardFix& fix);

// GFX10 / GFX10.3: a SOPP branch (s_branch, s_cbranch_*) or s_call_b64 whose encoded offset is exactly 0x3F misbehaves (section 16). Copies
// `code` to `out`, inserting an s_nop 0 after each such branch and re-targeting every branch that crosses an insertion, until none is
// left. Other levels: a plain copy. Code that reads its own PC (s_getpc_b64) is refused, since moving it would break its PC-relative
// data; constant data must be appended after this pass.
[[nodiscard]] SchedStatus fix_branch_offset_bug(const IsaTarget& target, ArrayView<const uint32_t> code, List<uint32_t>& out);

// GFX11.5 export priority (section 16): NGG and pixel shader waves raise their priority at the start and drop it around the last export.
[[nodiscard]] bool export_priority_required(const IsaTarget& target);
// s_setprio 2, at the start of the program.
void emit_export_priority_prologue(AmdIsaAssembler& code);
// After the last export: s_setprio 0, s_waitcnt expcnt(0), two s_nop, s_setprio 2.
void emit_export_priority_epilogue(AmdIsaAssembler& code);

}  // namespace hardware::amd_isa
