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

// Work submission on the Navi 1x graphics and compute rings (docs/Hardware/AMD/Navi1x.md 10.4, 10.6, 11.9 EVENT_WRITE, 11.10): the packets
// of 10.4 that the register and KIQ code do not already cover, the GCR barrier of 11.10, the context-save metadata of a preemptible graphics
// buffer, one submission frame, a submitter per ring and the indirect-buffer test.
//
// What is amd_core's and what is the unit's: the PM4 writer, RELEASE_MEM (its GFX10 fence word is exactly 10.4's), INDIRECT_BUFFER's control
// word, COND_EXEC, FRAME_CONTROL, SWITCH_BUFFER and PFP_SYNC_ME are amd_core's. ACQUIRE_MEM in its GFX10 form (7 payload words with a GCR
// word), EVENT_WRITE, INDIRECT_BUFFER_CNST, CONTEXT_CONTROL with the constant-engine RAM bit (bit 28) and the WRITE_DATA records of the
// context-save area are not in the core, so they are written here from the document.
//
// Locking: the emit functions only write into a writer the caller owns. AmdNavi1xRingSubmitter holds one kernel::Mutex for the reservation,
// the packets and the commit of its ring; fence waits run outside it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSubmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xKiq.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// --- 11.10 the GCR control word (ACQUIRE_MEM layout) ------------------------------------------------------------------------------------
namespace gcr {
inline constexpr uint32_t kGliInvAll = 1u << 0;             // GLI_INV [1:0] = 1: the whole instruction cache
inline constexpr uint32_t kGliInvMask = 3u << 0;
inline constexpr uint32_t kGl1RangeMask = 3u << 2;
inline constexpr uint32_t kGlmWb = 1u << 4;
inline constexpr uint32_t kGlmInv = 1u << 5;
inline constexpr uint32_t kGlkWb = 1u << 6;
inline constexpr uint32_t kGlkInv = 1u << 7;
inline constexpr uint32_t kGlvInv = 1u << 8;
inline constexpr uint32_t kGl1Inv = 1u << 9;
inline constexpr uint32_t kGl2Us = 1u << 10;
inline constexpr uint32_t kGl2RangeMask = 3u << 11;
inline constexpr uint32_t kGl2Discard = 1u << 13;
inline constexpr uint32_t kGl2Inv = 1u << 14;
inline constexpr uint32_t kGl2Wb = 1u << 15;
inline constexpr uint32_t kSeqMask = 3u << 16;
inline constexpr uint32_t kSeqForward = 1u << 16;
inline constexpr uint32_t kSeqReverse = 2u << 16;
inline constexpr uint32_t kRangeIsPa = 1u << 18;
inline constexpr uint32_t kValid = 0x7FFFFu;                // bits 18:0; anything above is refused
// The modifiers (range and sequence): a word of only these asks for no cache operation (11.10 step 4).
inline constexpr uint32_t kModifiers = kGl1RangeMask | kGl2RangeMask | kSeqMask | kRangeIsPa;
// The operations RELEASE_MEM can carry (everything but the instruction and scalar caches, 11.10).
inline constexpr uint32_t kReleasable = kGlmWb | kGlmInv | kGlvInv | kGl1Inv | kGl2Us | kGl2RangeMask | kGl2Discard | kGl2Inv | kGl2Wb | kSeqMask;

// The same operations at their RELEASE_MEM dword-1 positions: GLM_WB/GLM_INV 4,5 -> 12,13 and GLV_INV .. SEQ 8..17 -> 14..23.
constexpr uint32_t to_release_mem(uint32_t acquire) {
  return (acquire & (kGlmWb | kGlmInv)) << 8 | (acquire & (kReleasable & ~(kGlmWb | kGlmInv))) << 6;
}
static_assert(to_release_mem(kGlmWb) == 1u << 12 && to_release_mem(kGlmInv) == 1u << 13 && to_release_mem(kGlvInv) == 1u << 14 &&
              to_release_mem(kGl1Inv) == 1u << 15 && to_release_mem(kGl2Us) == 1u << 16 && to_release_mem(kGl2RangeMask) == 3u << 17 &&
              to_release_mem(kGl2Discard) == 1u << 19 && to_release_mem(kGl2Inv) == 1u << 20 && to_release_mem(kGl2Wb) == 1u << 21 &&
              to_release_mem(kSeqMask) == 3u << 22,
              "the RELEASE_MEM positions of 11.10");
}  // namespace gcr

