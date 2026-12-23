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

// The immediates of the control instructions (docs/Hardware/AMD/GcnShaderIsa.md 5.4 to 5.6, 5.9.5, 5.9.7, 5.9.8): wait counters
// (s_waitcnt packing per generation, the GFX12 per-counter waits, the GFX12.5 counters), s_waitcnt_depctr / s_wait_alu, s_delay_alu,
// s_sendmsg / s_sendmsg_rtn, s_wait_event, the s_getreg / s_setreg immediates with the hardware register IDs per generation, the MODE
// fields, GPR_ALLOC / LDS_ALLOC field positions and the HW_ID layouts.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaAssembler.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

// ---------------------------------------------------------------- wait counters (5.4, 5.9.8)

inline constexpr uint8_t kNoWait = 0xFF;   // a counter not waited for

// The counts to wait for (a counter must drop to at most this value). Which counters exist depends on the level:
//   GFX6-9: vm, exp, lgkm.   GFX10-11.x: vm, exp, lgkm, vs (stores).
//   GFX12: load, store, sample, bvh, exp, ds, km.   GFX12.5: load, store, ds, km, x, async, tensor.   GFX13: GFX12's plus async, tensor.
struct WaitCounts {
  uint8_t vm = kNoWait, exp = kNoWait, lgkm = kNoWait, vs = kNoWait;
  uint8_t load = kNoWait, store = kNoWait, sample = kNoWait, bvh = kNoWait, ds = kNoWait, km = kNoWait;
  uint8_t x = kNoWait, async = kNoWait, tensor = kNoWait;
};

struct WaitcntMax {
  uint8_t vm, exp, lgkm;
};
// The largest count of each s_waitcnt field (GFX6 to GFX11.x); all zero from GFX12 on.
WaitcntMax waitcnt_max(const IsaTarget& target);
// The s_waitcnt immediate for vm/exp/lgkm (kNoWait: the field's maximum) on GFX6 to GFX11.x, with the unused bits set as 5.4 asks.
// Empty when a count is above its field or the level has no s_waitcnt.
[[nodiscard]] Optional<uint16_t> waitcnt_imm(const IsaTarget& target, uint8_t vm, uint8_t exp, uint8_t lgkm);
// The counts an s_waitcnt immediate waits for (a field at its maximum comes back as kNoWait).
WaitCounts decode_waitcnt(const IsaTarget& target, uint16_t imm);

// Emits the instructions that wait for `counts` on the assembler's level: s_waitcnt (+ s_waitcnt_vscnt null on GFX10/11), or on GFX12
// and later the per-counter waits, combining loadcnt/storecnt with dscnt where an instruction does. Nothing for counts that are all
// kNoWait. A counter the level does not have, or a count above its maximum, fails the assembler with NotOnTarget / FieldRange.
void emit_wait(AmdIsaAssembler& code, const WaitCounts& counts);

// s_waitcnt_depctr / s_wait_alu (GFX10+): each field is the count to wait for; all ones (the defaults) mean no wait.
struct DepCtr {
  uint8_t va_vdst = 0xF, va_sdst = 7, va_ssrc = 1, hold_cnt = 1, vm_vsrc = 7, va_vcc = 1, sa_sdst = 1;
};
// The immediate (bits 6:5 set, as ACO encodes them); empty when a field is out of range.
[[nodiscard]] Optional<uint16_t> depctr_imm(const DepCtr& fields);
DepCtr decode_depctr(uint16_t imm);

// s_delay_alu (GFX11+): id0 [3:0], skip [6:4], id1 [10:7].
enum class DelayId : uint8_t {
  None = 0, Valu1 = 1, Valu2 = 2, Valu3 = 3, Valu4 = 4, Trans1 = 5, Trans2 = 6, Trans3 = 7, FmaAccumulation = 8, SaluCycle1 = 9,
  SaluCycle2 = 10, SaluCycle3 = 11,
};
[[nodiscard]] Optional<uint16_t> delay_alu_imm(DelayId id0, uint32_t skip = 0, DelayId id1 = DelayId::None);

// s_nop: n + 1 wait states, n 0-15 per instruction. Emits as many s_nop as `wait_states` needs.
void emit_nops(AmdIsaAssembler& code, uint32_t wait_states);

