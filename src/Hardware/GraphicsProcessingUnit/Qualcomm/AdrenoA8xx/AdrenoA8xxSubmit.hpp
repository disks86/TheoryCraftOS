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

// Kernel-driven command submission on the A8xx rings (docs/Hardware/Qualcomm/AdrenoA8xx.md sections 9 and 10):
//
//   submit()               "Kernel submission sequence" steps 1-18: the A8xx registers handed to AdrenoCommandStream's A7xx/A8xx emitter (the
//                          pagetable switch with both perf-counter SRAM clears and the SRAM-status wait, the CP_SET_PSEUDO_REG/CP_SET_AMBLE block,
//                          the statistics from RBBM_PERFCTR_CP[0] and CP_ALWAYS_ON_CONTEXT, CP_SCRATCH_GLOBAL[2] = sequence number, the BV and BR
//                          fences), the fenced CP_RB_WPTR doorbell when the ring is current and no switch is in flight, the deferred doorbell
//                          otherwise, then a preemption attempt.
//   retire()               the CP_CACHE_FLUSH_TS interrupt: each ring's memstore fence read, the submits up to it retired in order and their
//                          fences signalled, then a preemption attempt.
//   try_preempt()          "Triggering a switch" steps 1-6: the state machine NONE -> START -> TRIGGERED, the control value, the target ring's
//                          TTBR0 and context IDR copied into its SMMU-info block, its write pointer into its record, the GMU keep-alive vote, the
//                          fenced 64-bit SMMU-info and restore-address writes (mask bit 1), the 10 s watchdog, the postamble for the profiling
//                          state, the fenced CP_CONTEXT_SWITCH_CNTL write.
//   preemption_done()      step 7, the CP_SW interrupt: STOP still set is a failed switch (recovery); otherwise the target is current, the vote is
//                          dropped and its saved write pointer written.
//   check_watchdog()       a switch that has not finished 10 s after the trigger is a fault (recovery).
//   abandon()              recovery and device loss: every submit in flight is dropped and its fence signalled as failed.
//
// One FenceTimeline per ring: create() at admission and one signal per retired submit keep the 64-bit fence numbers in step with the ring's 32-bit
// sequence numbers (which wrap). The per-context memstore of KGSL's hardware scheduler (Hwsched companion) does not exist on this ring path: the
// ring's memstore (memptrs fence, BV fence, ttbr0 and context slots) is the only one the CP writes.
//
// Locking: one kernel::Mutex serializes submissions, retiring, the preemption state machine and recovery (all run in threads: the fast interrupt
// routine only collects bits). Lock order: this mutex, then the aperture lock (taken inside the fenced writes), then the FenceTimeline's own.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a8xx {

// Section 10 "Preemption": the kernel's defaults and the watchdog.
struct PreemptConfig {
  uint32_t level = 1;              // CP_CONTEXT_SWITCH_CNTL.LEVEL (2 bits)
  bool skip_save_restore = true;   // SKIP_SAVE_RESTORE
  bool uses_gmem = true;           // USES_GMEM
};
inline constexpr uint64_t kPreemptTimeoutUs = 10'000'000;
// Step 2: LEVEL in bits 7:6, USES_GMEM bit 8, SKIP_SAVE_RESTORE bit 9, STOP bit 0.
uint32_t preempt_control(const PreemptConfig& config);

// The record header's wptr and the SMMU-info block's TTBR0 and context IDR (section 10 tables), the fields the trigger writes.
inline constexpr uint32_t kRecordWptrOffset = 24, kSmmuInfoTtbr0Offset = 8, kSmmuInfoContextIdrOffset = 20;

enum class PreemptState : uint8_t {
  None,        // no switch in flight
  Start,       // the trigger owns the state (only inside try_preempt)
  Triggered,   // CP_CONTEXT_SWITCH_CNTL written; waiting for CP_SW
  Faulted,     // the switch failed (STOP still set, the watchdog, a dropped fenced write): recovery must run
};

struct SubmitRequest {
  uint32_t ring = 0;                         // 0 (highest priority) to rings - 1
  uint32_t context_seqno = 0;                // the submitting context (non-zero): whether the pagetable switch and context restores run
  bool has_pagetable = false;                // false: the page-table parameters cannot be read (section 9: the switch is skipped)
  uint64_t ttbr0 = 0;                        // the context's level-0 table
  ArrayView<const adreno_cs::SubmitCmd> cmds;   // at least one
  bool allow_preempt = false;                // the queue was created with ALLOW_PREEMPT (the IB1LIST markers)
  uint64_t cookie = 0;                       // the caller's, given back by retire()
};

enum class SubmitStatus : uint8_t {
  Ok,
  BadRequest,   // ring out of range, no command buffer, a context number of 0, or a command buffer the emitter refuses
  NotRunning,   // no hw_init since the last stop or recovery (start() was not called)
  Full,         // eight submits already in flight on the ring: wait for the oldest fence and try again (an ordinary outcome)
  Stream,       // the packet stream could not be built (out of memory)
  Ring,         // the ring had no room within 1 s (the CP is stuck): recovery
  Lost,         // the fenced CP_RB_WPTR write was dropped in both windows: recovery
};
const char* submit_status_name(SubmitStatus status);

struct SubmitResult {
  SubmitStatus status = SubmitStatus::Ok;
  uint32_t seqno = 0;        // the ring's sequence number (CP_SCRATCH_GLOBAL[2] and the memstore fence)
  uint64_t fence = 0;        // the ring's FenceTimeline number
  bool doorbell = false;     // CP_RB_WPTR was written for this submit
  bool switched_table = false;
};