// 10.4 "Flush GPU caches": GL2_INV | GL2_WB | GLM_INV | GLM_WB | GL1_INV | GLV_INV | GLK_INV | GLI_INV.
inline constexpr uint32_t kKernelFlushGcr = gcr::kGl2Inv | gcr::kGl2Wb | gcr::kGlmInv | gcr::kGlmWb | gcr::kGl1Inv | gcr::kGlvInv |
                                            gcr::kGlkInv | gcr::kGliInvAll;
static_assert(kKernelFlushGcr == 0xC3B1u, "10.4 flush word");

inline constexpr uint32_t kAcquireMemWords = 8;
inline constexpr uint32_t kAcquireMemSize = 0xFFFFFFFFu, kAcquireMemSizeHi = 0x00FFFFFFu, kAcquireMemPollInterval = 0x0A;
// ACQUIRE_MEM of 10.4/11.10 on a graphics or compute ring. `pfp` (the pre-fetch parser waits too) only on a graphics ring. The writer is
// refused for the KIQ, for `pfp` off a graphics ring and for bits above 18.
void emit_acquire_mem(amd_core::AmdCorePm4Writer& writer, RingKind kind, uint32_t gcr_word, bool pfp = false);
// 10.4: the full flush and invalidate of the kernel (engine 0).
inline void emit_cache_flush(amd_core::AmdCorePm4Writer& writer, RingKind kind) { emit_acquire_mem(writer, kind, kKernelFlushGcr, false); }

// --- 11.9 EVENT_WRITE and the VGT_EVENT_TYPE values 11.10 uses -------------------------------------------------------------------------
namespace event {
inline constexpr uint32_t kCsPartialFlush = 7, kVsPartialFlush = 15, kPsPartialFlush = 16, kCacheFlushAndInvTs = 20, kZpassDone = 21,
                          kSamplePipelineStat = 30, kSampleStreamoutStats = 32, kBottomOfPipeTs = 40, kFlushAndInvDbDataTs = 43,
                          kFlushAndInvDbMeta = 44, kFlushAndInvCbDataTs = 45, kFlushAndInvCbMeta = 46;
}  // namespace event
// The EVENT_INDEX of an event (11.9): 4 for the partial flushes, 5 for the timestamp events of 11.10, 0 for the other plain events.
uint32_t event_index(uint32_t event_type);
// Whether an event writes to memory (ZPASS_DONE, the pipeline and streamout statistics) and so needs the two address words.
bool event_samples(uint32_t event_type);
inline constexpr uint32_t kEventWriteWords = 2;
// EVENT_WRITE of a plain event; the writer is refused for a sampling event, a timestamp event (those go through RELEASE_MEM), an event
// number above 63, the KIQ, and a graphics-only event (VS/PS flush, CB/DB meta) on a compute ring.
void emit_event_write(amd_core::AmdCorePm4Writer& writer, RingKind kind, uint32_t event_type);

// --- 11.10 barrier -----------------------------------------------------------------------------------------------------------------------
struct BarrierRequest {
  bool instruction_cache = false;   // later shaders read code that was written
  bool scalar_reads = false;
  bool vector_reads = false;
  bool l2_invalidate = false;       // full L2 invalidate (write back and invalidate)
  bool l2_writeback = false;        // L2 write-back only
  bool l2_metadata_invalidate = false;
  bool flush_cb = false;            // colour data must be flushed (graphics)
  bool flush_db = false;            // depth data must be flushed (graphics)
  bool bottom_of_pipe = false;      // wait until everything before has finished
  bool wait_geometry = false;       // geometry work must finish (graphics)
  bool wait_pixel = false;          // pixel work must finish (graphics)
  bool wait_compute = false;
  bool parser_wait = false;         // the pre-fetch parser reads GPU-written data (indices, indirect arguments; graphics)
};
struct BarrierPlan {
  uint32_t meta_event = 0;          // EVENT_WRITE before the end-of-pipe event (CB or DB meta), 0 for none
  uint32_t eop_event = 0;           // RELEASE_MEM event, 0 for none
  uint32_t release_gcr = 0;         // GCR operations moved into the RELEASE_MEM (ACQUIRE_MEM layout)
  uint32_t shader_events[3] = {};   // the EVENT_WRITE waits of step 3, in this order
  uint32_t shader_event_count = 0;
  uint32_t acquire_gcr = 0;         // ACQUIRE_MEM word, 0 for none
  bool acquire_pfp = false;
  bool pfp_sync = false;            // PFP_SYNC_ME instead of an ACQUIRE_MEM
};
// Steps 1 to 4 of 11.10.
BarrierPlan plan_barrier(const BarrierRequest& request);
// The words emit_barrier() writes for a plan.
uint32_t barrier_words(const BarrierPlan& plan);
inline constexpr uint32_t kBarrierWaitInterval = 4;   // the fence wait interval of 10.4 (11.10 gives none)
// Writes a plan. The end-of-pipe RELEASE_MEM writes `counter_value` to `counter_address` (4-byte aligned) and the ring then waits for it
// (WAIT_REG_MEM on memory, equal, mask 0xFFFFFFFF). Refused for the KIQ, and on a compute ring for graphics events, the parser wait and a
// colour/depth flush.
void emit_barrier(amd_core::AmdCorePm4Writer& writer, RingKind kind, const BarrierPlan& plan, uint64_t counter_address, uint32_t counter_value);

