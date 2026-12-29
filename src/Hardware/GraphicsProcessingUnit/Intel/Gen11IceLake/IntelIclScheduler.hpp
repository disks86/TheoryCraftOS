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

// The unit's scheduler for one Gen11 engine (docs/Hardware/Intel/Gen11IceLake.md 10.4, 10.5, 10.8, 15.5): the requests of any number
// of contexts, completion by the sequence number each request's breadcrumb writes into its context's status page (each context's
// fences on its own timeline, IntelIclContext::timeline()), the ELSQ kept fed, priorities and timeslicing (10.8), and hang detection by
// heartbeat with the recovery of 10.8:
//
//  - choice: the waiting contexts (those with requests not on the hardware) in order of priority (higher first), then of the time they
//    last reached element 0 (longest ago first), then of their oldest request. An idle engine gets the first two; a running context
//    that has more requests gets them by lite restore (with the first waiting context behind it when it runs alone);
//  - priority: a waiting context of a higher priority than the running one preempts it at once (IntelIclEngine::preempt, the busy-wait
//    of 10.6 holding the engine at the next arbitration point): the new order is [waiting, running];
//  - timeslicing (10.8 without the GuC, intel_mem's IntelMemTimeslicer): while another context of the running one's priority waits, the
//    running context gets IclSchedulerConfig::timeslice_us; when the slice runs out it is preempted the same way and goes behind the
//    others (round robin). A context put back into the queue (it was in element 1 and was displaced, or it was preempted) is resubmitted
//    with force restore, which loads the state the hardware saved at the switch;
//  - every request gets a deadline when it reaches the hardware; check_hang() samples ACTHD and INSTDONE (intel_mem's IntelMemHangCheck)
//    and calls the engine hung when the running context's oldest request is past its deadline and neither moved nor a request completed
//    between two checks, or when a preemption was not acknowledged in time;
//  - recovery: the engine reset of 15.5 (IntelIclReset); the engine started again (7.4 steps 2 to 8); the guilty request's fence signalled
//    as failed; its context's ring HEAD moved to the start of the next request and its register state rewritten from the default image
//    when one is given; every other queued request resubmitted (their contexts reload: force restore);
//  - when the engine reset fails (an SFC that will not let go, GDRST that does not clear) check_hang() answers NeedsGtReset: the caller
//    resets the whole GT, re-initialises it and calls abandon_all(), which fails every outstanding fence.
//
// The scheduler runs from the context-switch / user interrupt's deferred work or from its own wait loop (wait() calls service() and
// check_hang() while it waits, so it works without interrupts and without threads). The slice is checked by service() and check_hang();
// slice_deadline_us() says when the next check is due for a caller that arms a timer.
//
// Threading: every call takes the scheduler's mutex, then the engine's (lock order: scheduler, engine). queue() may come from any thread;
// a request's fence may be waited on by any number of threads through its context's timeline().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_icl {

enum class IclHangResult : uint8_t {
  None,          // idle or making progress
  Suspect,       // overdue with no earlier sample: checked again next time
  Recovered,     // the engine was reset and the queue resubmitted (the guilty request failed)
  NeedsGtReset,  // the engine reset failed: reset the whole GT, then abandon_all()
};

struct IclSchedulerConfig {
  uint64_t request_timeout_us = 2'000'000;   // how long one request may run before the heartbeat looks at it
  uint64_t poll_interval_us = 100;           // wait(): between two looks at the engine
  // 10.8 names timeslicing without a length; 1 ms is the length the Gen12 document (Gen12XeLP.md, the i915 defaults) gives. 0 turns
  // timeslicing off (contexts of one priority then run to completion in turn; priority preemption stays).
  uint64_t timeslice_us = 1'000;
  bool interrupts = false;                   // a context-switch / user interrupt calls service(); false: wait() polls the CSB itself
};

class IntelIclScheduler {
 public:
  static constexpr uint32_t kQueue = 64;

  IntelIclScheduler(IntelIclEngine& engine, IntelIclReset& reset, intel_mem::IntelMemUncore& uncore, const IclSchedulerConfig& config);
  IntelIclScheduler(const IntelIclScheduler&) = delete;
  IntelIclScheduler& operator=(const IntelIclScheduler&) = delete;

