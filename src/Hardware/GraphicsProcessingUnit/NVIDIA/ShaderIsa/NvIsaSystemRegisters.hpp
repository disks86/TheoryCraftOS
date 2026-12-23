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

// The system registers S2R and CS2R read (docs/Hardware/Nvidia/ShaderIsa.md 5.3): the indices NAK and codegen use, the field layouts the
// compilers rely on, and which values are uniform across a warp. NV50 has no S2R; its own `mov $sr` space is listed at the end.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"

namespace hardware::nv_isa::sysreg {

inline constexpr uint8_t kLaneId = 0x00;
inline constexpr uint8_t kVirtCfg = 0x02;
inline constexpr uint8_t kVirtId = 0x03;
inline constexpr uint8_t kOrderingTicket = 0x0f;   // fragment interlock (SM 6.0 and later)
inline constexpr uint8_t kPrimType = 0x10;
inline constexpr uint8_t kInvocationId = 0x11;
inline constexpr uint8_t kYDirection = 0x12;       // +1.0 or -1.0 (envydis)
inline constexpr uint8_t kThreadKill = 0x13;       // non-zero for helper invocations
inline constexpr uint8_t kAffinity = 0x1c;
inline constexpr uint8_t kInvocationInfo = 0x1d;
inline constexpr uint8_t kCombinedTid = 0x20;      // x, y, z packed
inline constexpr uint8_t kTidX = 0x21, kTidY = 0x22, kTidZ = 0x23;
inline constexpr uint8_t kCtaIdX = 0x25, kCtaIdY = 0x26, kCtaIdZ = 0x27;
inline constexpr uint8_t kLaneMaskEq = 0x38, kLaneMaskLt = 0x39, kLaneMaskLe = 0x3a, kLaneMaskGt = 0x3b, kLaneMaskGe = 0x3c;
inline constexpr uint8_t kClockLo = 0x50, kClockHi = 0x51;
inline constexpr uint8_t kGlobalTimerLo = 0x52, kGlobalTimerHi = 0x53;
inline constexpr uint8_t kVariableRate = 0x84;     // fragment shading rate

// Field layouts (nak_nir.c, nak_nir_lower_vtg_io.c as the document gives them).
inline constexpr uint32_t prim_type_vertices(uint32_t value) { return (value >> 8) & 0xff; }          // patch / geometry input vertex count
inline constexpr uint32_t variable_rate_width(uint32_t value) { return (value >> 8) & 0xff; }         // 1, 2 or 4 pixels
inline constexpr uint32_t variable_rate_height(uint32_t value) { return (value >> 16) & 0xff; }
inline constexpr uint32_t virtcfg_sm_count(uint32_t value) { return (value >> 20) & 0x1ff; }          // bits 28:20
inline constexpr uint32_t virtid_warp(uint32_t value) { return (value >> 8) & 0x7f; }                 // bits 14:8 (NAK; envydis says 13:8)
inline constexpr uint32_t virtid_sm(uint32_t value) { return (value >> 20) & 0x1ff; }                 // bits 28:20
// INVOCATION_INFO: byte 0 times byte 2, plus the vertex index, is the ISBE map index ISBERD reads a per-vertex input with (SM 5.0 and later).
// Only the product is defined (document 19).
inline constexpr uint32_t invocation_info_isbe_index(uint32_t value, uint32_t vertex) { return (value & 0xff) * ((value >> 16) & 0xff) + vertex; }

// Whether a register holds the same value in every thread of a warp (CTAID, VIRTCFG, PRIM_TYPE, the clock, VARIABLE_RATE): those can go to a
// uniform register through S2UR on the uniform datapath.
inline constexpr bool warp_uniform(uint8_t index) {
  return index == kCtaIdX || index == kCtaIdY || index == kCtaIdZ || index == kVirtCfg || index == kPrimType || index == kClockLo || index == kClockHi ||
         index == kVariableRate;
}

// The 64-bit clock: CS2R reads both halves but not atomically. Read HI, LO, HI and repeat until two consecutive HI values agree; this combines
// such a sequence of reads (`hi_before`, `lo`, `hi_after`) and says whether it is consistent.
[[nodiscard]] inline constexpr bool combine_clock(uint32_t hi_before, uint32_t lo, uint32_t hi_after, uint64_t* out) {
  if (hi_before != hi_after) return false;   // the low half wrapped in between: read again (an ordinary outcome)
  *out = (uint64_t{hi_after} << 32) | lo;
  return true;
}

// NV50 (G80) `mov $sr` space (envydis g80.c): 0 physid, 1 clock, 3 vstride, 4-7 pm0-pm3, 8 sampleid (GT21x only).
inline constexpr uint8_t kNv50PhysId = 0, kNv50Clock = 1, kNv50VStride = 3, kNv50Pm0 = 4, kNv50SampleId = 8;

// The name of an S2R index as envytools' disassemblers print it (5.3, "the complete index space"), for the decoder's listings:
//   - SM 2.x and 3.x (the Fermi and Kepler encoders, envydis gf100.c and gk110.c): the left column; 0x50 is "clock" before SM 3.2 (gf100.c)
//     and "clocklo" from SM 3.2 (gk110.c); the global timer (0x52, 0x53) only on SM 3.x;
//   - SM 5.x and 6.x (gm107.c): the right column; the entries the table marks "SM 6.0 and later" only there, 0x3e "ctxaddr" on SM 5.x and
//     "barrieralloc" on SM 6.x;
//   - SM 7.0 and later: the document gives no envydis names, only the registers NAK uses (the first table of 5.3); those are named, in the
//     same lower case, and every other index has no name.
// nullptr for an index the column leaves empty ("-") or the generation does not have (NV50 has no S2R: always nullptr).
const char* s2r_name(const Generation& generation, uint8_t index);
// The NV50 `mov $sr` names (envydis g80.c): nullptr for 2 and 9 and above, and for 8 (sampleid) before GT21x (chipset 0xa3-0xaf).
const char* nv50_sr_name(const Generation& generation, uint8_t index);

}  // namespace hardware::nv_isa::sysreg
