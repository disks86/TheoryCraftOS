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

// Command submission on the A7xx (docs/Hardware/Qualcomm/AdrenoA7xx.md section 10): the ring sequence of 10.3 for every submit with the
// page-table switch of 10.4 when the process's TTBR0 differs from what the ring last installed, the fenced WPTR write (or only recording it while
// the ring is not current or a switch is in flight), retirement on CP_CACHE_FLUSH_TS (memptrs.fence per ring), and ring preemption (10.6):
// the trigger, its completion on CP_SW with the STOP check and the trigger re-check, and the 10-second watchdog. The A702 takes the A6xx
// sequence with one ring (an A6xx design, AdrenoA6xx.md).
//
// The packets themselves come from adreno_cs::emit_submit (its A7xx form is the sequence of section 10.3, its A6xx form the A702's).
//
// Locking: one kernel::Mutex serializes submit, the trigger check and the preemption completion (all run in threads: submitters, the deferred
// work of the GPU interrupt). retire() takes no lock of this class (the ring schedule locks itself). The preemption state is also readable
// without the lock (atomic). Lock order: this class's mutex, then the schedule's.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA7xx/AdrenoA7xxCp.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsSubmit.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::adreno_a7xx {

struct SubmitRequest {
  uint32_t ring = 0;                          // 0 = highest priority
  ArrayView<const adreno_cs::SubmitCmd> cmds;
  uint64_t ttbr0 = 0;                         // the process's page table (TTBR0 value)
  uint16_t asid = 0;
  uint32_t context_seqno = 0;                 // the submitting context (non-zero); decides whether context-restore buffers run
  bool sysprof = false;                       // system profiling: no counter clearing at the table switch
  bool allow_preempt = false;                 // the queue allows preemption (only used with more than one ring)
  uint64_t cookie = 0;                        // the caller's handle, given back at retirement
};

enum class SubmitStatus : uint8_t {
  Ok,
  Full,          // 8 submits in flight on the ring: an ordinary outcome, retry after retirement
  BadRequest,    // ring out of range, no command, a command the writer refuses
  OutOfMemory,   // the stream could not be built (nothing was written)
  RingFull,      // the ring had no room for a whole second: the CP is stuck (recover; the ring is reset there)
  Doorbell,      // the fenced WPTR write was lost (the submit is on the ring: recover)
  NotStarted,    // restart() not called since the buffers were allocated
};
const char* submit_status_name(SubmitStatus status);

enum class PreemptState : uint8_t { Idle, Triggered, Pending, Faulted };

enum class PreemptOutcome : uint8_t {
  None,          // nothing to do (one ring, no higher-priority work, or a switch already in flight)
  Triggered,     // a switch was started
  Completed,     // CP_SW: the switch finished (and the trigger check ran again)
  Ignored,       // CP_SW with no switch in flight
  Failed,        // the CP left STOP set, the watchdog fired, or a fenced write was lost: recover (section 15.9)
  WakeTimeout,   // RPMH_POWER_STATE never became ACTIVE after the first fenced write: recover
};
const char* preempt_outcome_name(PreemptOutcome outcome);

inline constexpr uint64_t kPreemptWatchdogUs = 10'000'000;
// CP_CONTEXT_SWITCH_CNTL = LEVEL(1) | USES_GMEM | SKIP_SAVE_RESTORE | STOP.
inline constexpr uint32_t kContextSwitchTrigger = 0x341;

class AdrenoA7xxSubmitter {
 public:
  AdrenoA7xxSubmitter(adreno_gmu::AdrenoGmuRegisterMap& map, const ChipConfig& chip, AdrenoA7xxKernelBuffers& buffers, driver::ITimeSource& time,
                      allocators::IAllocator& allocator);

  // After run_cp_start() (boot, resume, recovery): ring 0 is current, no ring has a page table or a context installed, no switch is in flight.
  // The schedule's in-flight submits are kept (recovery replays them).
  void restart();

  // Section 10.3. `*seqno` gets the submit's sequence number on its ring.
  [[nodiscard]] SubmitStatus submit(const SubmitRequest& request, uint32_t* seqno);

  // Section 15.9 recovery step 5: writes a submit that is still in flight (admitted before the reset, `seqno` its number) to the ring again, after
  // restart(). Nothing is admitted; the stream is the one submit() builds (the first replayed submit of a ring switches its page table again).
  [[nodiscard]] SubmitStatus replay(const SubmitRequest& request, uint32_t seqno);

  // CP_CACHE_FLUSH_TS (section 14.1): retires on every ring what memptrs.fence says has completed, oldest first; `done(ring, cookie, seqno)` is
  // called outside every lock. Returns how many retired. The caller runs check_preemption() afterwards.
  template <typename Done>
  uint32_t retire(Done&& done) {
    uint32_t total = 0;
    for (uint32_t r = 0; r < buffers_.rings(); ++r) {
      adreno_cs::Memptrs& memptrs = buffers_.memptrs(r);
      memptrs.invalidate();
      total += schedule_.retire(r, memptrs.fence(), [&](uint64_t cookie, uint32_t seqno) { done(r, cookie, seqno); });
    }
    return total;
  }

  // The trigger check of section 10.6 (after a submit, a retirement and a completed switch).
  [[nodiscard]] PreemptOutcome check_preemption();
  // CP_SW (section 10.6 "Completion").
  [[nodiscard]] PreemptOutcome preemption_interrupt();
  // The 10-second watchdog: true (and the state Faulted) when a switch has been in flight for that long. Called from the hang check.
  [[nodiscard]] bool preemption_watchdog_expired();

  uint32_t current_ring() const { return __atomic_load_n(&current_, __ATOMIC_ACQUIRE); }
  PreemptState preempt_state() const { return static_cast<PreemptState>(__atomic_load_n(&state_, __ATOMIC_ACQUIRE)); }
  adreno_cs::AdrenoCsRingSchedule& schedule() { return schedule_; }
  uint32_t rings() const { return buffers_.rings(); }
  // The page table the host last installed on `ring` (0 after restart()).
  uint64_t installed_ttbr0(uint32_t ring) const;

 private:
  struct RingState {
    uint64_t ttbr0 = 0;
    uint32_t asid = 0;
    uint32_t context = 0;
  };
  [[nodiscard]] SubmitStatus write_locked(const SubmitRequest& request, uint32_t seqno, bool admit);
  [[nodiscard]] PreemptOutcome trigger_locked();
  void set_state(PreemptState state) { __atomic_store_n(&state_, static_cast<uint8_t>(state), __ATOMIC_RELEASE); }
  PreemptOutcome fault_locked(PreemptOutcome outcome);

  adreno_gmu::AdrenoGmuRegisterMap& map_;
  const ChipConfig& chip_;
  AdrenoA7xxKernelBuffers& buffers_;
  driver::ITimeSource& time_;
  allocators::IAllocator& allocator_;
  adreno_cs::AdrenoCsRingSchedule schedule_;
  mutable kernel::Mutex mutex_;
  RingState ring_state_[kMaxRings];
  uint32_t current_ = 0;
  uint32_t next_ = 0;          // the ring a switch in flight goes to
  uint8_t state_ = 0;          // PreemptState
  uint64_t deadline_us_ = 0;   // watchdog
  bool started_ = false;
};

}  // namespace hardware::adreno_a7xx