  // A request the caller has written into `context`'s ring (emit_request()), ending at `tail`, whose breadcrumb writes `sequence`. `*fence`
  // gets its fence on context.timeline(). NoSpace when kQueue requests are outstanding (wait for one); BadArgument for a context of
  // another engine, a tail outside the ring, an empty request, one longer than ring_free(), or a sequence number that is not the
  // context's last one + 1.
  [[nodiscard]] intel_mem::MemStatus queue(IntelIclContext& context, uint32_t tail, uint32_t sequence, uint64_t* fence);
  // The thread half: the CSB processed, finished requests retired (their fences signalled), the slice checked, the hardware fed.
  [[nodiscard]] intel_mem::MemStatus service();
  // The heartbeat (10.8), with the recovery described above. `golden` is the engine class's default image (may be empty).
  [[nodiscard]] intel_mem::MemStatus check_hang(ConstByteView golden, IclHangResult* result);
  // 14.3 step 6, an engine error (CS master error): the hang is reported at once and the engine recovered as by check_hang() (the guilty
  // request failed, the rest resubmitted); NeedsGtReset when the engine reset fails.
  [[nodiscard]] intel_mem::MemStatus recover(ConstByteView golden, IclHangResult* result);
  // After a full GT reset: every outstanding request is dropped and its fence failed; the CSB state is forgotten.
  void abandon_all();
  // Waits for `fence` of `context`, servicing the engine and checking for hangs meanwhile. TimedOut after `timeout_us`.
  [[nodiscard]] driver::FenceStatus wait(IntelIclContext& context, uint64_t fence, uint64_t timeout_us, ConstByteView golden);

  // Bytes the caller may write into `context`'s ring from IntelIclContext::ring_end() without reaching its oldest outstanding request.
  uint32_t ring_free(const IntelIclContext& context) const;

  uint32_t outstanding() const;
  uint32_t recoveries() const { return __atomic_load_n(&recoveries_, __ATOMIC_RELAXED); }
  // Preemptions the scheduler started: for a context of a higher priority, and because a slice ran out.
  uint32_t priority_preemptions() const { return __atomic_load_n(&priority_preemptions_, __ATOMIC_RELAXED); }
  uint32_t timeslices() const { return __atomic_load_n(&timeslices_, __ATOMIC_RELAXED); }
  // When the running context's slice runs out (another of its priority waits); 0 when no slice is running.
  uint64_t slice_deadline_us() const;

 private:
  struct Request {
    IntelIclContext* context = nullptr;
    uint32_t head = 0;        // where the request starts in the ring
    uint32_t tail = 0;
    uint32_t sequence = 0;
    uint64_t fence = 0;
    uint64_t deadline_us = 0;
    bool submitted = false;
  };
  static constexpr uint32_t kNone = 0xFFFFFFFFu;
  static bool passed(uint32_t completed, uint32_t sequence) { return static_cast<int32_t>(completed - sequence) >= 0; }
  [[nodiscard]] intel_mem::MemStatus service_locked();
  void retire_locked();
  void remove_locked(uint32_t index);
  [[nodiscard]] intel_mem::MemStatus feed_locked();
  [[nodiscard]] intel_mem::MemStatus timeslice_locked();
  // The hardware's elements as contexts (null where an element's context has no request queued any more); the count in flight.
  uint32_t on_hardware(IntelIclContext** first, IntelIclContext** second) const;
  void observe_switch_locked();
  // The best waiting context other than `a` and `b` (requests not on the hardware), or null; `after` excludes it too (the second best).
  IntelIclContext* best_waiting(const IntelIclContext* a, const IntelIclContext* b, const IntelIclContext* after) const;
  bool waiting(const IntelIclContext* context) const;
  // Contexts with queued requests at `priority`.
  uint32_t runnable_at(int32_t priority) const;
  void mark_submitted(const IntelIclContext* context, uint64_t deadline_us);
  void put_back(IntelIclContext* context);
  // The oldest request on the hardware (of the element 0 context when it has one), or kNone.
  uint32_t oldest_running() const;
  [[nodiscard]] intel_mem::MemStatus submit_locked(IntelIclContext* first, IntelIclContext* second, bool preempt);
  uint32_t ring_free_locked(const IntelIclContext& context) const;
  [[nodiscard]] intel_mem::MemStatus recover_locked(ConstByteView golden, IclHangResult* result);

  IntelIclEngine& engine_;
  IntelIclReset& reset_;
  intel_mem::IntelMemUncore& uncore_;
  IclSchedulerConfig config_;
  intel_mem::IntelMemHangCheck hang_;
  intel_mem::IntelMemTimeslicer slicer_;
  mutable kernel::Mutex mutex_;
  Request queue_[kQueue];     // in the order queue() received them; completed ones are taken out wherever they are
  uint32_t count_ = 0;
  IntelIclContext* running_ = nullptr;   // the element 0 context last seen
  uint64_t stamps_ = 0;
  uint32_t recoveries_ = 0;
  uint32_t priority_preemptions_ = 0;
  uint32_t timeslices_ = 0;
};

}  // namespace hardware::intel_icl