enum class PreemptResult : uint8_t {
  Idle,         // nothing to switch to (the current ring's write pointer refreshed) or one ring only
  Busy,         // a switch is already in flight
  Triggered,    // CP_CONTEXT_SWITCH_CNTL written
  Completed,    // preemption_done(): the target ring is current
  Spurious,     // preemption_done() without a switch in flight
  Fault,        // the switch failed: run recovery
};

class AdrenoA8xxSubmitter {
 public:
  AdrenoA8xxSubmitter(AdrenoA8xxCp& cp, AdrenoA8xxAperture& aperture, adreno_gmu::AdrenoGmuRegisterMap& gmu, driver::ITimeSource& time,
                      allocators::IAllocator& allocator, uint32_t rings)
      : cp_(cp), aperture_(aperture), gmu_(gmu), time_(time), allocator_(allocator), schedule_(rings) {}
  AdrenoA8xxSubmitter(const AdrenoA8xxSubmitter&) = delete;
  AdrenoA8xxSubmitter& operator=(const AdrenoA8xxSubmitter&) = delete;

  // After a successful hw_init (power-up, resume, recovery): ring 0 current, no switch in flight, no context ran last (the first submit of every
  // ring switches tables). `buffers` must stay allocated until stop(). The in-flight bookkeeping and the fences carry over. False: the buffers
  // are not allocated or have another ring count than the submitter (`rings` of the constructor, 1 to 4).
  [[nodiscard]] bool start(AdrenoA8xxBuffers& buffers, const PreemptConfig& config, bool sysprof);
  // Before a power-down, a suspend or recovery: no submission until start() again. The in-flight submits stay (resubmitted or abandoned).
  void stop();
  bool running() const;

  [[nodiscard]] SubmitResult submit(const SubmitRequest& request);
  // CP_CACHE_FLUSH_TS. Calls `done(cookie, ring, seqno)` for each retired submit (under the submitter's lock: do not call back into it).
  template <typename Done>
  uint32_t retire(Done&& done) {
    kernel::ScopedMutex guard(mutex_);
    uint32_t retired = 0;
    if (buffers_ == nullptr) return 0;
    for (uint32_t ring = 0; ring < schedule_.rings(); ++ring) {
      adreno_cs::Memptrs& memptrs = buffers_->memptrs(ring);
      memptrs.invalidate();
      retired += schedule_.retire(ring, memptrs.fence(), [&](uint64_t cookie, uint32_t seqno) {
        timeline_[ring].signal(timeline_[ring].last_signalled() + 1);
        done(cookie, ring, seqno);
      });
    }
    last_preempt_ = try_preempt_locked();
    return retired;
  }
  uint32_t retire() {
    return retire([](uint64_t, uint32_t, uint32_t) {});
  }
  [[nodiscard]] PreemptResult try_preempt();
  // CP_SW (InterruptReport::preemption_done).
  [[nodiscard]] PreemptResult preemption_done();
  // True when a switch has been in flight for 10 s: the state is then Faulted and recovery must run.
  [[nodiscard]] bool check_watchdog();
  // Every submit in flight on every ring is dropped and its fence signalled as failed; `each(cookie, ring, seqno)` sees them first. The rings'
  // sequence numbers carry on (the memstore fences are kept by hw_init).
  template <typename Each>
  uint32_t abandon(Each&& each) {
    kernel::ScopedMutex guard(mutex_);
    uint32_t dropped = 0;
    for (uint32_t ring = 0; ring < schedule_.rings(); ++ring) {
      const uint32_t last = schedule_.last_issued(ring);
      (void)schedule_.for_each_inflight(ring, [&](uint64_t cookie, uint32_t seqno) { each(cookie, ring, seqno); });
      dropped += schedule_.retire(ring, last, [&](uint64_t, uint32_t) {
        timeline_[ring].signal(timeline_[ring].last_signalled() + 1, true);
      });
    }
    return dropped;
  }
  uint32_t abandon() {
    return abandon([](uint64_t, uint32_t, uint32_t) {});
  }
  // The oldest submit not retired (blamed for a hang).
  [[nodiscard]] bool oldest(uint32_t ring, uint64_t* cookie, uint32_t* seqno) const { return schedule_.oldest(ring, cookie, seqno); }

  driver::FenceTimeline& timeline(uint32_t ring) { return timeline_[ring < kMaxRings ? ring : 0]; }
  uint32_t current_ring() const;
  uint32_t next_ring() const;
  PreemptState preempt_state() const;
  PreemptResult last_preempt() const;
  bool restore_pending(uint32_t ring) const;
  uint32_t inflight(uint32_t ring) const { return schedule_.inflight(ring); }
  uint32_t rings() const { return schedule_.rings(); }
  // The profiling state the postamble follows (MSM_PARAM_SYSPROF); takes effect at the next trigger.
  void set_sysprof(bool sysprof);

 private:
  [[nodiscard]] PreemptResult try_preempt_locked();
  void refresh_current_locked();
  void keepalive(bool on);

  AdrenoA8xxCp& cp_;
  AdrenoA8xxAperture& aperture_;
  adreno_gmu::AdrenoGmuRegisterMap& gmu_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;

  mutable kernel::Mutex mutex_;
  AdrenoA8xxBuffers* buffers_ = nullptr;
  adreno_cs::AdrenoCsRingSchedule schedule_;
  driver::FenceTimeline timeline_[kMaxRings];
  PreemptConfig config_{};
  PreemptState state_ = PreemptState::None;
  PreemptResult last_preempt_ = PreemptResult::Idle;
  uint32_t current_ = 0, next_ = 0;
  bool restore_wptr_[kMaxRings] = {};
  uint64_t triggered_at_us_ = 0;
  bool sysprof_ = false;
  bool postamble_on_ = true;
};

}  // namespace hardware::adreno_a8xx
