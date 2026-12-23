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

// The one function every Gen7 PIPE_CONTROL goes through (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11, "PIPE_CONTROL rules
// on Gen7", and the TLB-invalidate rule of sections 10 and 16). A request names the flushes, invalidates, stalls and post-sync write
// it wants; the function turns it into the commands the rules allow:
//
//   - state cache invalidate, media state clear, indirect-state-pointers disable and TLB invalidate get CS stall;
//   - TLB invalidate gets a post-sync write (write immediate to the scratch dword when the request has none in that command), and is
//     preceded by a PIPE_CONTROL with only CS stall and stall at scoreboard;
//   - a CS stall with none of render target flush, depth cache flush, DC flush, stall at scoreboard, depth stall or a post-sync
//     operation gets stall at scoreboard;
//   - combinations the hardware forbids are split into consecutive commands, in the order: flushes and invalidates, stall at
//     scoreboard, depth stall, then the post-sync write with notify and store-data-index (the command a caller waits on comes last).
//     The forbidden pairs: depth stall with render target or depth cache flush (Ivy Bridge, Bay Trail); stall at scoreboard with depth
//     stall or render target flush; render target flush or stall at scoreboard with a depth-count or timestamp write;
//   - Ivy Bridge and Bay Trail: every fourth PIPE_CONTROL since the last with CS stall gets CS stall (WaCsStallAtEveryFourthPipecontrol;
//     the count is per command stream, so one instance per ring or batch);
//   - rejected: global snapshot count reset (must not be used), store-data-index without a post-sync operation, the Haswell
//     load-register post-sync bit on Ivy Bridge or Bay Trail, a misaligned post-sync address, flag bits that are not PIPE_CONTROL
//     flags (the post-sync field and the GGTT bit are given as `post` and `ggtt`), an empty request.
// Each command is the 4-dword form of section 10 (DW0 0x7a000002; DW1 flags; DW2 address; DW3 immediate data).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"

namespace hardware::intel_gen7 {

// PIPE_CONTROL DW1 bits (section 10).
namespace pc {
inline constexpr uint32_t kDepthCacheFlush = 1u << 0;
inline constexpr uint32_t kStallAtScoreboard = 1u << 1;
inline constexpr uint32_t kStateCacheInvalidate = 1u << 2;
inline constexpr uint32_t kConstantCacheInvalidate = 1u << 3;
inline constexpr uint32_t kVfCacheInvalidate = 1u << 4;
inline constexpr uint32_t kDcFlush = 1u << 5;
inline constexpr uint32_t kFlushEnable = 1u << 7;
inline constexpr uint32_t kNotify = 1u << 8;
inline constexpr uint32_t kIndirectStatePointersDisable = 1u << 9;
inline constexpr uint32_t kTextureCacheInvalidate = 1u << 10;
inline constexpr uint32_t kInstructionCacheInvalidate = 1u << 11;
inline constexpr uint32_t kRenderTargetFlush = 1u << 12;
inline constexpr uint32_t kDepthStall = 1u << 13;
inline constexpr uint32_t kPostSyncShift = 14;
inline constexpr uint32_t kPostSyncMask = 3u << 14;
inline constexpr uint32_t kWriteImmediate = 1u << 14;
inline constexpr uint32_t kWriteDepthCount = 2u << 14;
inline constexpr uint32_t kWriteTimestamp = 3u << 14;
inline constexpr uint32_t kMediaStateClear = 1u << 16;
inline constexpr uint32_t kTlbInvalidate = 1u << 18;
inline constexpr uint32_t kGlobalSnapshotCountReset = 1u << 19;
inline constexpr uint32_t kCsStall = 1u << 20;
inline constexpr uint32_t kStoreDataIndex = 1u << 21;
inline constexpr uint32_t kLriPostSync = 1u << 23;   // Haswell
inline constexpr uint32_t kGgtt = 1u << 24;
inline constexpr uint32_t kHeader = 0x7a000002u;     // 4 dwords
inline constexpr uint32_t kDwords = 4;
}  // namespace pc

enum class PostSync : uint8_t { None = 0, WriteImmediate = 1, WriteDepthCount = 2, WriteTimestamp = 3 };

struct PipeControlRequest {
  uint32_t flags = 0;          // pc:: bits, without the post-sync field and the GGTT bit
  PostSync post = PostSync::None;
  uint32_t address = 0;        // post-sync target: dword aligned (write immediate), qword aligned (depth count, timestamp)
  bool ggtt = true;            // the address is a GGTT address (bit 24); false: PPGTT (or a status-page index with store-data-index)
  uint32_t data = 0;           // write immediate data (DW3)
};

// One command of a plan: the four dwords.
struct PipeControlCommand {
  uint32_t dw[pc::kDwords];
};

class IntelGen7PipeControl {
 public:
  static constexpr uint32_t kMaxCommands = 5;   // the TLB pre-stall plus the four stages
  // `scratch_ggtt`: a GGTT dword nobody reads, the target of the write immediate a TLB invalidate needs (section 10 uses offset 128 of
  // the GT scratch page).
  IntelGen7PipeControl(const Gen7Variant& variant, uint32_t scratch_ggtt) : every_fourth_(!variant.hsw()), lri_post_sync_(variant.hsw()),
                                                                             scratch_(scratch_ggtt) {}

  // The commands for a request given the current count (nothing is written, the count is not changed). BadArgument for a rejected request.
  [[nodiscard]] intel_mem::MemStatus plan(const PipeControlRequest& request, PipeControlCommand* out, uint32_t* count) const;
  // Plans and writes the commands; NoSpace (nothing written, the count unchanged) if they do not all fit.
  [[nodiscard]] intel_mem::MemStatus emit(intel_mem::IntelMemCommandWriter& writer, const PipeControlRequest& request);
  // Tells the counter about a PIPE_CONTROL written elsewhere into the same stream (the fixed sequences of section 10).
  void observe(uint32_t dw1) { since_cs_stall_ = (dw1 & pc::kCsStall) != 0 ? 0 : since_cs_stall_ + 1; }
  // A new stream (a new batch, or the ring after a reset).
  void restart() { since_cs_stall_ = 0; }
  uint32_t since_cs_stall() const { return since_cs_stall_; }

 private:
  bool every_fourth_;
  bool lri_post_sync_;
  uint32_t scratch_;
  uint32_t since_cs_stall_ = 0;
};

}  // namespace hardware::intel_gen7
