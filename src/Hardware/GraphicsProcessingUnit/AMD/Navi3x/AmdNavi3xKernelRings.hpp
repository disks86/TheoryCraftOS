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

// The kernel ring schedulers of a GC 11 device (Navi3x.md 10.5, 10.6, 10.7 and 14.5; AmdgpuCore.md 10.6): the submission side of every
// kernel ring the GC and SDMA blocks built, for the kernel's own work (the 3D device of contract section 4.3, the IB tests, copies).
//
//   - one fence timeline per ring (amd_core::AmdCoreFences over the ring's fence slot, 2 x hw_submissions jobs in flight), bound into the
//     interrupt router (14.4: the end-of-pipe interrupt of a CP ring at its ME / pipe / queue, the SDMA trap of an instance's queue 0), so
//     that an interrupt signals the timeline; without interrupts the waits poll the fence slot (AmdCoreFences::wait);
//   - submit(): a kernel job of up to kMaxJobIbs IBs at VMID 0 (10.5 steps 3 to 6 on a CP ring: CONTEXT_CONTROL with a context switch on
//     the first job, FRAME_CONTROL, the IBs, RELEASE_MEM of the sequence to the fence slot with an interrupt; on an SDMA ring the 10.7
//     INDIRECT and the fence with a TRAP), written into the ring under the ring's lock and published by its doorbell;
//   - the recovery side of 15.4 (the K7 ladder): stop() refuses new jobs, hung() names the ring whose oldest unfinished job is older than
//     the job time-out of AmdgpuCore.md 10.6 (2000 ms by default), guilty() its sequence, force_completion() signals every emitted job as
//     failed (the waiters return FenceStatus::Failed), restart() publishes the write pointer again and accepts jobs;
//   - the resubmission of 15.2 level 2 and 15.4 step 9: every job keeps its IB list until its fence signals, so that after the queue was
//     programmed again (an empty ring) resubmit() writes the unfinished jobs once more with their own sequence numbers, the guilty one
//     (the oldest unfinished job of a hung ring) left out and reported as failed (mark_failed: wait() answers kFailed for it), and
//     test_ib() runs the IB test of AmdgpuCore.md 10.10 on a stopped ring with a fence of its own (outside the timeline, so that it can
//     never signal the jobs that still wait for their resubmission).
//
// Locking: each ring has its own kernel::Mutex (submit, stop, restart, force_completion); the waits take no lock (the timeline is
// safe to read and signal from any thread). add_*(), bind_interrupts() and clear() run on the device's bring-up thread with no submitter.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreSdma.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xIrq.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xQueues.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/Optional.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::amd_navi3x {

enum class RingSubmitStatus : uint8_t {
  kOk,
  kBadRing,    // no ring at that index, or a ring that is not ready
  kBadJob,     // no IB, too many IBs, an IB the packets cannot carry (alignment, size)
  kStopped,    // the ring is stopped for recovery
  kBusy,       // every fence slot is held by an unfinished job and none finished within the wait
  kNoRoom,     // the ring has no room for the job
  kTimeout,    // the job did not finish within the wait (it may still finish)
  kFailed,     // the job was abandoned by a recovery (force_completion)
};
const char* ring_submit_status_name(RingSubmitStatus status);

inline constexpr uint32_t kMaxJobIbs = 4;
// A kernel job on a CP ring: CONTEXT_CONTROL (3) + FRAME_CONTROL (2) + 4 per IB + RELEASE_MEM (8) + FRAME_CONTROL (2); on SDMA up to 7
// NOPs + INDIRECT (6) per IB + two FENCEs (10) + TRAP (2). Reserved with room to spare.
inline constexpr uint32_t kKernelJobWords = 96;

enum class KernelRingKind : uint8_t { kGfx, kCompute, kSdma };

