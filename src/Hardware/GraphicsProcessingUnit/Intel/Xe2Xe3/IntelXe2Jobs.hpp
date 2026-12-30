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
// What the driver puts in a ring for a job (docs/Hardware/Intel/Xe2Xe3.md 10.6) and the default-image job of 10.4: the forms for
// render and compute, video, copy and GSC engines, kernel migration jobs, the fake watchdog that forces an engine reset, and the
// batch that programs a class's context list (with the explicit 3D state of workaround 14019789679) into the context that becomes the
// class's golden image.
//
// Every function writes whole commands through Xe2CommandWriter, which never writes past its buffer: false means the ring space was
// too small or an operand could not be encoded, and the caller does not advance the tail.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2RegisterList.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Steering.hpp"

namespace hardware::intel_xe2 {

// 10.6: the PIPE_CONTROL DW1 flag sets.
inline constexpr uint32_t kPipeControlGlobalSnapshotReset = 1u << 19;
inline constexpr uint32_t kPipeControlAmfsFlush = 1u << 25;
inline constexpr uint32_t kPipeControl3dEngineFlags =
    PipeControlBits::kRenderTargetCacheFlush | PipeControlBits::kDepthCacheFlush | PipeControlBits::kTileCacheFlush |
    PipeControlBits::kDepthStall | PipeControlBits::kStallAtPixelScoreboard | PipeControlBits::kPsdSync | kPipeControlAmfsFlush |
    PipeControlBits::kVfCacheInvalidate | kPipeControlGlobalSnapshotReset;
inline constexpr uint32_t kPipeControl3dArchFlags = kPipeControl3dEngineFlags | PipeControlBits::kIndirectStatePointersDisable |
                                                    PipeControlBits::kFlushEnable | PipeControlBits::kTextureCacheInvalidate |
                                                    PipeControlBits::kForceDeviceCoherency;

// The context a job runs in.
struct Xe2JobContext {
  EngineClass engine_class = EngineClass::Render;
  bool gt_has_render = true;          // the GT has a render engine (35.11 has none)
  bool multi_queue = false;           // a multi-queue context: queue timestamp, queue drain instead of stalls
  uint32_t context_ggtt = 0;          // the context's GGTT address (the fake watchdog waits on it)
  uint32_t pphwsp_ggtt = 0;           // its status page
  uint32_t seqno_ggtt = 0;            // its sequence-number buffer (8-byte aligned)
  uint32_t image_timestamp_ggtt = 0;  // the image's context-timestamp slot (a virtual function stores it again)
  bool virtual_function = false;
};

struct Xe2Job {
  uint64_t batch_address = 0;
  bool batch_ppgtt = true;            // the batch is in the context's VM (MI_BATCH_BUFFER_START bit 8)
  uint32_t seqno = 0;
  bool invalidate_tlb = false;        // the VM's mappings changed since the context last ran
  bool user_fence = false;
  uint64_t fence_address = 0;         // per-process, 8-byte aligned
  uint64_t fence_value = 0;
  bool force_reset = false;           // precede the job with the fake watchdog
};

// The job forms of 10.6 by the context's class (render and compute; video decode and enhancement; copy and other, the GSC engine).
[[nodiscard]] bool emit_job(Xe2CommandWriter& w, const Xe2JobContext& context, const Xe2Job& job);

// --- Parallel jobs (1.5, 13: video decode and enhancement only; GuCHuC.md 10.4)
//
// A parallel queue of width N is N contexts (a parent and N - 1 children) that start each job together. Their meeting points are the
// semaphores of the parent's parallel scratch area (10.2: byte 2048 of the parent's status page): one "go" dword at +128, written by
// the parent, and one cache line per child i (1 to N - 1) at +192 + 64 (i - 1), written by that child. The document gives the slots
// and who writes them, not the commands around them; this unit's protocol (see the status file) is, for the job numbered s:
//   child i:  timestamp, the TLB flush when asked for, join[i] = s (dword 0 of its line), wait until go == s, its batch, arbitration
//             off, MI_FLUSH_DW whose post-sync write sets done[i] = s (byte 8 of its line, so the child's writes are flushed before
//             it), arbitration on, MI_ARB_CHECK. Children write no sequence numbers and raise no interrupt.
//   parent:   timestamp and started sequence number as the video form of 10.6, wait until every join == s, go = s, its batch,
//             arbitration off, wait until every done == s, the user fence, the completed sequence number and the user interrupt as
//             10.6.
// The parent's completed number therefore means that every context of the job is done. Start and end use different dwords: a child
// that finished job s may reach job s + 1 and write its join before the parent has seen its done, and neither value is lost (a
// child cannot pass go of job s + 1 before the parent has seen every done of job s).
inline constexpr uint32_t kParallelGoOffset = 128;
inline constexpr uint32_t kParallelJoinOffset = 192;
inline constexpr uint32_t kParallelJoinStride = 64;
inline constexpr uint32_t kParallelDoneOffset = 8;     // inside a child's line (a post-sync write is qword aligned)
inline constexpr uint32_t kParallelMaxWidth = 10;      // GuCHuC.md 10.4: a parent and up to 9 children
constexpr uint32_t parallel_join_ggtt(uint32_t scratch_ggtt, uint32_t child) {
  return scratch_ggtt + kParallelJoinOffset + (child - 1) * kParallelJoinStride;
}
constexpr uint32_t parallel_done_ggtt(uint32_t scratch_ggtt, uint32_t child) {
  return parallel_join_ggtt(scratch_ggtt, child) + kParallelDoneOffset;
}

struct Xe2ParallelSlot {
  uint32_t index = 0;          // 0: the parent; 1 to width - 1: a child
  uint32_t width = 2;
  uint32_t scratch_ggtt = 0;   // the parent's parallel scratch area (its status page + 2048), 64-byte aligned
};
// One context's part of a parallel job. `context` is that context's own (its status page; the child's sequence buffer is unused).
// False for a class other than video decode and enhancement, a width outside 2 to 10, an index past it, or an unaligned scratch area.
[[nodiscard]] bool emit_parallel_job(Xe2CommandWriter& w, const Xe2JobContext& context, const Xe2Job& job, const Xe2ParallelSlot& slot);

// The fake watchdog of 10.6: PR_CTR_THRSH(0) = 2 and PR_CTR_CTRL(0) = start, a semaphore wait for 0xDEAD at the context's own address
// that never matches, then the counter stopped.
[[nodiscard]] bool emit_fake_watchdog(Xe2CommandWriter& w, uint32_t context_ggtt);

// 10.6, 9.8: a kernel migration job on a copy engine. The page-table update batch, a TLB-invalidating flush that also writes the started
// sequence number, then the copy batch; the completed number is written by a flush with `final_flush_flags` (kFlushDw*: the TLB and
// CCS flushes the copy needs).
struct Xe2MigrationJob {
  uint64_t update_batch = 0;
  bool update_batch_ppgtt = false;    // 10.6: the update batch is started from the GGTT (see the status file)
  uint64_t copy_batch = 0;
  uint32_t seqno = 0;
  uint32_t final_flush_flags = 0;
};
[[nodiscard]] bool emit_migration_job(Xe2CommandWriter& w, const Xe2JobContext& context, const Xe2MigrationJob& job);

// --- 10.4 default image

// 10.4 step 2: the batch that programs `list` (the class's context list, 16) into the context it runs in: one MI_LOAD_REGISTER_IMM
// of every masked or wholly replaced register, then a read-modify-write through the general registers and MI_MATH for each other one
// (steered through CS_MMIO_GROUP_INSTANCE_SELECT when replicated), then the general registers and the select register cleared. With
// `explicit_3d_state` (workaround 14019789679 on a render engine) the 3D state packets follow, each with its length and a zero
// payload. Ends with MI_BATCH_BUFFER_END. A replicated register is read from the instance `steering` steers its reads to (6.3).
[[nodiscard]] bool emit_default_image_job(Xe2CommandWriter& w, EngineId engine, Gt gt, const Xe2RegisterList& list,
                                          const IntelXe2Steering& steering, bool explicit_3d_state, uint16_t graphics_version);

// The explicit 3D state of workaround 14019789679 (10.4): `3DSTATE_DRAWING_RECTANGLE_FAST` in place of the legacy drawing
// rectangle on version 20 and later.
[[nodiscard]] bool emit_explicit_3d_state(Xe2CommandWriter& w, uint16_t graphics_version);
// Total dwords emit_explicit_3d_state writes.
uint32_t explicit_3d_state_dwords();

}  // namespace hardware::intel_xe2