// --- 10.4 CONTEXT_CONTROL -------------------------------------------------------------------------------------------------------------
struct ContextControl {
  bool context_switch = false;
  bool preamble = false;            // the submission carries its own state preamble
  bool first_preamble = false;      // the first submission with a preamble on this ring
};
inline constexpr uint32_t kContextControlLoadEnable = 0x80000000u, kContextControlSwitchLoads = 0x01018003u,
                          kContextControlCeRam = 0x10000000u;
inline constexpr uint32_t kContextControlWords = 3;
// Dword 1 of 10.4: bit 31 always; on a switch 0x01018003, plus bit 28 with a preamble; without a switch bit 28 only on the first preamble.
uint32_t context_control_load(const ContextControl& control);
// Graphics rings only (refused elsewhere). `clear_state` is the clear-state sequence's form (dword 2 = 0x80000000).
void emit_context_control(amd_core::AmdCorePm4Writer& writer, RingKind kind, const ContextControl& control, bool clear_state = false);

// --- 10.4 indirect buffers ------------------------------------------------------------------------------------------------------------
struct IbRequest {
  uint64_t address = 0;             // 4-byte aligned
  uint32_t size_words = 0;          // below 2^20
  uint32_t vmid = 0;                // 0 .. 15
  bool preemptible = false;         // PRE_ENB (graphics)
  bool resume = false;              // PRE_RESUME (graphics)
  bool constant_engine = false;     // INDIRECT_BUFFER_CNST (graphics)
};
inline constexpr uint32_t kIbWords = 4;
inline constexpr uint8_t kIndirectBufferCnst = 0x33;
// INDIRECT_BUFFER (or INDIRECT_BUFFER_CNST) on a graphics or compute ring; compute sets VALID (amd_core's control word). Refused for the
// KIQ, a constant-engine or preemptible buffer on a compute ring, and bad sizes, VMIDs and addresses.
void emit_ib(amd_core::AmdCorePm4Writer& writer, RingKind kind, const IbRequest& ib);

// --- 10.4 fences and the pipeline sync --------------------------------------------------------------------------------------------------
inline constexpr uint32_t kFenceWords = 8, kPipelineSyncWords = 7, kPipelineSyncInterval = 4;
// RELEASE_MEM of 10.4 on a graphics or compute ring: 32- or 64-bit value, interrupt after the write confirm when `interrupt`. Refused for
// the KIQ (its fence is AmdNavi1xKiq's WRITE_DATA).
void emit_fence(amd_core::AmdCorePm4Writer& writer, RingKind kind, uint64_t address, uint64_t sequence, bool wide, bool interrupt);
// 10.4 "Wait for a fence": WAIT_REG_MEM on memory, equal, mask 0xFFFFFFFF, interval 4; on the PFP of a graphics ring (so that nothing
// after it is fetched early) and on the ME of a compute ring.
void emit_pipeline_sync(amd_core::AmdCorePm4Writer& writer, RingKind kind, uint64_t fence_address, uint32_t sequence);

// --- 10.4 context-save metadata ---------------------------------------------------------------------------------------------------------
struct CsaLayout {
  uint64_t address = 0;             // the per-context save area (4 KiB aligned)
  uint64_t bytes = 0;               // its size; at least the metadata (v10_gfx_meta_data, 4 KiB) plus the GDS backup
  uint32_t gds_bytes = 0;           // the GDS backup at its page-aligned tail
};
// The GDS backup address: the end of the area minus the GDS size, rounded up to a page, or absent when that does not fit after the
// metadata and before the end.
[[nodiscard]] Optional<uint64_t> csa_gds_backup_address(const CsaLayout& csa);
inline constexpr uint32_t kCsaMetadataWords = 4 + 10 + 4 + 27;
// The two records of 10.4 before a preemptible graphics buffer: v10_ce_ib_state at ce_payload (WRITE_DATA, DST_SEL 8, WR_CONFIRM,
// ENGINE_SEL 2) and v10_de_ib_state at de_payload (ENGINE_SEL 1) with GDS_BACKUP_ADDRLO/HI set to the backup address. `ce_resume` and
// `de_resume` are the records saved by a preemption (exactly 10 and 27 words) when the buffer resumes; empty for a fresh start (zeros).
void emit_csa_metadata(amd_core::AmdCorePm4Writer& writer, RingKind kind, const CsaLayout& csa, ArrayView<const uint32_t> ce_resume = {},
                       ArrayView<const uint32_t> de_resume = {});

