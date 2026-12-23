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

// The job manager of a Mali Valhall JM GPU (docs/Hardware/Arm/MaliValhallJm.md section 10, registers 5.2, the `job` line of 14, hang recovery of
// 15.3): a queue of chains per job slot, submission through the NEXT registers, completion from the `job` interrupt (or a poll), a fence timeline
// per slot, the 500 ms job timeout with the soft stop of every slot, a full device reset and resubmission, and context teardown.
//
//   MaliValhallJmJobManager jobs(registers, time, mmu, settings, hooks);      // hooks: the device's full reset (7.6) and the cycle counter
//   jobs.set_work(&work);  jobs.set_interrupts_attached(attached);  jobs.set_powered(true);  jobs.reset_interrupts();
//   ChainSubmission chain;  chain.slot = 1;  chain.first_job = builder.first();  chain.vm = &vm;
//   chain.memory = buffer.view();  chain.memory_gpu_address = va;            // checked with check_chain() before the GPU sees it
//   uint64_t fence = 0;
//   if (jobs.submit(chain, &fence) != SubmitError::None) ...
//   if (jobs.wait(1, fence, 1'000'000) != driver::FenceStatus::Done) ...
//
// Bookkeeping. Each slot keeps its chains in a ring in submission order. A chain is Queued (in the ring only), on the hardware (at most two: the
// running one in JS_HEAD and the one in the NEXT registers, oldest first), or finished (Done or Failed) and waiting for every earlier chain to be
// signalled, since a fence timeline is signalled in order. Completed chains are counted as in kbase (10.3): the chains on the hardware minus those
// JOB_IRQ_JS_STATE still shows (bit n running, bit 16 + n queued), latched by the JOB_IRQ_CLEAR write. A failure (bit 16 + n) belongs to the newest
// chain that had started: JS_COMMAND_NEXT, read before it is written NOP, says whether the queued chain had started; if it had not, it is "parked"
// in the NEXT registers and restarted with START after the failure (step 4) unless a reset is pending.
//
// Timeouts are checked by submit(), wait(), poll() and the deferred part; a chain nobody waits on is caught at the next call.
//
// Locking: one mutex (mutex_) for the rings, the job registers and the recovery; it is taken before the MMU's mutex (acquire, release). The
// hooks are called with mutex_ held, so IJobManagerHooks::full_reset() must not call back into this object except reset_interrupts(), which takes
// no lock. handle_interrupt() is the fast routine: registers and atomics only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmRegisters.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_valhall_jm {

inline constexpr uint32_t kMaxJobSlots = 3;           // JS0 fragment, JS1 everything else, JS2 compute only (10.1)
inline constexpr uint32_t kSlotQueueDepth = 64;       // chains per slot, queued and on the hardware
inline constexpr uint64_t kJobTimeoutUs = 500'000;    // 10.4
inline constexpr uint64_t kStopPollUs = 10, kStopTimeoutUs = 10'000;   // waiting for the slots to go idle after the soft stop (10.4)
inline constexpr uint64_t kWaitPollUs = 100;          // the wait loop's step when it polls
inline constexpr uint32_t kThreadPriority = 8;        // JS_CONFIG THREAD_PRI (10.2)
inline constexpr uint32_t kFlushCleanInvalidate = 3;  // START_FLUSH / END_FLUSH clean and invalidate (10.2)
// A chain that ran into the job timeout this many times is failed instead of resubmitted (the document says only "resubmit the jobs that were
// not finished"; without a bound a chain that always hangs would reset the GPU forever).
inline constexpr uint32_t kMaxChainTimeouts = 2;
// The JS_STATUS values the completion path tells apart (5.4).
inline constexpr uint32_t kJsStatusDone = 0x01, kJsStatusStopped = 0x03, kJsStatusTerminated = 0x04, kJsStatusJobBusFault = 0x48,
                          kJsStatusUnknown = 0x7F;
inline constexpr uint32_t kJsStatusFaultFirst = 0x40;   // above 0x3F: the chain failed (5.4)

// The slot 10.1 gives a set of job types (bit t = type t): a fragment job goes to JS0, everything else to JS1.
constexpr uint32_t slot_for_job_types(uint32_t job_types) { return (job_types & (1u << desc::JobType::kFragment)) ? 0u : 1u; }