// ---------------------------------------------------------------- messages (5.5, 5.9.7)

enum class Message : uint8_t {
  Interrupt = 1,
  Gs = 2,             // GFX6 to GFX10.3
  HsTessfactor = 2,   // GFX11+
  GsDone = 3,         // GFX6 to GFX10.3
  DeallocVgprs = 3,   // GFX11+
  SaveWave = 4,       // GFX8 to GFX10.3
  StallWaveGen = 5,   // GFX9 to GFX11.x
  HaltWaves = 6,      // GFX9 to GFX11.x
  OrderedPsDone = 7,  // GFX9 to GFX10.3
  EarlyPrimDealloc = 8,   // GFX9 to GFX10.3
  GsAllocReq = 9,     // GFX9+
  GetDoorbell = 10,   // GFX9 to GFX10.3
  GetDdid = 11,       // GFX10, GFX10.3
  Sysmsg = 15,
};
// The level's name for `id` is what the caller means: Message::Gs and Message::HsTessfactor are both 2, and the level decides.
[[nodiscard]] bool message_exists(const IsaTarget& target, uint32_t id);

enum class GsOp : uint8_t { Nop = 0, Cut = 1, Emit = 2, EmitCut = 3 };
enum class SysmsgOp : uint8_t { EccErrInterrupt = 1, RegRd = 2, HostTrapAck = 3, TtracePc = 4 };
// The s_sendmsg immediate for a message without operation; empty for an ID the level lacks.
[[nodiscard]] Optional<uint16_t> sendmsg_imm(const IsaTarget& target, uint32_t id);
// A GS message (GFX6 to GFX10.3): op [5:4], stream [9:8]. GS_DONE takes GsOp::Nop only.
[[nodiscard]] Optional<uint16_t> sendmsg_gs_imm(const IsaTarget& target, uint32_t id, GsOp op, uint32_t stream);
// SYSMSG with its operation [6:4] (HOST_TRAP_ACK GFX6 to GFX8 only).
[[nodiscard]] Optional<uint16_t> sendmsg_sys_imm(const IsaTarget& target, SysmsgOp op);
// M0 of GS_ALLOC_REQ: vertex count [10:0], primitive count [22:12]. Empty for counts beyond 2047.
[[nodiscard]] Optional<uint32_t> gs_alloc_req_m0(uint32_t vertices, uint32_t primitives);

// s_sendmsg_rtn (GFX11+): the immediate is 128 + the message.
enum class MessageRtn : uint8_t {
  GetDoorbell = 128, GetDdid = 129, GetTma = 130, GetRealtime = 131, SaveWave = 132, GetTba = 133, GetTbaToPc = 134, GetSeAidId = 135,
  GetClusterBarrierState = 136, SaveWaveHasTdm = 152,
};
[[nodiscard]] Optional<uint16_t> sendmsg_rtn_imm(const IsaTarget& target, MessageRtn message);

// s_wait_event: wait (or not) for the export-ready event. GFX11 has the inverted DONT_WAIT_EXPORT_READY in bit 0, GFX12+ EXPORT_READY
// in bit 1. Empty before GFX11 and on GFX12.5 (no exports).
[[nodiscard]] Optional<uint16_t> wait_event_imm(const IsaTarget& target, bool wait_export_ready);

// ---------------------------------------------------------------- hardware registers (5.6, 5.9.5)

namespace hwreg {
inline constexpr uint8_t kMode = 1, kStatus = 2, kTrapsts = 3, kHwId = 4, kStatePriv = 4, kGprAlloc = 5, kLdsAlloc = 6, kIbSts = 7;
inline constexpr uint8_t kPcLo = 8, kPcHi = 9, kInstDw0 = 10, kInstDw1 = 11, kIbDbg0 = 12, kIbDbg1 = 13, kFlushIb = 14;   // GFX9
inline constexpr uint8_t kShMemBases = 15, kTbaLo = 16, kTbaHi = 17, kTmaLo = 18, kTmaHi = 19;
inline constexpr uint8_t kFlatScratchLo = 20, kFlatScratchHi = 21, kXnackMaskGfx10 = 22, kHwId1 = 23, kHwId2 = 24, kPopsPacker = 25;
inline constexpr uint8_t kSchedMode = 26, kPerfSnapshotDataGfx11 = 27, kIbSts2 = 28, kShaderCycles = 29, kShaderCyclesHi = 30;
inline constexpr uint8_t kDvgprAllocLo = 31, kDvgprAllocHi = 32, kXnackStatePriv = 33, kXnackMask = 34;
}  // namespace hwreg

