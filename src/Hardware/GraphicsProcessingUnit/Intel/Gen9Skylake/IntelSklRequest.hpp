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

// What surrounds a user batch in a Gen9 context's ring (docs/Hardware/Intel/Gen9Skylake.md 10.5), with the Gen9 flush recipes:
//
//   1. (optional) the initial marker: MI_STORE_DWORD_IMM (GGTT) of sequence - 1 to the timeline slot, MI_NOOP, MI_ARB_CHECK;
//   2. (first request of a new render context) the caller's prologue: the context workaround list and the golden state start;
//   3. the invalidation. Render: [Kaby Lake before C0: PIPE_CONTROL DC flush], a PIPE_CONTROL with no flags, the invalidating
//      PIPE_CONTROL (CS stall, TLB, instruction, texture, VF, constant and state caches, qword store-data-index to the scratch slot of
//      the per-process status page), [Kaby Lake before C0: PIPE_CONTROL CS stall]. Other engines: MI_FLUSH_DW with store-index and
//      store-dword post-sync and TLB invalidate, plus bit 7 on the video decode engines;
//   4. MI_ARB_ON_OFF on, MI_BATCH_BUFFER_START of the batch (non-secure, PPGTT), MI_ARB_ON_OFF off, MI_NOOP;
//   5. render: PIPE_CONTROL CS stall, TLB invalidate, render target, depth and DC flush; PIPE_CONTROL flush enable, CS stall and qword
//      write of the sequence number to its GGTT slot. Other engines: MI_STORE_DWORD_IMM (GGTT) of the sequence number;
//   6. MI_USER_INTERRUPT, MI_ARB_ON_OFF on, and (optionally) the busy-wait: MI_ARB_CHECK, MI_SEMAPHORE_WAIT polling for the preempt dword
//      to equal 0, MI_NOOP. RING_TAIL points after this;
//   7. the WaIdleLiteRestore tail after the request's tail: MI_ARB_CHECK, MI_NOOP.
//
// The request's tail is qword aligned (an MI_NOOP pads the prologue if it has an odd length).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_skl {

// 10.5 step 3 and 5 recipes (PIPE_CONTROL dword 1, MI_FLUSH_DW header bits).
inline constexpr uint32_t kRenderInvalidate =
    intel_mem::cmd::kPipeControlCsStall | intel_mem::cmd::kPipeControlTlbInvalidate | intel_mem::cmd::kPipeControlInstructionCacheInvalidate |
    intel_mem::cmd::kPipeControlTextureCacheInvalidate | intel_mem::cmd::kPipeControlVfCacheInvalidate |
    intel_mem::cmd::kPipeControlConstCacheInvalidate | intel_mem::cmd::kPipeControlStateCacheInvalidate |
    intel_mem::cmd::kPipeControlQwWrite | intel_mem::cmd::kPipeControlStoreDataIndex;
inline constexpr uint32_t kRenderFlushAfter = intel_mem::cmd::kPipeControlCsStall | intel_mem::cmd::kPipeControlTlbInvalidate |
                                              intel_mem::cmd::kPipeControlRenderTargetCacheFlush | intel_mem::cmd::kPipeControlDepthCacheFlush |
                                              intel_mem::cmd::kPipeControlDcFlushEnable;
inline constexpr uint32_t kRenderBreadcrumb =
    intel_mem::cmd::kPipeControlFlushEnable | intel_mem::cmd::kPipeControlCsStall | intel_mem::cmd::kPipeControlQwWrite;
inline constexpr uint32_t kOtherInvalidate = intel_mem::cmd::kMiFlushDwStoreIndex | intel_mem::cmd::kMiInvalidateTlb;
inline constexpr uint32_t kRequestScratchIndex = 0xD0;   // the scratch slot of the per-process status page (dword 0x34)

struct RequestConfig {
  Engine engine = Engine::Rcs0;
  uint64_t batch = 0;                  // the user batch's PPGTT address (dword aligned, 48-bit)
  uint64_t sequence_ggtt = 0;          // GGTT address of the sequence-number slot (8-byte aligned on the render engine)
  uint32_t sequence = 0;
  bool initial_marker = false;         // step 1
  uint64_t timeline_ggtt = 0;          // its slot (dword aligned)
  ArrayView<const uint32_t> prologue;  // step 2 (empty for every later request)
  bool busywait = false;               // step 6 semaphore
  uint64_t preempt_ggtt = 0;           // the engine's preempt dword in its status page (dword aligned)
};

// Dword offsets inside the emitted request, from its first dword.
struct RequestOffsets {
  uint32_t batch_start = 0;   // the MI_BATCH_BUFFER_START
  uint32_t tail = 0;          // RING_TAIL for this request (after step 6), even
  uint32_t end = 0;           // after the WaIdleLiteRestore tail (step 7)
};

// Dwords the request takes (end), or 0 for a configuration emit_request refuses.
uint32_t request_dwords(const IntelSklIdentity& identity, const RequestConfig& config);
// Emits the request. BadArgument for an unaligned address, a marker or busy-wait without its slot, a prologue on another engine than
// the render engine; NoSpace when the writer cannot hold it (then nothing of it is to be used: the writer has failed).
[[nodiscard]] intel_mem::MemStatus emit_request(const intel_mem::IntelMemCommands& commands, const IntelSklIdentity& identity,
                                                const RequestConfig& config, intel_mem::IntelMemCommandWriter& w, RequestOffsets* offsets);

// Whether Kaby Lake's pre-C0 extra flushes apply (10.5 step 3).
inline bool needs_kbl_flush_extras(const IntelSklIdentity& identity) {
  return identity.stepping_before(intel_mem::Platform::KabyLake, Stepping::C0);
}

// WaIdleLiteRestore (10.5 step 7): a context is resubmitted with a tail that is not the one last submitted for it. Given the tail last
// submitted and the request's offsets (as ring byte offsets), the tail to submit: the request's tail if it differs, otherwise the end of
// its workaround tail. Sets *force_restore when even that equals the last tail (nothing new to run): the descriptor then needs the
// force-restore bit (10.1 bit 2) instead of a lite restore.
uint32_t lite_restore_tail(uint32_t last_tail, uint32_t request_tail, uint32_t request_end, bool* force_restore);

}  // namespace hardware::intel_skl
