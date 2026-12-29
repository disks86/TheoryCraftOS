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

// Compute dispatch on GFX6 and GFX7 (docs/Hardware/AMD/SouthernSeaIslands.md section 11.5, the COMPUTE_* registers of the StateRegisters
// companion section 3, the workgroup limit of GcnShaderIsa.md 11.7 and the register-allocation hang of section 16):
//   1. the program: COMPUTE_PGM_LO / HI, COMPUTE_PGM_RSRC1 / RSRC2, the user data, COMPUTE_RESOURCE_LIMITS, COMPUTE_TMPRING_SIZE;
//   2. the preamble state: COMPUTE_STATIC_THREAD_MGMT_SE0 / SE1 (GFX7 also SE2 / SE3) from the active CUs of each shader array, and the
//      compute border-colour base TA_CS_BC_BASE_ADDR (GFX6 config 0x950C; GFX7 uconfig 0x30E00 / 0x30E04);
//   3. the grid: COMPUTE_START_X/Y/Z and COMPUTE_NUM_THREAD_X/Y/Z (full and partial group sizes);
//   4. DISPATCH_DIRECT with the compute shader-type bit, or DISPATCH_INDIRECT: on a CP ring (GFX6 rings 0 to 2, GFX7 ring 0) SET_BASE base
//      index 1 then (offset, initiator); on a GFX7 compute queue (address low, high, initiator).
//
// The encoder writes into an AmdSiPm4Writer; a description the hardware cannot take is refused before anything is written. The engines'
// dispatch() (AmdSiEngines) adds the cache invalidate and the fence around it and submits it on a kernel ring.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"