// --- one submission ---------------------------------------------------------------------------------------------------------------------
struct Navi1xJob {
  RingKind kind = RingKind::kGfx;   // graphics or compute
  uint32_t pipe = 0;                // the ring's pipe (HDP flush bit)
  bool pipeline_sync = false;       // wait for the ring's previous fence first (VMID change)
  bool cond_exec = false;           // skip the job when the ring's condition slot is 0 (preemption)
  bool hdp_flush = false;
  bool context_control = false;     // graphics
  ContextControl context;
  bool frame_control = false;       // graphics: FRAME_CONTROL begin/end around the buffers
  bool tmz = false;
  const CsaLayout* csa = nullptr;   // graphics: context-save area; the metadata is written before the first preemptible buffer
  ArrayView<const IbRequest> ibs;
  ArrayView<const uint32_t> ce_resume;   // the saved records when the preemptible buffer resumes (emit_csa_metadata)
  ArrayView<const uint32_t> de_resume;
  bool interrupt = true;            // the fence raises the end-of-pipe interrupt
  bool switch_buffer = false;       // graphics
};
// The exact number of words emit_job() writes.
uint32_t job_words(const Navi1xJob& job);
// The frame, in the order of the 10.4 frame amd_core follows (a VM flush, when needed, is AmdNavi1xGmc's emit_vm_flush() before it):
// pipeline sync, COND_EXEC, HDP flush, CONTEXT_CONTROL, FRAME_CONTROL begin, the context-save records, the buffers, FRAME_CONTROL end,
// the 32-bit fence, the COND_EXEC skip count, SWITCH_BUFFER.
void emit_job(amd_core::AmdCorePm4Writer& writer, const Navi1xJob& job, uint64_t fence_address, uint32_t last_sequence, uint32_t sequence,
              uint64_t cond_exec_address);

enum class SubmitStatus : uint8_t { kOk, kNotReady, kBusy, kNoRoom, kBadRequest };

// Submissions on one graphics or compute ring (10.6 "Submitting work": the packets at the write pointer, NOP padding, the write-pointer
// slot and the doorbell, all amd_core's ring commit).
class AmdNavi1xRingSubmitter {
 public:
  AmdNavi1xRingSubmitter(amd_core::AmdCoreRing& ring, amd_core::AmdCoreFences& fences) : ring_(ring), fences_(fences) {}
  AmdNavi1xRingSubmitter(const AmdNavi1xRingSubmitter&) = delete;
  AmdNavi1xRingSubmitter& operator=(const AmdNavi1xRingSubmitter&) = delete;

  // Submits `job` (its pipeline sync waits for the previous job of this ring); `sequence` gets the job's fence sequence number.
  [[nodiscard]] SubmitStatus submit(const Navi1xJob& job, uint64_t* sequence, bool can_sleep = true);
  // Waits for a sequence number (amd_core's fence wait).
  [[nodiscard]] driver::FenceStatus wait(uint64_t sequence, uint64_t timeout_us) { return fences_.wait(sequence, timeout_us); }

 private:
  amd_core::AmdCoreRing& ring_;
  amd_core::AmdCoreFences& fences_;
  uint32_t last_sequence_ = 0;
  bool submitted_ = false;
  kernel::Mutex lock_;
};

// 10.6 indirect-buffer test of a graphics or compute ring: a write-back slot preset to 0xCAFEDEAD, a buffer `ib` (CPU view of `ib_address`)
// with WRITE_DATA (DST_SEL 5, WR_CONFIRM) of 0xDEADBEEF to it, run with INDIRECT_BUFFER, the fence waited for `timeout_ms`, the slot compared.
// The KIQ runs no buffers (kBadPacket).
[[nodiscard]] amd_core::RingTestResult ib_test(amd_core::AmdCoreRing& ring, amd_core::AmdCoreFences& fences, ArrayView<uint32_t> ib,
                                               uint64_t ib_address, uint32_t timeout_ms);

}  // namespace hardware::amd_navi1x
