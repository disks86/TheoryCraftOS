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

// The job manager of a Mali Midgard GPU (docs/Hardware/Arm/MaliMidgard.md 10.1, 10.2, 10.4, 14.2, 15.1, 15.5 and the job errata of 16):
// a queue of chains per slot, the slot choice and core affinity (core groups, 8987), chain submission through the NEXT registers (START_MMU
// for 10649, JOB_CHAIN_FLAG on v5, one chain per slot on v4), the job interrupt's top and bottom half (failures, the JS_STATE count of chains
// that finished behind one interrupt, the restart of a cancelled chain, 10883), soft and hard stops and the killing of a context's chains
// (TMIX_8438, 10673, 8394, 8408), the kbase errata of a finished chain (10817/10959, 10969, 6787, 10676, 8401/9510, T76X_3542, 8316), one
// completion fence per chain, the 500 ms watchdog, and the job manager's steps of the full reset (15.5 steps 1 to 6 and 8).
//
//   MaliMidgardJobManager jobs(registers, time, binder, &cache);
//   jobs.configure(identity, features, control.core_mask());   // after bring-up; set_running(true) once powered
//   ChainRequest request;  request.space = &space;  request.head = va;  request.kind = ChainKind::kFragment;  ...
//   Submission s;
//   if (jobs.submit(request, &s) != JobStatus::kOk) ...
//   if (jobs.wait(s, 500'000) != driver::FenceStatus::Done) ...
//   fast routine:  if (jobs.top_half()) work.signal();      thread half:  jobs.bottom_half();
//   periodically:  if (jobs.tick() == TickResult::kResetNeeded) device.full_reset();   // begin_reset(), the GPU reset, end_reset()
//
// Each slot keeps its chains in one ring in submission order: the first `hardware` entries are in the slot's registers (current, then NEXT),
// the rest wait. A chain always completes from the front, so each slot's FenceTimeline is signalled in order. A killed or refused chain
// behind a running one completes when it reaches the front.
//
// Locking: one kernel::Mutex (the "job lock") serializes submissions, the bottom half, stops, ticks and the reset steps. The fast routine
// takes no lock (JOB_IRQ_STATUS, JOB_IRQ_MASK and an atomic). Under the job lock the manager calls the binder (the MMU lock), the cache
// maintenance (the cache lock; 6787, 10676), the fences (their own mutex) and the listener, in that order of locks; none of them calls back
// into the manager. Completions of one operation are collected and finished at its end: the clean the errata ask for first, then the fences
// in slot order, then the listener. Not from interrupt context except top_half().
#pragma once
#include <stdint.h>
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardGpuInterrupt.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmuManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardPack.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::mali_midgard {

enum class ChainKind : uint8_t {
  kFragment,      // one fragment job (slot 0)
  kVertexTiler,   // the vertex/tiler chain of a render pass, write-value and cache-flush jobs (slot 1)
  kCompute,       // compute jobs (slot 1, slot 2 on parts with two core groups or with 8987)
};

struct ChainRequest {
  MaliMidgardAddressSpace* space = nullptr;   // the context's address space (bound to an AS when the chain goes to its slot)
  uint64_t head = 0;                          // GPU address of the first job descriptor (64-byte aligned, not 0)
  ChainKind kind = ChainKind::kVertexTiler;
  uint32_t context = 0;                       // the owner, for kill_context()
  bool uses_tiler = false;                    // the chain has tiler jobs (8394, 8408, the core-0 rule of 15.1)
  bool tiler_only = false;                    // it uses only the tiler: affinity 0 with XAFFINITY, core 0 without (15.1 point 3)
  bool coherent_group = false;                // compute whose threads must stay within one core group (15.1 point 2)
  bool writes_afbc = false;                   // a fragment chain that writes AFBC (T76X_3542)
  // The CPU view of the fragment job descriptor (at least jobs::kFragmentJobWordsV4 words), for the 10969 rerun. May be empty: the
  // workaround is then not possible and the fault is reported.
  Words fragment_descriptor;
};

enum class JobStatus : uint8_t {
  kOk,
  kBadRequest,    // no space, a bad head, a kind the slot does not accept (JSn_FEATURES), tiler_only without uses_tiler
  kQueueFull,     // kSlotQueueDepth chains wait on the slot already
  kNotConfigured, // configure() was not called
  kNoCores,       // the affinity the chain needs is empty (core group 1 absent, core 0 not available for the tiler)
  kStopped,       // (MaliMidgardDevice) the device is not started, was lost, or could not be woken from runtime suspend
};
const char* job_status_name(JobStatus status);

struct Submission {
  uint32_t slot = 0;
  uint64_t fence = 0;    // on the slot's timeline
};

enum class ChainOutcome : uint8_t {
  kDone,             // DONE (or a status the errata say means done)
  kFault,            // an exception >= 0x40: the context is guilty
  kCancelled,        // TERMINATED: hard-stopped (kill_context), or killed before it ran
  kTimedOut,         // the watchdog expired: the guilty chain of a reset
  kRefused,          // its context's address space faulted (14.3) or could not be bound: never started
};
const char* chain_outcome_name(ChainOutcome outcome);

struct ChainCompletion {
  uint64_t fence = 0;
  uint32_t slot = 0;
  uint32_t context = 0;
  ChainOutcome outcome = ChainOutcome::kDone;
  uint8_t code = 0;          // the JS_STATUS exception code as corrected (10673, TMIX_8438, 10817/10959)
  uint64_t fault_head = 0;   // JS_HEAD at the failure: the job that failed
};

// Told about every completed chain, after its fence was signalled, under the job lock: it must not call the manager.
class IMaliMidgardJobListener {
 public:
  virtual void chain_completed(const ChainCompletion& completion) = 0;

 protected:
  constexpr IMaliMidgardJobListener() = default;
  ~IMaliMidgardJobListener() = default;
};

enum class TickResult : uint8_t {
  kIdle,          // nothing runs
  kRunning,       // chains run within their time
  kResetNeeded,   // a chain exceeded the watchdog, or an erratum asked for a reset: run the full reset (15.5)
};

// Why a reset is due (several may be set).
enum ResetReason : uint32_t {
  kResetWatchdog = 1u << 0,           // a chain ran longer than kWatchdogUs
  kResetAfterHardStop = 1u << 1,      // 8401/9510 (T600): soft reset after every hard stop
  kResetAfbcHardStop = 1u << 2,       // T76X_3542: a hard-stopped fragment chain that wrote AFBC
  kResetCacheClean = 1u << 3,         // a 6787/10676 clean did not complete
  kResetAddressSpace = 1u << 4,       // binding an AS timed out (9.4)
};

class MaliMidgardJobManager {
 public:
  static constexpr uint32_t kSlots = 3;
  static constexpr uint32_t kSlotQueueDepth = 32;                // chains per slot, the two in the registers included
  static constexpr uint64_t kWatchdogUs = 500'000;               // per chain (10.2, 15.5)
  static constexpr uint64_t kDrainStepUs = 10, kDrainLimitUs = 10'000;   // 15.5 step 3
  static constexpr uint32_t kJobIrqAll = 0x00070007;
  static constexpr uint32_t kConfigFlushes = 0x3300;             // START_FLUSH = END_FLUSH = clean and invalidate
  static constexpr uint32_t kConfigPriority = 0x0008'0000;       // THREAD_PRIORITY 8
  static constexpr uint32_t kMaxBottomHalfPasses = 16;           // RAWSTAT re-reads per bottom half (each pass retires at least one event)

  MaliMidgardJobManager(driver::IRegisterSpace& registers, driver::ITimeSource& time, IMaliMidgardAsBinder& binder,
                        IMaliMidgardCacheMaintenance* cache)
      : registers_(registers), time_(time), binder_(binder), cache_(cache) {}
  MaliMidgardJobManager(const MaliMidgardJobManager&) = delete;
  MaliMidgardJobManager& operator=(const MaliMidgardJobManager&) = delete;

  // What the part has: its errata and features, and the shader cores that are powered (MaliMidgardControl::core_mask()). Chains already
  // queued keep their place.
  void configure(const Identity& identity, const Features& features, uint64_t available_cores);
  // Whether chains may go to the slots (powered and not in a reset). Turning it on feeds every slot.
  void set_running(bool running);
  bool running() const { return __atomic_load_n(&running_, __ATOMIC_ACQUIRE); }
  void set_listener(IMaliMidgardJobListener* listener) { listener_ = listener; }

  // Queues a chain on the slot its kind and the part choose (15.1, 8987) and starts it when the slot has room (10.2).
  [[nodiscard]] JobStatus submit(const ChainRequest& request, Submission* out);
  [[nodiscard]] driver::FenceStatus wait(const Submission& submission, uint64_t timeout_us);
  bool finished(const Submission& submission) const;

  // --- The job interrupt (14.2).
  // Fast routine: false when not running or JOB_IRQ_STATUS reads 0 (not ours); otherwise JOB_IRQ_MASK = 0 and true.
  bool top_half();
  // Thread half: retires every finished and failed chain, restarts what a failure cancelled, feeds the slots, signals the fences and writes
  // JOB_IRQ_MASK back (unless a reset is in progress). Returns the number of chains it completed.
  uint32_t bottom_half();

  // --- Stopping (10.4).
  // Hard-stops (or cancels, if queued) every chain of `context`; they complete as kCancelled. A chain the errata forbid to stop (8394: a
  // tiler chain on T600 r0p0_15dev0) runs to its end and completes as kCancelled then.
  void kill_context(uint32_t context);
  // Soft-stops the current chain of `slot` (it resumes from JS_TAIL when it reports STOPPED). False when 8408 forbids it (a tiler chain on
  // T600) or the slot runs nothing.
  bool soft_stop(uint32_t slot);

  // --- Watchdog and errata timers: call every few milliseconds (and from wait loops). Starts the 8316 UNLOCK ticks of soft-stopped chains,
  // re-examines slots for 10883, and checks every running chain against kWatchdogUs.
  TickResult tick();
  uint32_t reset_reasons() const { return __atomic_load_n(&reset_reasons_, __ATOMIC_ACQUIRE); }

  // --- The full reset (15.5). begin_reset() runs steps 1 to 6: no new chain goes to a slot, JOB_IRQ_MASK = 0, NOP and SOFT_STOP on every
  // slot, the drain poll, one bottom half, the timed-out chains completed as kTimedOut and every other chain put back to wait (from JS_TAIL
  // when it stopped), every AS reference dropped. The device then resets the GPU (step 7: MaliMidgardControl::reinitialize(false),
  // MaliMidgardMmuManager::forget_all()) and calls end_reset(), which resubmits the waiting chains and writes JOB_IRQ_MASK (step 8).
  // `guilty_slots`: slots whose current chain is to blame besides those the watchdog marked (bit n: slot n).
  void begin_reset(uint32_t guilty_slots = 0);
  void end_reset();
  // The device goes away or cannot be reset: every chain completes as kCancelled (its fence failed).
  void abandon_all();

  // --- State for runtime PM (15.3) and frequency scaling (15.4).
  // No chain is queued or running on any slot.
  bool idle();
  // A chain of `context` is queued or running (after kill_context(): not all of them have completed yet).
  bool has_chains(uint32_t context);
  // Microseconds during which at least one slot had a chain in its registers, since the last call.
  uint64_t take_busy_us();
  uint64_t last_activity_us();

  // --- For tests and the status text.
  uint32_t queued(uint32_t slot);      // chains on the slot, those in the registers included
  uint32_t in_hardware(uint32_t slot);
  uint64_t affinity_for(const ChainRequest& request, uint32_t slot);   // (after configure)
  uint32_t choose_slot(const ChainRequest& request);                    // (after configure) kSlots: none fits

 private:
  struct Entry {
    MaliMidgardAddressSpace* space = nullptr;
    uint64_t head = 0;
    uint64_t original_head = 0;
    uint64_t affinity = 0;
    uint64_t fence = 0;
    uint64_t started_us = 0;
    Words fragment_descriptor;
    uint32_t context = 0;
    uint32_t as = 0;
    ChainKind kind = ChainKind::kVertexTiler;
    bool uses_tiler = false, writes_afbc = false, group1_only = false;
    bool bound = false;          // holds an AS reference
    bool flag = false;           // JOB_CHAIN_FLAG it was started with (v5)
    bool killed = false;         // its context was killed: never restarted, completes as kCancelled
    bool hard_stopped = false;   // a hard stop was written for it (TMIX_8438, 8401/9510, T76X_3542)
    bool soft_stopped = false;   // a soft stop was written for it (10817/10959, 10969, 8316)
    bool cancelled_next = false; // in the NEXT registers, cancelled by a NOP after the chain before it failed
    bool timed_out = false;
    bool clocked = false;        // started_us is the time it became the slot's current chain (the watchdog runs)
    bool ran = false;            // it was in the registers at least once
    uint8_t reruns_10969 = 0;
  };
  struct Slot {
    Entry ring[kSlotQueueDepth];
    uint32_t first = 0;      // index of the oldest entry
    uint32_t count = 0;      // entries in the ring
    uint32_t hardware = 0;   // the first `hardware` entries are in the slot's registers
    uint32_t sequence = 0;   // JOB_CHAIN_FLAG = sequence & 1
    Entry& at(uint32_t n) { return ring[(first + n) % kSlotQueueDepth]; }
  };
  struct Pending {
    ChainCompletion completions[kSlots * kSlotQueueDepth];
    uint32_t count = 0;
    bool clean_6787 = false;
    bool clean_10676 = false;
  };

  uint32_t slot_base(uint32_t slot) const;
  uint32_t choose_slot_locked(const ChainRequest& request);
  uint64_t affinity_locked(const ChainRequest& request, uint32_t slot) const;
  bool may_feed_locked(uint32_t slot) const;
  void feed_all_locked();
  void feed_locked(uint32_t slot);
  [[nodiscard]] bool start_locked(uint32_t slot, Entry& entry);
  void write_next_locked(uint32_t slot, Entry& entry);
  void complete_front_locked(uint32_t slot, ChainOutcome outcome, uint8_t code, uint64_t fault_head);
  void leave_hardware_locked(Entry& entry);
  void handle_failure_locked(uint32_t slot);
  void handle_done_locked(uint32_t slot, uint32_t js_state, bool forced);
  bool rerun_10969_locked(Entry& entry);
  uint32_t process_locked(uint32_t status);
  void update_busy_locked(uint64_t now);
  void request_reset(uint32_t reason) { __atomic_or_fetch(&reset_reasons_, reason, __ATOMIC_ACQ_REL); }
  void finish_locked();

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  IMaliMidgardAsBinder& binder_;
  IMaliMidgardCacheMaintenance* cache_;
  IMaliMidgardJobListener* listener_ = nullptr;
  kernel::Mutex lock_;
  Slot slots_[kSlots];
  Pending pending_;
  driver::FenceTimeline timelines_[kSlots];
  Identity identity_;
  Features features_;
  uint64_t available_cores_ = 0;
  uint64_t group_cores_[2] = {};   // the coherent groups' cores that are available (group 1 empty: one group in use)
  uint64_t busy_since_us_ = 0, busy_total_us_ = 0, last_activity_us_ = 0;
  uint32_t reset_reasons_ = 0;
  bool configured_ = false;
  bool running_ = false;
  bool in_reset_ = false;
  bool busy_ = false;
  bool favor_slots01_ = false;     // 8987: slots 0 and 1 get the next turn after slot 2 ran
  bool v5_ = false, xaffinity_ = false;
  bool erratum_10649_ = false, erratum_8987_ = false, erratum_8394_ = false, erratum_8408_ = false, erratum_8401_ = false;
  bool erratum_6787_ = false, erratum_10676_ = false, erratum_10817_ = false, erratum_10969_ = false, erratum_10883_ = false;
  bool erratum_3542_ = false, erratum_8316_ = false;
};

}  // namespace hardware::mali_midgard
