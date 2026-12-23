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

// The register-access rules of the QPU (docs/Hardware/Broadcom/VideoCoreIV.md section 11.8, "Register access rules", "Latencies", and the TMU FIFO
// limits of 11.7) as a checker. The shader validator (Vc4V3dShaderValidator, 11.9) decides what an untrusted program may reach; this decides whether a
// program will compute what it means to: a program that breaks one of these rules gives wrong results or hangs its QPU. The unit runs it on its own
// shaders (Vc4V3dShaders) in the host tests, and on every program it builds before giving it to the hardware.
//
// Rules, one error each (the program is the instructions up to PROG_END's second delay slot):
//  - a regfile A/B register (0..31) written by one instruction is not read by the next one; across a branch the "next one" is also the branch
//    target, after the branch's third delay slot;
//  - for two instructions after a write to an SFU address, r4 is neither read nor written (SFU write, TMU load, colour/coverage/alpha load);
//  - MUL vector rotation (small immediate 48..63 with a MUL op): both MUL operands in r0..r3; rotate-by-r5 (48) not right after a write of r5 (an
//    ALU write of r5, or a varyings read, which loads r5); the rotated accumulators not written by the previous instruction;
//  - for two instructions after a write to tlb_z, ms_flags is not read;
//  - at most one peripheral per instruction (below);
//  - for two instructions after a write to uniforms_addr, no uniform is read;
//  - no TMU coordinate write within three instructions after a TMU_NOSWAP write;
//  - the first two instructions do not access the TLB (tlb writes, colour/coverage/alpha loads: they wait on the scoreboard);
//  - PROG_END and its two delay slots do not access the VPM, the varyings, the uniform stream or uniforms_addr, and do not read or write register
//    14 of either file; PROG_END does not write a regfile register; the last instruction does not write tlb_z;
//  - threading (a program with THREAD_SWITCH or LAST_THREAD_SWITCH): no switch while the scoreboard is locked (from WAIT_FOR_SCOREBOARD or the
//    first TLB access to SCOREBOARD_UNLOCK), none after LAST_THREAD_SWITCH, none within two instructions of another, the final switch is
//    LAST_THREAD_SWITCH; only registers 0..15 of each file; a texture result is collected only after a switch that follows its request; an
//    accumulator (r0..r3, r5) or the flags are not read after a switch until written again;
//  - TMU FIFOs (11.7): a TMU load needs an outstanding request on that TMU; outstanding requests on both TMUs together stay within 4 requests and
//    8 coordinate words (2 and 4 in a threaded program).
//
// Decisions where 11.8 leaves the grouping open (listed under Open gaps in the status file): the peripherals are the TMUs (coordinate writes and
// TMU loads), the TLB (writes 43..47 and the colour, coverage and alpha-mask loads), the SFU, the VPM (reads and writes of 48..50), the mutex, the
// varyings and uniforms_addr; uniform reads are not counted, because the direct texture access 11.9 requires (ADD to tmu_s with a uniform operand)
// and every uniform-to-TLB move read the stream in the same instruction as another peripheral. Two writes to one peripheral count twice. A
// regfile register counts as read when the instruction names it (raddr), whatever the muxes select; an accumulator when a mux of an ALU op that is
// not NOP selects it. Reads by the delay slots of a taken branch are checked linearly, as if not taken.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_v3d {

enum class QpuRuleError : uint8_t {
  None,
  NoProgramEnd,              // no PROG_END with its two delay slots
  RegisterReadAfterWrite,    // regfile register read right after it was written
  R4AfterSfu,                // r4 read or written within two instructions of an SFU write
  RotateOperands,            // MUL rotation with an operand outside r0..r3
  RotateAfterR5Write,
  RotateAfterAccumulatorWrite,
  MsFlagsAfterTlbZ,
  TwoPeripherals,
  UniformAfterAddressWrite,
  TmuAfterNoswap,
  TlbAtStart,
  EndPeripheral,             // VPM, varyings or uniforms in PROG_END or its delay slots
  EndRegister14,
  EndPhysicalWrite,          // PROG_END writes a regfile register
  LastWritesTlbZ,
  SwitchWhileLocked,
  SwitchAfterLast,
  SwitchTooClose,
  LastSwitchNotLast,
  ThreadedHighRegister,
  TextureNotSwitched,        // a threaded program collects a texture result without a switch since the request
  TmuLoadWithoutRequest,
  TmuFifoFull,
  LostAccumulator,           // an accumulator read after a thread switch before being written again
  LostFlags,                 // a condition used after a thread switch before the flags were set again
};
const char* qpu_rule_error_name(QpuRuleError error);

struct QpuRuleResult {
  QpuRuleError error = QpuRuleError::None;
  uint32_t ip = 0;                 // the instruction the rule broke at
  uint32_t instructions = 0;       // through PROG_END's last delay slot (when found)
  bool threaded = false;
};

// Checks `program` (one little-endian 64-bit word per instruction, as built; instructions after PROG_END's delay slots are not looked at).
[[nodiscard]] QpuRuleResult check_qpu_rules(ArrayView<const uint64_t> program);

}  // namespace hardware::vc4_v3d
