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
// Barriers and cache control on GFX8 (VolcanicIslandsPolaris.Descriptors.md section 7) and the end-of-pipe / end-of-shader events
// that go with them. A barrier is a set of flags; pm4_barrier() emits the document's steps 1 to 7 in order on the graphics ring or a
// compute queue.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisPm4.hpp"

namespace hardware::amd_polaris {

// Event types (VGT_EVENT_TYPE, VolcanicIslandsPolaris.Registers.md) used by the barriers, the performance counters and the thread trace
// (Descriptors companion 7, Debug companion 2.2 and 2.4), next to kEventCsPartialFlush, kEventVsPartialFlush and kEventVgtFlush of
// AmdPolarisPm4.hpp.
inline constexpr uint32_t kEventStreamoutSync = 8, kEventPsPartialFlush = 16, kEventPerfcounterStart = 23, kEventPerfcounterStop = 24,
                          kEventPerfcounterSample = 27, kEventBottomOfPipeTs = 40, kEventFlushAndInvDbMeta = 44,
                          kEventFlushAndInvCbDataTs = 45, kEventFlushAndInvCbMeta = 46, kEventCsDone = 47, kEventPsDone = 48,
                          kEventThreadTraceStart = 51, kEventThreadTraceStop = 52, kEventThreadTraceFinish = 55;
// Partial flushes use event index 4; end-of-pipe events index 5; end-of-shader events index 6.
inline constexpr uint32_t kEventIndexPartialFlush = 4, kEventIndexEop = 5, kEventIndexEos = 6;

// CP_COHER_CNTL bit 3: L2 write-back of non-coherent lines (GFX8), with TC_WB_ACTION_ENA for "write back L2 only".
inline constexpr uint32_t kCoherTcNcActionEna = 1u << 3;
// Bit 31 of the SURFACE_SYNC / ACQUIRE_MEM control word: the engine (1 = ME). Not a CP_COHER_CNTL bit (section 7 step 6).
inline constexpr uint32_t kCoherEngineMe = 1u << 31;

namespace barrier {
inline constexpr uint32_t kFlushCbData = 1u << 0;     // colour data flushed and invalidated (CB_ACTION_ENA, CB0..7 bases; GFX8 EOP)
inline constexpr uint32_t kFlushCbMeta = 1u << 1;     // colour metadata (FLUSH_AND_INV_CB_META)
inline constexpr uint32_t kFlushDbData = 1u << 2;     // depth data (DB_ACTION_ENA, DB_DEST_BASE_ENA)
inline constexpr uint32_t kFlushDbMeta = 1u << 3;     // HTILE (FLUSH_AND_INV_DB_META)
inline constexpr uint32_t kWaitPs = 1u << 4;          // pixel shaders finish (PS_PARTIAL_FLUSH)
inline constexpr uint32_t kWaitVs = 1u << 5;          // vertex-stage shaders finish (VS_PARTIAL_FLUSH)
inline constexpr uint32_t kWaitCs = 1u << 6;          // compute shaders finish (CS_PARTIAL_FLUSH)
inline constexpr uint32_t kWaitEndOfPipe = 1u << 7;   // everything before is complete (BOTTOM_OF_PIPE_TS + WAIT_REG_MEM)
inline constexpr uint32_t kStreamoutSync = 1u << 8;   // VGT_STREAMOUT_SYNC
inline constexpr uint32_t kVgtFlush = 1u << 9;        // VGT_FLUSH
inline constexpr uint32_t kInvIcache = 1u << 10;      // SH_ICACHE_ACTION_ENA
inline constexpr uint32_t kInvKcache = 1u << 11;      // SH_KCACHE_ACTION_ENA
inline constexpr uint32_t kInvL1 = 1u << 12;          // TCL1_ACTION_ENA
inline constexpr uint32_t kInvL2 = 1u << 13;          // TC_ACTION_ENA | TCL1_ACTION_ENA | TC_WB_ACTION_ENA (write back and invalidate)
inline constexpr uint32_t kWbL2 = 1u << 14;           // TC_WB_ACTION_ENA | TC_NC_ACTION_ENA (write back only)
inline constexpr uint32_t kInvL2Metadata = 1u << 15;  // GFX8: the L2 actions in the end-of-pipe event (implies kWaitEndOfPipe)
inline constexpr uint32_t kPfpSyncMe = 1u << 16;      // the next commands are fetched by the PFP
inline constexpr uint32_t kAll = (1u << 17) - 1;
// Flags that exist only on the graphics ring (compute queues have no colour or depth block, no PFP and no VGT).
inline constexpr uint32_t kGraphicsOnly = kFlushCbData | kFlushCbMeta | kFlushDbData | kFlushDbMeta | kWaitPs | kWaitVs | kStreamoutSync |
                                          kVgtFlush | kPfpSyncMe;
}  // namespace barrier

// The memory the end-of-pipe wait uses: a 32-bit counter in GPU memory the event writes and WAIT_REG_MEM polls (incremented per
// barrier; the value of the last one is kept here) and, on the graphics ring, the scratch dword the GFX7/GFX8 dummy end-of-pipe
// event writes 0 to first. Both 4-byte aligned.
struct BarrierState {
  uint64_t counter_address = 0;
  uint32_t counter = 0;
  uint64_t eop_bug_address = 0;
};

// The CP_COHER_CNTL value of step 6 for `flags` (without the L2 actions when `l2_in_eop`).
uint32_t barrier_coher_cntl(uint32_t flags, bool l2_in_eop);

// Steps 1 to 7. False (nothing left in the writer) for a flag the ring does not have, a misaligned address, or no room. With nothing
// to do the writer is left as it was and the result is true. A barrier that waits for the end of pipe increments state.counter.
[[nodiscard]] bool pm4_barrier(AmdPolarisCommandWriter& writer, Pm4Ring ring, uint32_t flags, BarrierState& state);

// An end-of-pipe event on the graphics ring (EVENT_WRITE_EOP, 5 body words): `event` with index 5 and `actions` (the kBitEop* L2
// bits), writing `data` (data_sel 1: 32 bits, 2: 64 bits, 0: nothing) to `address`; int_sel 0.
[[nodiscard]] bool pm4_end_of_pipe(AmdPolarisCommandWriter& writer, uint32_t event, uint32_t actions, uint64_t address, uint32_t data_sel,
                                   uint64_t data);
// The same on a compute queue (RELEASE_MEM, 6 body words: Kfd companion 2.7).
[[nodiscard]] bool pm4_release_mem(AmdPolarisCommandWriter& writer, uint32_t event, uint32_t actions, uint64_t address, uint32_t data_sel,
                                   uint64_t data);
// An end-of-shader event (EVENT_WRITE_EOS, 4 body words) for CS_DONE / PS_DONE: data_sel 2 writes `data` (32 bits), 0 the append
// count, 1 GDS. Only kEventCsDone and kEventPsDone are accepted.
[[nodiscard]] bool pm4_end_of_shader(AmdPolarisCommandWriter& writer, uint32_t event, uint64_t address, uint32_t data_sel, uint32_t data);

}  // namespace hardware::amd_polaris
