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

// The per-engine execlist scheduler of docs/Hardware/Intel/Gen8Broadwell.md 10.3, 10.4, 10.8 and 10.9, on the memory-and-submission
// unit's IntelMemExeclistEngine (ELSP writes, CSB processing):
//
//  - a request is written into its context's ring (IntelMemRing keeps the 64-byte gap between TAIL and HEAD) with the framing of 10.8,
//    and gets the next sequence number of the context's timeline;
//  - a pair is sent only when the engine has no submission pending. With nothing running, element 0 is the context of the oldest queued
//    request and element 1 the next other context with queued work. With one context running, Gen8 has no preemption (Linux does not
//    use it before Gen9): the only submission allowed is a lite restore of the running context with a larger tail (plus a second
//    context), and a running context without new work is left to finish. With both elements on the hardware nothing is sent.
//  - before ELSP each context's RING_TAIL slot is written in its image (with the write barrier of 10.3), and force restore is set on the
//    first submission after the CPU changed the image and for an unchanged tail (WaIdleLiteRestore, gen8_force_restore);
//  - each context on the hardware holds a tag of the engine's 63-tag pool (its context ID (tag + 1) << 5); the tag returns when the
//    context is neither running nor pending any more;
//  - on the context-switch interrupt the CSB is processed (process_csb), requests are retired by comparing each timeline's stored
//    sequence number (wrap-safe), the ring HEAD moves past them, and the next pair is sent;
//  - a Gen8Fence is a (context, sequence number) pair, signalled when the timeline reached it.
//
//  - after a reset (15.4 step 7, recover()): the guilty context's remaining requests are cancelled (its register state rebuilt from the
//    default image by the caller's IGen8ContextRebuild, HEAD = TAIL = the end of its ring, the timeline set to the last cancelled
//    sequence number so that waiters wake, the cancelled range remembered for fence_failed()); every other context with requests on the
//    hardware gets RING_HEAD back at the start of its first unfinished request so that it runs again; each with force restore.
//
// Threading: every call takes the scheduler's mutex (then the execlist engine's own). submit() comes from submitting threads,
// process_interrupt() from the context-switch interrupt's deferred work; fence_signalled() reads only the timeline and takes no lock.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Contexts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Requests.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemExeclist.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRing.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen8 {

struct Gen8SchedContextConfig {
  intel_mem::IntelMemRing* ring = nullptr;                // the context's ring (initialised); not owned
  intel_mem::IntelMemLogicalContext* image = nullptr;     // its image (created); not owned
  uint64_t lrca = 0;                                      // GGTT address of the image's page 0
  ArrayView<uint32_t> timeline;                           // the CPU's view of the page holding the sequence dword
  uint32_t seqno_dword = 0;                               // index of that dword in `timeline`
  uint32_t seqno_ggtt = 0;                                // its GGTT address (8-byte aligned)
  uint64_t pdp[4] = {};                                   // Cherryview: the page directories, reloaded in every request
};

class IntelGen8Scheduler;

// One logical context on one engine. The object must stay where it is while the scheduler knows it (the scheduler keeps a pointer).
class Gen8SchedContext {
 public:
  explicit Gen8SchedContext(const Gen8SchedContextConfig& config) : config_(config) {}
  Gen8SchedContext(const Gen8SchedContext&) = delete;
  Gen8SchedContext& operator=(const Gen8SchedContext&) = delete;

  // The last sequence number the GPU stored (the timeline dword).
  uint32_t completed_seqno() const;
  // The CPU changed the image (a reset fix-up, a register slot): the next submission forces a restore.
  void mark_image_modified() { submit_state_.image_dirty = true; }
  bool on_hardware() const { return tag_ >= 0; }

 private:
  friend class IntelGen8Scheduler;
  struct FailedRange {
    uint32_t from = 0, through = 0;   // sequence numbers cancelled by a reset, inclusive
    bool valid = false;
  };
  static constexpr uint32_t kFailedRanges = 4;
  void record_failed(uint32_t from, uint32_t through);
  bool seqno_failed(uint32_t seqno) const;

  Gen8SchedContextConfig config_;
  FailedRange failed_[kFailedRanges];
  uint32_t failed_next_ = 0;
  Gen8ContextSubmitState submit_state_;
  uint32_t next_seqno_ = 1;
  uint32_t queued_tail_ = 0;   // ring offset after the last written request
  int32_t tag_ = -1;           // the pool tag while on the hardware
};

struct Gen8Fence {
  Gen8SchedContext* context = nullptr;
  uint32_t seqno = 0;
};

struct Gen8Submission {
  uint64_t batch_address = 0;
  bool batch_ppgtt = true;     // a user batch from the PPGTT; false: a privileged batch from the GGTT
};

