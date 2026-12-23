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

// The register side of the Navi 1x command processor (Navi1x.md 7.8, 7.9): halting and releasing the graphics and compute engines, the
// KIQ selection in RLC_CP_SCHEDULERS, the legacy context registers of the clear state, direct microcode loading through the engines'
// instruction caches and jump-table ports (no PSP), and the legacy graphics ring programmed by register writes. The MQDs, the KIQ
// commit and the ring packets are amd_core's (AmdCoreKiq, AmdCorePm4).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xGc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

enum class CpStatus : uint8_t {
  kOk,
  kBusy,          // CP_STAT did not read 0 after releasing graphics (100 ms)
  kCacheTimeout,  // INVALIDATE_CACHE_COMPLETE never set (50 ms)
  kGuardedWriteFailed,  // a virtual function's RLC-guarded CP_ME_CNTL write was refused (16: always guarded on a VF)
  kBadArgument,   // an unaligned address, a ring size that is not a power of two in range, a jump table not of whole dwords
};

inline constexpr uint32_t kCpIdleTimeoutUs = 100'000;
inline constexpr uint32_t kCacheInvalidateTimeoutUs = 50'000;
inline constexpr uint32_t kComputeHaltWaitUs = 50;
inline constexpr uint32_t kLegacyRingSettleUs = 1000;

// 7.8 "Halting and releasing": graphics halts ME, PFP and CE together; releasing waits for CP_STAT to read 0. On a virtual function the
// CP_ME_CNTL write goes through the RLC-guarded path (16).
[[nodiscard]] CpStatus cp_gfx_halt(AmdNavi1xGc& gc, bool halt);
// Compute: CP_MEC_CNTL = 0 (run) or MEC_ME1_HALT | MEC_ME2_HALT (halt), then 50 us.
void cp_compute_halt(AmdNavi1xGc& gc, bool halt);
// 7.8 step 1: RLC_CP_SCHEDULERS byte 0 = ME << 5 | pipe << 3 | queue, then the same with bit 7 set. False for an out-of-range queue.
[[nodiscard]] bool kiq_select(AmdNavi1xGc& gc, uint32_t me, uint32_t pipe, uint32_t queue);
constexpr uint32_t kiq_scheduler_value(uint32_t me, uint32_t pipe, uint32_t queue) { return (me & 3u) << 5 | (pipe & 3u) << 3 | (queue & 7u); }
// 7.8 step 3: CP_MAX_CONTEXT = 7 (8 contexts), CP_DEVICE_ID = 1, before the clear state on a legacy ring.
void cp_legacy_context(AmdNavi1xGc& gc);

// 7.8 "Direct microcode loading" for one engine.
enum class CpEngineId : uint8_t { kPfp, kCe, kMe, kMec };
struct CpEngineRegisters {
  uint32_t ic_op_cntl, ic_base_cntl, ic_base_lo, ic_base_hi;
  uint32_t ucode_addr, ucode_data;
};
CpEngineRegisters cp_engine_registers(CpEngineId engine);
// Steps 2 to 5: the code image is already in video memory at `code_address` (4 KiB aligned); `jump_table` is the image's jt_size dwords
// at jt_offset (little-endian bytes). The engine must be halted by the caller (step 1).
[[nodiscard]] CpStatus cp_load_engine(AmdNavi1xGc& gc, CpEngineId engine, uint64_t code_address, ConstByteView jump_table,
                                      uint32_t firmware_version);

// 7.9: the legacy graphics ring.
struct LegacyRing {
  uint64_t ring_address = 0;          // 256-byte aligned
  uint32_t ring_bytes = 0;            // a power of two, 32 bytes to 4 MiB (see legacy_ring_cntl)
  uint64_t rptr_address = 0;          // write-back slot, 4-byte aligned
  uint64_t wptr_poll_address = 0;     // polled write-pointer slot, 4-byte aligned
  uint32_t doorbell_index = 0;        // doorbell slot (dword index in the doorbell BAR)
};
// RB_BUFSZ = log2(ring bytes / 8), RB_BLKSZ = RB_BUFSZ - 2. False for a size that is not a power of two, below 32 bytes (RB_BLKSZ would
// be negative) or above 4 MiB (CP_RB0_RPTR.RB_RPTR counts dwords in 20 bits).
[[nodiscard]] bool legacy_ring_cntl(uint32_t ring_bytes, uint32_t* cntl);
[[nodiscard]] CpStatus cp_program_legacy_ring(AmdNavi1xGc& gc, const LegacyRing& ring);

}  // namespace hardware::amd_navi1x