// What a scheduler's frame (submit_frame) is written with.
struct RingFrameContext {
  KernelRingKind kind = KernelRingKind::kGfx;
  bool first_job = false;     // the ring's first job since its queue was programmed: CONTEXT_CONTROL switches context
  uint64_t fence_gpu = 0;     // the ring's fence slot
  uint64_t sequence = 0;      // the job's ring fence
  uint64_t previous = 0;      // the sequence emitted before it (0: none), for the pipeline sync
};

// The frame of a job the ring does not build itself (a CS job, AmdNavi3xJobRing): the whole frame, ending with the ring fence (`sequence`
// to `fence_gpu` with the end-of-pipe interrupt, or the SDMA fence and TRAP), written into the writer of the ring's kind. False refuses
// the frame (nothing is committed).
class IRingFrame {
 public:
  [[nodiscard]] virtual bool write_pm4(const RingFrameContext& context, amd_core::AmdCorePm4Writer& writer) = 0;
  [[nodiscard]] virtual bool write_sdma(const RingFrameContext& context, amd_core::AmdCoreSdmaWriter& writer) = 0;

 protected:
  constexpr IRingFrame() = default;
  ~IRingFrame() = default;
};

struct KernelRingInfo {
  KernelRingKind kind = KernelRingKind::kGfx;
  uint8_t me = 0, pipe = 0, queue = 0;   // CP rings (KernelQueueSlot); SDMA: queue 0 of instance `pipe`
  uint32_t hw_submissions = 0;
};

class AmdNavi3xKernelRings {
 public:
  static constexpr uint32_t kMaxRings = kMaxKernelGfxRings + kMaxKernelComputeRings + 2;

  // `gc` the GC the CP jobs are written for (emit_job); `job_timeout_us`: the time after which hung() names a ring (AmdgpuCore.md 10.6;
  // 0: the 2000 ms default).
  AmdNavi3xKernelRings(AmdNavi3xGc& gc, allocators::IAllocator& allocator, driver::ITimeSource& time, uint64_t job_timeout_us = 0);
  ~AmdNavi3xKernelRings() { clear(); }
  AmdNavi3xKernelRings(const AmdNavi3xKernelRings&) = delete;
  AmdNavi3xKernelRings& operator=(const AmdNavi3xKernelRings&) = delete;

  // A kernel gfx or compute ring at its topology slot. False for a ring of another type, a full table, a slot already added, or no memory.
  [[nodiscard]] bool add_cp_ring(amd_core::AmdCoreRing& ring, const KernelQueueSlot& slot);
  // SDMA instance `instance`'s kernel ring (queue 0).
  [[nodiscard]] bool add_sdma_ring(amd_core::AmdCoreRing& ring, uint32_t instance);
  // Binds every ring's timeline into the router (before the router is sealed). False when the router refuses one (nothing is undone in the
  // router, which has no unbind: the caller drops the router then).
  [[nodiscard]] bool bind_interrupts(AmdNavi3xIrqRouter& router);
  // Forgets every ring (before the blocks destroy them); unfinished jobs are signalled as failed first.
  void clear();

  uint32_t count() const { return count_; }
  // The `nth` ring of a kind, as an index.
  [[nodiscard]] Optional<uint32_t> find(KernelRingKind kind, uint32_t nth = 0) const;
  const KernelRingInfo* info(uint32_t index) const { return index < count_ ? &rings_[index]->info : nullptr; }
  amd_core::AmdCoreFences* fences(uint32_t index) { return index < count_ ? rings_[index]->fences.get() : nullptr; }
  amd_core::AmdCoreRing* ring(uint32_t index) { return index < count_ ? rings_[index]->ring : nullptr; }

  // Submits a kernel job (VMID 0) of `ibs` on ring `index`; *sequence gets its fence number. Waits up to `slot_wait_us` for a fence slot
  // when 2 x hw_submissions jobs are in flight.
  [[nodiscard]] RingSubmitStatus submit(uint32_t index, ArrayView<const JobIb> ibs, uint64_t* sequence, uint64_t slot_wait_us = 0);
  // Waits for a job (polling the fence slot; an interrupt that signalled it first ends the wait at once).
  [[nodiscard]] RingSubmitStatus wait(uint32_t index, uint64_t sequence, uint64_t timeout_us);
  // submit() then wait().
  [[nodiscard]] RingSubmitStatus run(uint32_t index, ArrayView<const JobIb> ibs, uint64_t timeout_us);
  // Reads every ring's fence slot (the 500 ms fallback timer of AmdgpuCore.md 10.6, or after an interrupt was lost).
  void process();