struct JobManagerSettings {
  uint32_t js_present = 0;                       // JS_PRESENT
  uint32_t js_features[kMaxJobSlots] = {};       // JS_FEATURES_n: the job types each slot accepts
  uint64_t shader_present = 0;                   // JS_AFFINITY_NEXT (10.2 step 4: the whole present mask)
  bool flush_reduction = true;                   // FLUSH_REDUCTION (every v9 part)
  bool reset_after_bus_fault = false;            // TTRX_3076 (G77, G57): reset the GPU after any JOB_BUS_FAULT
  // HW_ISSUE_9435 (every v9 part, section 16): long-running compute work. kbase stops its soft-stop timer while a single compute context is the only
  // active one; this driver has no scheduling timer, only the hang timeout of 10.4, so for that case the timeout is made k9435TimeoutFactor times
  // longer (the factor kbase's note says the timeouts would otherwise need) instead of being dropped, so that a real hang is still recovered.
  bool long_compute_rule = false;
};
inline constexpr uint64_t k9435TimeoutFactor = 4;
// The job types of a compute context (bit t = type t): null, write value, cache flush, compute. Any other type makes a context a non-compute one.
inline constexpr uint32_t kComputeContextTypes = (1u << 1) | (1u << 2) | (1u << 3) | (1u << 4);

// What the job manager needs from the device around it.
class IJobManagerHooks {
 public:
  // 7.6, with every slot quiet and the job interrupt masked: soft reset, power on, MMU reset, then reset_interrupts() of the job manager, then the
  // counters. False: the GPU did not come back; every chain is then failed and the job manager refuses further work.
  [[nodiscard]] virtual bool full_reset() = 0;
  // 15.5: a chain submitted with the cycle-counter requirement keeps the counter running from submission to its end.
  virtual void cycle_counter_get() = 0;
  virtual void cycle_counter_put() = 0;
  // 15.7, called with every slot empty before the first chain of the other mode. enter: counters off, cores and L2 down, SET_PROTECTED_MODE, power
  // on; false: protected mode is not available (the protected chains are then failed). exit: L2 off and the full reset of 7.6 (the only way out),
  // counters back on; false: the GPU did not come back (as full_reset()).
  [[nodiscard]] virtual bool enter_protected_mode() = 0;
  [[nodiscard]] virtual bool exit_protected_mode() = 0;

 protected:
  ~IJobManagerHooks() = default;
};

struct ChainSubmission {
  uint32_t slot = 1;
  uint64_t first_job = 0;            // GPU address of the first job
  MaliValhallJmVm* vm = nullptr;     // the context the chain runs in
  // The chain's memory as the CPU sees it and the GPU address of its first byte: when given, the chain is checked with check_chain() and its job
  // types come from the walk. When empty, `job_types` says what the chain holds (for a chain spread over several buffers).
  ConstByteView memory;
  uint64_t memory_gpu_address = 0;
  uint32_t job_types = 0;
  bool cycle_counter = false;        // the CYCLE_COUNT requirement (17)
  // 15.7: the chain runs in protected mode, with DISABLE_DESCRIPTOR_WR_BK (its memory is normally not readable by the CPU: leave `memory` empty and
  // give `job_types`). Chains of the two modes never share the hardware: the mode changes only when every slot is empty, and once a chain of the
  // other mode is waiting, no further chain of the current mode is started.
  bool protected_mode = false;
};

enum class SubmitError : uint8_t {
  None,
  BadArguments,   // slot not present, first job 0 or not 128-aligned, no VM
  BadChain,       // check_chain() refused it (chain_check() says why)
  SlotRefuses,    // the slot's JS_FEATURES lacks a job type of the chain
  QueueFull,      // kSlotQueueDepth chains already
  DeviceLost,     // a reset failed: the GPU is gone
};
const char* submit_error_name(SubmitError error);

struct ChainFailure {
  uint32_t slot = 0;
  uint64_t fence = 0;
  uint32_t status = 0;      // JS_STATUS (or kJsStatusUnknown when the chain was lost to a reset, kJsStatusTerminated when it was cancelled)
  uint64_t head = 0;        // where the chain was started from
  bool valid = false;
};

class MaliValhallJmJobManager {
 public:
  MaliValhallJmJobManager(driver::IRegisterSpace& registers, driver::ITimeSource& time, MaliValhallJmMmu& mmu, const JobManagerSettings& settings,
                          IJobManagerHooks& hooks);
  MaliValhallJmJobManager(const MaliValhallJmJobManager&) = delete;
  MaliValhallJmJobManager& operator=(const MaliValhallJmJobManager&) = delete;

