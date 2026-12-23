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

// The shader core (SQ) toward the kernel (docs/Hardware/AMD/GcnShaderIsa.md sections 14 and 15): decoding the two context dwords of an
// SQ interrupt from the IH ring, what amdkfd does with each kind, and the SQ_CMD register that halts, kills, traps or single-steps waves
// (soft recovery of a hung VMID, the debugger's wave control).
//
// The IH entry itself (ring, client and source IDs, the entry layout) is the core unit's (AmdgpuCore.md); this unit is handed ctx0 and
// ctx1 of an entry whose source ID is kSqInterruptSourceId.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGcRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_isa {

// ---------------------------------------------------------------- 14 SQ interrupts

inline constexpr uint32_t kSqInterruptSourceId = 239;   // SOC15_INTSRC_SQ_INTERRUPT_MSG

enum class SqIntEncoding : uint8_t { Auto = 0, Wave = 1, Error = 2, Reserved = 3 };
enum class SqErrorType : uint8_t { EdcFue = 0, IllegalInstruction = 1, MemoryViolation = 2, EdcFed = 3 };

// The "auto" interrupt causes, normalised over the levels (bit n of SqInterrupt::auto_causes).
namespace sq_auto {
inline constexpr uint32_t kThreadTrace = 1u << 0;
inline constexpr uint32_t kWlt = 1u << 1;
inline constexpr uint32_t kThreadTraceBufferFull = 1u << 2;    // GFX9 (one buffer)
inline constexpr uint32_t kThreadTraceBuffer0Full = 1u << 3;   // GFX10+
inline constexpr uint32_t kThreadTraceBuffer1Full = 1u << 4;   // GFX10+
inline constexpr uint32_t kRegTimestamp = 1u << 5;             // GFX9
inline constexpr uint32_t kCmdTimestamp = 1u << 6;             // GFX9
inline constexpr uint32_t kHostCmdOverflow = 1u << 7;          // GFX9
inline constexpr uint32_t kHostRegOverflow = 1u << 8;          // GFX9
inline constexpr uint32_t kImmediateOverflow = 1u << 9;        // GFX9
inline constexpr uint32_t kThreadTraceUtcError = 1u << 10;
}  // namespace sq_auto

struct SqInterrupt {
  SqIntEncoding encoding = SqIntEncoding::Auto;
  uint32_t auto_causes = 0;        // Auto: sq_auto bits
  // Wave and Error:
  uint32_t data = 0;               // the message data: 24 bits (GFX9, GFX11+), 23 bits (GFX10/10.3)
  bool priv = false;               // sent by a trap handler (the CWSR handler on behalf of the debugger)
  uint8_t wave_id = 0, simd_id = 0;
  Optional<uint8_t> cu_id;         // GFX9
  Optional<uint8_t> wgp_id;        // GFX10+
  Optional<uint8_t> se_id;         // GFX9; GFX10/10.3 (also for Auto). Not given from GFX11
  uint8_t sh_id = 0;               // SH_ID (GFX9, GFX11+) or SA_ID (GFX10/10.3)
  // Error:
  uint8_t error_type = 0;          // SqErrorType value (4 bits; other values are kept as they are)
  uint32_t error_detail = 0;       // GFX11+: ctx0 [20:0], GFX12.5 [18:0]
  uint8_t memory_violation_kind = 0;   // GFX12.5: ctx0 [20:19]
  // PRIV set:
  uint16_t doorbell_id = 0;        // data [9:0]
  uint16_t trap_code = 0;          // data [18:10]; GFX12.5 [23:10]
};

// Decodes ctx0/ctx1 for the level: GFX9 (gfx908, gfx90a), GFX10/10.3, GFX11 to GFX12, GFX12.5. Empty on GFX6 to GFX8, GFX13, and gfx942 /
// gfx950 (GC 9.4.3 and later use another interrupt class the document does not cover).
[[nodiscard]] Optional<SqInterrupt> decode_sq_interrupt(const IsaTarget& target, uint32_t ctx0, uint32_t ctx1);
// GFX10/10.3: the error code of a CP bad-opcode report, ctx0 [25:10]. Empty on other levels.
[[nodiscard]] Optional<uint16_t> sq_cp_bad_opcode_code(const IsaTarget& target, uint32_t ctx0);