namespace hardware::amd_si {

// COMPUTE_* registers (StateRegisters companion, both generations unless noted).
inline constexpr uint32_t kComputeDispatchInitiator = 0xB800;
inline constexpr uint32_t kComputeStartX = 0xB810;       // START_X/Y/Z, then NUM_THREAD_X/Y/Z at 0xB81C
inline constexpr uint32_t kComputeNumThreadX = 0xB81C;
inline constexpr uint32_t kComputePgmLo = 0xB830;
inline constexpr uint32_t kComputePgmRsrc1 = 0xB848;
inline constexpr uint32_t kComputeResourceLimits = 0xB854;
inline constexpr uint32_t kComputeStaticThreadMgmtSe0 = 0xB858;   // SE0, SE1 at 0xB85C
inline constexpr uint32_t kComputeTmpringSize = 0xB860;
inline constexpr uint32_t kComputeStaticThreadMgmtSe2 = 0xB864;   // GFX7: SE2, SE3 at 0xB868
inline constexpr uint32_t kComputeUserData0 = 0xB900;
inline constexpr uint32_t kComputeUserDataCount = 16;
inline constexpr uint32_t kTaCsBcBaseAddrGfx6 = 0x950C;
inline constexpr uint32_t kTaCsBcBaseAddrGfx7 = 0x30E00;          // _HI at 0x30E04
// COMPUTE_DISPATCH_INITIATOR bits (11.5).
inline constexpr uint32_t kDispatchComputeShaderEn = 1u << 0;
inline constexpr uint32_t kDispatchPartialTgEn = 1u << 1;
inline constexpr uint32_t kDispatchForceStartAt000 = 1u << 2;
inline constexpr uint32_t kDispatchOrderedAppendEnbl = 1u << 3;
inline constexpr uint32_t kDispatchOrderedAppendMode = 1u << 4;
inline constexpr uint32_t kDispatchUseThreadDimensions = 1u << 5;
inline constexpr uint32_t kDispatchOrderMode = 1u << 6;
// The initiator bits a caller may ask for: those of 11.5 and the companion's DISPATCH_CACHE_CNTL, SCALAR_L1_INV_VOL, VECTOR_L1_INV_VOL.
// (DATA_ATC and RESTORE are for ATC and preemption, which the unit does not use.)
inline constexpr uint32_t kDispatchCallerBits = 0x0FFE;
// COMPUTE_PGM_RSRC2.USER_SGPR (bits 5:1): how many user-data registers the shader loads.
constexpr uint32_t rsrc2_user_sgprs(uint32_t rsrc2) { return (rsrc2 >> 1) & 0x1F; }
// GcnShaderIsa.md 11.7: a workgroup has 1 to 1024 threads.
inline constexpr uint32_t kMaxWorkgroupThreads = 1024;
// Section 16: GFX6, Bonaire and Kabini hang on register allocation with groups above this on asynchronous compute.
inline constexpr uint32_t kRegallocHangGroupLimit = 256;
// Section 16: GFX7 asynchronous compute needs indirect arguments aligned to 32 bytes.
inline constexpr uint32_t kGfx7AsyncIndirectAlignment = 32;

struct ComputeProgram {
  uint64_t code_address = 0;        // 256-byte aligned, below 2^48 (LO = bits 39:8, HI = bits 47:40)
  uint32_t rsrc1 = 0;
  uint32_t rsrc2 = 0;
  uint32_t user_data[kComputeUserDataCount] = {};
  uint32_t user_data_count = 0;     // at least USER_SGPR of rsrc2, at most 16
  uint32_t resource_limits = 0;     // COMPUTE_RESOURCE_LIMITS as written
  uint32_t tmpring_size = 0;        // COMPUTE_TMPRING_SIZE: WAVES 11:0, WAVESIZE 24:12 (1 KiB units)
};

struct ComputeGrid {
  uint32_t groups[3] = {1, 1, 1};   // thread groups in X, Y, Z (each at least 1)
  uint32_t start[3] = {0, 0, 0};    // COMPUTE_START_X/Y/Z: the first group
  uint32_t block[3] = {1, 1, 1};    // threads per full group (1 to 65535 each, 1 to 1024 in all)
  // Partial groups (PARTIAL_TG_EN): the size of the last group in each dimension, 0 for "full". With any non-zero, the initiator gets
  // PARTIAL_TG_EN and NUM_THREAD_PARTIAL takes the sizes (a dimension left 0 repeats its full size).
  uint32_t last_block[3] = {0, 0, 0};
  uint32_t initiator = 0;           // extra initiator bits (kDispatchCallerBits); COMPUTE_SHADER_EN is always set
};

// One dispatch as AmdSiEngines::dispatch() takes it.
struct ComputeDispatch {
  ComputeProgram program;
  ComputeGrid grid;
  bool indirect = false;            // the group counts come from `indirect_arguments` (grid.groups unused)
  uint64_t indirect_arguments = 0;
  uint64_t border_color_base = 0;   // TA_CS_BC_BASE_ADDR (256-byte aligned)
};

// Where a dispatch runs: a CP ring (GFX6 ring 0 is the graphics ring, 1 and 2 the compute rings; GFX7 ring 0) or a GFX7 compute queue.
enum class DispatchRing : uint8_t { CpRing, ComputeQueue };

enum class DispatchStatus : uint8_t {
  Ok,
  BadProgram,      // unaligned or too wide code address, more than 16 user data, fewer than USER_SGPR
  BadGrid,         // a zero group count or block size, a block above 65535 per dimension or 1024 threads, a partial size above the full
  RegallocLimit,   // section 16: above 256 threads per group on asynchronous compute on GFX6, Bonaire, Kabini
  BadIndirect,     // indirect arguments unaligned, or beyond the packet's address width
  NoRoom,          // the writer is full or failed
  WrongRing,       // a GFX7 compute queue on GFX6, or a ring the generation lacks
  NotRunning,      // AmdSiEngines::dispatch: the engines are not started
  RingFull,        // AmdSiEngines::dispatch: the ring has not room yet (an ordinary outcome: wait for a fence and retry)
};
const char* dispatch_status_name(DispatchStatus status);

// Section 16: whether the chip has the register-allocation hang with groups above 256 threads.
bool has_regalloc_hang(Chip chip);

// Checks a grid against the limits (11.5, GcnShaderIsa 11.7, section 16). `async` says whether the ring is an asynchronous compute ring
// (GFX6 CP rings 1 and 2, the GFX7 compute queues).
[[nodiscard]] DispatchStatus check_grid(Chip chip, const ComputeGrid& grid, bool async);

// COMPUTE_STATIC_THREAD_MGMT_SEn: SH0's active CUs in bits 15:0, SH1's in 31:16 (0 for an engine the chip lacks).
uint32_t static_thread_mgmt(const GfxConfig& config, uint32_t se);

// The preamble of 11.5 step 2: the CU masks and the border-colour base (256-byte aligned, below 2^40 on GFX6 and 2^48 on GFX7).
[[nodiscard]] DispatchStatus write_compute_preamble(AmdSiPm4Writer& writer, Chip chip, const GfxConfig& config, uint64_t border_color_base);
// Steps 1 and 3: the program and the grid registers.
[[nodiscard]] DispatchStatus write_compute_state(AmdSiPm4Writer& writer, Chip chip, const ComputeProgram& program, const ComputeGrid& grid,
                                                 DispatchRing ring, bool async);
// Step 4: DISPATCH_DIRECT of `grid.groups`.
[[nodiscard]] DispatchStatus write_dispatch_direct(AmdSiPm4Writer& writer, const ComputeGrid& grid);
// Step 4: DISPATCH_INDIRECT with the three group counts (12 bytes) at `arguments`: 4-byte aligned on a CP ring, 32 on a GFX7 compute queue.
[[nodiscard]] DispatchStatus write_dispatch_indirect(AmdSiPm4Writer& writer, const ComputeGrid& grid, DispatchRing ring, uint64_t arguments);

// The DISPATCH_INITIATOR value write_dispatch_* uses.
uint32_t dispatch_initiator(const ComputeGrid& grid);

}  // namespace hardware::amd_si