  // A scheduler's job (amd_core::AmdCoreScheduler through AmdNavi3xJobRing) on ring `index`: `words` reserved (the frame's upper bound)
  // and `frame` writes them; never waits. kOk with *sequence, kStopped, kBadRing (no ring, or not ready), kBusy (no free fence slot),
  // kNoRoom (the ring is full now, or `words` can never fit: words_fit() says which), kBadJob (the frame refused). The job shares the
  // ring's timeline with the kernel's own jobs and counts for hung() / guilty() like them, but resubmit() never writes it again: its
  // scheduler emits it anew after a recovery (AmdCoreScheduler::restart).
  [[nodiscard]] RingSubmitStatus submit_frame(uint32_t index, uint32_t words, IRingFrame& frame, uint64_t* sequence);
  // Whether a reservation of `words` can ever succeed on ring `index` (at most half the ring).
  bool words_fit(uint32_t index, uint32_t words) const;
  // Whether `sequence` of ring `index` was a scheduler's job (submit_frame) and is still tracked.
  bool scheduled_job(uint32_t index, uint64_t sequence) const;

  // --- Recovery (15.4).
  void stop(uint32_t index);
  void stop_all();
  bool stopped(uint32_t index) const;
  // The ring's oldest unfinished job has run longer than the job time-out (the time is taken when the job was submitted).
  [[nodiscard]] bool hung(uint32_t index);
  // The first ring that is hung or faulted, if any.
  [[nodiscard]] Optional<uint32_t> find_hung();
  // 14.4: a bad opcode, privileged register or privileged instruction interrupt of the CP ring at (me, pipe, queue). Marks the ring as
  // faulted (find_hung() names it, the recovery resets its queue) and returns its index; absent when no kernel ring sits there (a user
  // queue). Takes no lock: safe from the interrupt path.
  Optional<uint32_t> note_fault(uint8_t me, uint8_t pipe, uint8_t queue);
  bool faulted(uint32_t index) const { return index < count_ && __atomic_load_n(&rings_[index]->faulted, __ATOMIC_ACQUIRE); }
  // The sequence of the oldest unfinished job (absent when none is unfinished).
  [[nodiscard]] Optional<uint64_t> guilty(uint32_t index);
  // Every emitted job of the ring finished as failed.
  void force_completion(uint32_t index);
  // Accepts jobs again and clears the fault mark; with `publish` the write pointer is published again (the queue was reprogrammed after
  // a reset).
  void restart(uint32_t index, bool publish);
  // Jobs abandoned by force_completion, over the object's life.
  uint64_t abandoned() const { return __atomic_load_n(&abandoned_, __ATOMIC_RELAXED); }
  // Job `sequence` (emitted, not yet known to have failed) finishes as failed whatever its fence says (the guilty job of a recovery: its
  // waves were killed, or it is left out of the resubmission). False for a sequence that was never emitted.
  [[nodiscard]] bool mark_failed(uint32_t index, uint64_t sequence);
  bool failed(uint32_t index, uint64_t sequence) const;
  // 15.2 level 2 / 15.4 step 9, after the ring's queue was programmed again from an empty ring (ring.init() and a new MQD, or the SDMA
  // start): with `skip_guilty` the oldest unfinished job is marked failed and its fence written by the CPU (the engine will never write
  // it); every later unfinished kernel job (every unfinished one without `skip_guilty`) is written into the ring again with its own
  // sequence number, its time-out starting again, and published (the queue runs again). A scheduler's job (submit_frame) is not written
  // again: its sequence completes with the next kernel job written after it, or, when it is among the newest, with a fence-only frame of
  // the last emitted sequence, so the timeline never stalls on it (its scheduler emits it again with a new sequence). Jobs the ring cannot
  // take (it cannot happen on an empty ring) are marked failed. Works on a stopped ring; restart() then accepts new jobs. Returns the
  // number of kernel jobs written again.
  uint32_t resubmit(uint32_t index, bool skip_guilty);
  // AmdgpuCore.md 10.10 IB test on ring `index`, also while it is stopped: `memory` (at least kIbTestWords words at `memory_gpu`, 256-byte
  // aligned) gets an IB of one WRITE_DATA of 0xDEADBEEF (SDMA: a linear WRITE and three NOPs) to a word of it preset to 0xCAFEDEAD; the IB
  // runs with a fence of its own to another word of `memory`; the fence is polled up to `timeout_us`, then the word compared. A failure
  // marks the ring not ready (10.10). kOk, kTimeout (no fence), kFailed (the fence came, the word did not change), kBadRing, kBadJob
  // (memory too small or misaligned), kNoRoom.
  static constexpr uint32_t kIbTestWords = 16;
  static constexpr uint32_t kIbTestTimeoutUs = 1'000'000;   // 10.10: 1000 ms (not SR-IOV, not an XGMI hive)
  [[nodiscard]] RingSubmitStatus test_ib(uint32_t index, ArrayView<uint32_t> memory, uint64_t memory_gpu, uint64_t timeout_us = kIbTestTimeoutUs);