  const JobManagerSettings& settings() const { return settings_; }
  // The deferred work the fast routine signals; null: the deferred part runs from poll() and wait().
  void set_work(driver::DeferredWork* work) { work_ = work; }
  // False: no interrupt line is attached, and poll() calls the fast routine itself.
  void set_interrupts_attached(bool attached) { __atomic_store_n(&interrupts_attached_, attached, __ATOMIC_RELEASE); }
  // While false the fast routine ignores the line and nothing is put on the hardware (runtime suspend).
  void set_powered(bool powered) { __atomic_store_n(&powered_, powered, __ATOMIC_RELEASE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }

  // 7.6 step 4: JOB_IRQ_CLEAR for every slot bit, then JOB_IRQ_MASK = the done and failed bits of the present slots (also when polling: the fast
  // routine reads JOB_IRQ_STATUS). Takes no lock: the device's full_reset() calls it from inside the recovery.
  void reset_interrupts();
  uint32_t interrupt_mask() const { return slot_mask_ | (slot_mask_ << 16); }

  // Queues a chain (10.2); `fence` gets its number on the slot's timeline. The chain goes to the hardware at once when the slot has room and an
  // address space is free, else as soon as one is.
  [[nodiscard]] SubmitError submit(const ChainSubmission& chain, uint64_t* fence);
  ChainCheck chain_check() const { return static_cast<ChainCheck>(__atomic_load_n(&last_check_, __ATOMIC_ACQUIRE)); }
  // Waits for a fence of `slot`, driving the deferred part, the poll and the timeouts itself. TimedOut after `timeout_us` (the chain may still end).
  [[nodiscard]] driver::FenceStatus wait(uint32_t slot, uint64_t fence, uint64_t timeout_us);
  driver::FenceTimeline& timeline(uint32_t slot) { return timelines_[slot < kMaxJobSlots ? slot : 0]; }
  // Puts queued chains on the hardware (after a resume, or when an address space was freed elsewhere).
  void kick();

  // The fast routine of the `job` line (10.3): JOB_IRQ_STATUS 0 or all-ones (no power) is not ours; otherwise the line is masked and the deferred
  // part is signalled.
  bool handle_interrupt();
  static bool interrupt_routine(void* context) { return static_cast<MaliValhallJmJobManager*>(context)->handle_interrupt(); }
  // The deferred part (10.3 steps 1 to 5), then a pending reset (10.4, 15.3), then the queues refilled and the line unmasked.
  void process();
  static void work_routine(void* context) { static_cast<MaliValhallJmJobManager*>(context)->process(); }
  // Without an interrupt line: the fast routine by hand, the deferred part, the timeouts.
  void poll();
  // The 500 ms timeout of the running chain of every slot, and a reset the MMU asked for (an AS command timed out); either runs the recovery.
  void check_timeouts();
  // The hang timeout that applies now: kJobTimeoutUs, or k9435TimeoutFactor times that under the 9435 rule (one compute context is all that is active).
  uint64_t job_timeout_us() const;

  // 10.4, context teardown: the context's queued chains are failed, a chain of it in the NEXT registers is taken back with NOP, a running one is
  // stopped with HARD_STOP_0/1 by its chain flag. Waits until none of its chains is on the hardware (at most `timeout_us`, then the GPU is reset).
  // Afterwards the VM may be destroyed. False: the wait ended in a reset that failed.
  [[nodiscard]] bool cancel_context(const MaliValhallJmVm& vm, uint64_t timeout_us = kJobTimeoutUs);

  // The device is going away: JOB_IRQ_MASK 0, the queued chains taken back with NOP and the running ones hard-stopped (while powered), every chain
  // failed with kJsStatusTerminated, and further submissions refused (DeviceLost).
  void shutdown();

  // Nothing queued or on the hardware (runtime suspend refuses otherwise, 15.2).
  bool idle() const;
  bool device_lost() const { return __atomic_load_n(&lost_, __ATOMIC_ACQUIRE); }
  uint32_t resets() const { return __atomic_load_n(&resets_, __ATOMIC_ACQUIRE); }
  uint32_t timeouts() const { return __atomic_load_n(&timeouts_, __ATOMIC_ACQUIRE); }
  // 15.7: the GPU is in protected mode (as this object put it there), and how often it entered it and was refused.
  bool protected_mode() const { return __atomic_load_n(&protected_active_, __ATOMIC_ACQUIRE); }
  uint32_t protected_entries() const { return __atomic_load_n(&protected_entries_, __ATOMIC_ACQUIRE); }
  uint32_t protected_refusals() const { return __atomic_load_n(&protected_refusals_, __ATOMIC_ACQUIRE); }
  // The device reset the GPU (a resume, a recovery, an exit), which ends protected mode. Takes no lock (called from inside the hooks).
  void gpu_was_reset() { __atomic_store_n(&protected_active_, false, __ATOMIC_RELEASE); }
  ChainFailure last_failure() const;
  uint32_t queued(uint32_t slot) const;        // chains in the ring of `slot` that are not finished
  uint32_t on_hardware(uint32_t slot) const;   // chains of `slot` the hardware holds

 private:
  enum class State : uint8_t { Queued, OnHardware, Done, Failed };
  struct Record {
    uint64_t fence = 0;
    uint64_t head = 0;                // where the chain (re)starts
    uint64_t first_head = 0;          // as submitted
    MaliValhallJmVm* vm = nullptr;
    uint64_t started_us = 0;          // when it became the running chain
    uint32_t flush_id = 0;
    uint32_t status = 0;              // JS_STATUS of a failure
    uint8_t as = 0;
    uint8_t timeouts = 0;
    State state = State::Queued;
    bool has_as = false;
    bool cycle_counter = false;
    bool chain_flag = false;
    bool parked = false;              // in the NEXT registers, its START taken back with NOP
    bool running = false;             // started (in JS_HEAD) rather than waiting in NEXT
    bool compute_only = false;        // every job type of the chain is in kComputeContextTypes
    bool protected_mode = false;      // 15.7
  };
  struct Slot {
    Record ring[kSlotQueueDepth];
    uint32_t front = 0, count = 0;    // ring[front] is the oldest chain not yet signalled
    uint32_t hw[2] = {};              // ring positions of the chains on the hardware, oldest first
    uint32_t hw_count = 0;
    uint32_t sequence = 0;            // chains put on the hardware: the JOB_CHAIN_FLAG alternates with it
  };

  uint32_t slot_base(uint32_t slot) const { return reg::job_slot(slot); }
  Record& at(Slot& slot, uint32_t position) { return slot.ring[position % kSlotQueueDepth]; }
  // With mutex_ held.
  void fill_locked(uint32_t slot);
  void fill_all_locked();
  [[nodiscard]] bool start_on_hardware(uint32_t slot, uint32_t position);
  void remove_hw(Slot& slot, uint32_t index);
  void finish(uint32_t slot, Record& record, bool failed, uint32_t status, bool release_as);
  void signal_locked(uint32_t slot);
  void signal_all_locked();
  // One round of 10.3 steps 1 to 4. False: nothing was pending. `restart`: step 4 allowed.
  bool process_round_locked(bool restart);
  void handle_failure_locked(uint32_t slot, bool next_queued, uint32_t status);
  void recover_locked();
  [[nodiscard]] bool wait_slots_idle();
  void fail_everything_locked(uint32_t status);
  bool vm_on_hardware(const MaliValhallJmVm& vm);
  uint64_t job_timeout_locked() const;
  // 15.7. Go: the record's mode is the GPU's; Wait: chains of the other mode are still on the hardware (or are waiting first); Refused: protected
  // mode could not be entered and every queued protected chain was failed.
  enum class Gate : uint8_t { Go, Wait, Refused };
  Gate mode_gate_locked(bool protected_mode);
  bool any_on_hardware_locked() const;
  bool other_mode_waiting_locked() const;

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  MaliValhallJmMmu& mmu_;
  JobManagerSettings settings_;
  IJobManagerHooks& hooks_;
  uint32_t slot_mask_ = 0;
  mutable kernel::Mutex mutex_;
  Slot slots_[kMaxJobSlots];
  driver::FenceTimeline timelines_[kMaxJobSlots];
  driver::DeferredWork* work_ = nullptr;
  bool reset_pending_ = false;
  ChainFailure last_failure_;
  uint8_t last_check_ = 0;            // the ChainCheck of the last validated submission
  // Touched by the fast routine.
  bool powered_ = false;
  bool interrupts_attached_ = false;
  bool interrupt_pending_ = false;
  bool lost_ = false;
  uint32_t resets_ = 0;
  uint32_t timeouts_ = 0;
  bool protected_active_ = false;
  bool refill_again_ = false;          // a refusal failed chains of slots fill_all_locked() had already passed
  uint32_t protected_entries_ = 0, protected_refusals_ = 0;
};

}  // namespace hardware::mali_valhall_jm
