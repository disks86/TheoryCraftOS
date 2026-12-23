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

// The unit's scheduler for one Gen11 engine (docs/Hardware/Intel/Gen11IceLake.md 10.4, 10.5, 10.8, 15.5): requests in submission order
// with a fence timeline, completion by the sequence number each request's breadcrumb writes into its context's status page, the ELSQ
// kept fed (two contexts when the hardware is idle, a lite restore when more requests of the running context arrive), and hang
// detection by heartbeat with the recovery of 10.8:
//
//  - every request gets a deadline when it reaches the hardware; check_hang() samples ACTHD and INSTDONE (intel_mem's IntelMemHangCheck)
//    and calls the engine hung when the oldest request is past its deadline and neither moved nor a request completed between two
//    checks, or when a preemption was not acknowledged in time;
//  - recovery: the engine reset of 15.5 (IntelIclReset); the engine started again (7.4 steps 2 to 8); the guilty request's fence signalled
//    as failed; its context's ring HEAD moved to the start of the next request and its register state rewritten from the default image
//    when one is given; every other queued request resubmitted (their contexts reload: force restore);
//  - when the engine reset fails (an SFC that will not let go, GDRST that does not clear) check_hang() answers NeedsGtReset: the caller
//    resets the whole GT, re-initialises it and calls abandon_all(), which fails every outstanding fence.
//
// The scheduler runs from the context-switch / user interrupt's deferred work or from its own wait loop (wait() calls service() and
// check_hang() while it waits, so it works without interrupts and without threads).
//
// Threading: every call takes the scheduler's mutex, then the engine's (lock order: scheduler, engine). queue() may come from any thread;
// a request's fence may be waited on by any number of threads through timeline().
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
  bool interrupts = false;                   // a context-switch / user interrupt calls service(); false: wait() polls the CSB itself
};

class IntelIclScheduler {
 public:
  static constexpr uint32_t kQueue = 64;

  IntelIclScheduler(IntelIclEngine& engine, IntelIclReset& reset, intel_mem::IntelMemUncore& uncore, const IclSchedulerConfig& config);
  IntelIclScheduler(const IntelIclScheduler&) = delete;
  IntelIclScheduler& operator=(const IntelIclScheduler&) = delete;

  // A request the caller has written into `context`'s ring (emit_request()), ending at `tail`, whose breadcrumb writes `sequence`. `*fence`
  // gets its fence. NoSpace when kQueue requests are outstanding (wait for one); BadArgument for a context of another engine, a tail
  // outside the ring, an empty request, one longer than ring_free(), or a sequence number that is not the context's last one + 1.
  [[nodiscard]] intel_mem::MemStatus queue(IntelIclContext& context, uint32_t tail, uint32_t sequence, uint64_t* fence);
  // The thread half: the CSB processed, finished requests retired (their fences signalled in order), the hardware fed.
  [[nodiscard]] intel_mem::MemStatus service();
  // The heartbeat (10.8), with the recovery described above. `golden` is the engine class's default image (may be empty).
  [[nodiscard]] intel_mem::MemStatus check_hang(ConstByteView golden, IclHangResult* result);
  // 14.3 step 6, an engine error (CS master error): the hang is reported at once and the engine recovered as by check_hang() (the guilty
  // request failed, the rest resubmitted); NeedsGtReset when the engine reset fails.
  [[nodiscard]] intel_mem::MemStatus recover(ConstByteView golden, IclHangResult* result);
  // After a full GT reset: every outstanding request is dropped and its fence failed; the CSB state is forgotten.
  void abandon_all();
  // Waits for `fence`, servicing the engine and checking for hangs meanwhile. TimedOut after `timeout_us`.
  [[nodiscard]] driver::FenceStatus wait(uint64_t fence, uint64_t timeout_us, ConstByteView golden);

  // Bytes the caller may write into `context`'s ring from IntelIclContext::ring_end() without reaching its oldest outstanding request.
  uint32_t ring_free(const IntelIclContext& context) const;

  driver::FenceTimeline& timeline() { return timeline_; }
  uint32_t outstanding() const;
  uint32_t recoveries() const { return __atomic_load_n(&recoveries_, __ATOMIC_RELAXED); }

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
  static bool passed(uint32_t completed, uint32_t sequence) { return static_cast<int32_t>(completed - sequence) >= 0; }
  Request& at(uint32_t i) { return queue_[(head_ + i) % kQueue]; }
  [[nodiscard]] intel_mem::MemStatus service_locked();
  void retire_locked();
  [[nodiscard]] intel_mem::MemStatus feed_locked();
  // The last request of the run of `context` starting at index `from`.
  uint32_t run_end(uint32_t from) const;
  uint32_t ring_free_locked(const IntelIclContext& context) const;
  [[nodiscard]] intel_mem::MemStatus recover_locked(ConstByteView golden, IclHangResult* result);

  IntelIclEngine& engine_;
  IntelIclReset& reset_;
  intel_mem::IntelMemUncore& uncore_;
  IclSchedulerConfig config_;
  intel_mem::IntelMemHangCheck hang_;
  driver::FenceTimeline timeline_;
  mutable kernel::Mutex mutex_;
  Request queue_[kQueue];
  uint32_t head_ = 0;
  uint32_t count_ = 0;
  uint32_t recoveries_ = 0;
};

}  // namespace hardware::intel_icl