 private:
  struct Ring {
    amd_core::AmdCoreRing* ring = nullptr;
    KernelRingInfo info;
    UniquePointer<amd_core::AmdCoreFences> fences;
    kernel::Mutex lock;
    bool stopped = false;
    bool first_job = true;
    bool faulted = false;   // (atomic: set from the interrupt path)
    // Each in-flight job by sequence % kMaxTrackedJobs (2 x hw_submissions; the kernel rings have 2 submissions, AmdgpuCore.md 10.1): its
    // submit time and its IBs, for the resubmission.
    static constexpr uint32_t kMaxTrackedJobs = 64;
    struct Job {
      uint64_t submitted_us = 0;
      uint32_t ib_count = 0;
      bool scheduled = false;   // a scheduler's frame (submit_frame): no IBs kept
      JobIb ibs[kMaxJobIbs];
    };
    Job jobs[kMaxTrackedJobs];
    // The sequences marked failed (mark_failed, resubmit), newest last; more than the jobs that can be in flight.
    static constexpr uint32_t kFailedRecords = 2 * kMaxTrackedJobs;
    uint64_t failed[kFailedRecords] = {};
    uint32_t failed_next = 0;
  };
  [[nodiscard]] bool add(amd_core::AmdCoreRing& ring, const KernelRingInfo& info);
  [[nodiscard]] RingSubmitStatus write_job(Ring& r, ArrayView<const JobIb> ibs, uint64_t* sequence);
  // The job's words (IBs and a fence of `value` to `fence_gpu`) reserved and written into the ring; the caller commits `*written` words or
  // undoes the reservation.
  [[nodiscard]] RingSubmitStatus write_words(Ring& r, ArrayView<const JobIb> ibs, uint64_t fence_gpu, uint64_t value, bool interrupt,
                                             uint32_t* written);
  // A frame of the ring fence alone for `value` (resubmit's tail after jobs it does not write again).
  [[nodiscard]] RingSubmitStatus write_fence_only(Ring& r, uint64_t value, uint32_t* written);
  static void note_failed(Ring& r, uint64_t sequence);
  static bool is_failed(const Ring& r, uint64_t sequence);

  AmdNavi3xGc& gc_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  uint64_t job_timeout_us_;
  // (each ring on its own allocation: its lock and submit times are written by its submitters only, away from the other rings')
  UniquePointer<Ring> rings_[kMaxRings];
  uint32_t count_ = 0;
  uint64_t abandoned_ = 0;
};

}  // namespace hardware::amd_navi3x