// 15.4 step 7: the guilty context's register state rewritten from the engine's default image (IntelGen8ContextImage::create_from_default
// with the context's own parameters), done by whoever owns the parameters.
class IGen8ContextRebuild {
 public:
  [[nodiscard]] virtual MemStatus rebuild(Gen8SchedContext& context) = 0;

 protected:
  ~IGen8ContextRebuild() = default;
};

struct Gen8RecoveryReport {
  Gen8SchedContext* guilty = nullptr;
  uint32_t cancelled = 0;              // requests of the guilty context dropped
  uint32_t first_cancelled = 0, last_cancelled = 0;
  uint32_t replayed_contexts = 0;      // innocent contexts set back to run their unfinished requests again
};

class IntelGen8Scheduler {
 public:
  static constexpr uint32_t kMaxRequests = 128;

  IntelGen8Scheduler(intel_mem::IntelMemExeclistEngine& engine, const Gen8DeviceInfo& device, const intel_mem::IntelMemDevice& mem_device,
                     Gen8Engine which, uint32_t engine_hwsp_ggtt);
  IntelGen8Scheduler(const IntelGen8Scheduler&) = delete;
  IntelGen8Scheduler& operator=(const IntelGen8Scheduler&) = delete;

  // Writes one request for `context` into its ring and queues it; sends a pair if the engine can take one. `*fence` gets the request's
  // fence. Busy if the ring (after retiring what completed) or the request table is full: wait for a fence and try again. BadArgument
  // for a context without a ring or image, or an argument emit_request refuses. A failure to send (NoWake, Dead) is returned after the
  // request was queued: it goes out on the next interrupt or submit.
  [[nodiscard]] MemStatus submit(Gen8SchedContext& context, const Gen8Submission& submission, Gen8Fence* fence);
  // The context-switch interrupt: processes the CSB, gives back the tags of contexts that left the hardware, retires completed
  // requests, and sends the next pair.
  [[nodiscard]] MemStatus process_interrupt();
  // Retires completed requests and sends what can be sent (also called by submit()).
  [[nodiscard]] MemStatus kick();

  static bool fence_signalled(const Gen8Fence& fence);
  uint32_t queued_requests() const;            // written, not yet retired
  uint32_t unsubmitted_requests() const;       // written, never sent to the hardware
  uint32_t tags_in_use() const { return tags_.in_use(); }
  // After an engine reset (K4): every request is dropped (the caller completes their fences as failed), every tag returned.
  void forget_all();

  // 15.4 step 7, after the engine was reset and its execlists enabled again (which reset the CSB pointers). `guilty` (may be null: every
  // context is innocent) loses its remaining requests and gets its image rebuilt through `rebuild` (required with a guilty context:
  // BadArgument otherwise); the others are replayed from the start of their first unfinished request. Every tag is returned, the next
  // pair is sent. The rebuild's error is returned after the innocent contexts were recovered (the guilty context's requests are
  // cancelled either way); NoWake / Dead from sending the pair.
  [[nodiscard]] MemStatus recover(Gen8SchedContext* guilty, IGen8ContextRebuild* rebuild, Gen8RecoveryReport* report);
  // A fence whose request was cancelled by recover() (it also reads as signalled: waiters must check this).
  bool fence_failed(const Gen8Fence& fence) const;
  // The context in the running element as this scheduler last saw it (null when idle), and the context of a hardware context ID
  // (EXECLIST_STATUS_HI); null if no context holds that ID.
  Gen8SchedContext* running_context() const;
  Gen8SchedContext* context_of_id(uint32_t context_id) const;
  // Requests retired since creation (wraps; for hang detection: "something completed") and whether any request is on the hardware.
  uint32_t retired_total() const;
  bool busy() const;

 private:
  struct Request {
    Gen8SchedContext* context = nullptr;
    uint32_t seqno = 0;
    uint32_t tail = 0;          // ring offset of the request's tail
    bool submitted = false;
  };
  [[nodiscard]] MemStatus dequeue_locked();
  void retire_locked();
  void release_tags_locked();
  [[nodiscard]] bool element_for(Gen8SchedContext& context, intel_mem::ExeclistElement* out, MemStatus* status);
  void mark_submitted(Gen8SchedContext& context);

  intel_mem::IntelMemExeclistEngine& engine_;
  const Gen8DeviceInfo& device_;
  intel_mem::IntelMemDevice mem_device_;
  Gen8Engine which_;
  uint32_t engine_hwsp_ggtt_;

  mutable kernel::Mutex mutex_;
  IntelGen8ContextIdPool tags_;
  Gen8SchedContext* by_tag_[IntelGen8ContextIdPool::kTags] = {};
  Gen8SchedContext* pending_[2] = {};          // the contexts of the last pair sent, until it is promoted
  Request requests_[kMaxRequests];             // in submission order
  uint32_t request_count_ = 0;
  uint32_t retired_total_ = 0;
};

}  // namespace hardware::intel_gen8
