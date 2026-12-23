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

// PIPE_CONTROL on the Gen8 render engine (docs/Hardware/Intel/Gen8Broadwell.md 11.4): the DW1 flag bits, the rules a driver applies when
// it builds one (fix_up() adds what rules 1 to 4 and 7 ask for, check() refuses what rules 5 and 6 and the reserved bits forbid), the
// 6-dword encoder, and the barrier sequences of rules 8 to 10 (around PIPELINE_SELECT, around STATE_BASE_ADDRESS, end-of-pipe sync).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen8 {

using intel_mem::IntelMemCommandWriter;
using intel_mem::MemStatus;

namespace pc {
inline constexpr uint32_t kDepthCacheFlush = 1u << 0;
inline constexpr uint32_t kStallAtScoreboard = 1u << 1;
inline constexpr uint32_t kStateCacheInvalidate = 1u << 2;
inline constexpr uint32_t kConstantCacheInvalidate = 1u << 3;
inline constexpr uint32_t kVfCacheInvalidate = 1u << 4;
inline constexpr uint32_t kDcFlush = 1u << 5;
inline constexpr uint32_t kFlushEnable = 1u << 7;
inline constexpr uint32_t kNotify = 1u << 8;
inline constexpr uint32_t kIndirectStateDisable = 1u << 9;
inline constexpr uint32_t kTextureCacheInvalidate = 1u << 10;
inline constexpr uint32_t kInstructionCacheInvalidate = 1u << 11;
inline constexpr uint32_t kRenderTargetFlush = 1u << 12;
inline constexpr uint32_t kDepthStall = 1u << 13;
inline constexpr uint32_t kPostSyncShift = 14, kPostSyncMask = 3u << 14;
inline constexpr uint32_t kWriteImmediate = 1u << 14, kWriteDepthCount = 2u << 14, kWriteTimestamp = 3u << 14;
inline constexpr uint32_t kMediaStateClear = 1u << 16;
inline constexpr uint32_t kTlbInvalidate = 1u << 18;
inline constexpr uint32_t kGlobalSnapshotReset = 1u << 19;   // never used
inline constexpr uint32_t kCsStall = 1u << 20;
inline constexpr uint32_t kStoreDataIndex = 1u << 21;
inline constexpr uint32_t kLriPostSync = 1u << 23;
inline constexpr uint32_t kGlobalGtt = 1u << 24;
inline constexpr uint32_t kFlushL3 = 1u << 27;               // kernel side only (10.7)
// Every bit of the 11.4 table. Bit 19 is in it but is refused by check(); bit 26 (Gen12.5 "flush LLC") is not.
inline constexpr uint32_t kKnownBits = 0x09BDFFBFu;
}  // namespace pc

enum class Gen8Pipeline : uint8_t { Render3D, Gpgpu };

struct PipeControl {
  uint32_t flags = 0;
  uint64_t address = 0;   // post-sync target (an offset in the status page with store-data-index)
  uint64_t data = 0;
};

// Which rule a PIPE_CONTROL broke (0: none). Rules as numbered in 11.4; 12 is a reserved or never-use bit.
struct PipeControlCheck {
  MemStatus status = MemStatus::Ok;
  uint32_t rule = 0;
};

class IntelGen8PipeControl {
 public:
  // Adds what rules 3 (VF invalidate gets a write immediate to `scratch`), 7 (GPGPU), 2, 4 and then 1 ask for, in that order (each can
  // need the next). `scratch` must be 8-byte aligned when rule 3 needs it, else BadArgument. Then check()s the result.
  [[nodiscard]] static PipeControlCheck fix_up(PipeControl& pc, Gen8Pipeline pipeline, uint64_t scratch);
  // Every rule, without changing anything: Ok or BadArgument with the first broken rule.
  [[nodiscard]] static PipeControlCheck check(const PipeControl& pc, Gen8Pipeline pipeline);
  // The 6 dwords (0x7a000004, flags, address low, high, data low, high), with no rule applied. BadArgument for a post-sync address that
  // is not 8-byte aligned, NoSpace if the writer is full.
  [[nodiscard]] static MemStatus emit(IntelMemCommandWriter& w, const PipeControl& pc);
  // fix_up() then emit().
  [[nodiscard]] static MemStatus emit_checked(IntelMemCommandWriter& w, PipeControl pc, Gen8Pipeline pipeline, uint64_t scratch);

  // Rule 8: the flush and the invalidate before PIPELINE_SELECT, then PIPELINE_SELECT itself. On Gen8 a switch to GPGPU is preceded by
  // an empty 3DSTATE_CC_STATE_POINTERS (16.3). `from` is the pipeline the commands are emitted under.
  [[nodiscard]] static MemStatus emit_pipeline_select(IntelMemCommandWriter& w, Gen8Pipeline from, Gen8Pipeline to, uint64_t scratch);
  // Rule 9, before STATE_BASE_ADDRESS: end-of-pipe sync with render target, depth and DC flush.
  [[nodiscard]] static MemStatus emit_before_state_base_address(IntelMemCommandWriter& w, Gen8Pipeline pipeline, uint64_t scratch);
  // Rule 9, after it: texture, constant and state cache invalidate (rules 2 and 1 add CS stall and scoreboard stall).
  [[nodiscard]] static MemStatus emit_after_state_base_address(IntelMemCommandWriter& w, Gen8Pipeline pipeline, uint64_t scratch);
  // Rule 10: CS stall and a write immediate of `value` to `scratch`, with `flush_flags` (any of the flush bits).
  [[nodiscard]] static MemStatus emit_end_of_pipe_sync(IntelMemCommandWriter& w, Gen8Pipeline pipeline, uint32_t flush_flags, uint64_t scratch,
                                                       uint64_t value);

  // Rule 11: the 36 valid bits of a timestamp, and the ticks between two (wrap-around handled). 80 ns per tick.
  static constexpr uint64_t kTimestampMask = (1ull << 36) - 1;
  static constexpr uint64_t timestamp_delta(uint64_t begin, uint64_t end) { return ((end & kTimestampMask) - (begin & kTimestampMask)) & kTimestampMask; }
  static constexpr uint64_t timestamp_ns(uint64_t ticks) { return ticks * 80; }
};

}  // namespace hardware::intel_gen8