// What amdkfd does with an interrupt (section 14, "Handling order").
enum class SqIntAction : uint8_t {
  None,                    // Auto: thread trace and timestamp events, for the profiler
  SignalEvent,             // a wave message, an illegal instruction or a memory violation: signal the process's event with the data
  SignalEventAndDebugger,  // the same with PRIV set: also signal the debugger event of the queue with doorbell_id
  RasPoison,               // EDC_FUE / EDC_FED: the RAS poison-consumption handler
  Ignore,                  // reserved encoding or an unknown error type
};
SqIntAction sq_interrupt_action(const SqInterrupt& interrupt);

// ---------------------------------------------------------------- 15 SQ_CMD

enum class SqCmd : uint8_t {
  Null = 0, SetHalt = 1, SaveContext = 2, Kill = 3,
  Debug = 4,               // GFX9, GFX10: debug; GFX11+: trap after the instruction
  Trap = 5, SetSpiPriority = 6, SetFatalHalt = 7,
  SingleStep = 8,          // GFX10+
};
enum class SqCmdMode : uint8_t { SingleWave = 0, Broadcast = 1, BroadcastQueue = 2, BroadcastPipe = 3, BroadcastMe = 4 };

struct SqCommand {
  SqCmd cmd = SqCmd::Null;
  SqCmdMode mode = SqCmdMode::SingleWave;
  bool check_vmid = false;
  uint8_t data = 0;          // 4 bits
  uint8_t wave_id = 0;       // 4 bits on GFX9, 5 from GFX10
  uint8_t simd_id = 0;       // GFX9 only (2 bits); must be 0 from GFX10 (the wave is chosen within the GRBM_GFX_INDEX target)
  uint8_t queue_id = 0;      // 3 bits
  uint8_t vmid = 0;          // 4 bits
};

enum class SqCmdStatus : uint8_t {
  Ok,
  NotOnLevel,    // no SQ_CMD layout for the level (GFX6 to GFX8, GFX11.7, GFX13), or a command the level lacks (SingleStep on GFX9)
  FieldRange,    // a field value that does not fit, a mode above 4, a SIMD ID from GFX10
};

struct SqCmdWrite {
  GcRegWrite write;
  bool needs_gfx_index = false;   // single-wave mode: select the SE/SH/CU with GRBM_GFX_INDEX first (and restore broadcast after)
};

// SQ_CMD: GFX9 (and the CDNA cores) offset 0x037B base 0, CMD [2:0], MODE [6:4], CHECK_VMID [7], DATA [11:8], WAVE_ID [19:16], SIMD_ID
// [21:20], QUEUE_ID [26:24], VM_ID [31:28]. GFX10 to GFX12.5 offset 0x111B base 0, CMD [3:0], WAVE_ID [20:16], no SIMD_ID.
[[nodiscard]] SqCmdStatus encode_sq_cmd(const IsaTarget& target, const SqCommand& command, SqCmdWrite* out);
// The fields of an SQ_CMD value. Empty where the level has no layout or CMD holds a value the level does not define.
[[nodiscard]] Optional<SqCommand> decode_sq_cmd(const IsaTarget& target, uint32_t value);

// Kill every wave of `vmid`: CMD = KILL, MODE = broadcast, CHECK_VMID = 1. This is amdgpu's soft recovery on GFX9, written under the RLC
// safe mode; from GFX10 amdgpu does not use it (only amdkfd writes SQ_CMD), but the command has the same fields.
[[nodiscard]] SqCmdStatus sq_kill_vmid(const IsaTarget& target, uint32_t vmid, SqCmdWrite* out);
// Whether amdgpu soft-recovers a hung ring through SQ_CMD on the level (GFX9 only).
constexpr bool has_sq_soft_recovery(const IsaTarget& target) { return target.level == GfxLevel::Gfx9; }

}  // namespace hardware::amd_isa