// Whether hardware register `id` is defined on the level (the table of 5.6 and 5.9.7). Register 4 on GFX11 is not (5.6).
[[nodiscard]] bool hwreg_exists(const IsaTarget& target, uint32_t id);
// The SOPK immediate (size - 1) << 11 | offset << 6 | id for the bit field [offset, offset + size) of register `id`; empty when the
// field leaves the 32-bit register, size is 0, or the register does not exist on the level.
[[nodiscard]] Optional<uint16_t> hwreg_imm(const IsaTarget& target, uint32_t id, uint32_t offset = 0, uint32_t size = 32);
struct HwregField {
  uint8_t id, offset, size;
};
HwregField decode_hwreg(uint16_t imm);

// MODE (GFX6 to GFX11.x layout; the low byte is also RSRC1.FLOAT_MODE).
enum class RoundMode : uint8_t { NearestEven = 0, PlusInf = 1, MinusInf = 2, TowardZero = 3 };
enum class DenormMode : uint8_t { FlushBoth = 0, KeepInputs = 1, KeepOutputs = 2, KeepBoth = 3 };
struct FloatMode {
  RoundMode round_f32 = RoundMode::NearestEven, round_f16_f64 = RoundMode::NearestEven;
  DenormMode denorm_f32 = DenormMode::FlushBoth, denorm_f16_f64 = DenormMode::KeepBoth;
};
uint8_t float_mode_byte(const FloatMode& mode);
FloatMode decode_float_mode(uint8_t byte);
// s_round_mode / s_denorm_mode immediates (GFX10+): the four rounding or denormal bits.
uint16_t round_mode_imm(const FloatMode& mode);
uint16_t denorm_mode_imm(const FloatMode& mode);
namespace mode_bit {
inline constexpr uint32_t kDx10Clamp = 1u << 8, kIeee = 1u << 9, kLodClamp = 1u << 10, kDebug = 1u << 11;
inline constexpr uint32_t kExcpInvalid = 1u << 12, kExcpInputDenorm = 1u << 13, kExcpDivZero = 1u << 14, kExcpOverflow = 1u << 15;
inline constexpr uint32_t kExcpUnderflow = 1u << 16, kExcpInexact = 1u << 17, kExcpIntDivZero = 1u << 18;
inline constexpr uint32_t kFp16Ovfl = 1u << 23, kGprIdxEn = 1u << 27, kVskip = 1u << 28;
inline constexpr uint32_t kReplayModeGfx125 = 1u << 25, kFlatScratchIsNvGfx125 = 1u << 26;
}  // namespace mode_bit
// GFX12.5: MODE [19:12] for the VGPR MSBs (dst [13:12], src0 [15:14], src1 [17:16], src2 [19:18]), the order s_setreg writes them.
uint32_t mode_vgpr_msb_bits(uint32_t dst, uint32_t src0, uint32_t src1, uint32_t src2);

// GPR_ALLOC and LDS_ALLOC fields (5.6): offset and width per level; width 0 when the level has no such field.
HwregField gpr_alloc_vgpr_size(const IsaTarget& target);
HwregField gpr_alloc_sgpr_size(const IsaTarget& target);
HwregField lds_alloc_lds_size(const IsaTarget& target);
HwregField lds_alloc_vgpr_shared_size(const IsaTarget& target);

// HW_ID (GFX6 to GFX9; HW_ID_LEGACY on GFX10/10.3) and HW_ID1 (GFX10+).
struct HwId {
  uint8_t wave, simd, pipe, cu, sh, se, tg, vm, queue, state, me;
};
HwId decode_hw_id(uint32_t value);
struct HwId1 {
  uint8_t wave, simd, wgp, sa, se;
};
HwId1 decode_hw_id1(uint32_t value);

}  // namespace hardware::amd_isa
