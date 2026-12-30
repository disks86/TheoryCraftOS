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

// The GuC submission backend of an Xe2/Xe3 device (docs/Hardware/Intel/Xe2Xe3.md 10, 15.3, 15.4; GuCHuC.md 10): every exec queue is
// one context (10.2 to 10.5) in GGTT memory, registered with the GT's GuC through IntelUc's UcSubmission; a job is written into the
// context's ring in the form of 10.6, the new tail goes into the image and the GuC is told with SCHED_CONTEXT. Completion is read
// from the context's sequence-number buffer (10.2) on the engine's user interrupt, or by polling where there is no interrupt.
//
// It is the IXe2GtClient of both GTs:
//   - record_golden_contexts (7.2 step 19, 10.4): per engine class of the GT, a context made from the bare skeleton runs the
//     default-image job (the class's context list of 16, with the explicit 3D state of workaround 14019789679 on render), a second
//     context of the class runs an empty job so that the first one is switched out and saved, and the first one's status page and
//     image (and indirect ring state page) become the class's golden image: copied into the ADS and kept for every later context of
//     the class, which then starts from it with restore inhibit cleared (10.3);
//   - create_migration (7.2 step 17, 9.8): the kernel's queue on the GT's first copy engine with the migration VM;
//   - stop_scheduling / guc_restarted / wedged (15.3, 15.4): see "Resets" below;
//   - on_guc_event / on_fast_request_failed: the submission events of GuCHuC.md 10.7 go to UcSubmission.
//
// Queues. create_queue() lays the context out and writes its image, workaround batch, sequence buffer and the first ring content
// (10.3: MI_ARB_ON_OFF and the state-cache property, then the start-of-context state of 11.2 when asked for). The context is
// registered with the GuC at its first submission (10.2) and enabled by it (10.3). A queue runs on the logical instances of its class
// named by its mask (the GuC load-balances when there are several); a queue's context starts from the class's golden image once it
// exists.
//
// Jobs. A job gets the next number of the queue's FenceTimeline, whose low 32 bits are its sequence number. The ring keeps a guard of
// kRingGuardBytes behind the oldest unfinished job (the engine may still be reading the commands that follow the last completed
// sequence-number write); a submission that does not fit returns NoSpace (EAGAIN to user space).
//
// Hangs and bans (15.4). The GuC resets an engine whose context does not preempt within its preemption timeout and reports it
// (CONTEXT_RESET_NOTIFICATION): the queue is banned. The driver's own job timeout (5 s by default) bans the queue too, and disables
// it with a 1 us preemption timeout (GuCHuC.md 10.3) so that the GuC preempts or resets it. A banned or killed queue is torn down in
// order: disabled (when it was enabled), its unfinished jobs signalled as failed once the GuC confirms the disable (or reset the
// engine itself), deregistered, and its memory released at DEREGISTER_CONTEXT_DONE. A mode change that never completes is UcSubmission's
// (5 s: ban and GT reset through IXe2SubmissionHost::request_gt_reset).
//
// Resets (15.4 steps 1 and 5, 15.3). stop_scheduling() holds new work back (it is written into the rings but not sent). After the
// GuC was reloaded, guc_restarted() drops the GuC state of every context (UcSubmission::reset_all_contexts), fails and forgets the banned
// and killed queues, and resubmits the others: a queue with unfinished jobs gets its image's ring head put back to the start of its
// oldest unfinished job, is registered again and scheduled; an idle queue is registered again at its next submission. wedged() fails
// every job of the GT, and every later submission there fails with Wedged.
//
// Threading. Every public call may come from any thread; engine_interrupt() from interrupt context (it only sets a bit and signals the
// worker). The completion work runs on a DeferredWork thread when one could be started and from poll() (and every wait) otherwise.
// Locks: the backend's mutex (the queue table), then a queue's mutex. UcSubmission is called with them held; its listener calls (CT
// receive path) touch only atomics and signal the worker, so they never wait for these locks.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/GuCHuC/IntelUcSubmission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Context.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2ContextStart.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Gt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Jobs.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Memirq.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Migrate.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Workarounds.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/Optional.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kXe2JobTimeoutUs = 5'000'000;     // 15.4: the driver's job time-out
inline constexpr uint32_t kRingGuardBytes = 256;            // kept free behind the oldest unfinished job (see above)
inline constexpr uint32_t kMaxJobDwords = 192;              // the largest job form of 10.6 with the fake watchdog fits
inline constexpr uint32_t kMinJobBytes = 64;                // no job form is shorter: bounds the jobs a ring can hold
inline constexpr uint64_t kWaitStepUs = 100;                // the polling step of waits
// Policies of a queue unless its description says otherwise: the xe interface's default time slice (1 ms) and a 640 ms preemption
// timeout (see the status file: the document gives no default).
inline constexpr uint32_t kXe2DefaultQuantumUs = 1000;
inline constexpr uint32_t kXe2DefaultPreemptTimeoutUs = 640'000;

// What the backend needs from the device and its GTs.
class IXe2SubmissionHost {
 public:
  // The GT's CT channel while its GuC runs (null otherwise), the GuC's submission interface version and the lowest GGTT address the
  // GuC reaches (its WOPCM size).
  virtual intel_uc::UcCtChannel* guc_ct(Gt gt) = 0;
  virtual intel_uc::UcVersion guc_submission_version(Gt gt) = 0;
  virtual uint64_t guc_ggtt_floor(Gt gt) = 0;
  // What the GT's context lists are built for (16); false when the GT is not set up.
  [[nodiscard]] virtual bool workaround_target(Gt gt, Xe2WaTarget* out) = 0;
  // The GT needs a full reset (15.4): run IntelXe2Gt::reset() on a worker. Any context, the CT receive path included.
  virtual void request_gt_reset(Gt gt) = 0;

 protected:
  ~IXe2SubmissionHost() = default;
};

// Told of every job the backend signals (done or failed), after its fence's timeline has been signalled: the upper layer's fences
// follow the backend's this way. Called from the completion work (the worker thread, poll() or a wait) with the queue's mutex held:
// it must not call back into the backend, and should only signal fences and wake its own worker.
class IXe2JobListener {
 public:
  virtual void job_signalled(uint64_t token, uint64_t fence, bool failed) = 0;

 protected:
  ~IXe2JobListener() = default;
};

struct Xe2SubmissionParts {
  const Xe2Identity* identity = nullptr;
  intel_uc::IUcGgtt* ggtt = nullptr;               // context memory (IntelXe2UcGgtt on the device)
  driver::ITimeSource* time = nullptr;
  allocators::IAllocator* allocator = nullptr;
  IXe2SubmissionHost* host = nullptr;
  const IntelXe2Steering* steering = nullptr;      // the default-image job reads replicated registers where it steers (6.3)
  const IntelXe2Memirq* memirq = nullptr;          // memory-based interrupts (14.6, MSI-X); null: the interrupt registers are used
  const IntelXe2Migrate* migrate[2] = {};          // the migration VM of each GT with a copy engine (9.8); may be null for a GT without
  IXe2JobListener* listener = nullptr;             // may be null; or set later with set_listener() before the first job
};

struct Xe2SubmissionConfig {
  EngineMask engines = 0;                     // the fused engines of both GTs (7.4)
  bool indirect_ring_state[2] = {};           // per GT: indirect_ring_state_usable() (10.5)
  bool thread_group_preemption[2] = {};       // per GT: mid-thread preemption fused off (7.2 step 9)
  uint16_t msix_vector = 1;                   // the vector engine contexts report on with MSI-X (14.6)
  uint64_t job_timeout_us = kXe2JobTimeoutUs;
  uint8_t migrate_table_pat_index = 3;        // the PAT index of the migration VM's root entry (9.5: the uncached index)
  bool virtual_function = false;              // workaround batch and job forms of a VF (10.4, 10.6)
};

enum class Xe2GroupRole : uint8_t { None, Primary, Secondary };

struct Xe2QueueDesc {
  Gt gt = Gt::Primary;
  EngineClass engine_class = EngineClass::Render;
  uint32_t logical_mask = 0;                  // the logical instances it may run on (0: every instance of the class on the GT)
  uint32_t ring_bytes = kRingDefaultBytes;
  bool has_vm = false;
  uint64_t root_table_entry = 0;              // the VM's root as a table entry (9.3)
  bool asid_valid = false;
  uint32_t asid = 0;
  intel_uc::UcContextPolicies policies{kXe2DefaultQuantumUs, kXe2DefaultPreemptTimeoutUs, intel_uc::UcPriority::Normal, false, 0};
  bool disable_state_cache_perf_fix = false;  // 10.3: the exec-queue property
  bool run_alone = false;
  bool protected_content = false;
  bool context_start = false;                 // emit the start-of-context state of 11.2 into the first ring content
  bool long_running = false;                  // a long-running VM's queue: its jobs may run for ever, so the job timeout does not apply
  ContextStartParams start;
  // Parallel queues (1.5, 13; GuCHuC.md 10.4): `width` contexts (2 to 10, video decode and enhancement only) placed on consecutive
  // logical instances: each set bit k of the mask is a placement of the parent, and child i then runs on instance k + i.
  uint16_t width = 1;
  // Multi-queue groups (10.8, GuCHuC.md 10.8; copy and compute on 35.10 and 35.11): a primary makes a group; a secondary joins the
  // group of the primary named by `group_primary` (same GT, class, engines and VM).
  Xe2GroupRole group = Xe2GroupRole::None;
  uint64_t group_primary = 0;
  uint8_t group_priority = 1;                 // descriptor bits 10:9: 0 low, 1 normal, 2 high
};

struct Xe2SubmitJob {
  uint64_t batch_address = 0;
  bool batch_ppgtt = true;                    // the batch is in the queue's VM (false: in the GGTT; kernel queues only)
  bool invalidate_tlb = false;                // the VM's mappings changed since the queue last ran
  bool user_fence = false;
  uint64_t fence_address = 0;                 // per-process, 8-byte aligned
  uint64_t fence_value = 0;
  // A parallel queue: every context's batch, the parent's first (`width` addresses; batch_address is then unused).
  ArrayView<const uint64_t> parallel_batches;
};

enum class Xe2SubmitStatus : uint8_t {
  Ok,
  BadArgument,    // a description or job the hardware cannot take (no such engine, a ring size, an unaligned fence)
  NoQueue,        // unknown token
  OutOfMemory,
  NoSpace,        // the ring is full: try again once jobs have finished
  Banned,         // the queue was banned (hang, error, timeout): recreate it
  Killed,         // the queue was destroyed
  Wedged,         // the GT's reset failed: nothing runs until the device is recovered
  NotReady,       // the GT's GuC has not been loaded yet
  Transport,      // the GuC refused or did not take the message
};
const char* submit_status_name(Xe2SubmitStatus status);

enum class Xe2BanCause : uint8_t {
  None,
  ContextReset,        // the GuC reset the engine for this context (hang)
  CatError,            // unrecoverable page fault
  UncorrectableError,
  MultiQueueError,
  ModeChangeTimeout,   // 5 s without a mode-change completion (GT reset follows)
  GroupSyncTimeout,
  GroupGone,           // a secondary queue whose group's primary was banned or destroyed
  JobTimeout,          // the driver's job timeout
  Killed,              // destroyed by its owner
  Wedged,              // the GT is wedged
  Lost,                // it could not be registered again after a GT reset
};
const char* ban_cause_name(Xe2BanCause cause);

struct Xe2QueueState {
  uint32_t pending = 0;          // jobs submitted and not yet signalled
  uint64_t last_fence = 0;       // the last fence handed out
  uint64_t completed = 0;        // the last fence signalled
  bool banned = false;           // banned or killed: submissions fail
  bool reset = false;            // it was running when its GT was reset
  Xe2BanCause cause = Xe2BanCause::None;
  uint32_t guc_id = intel_uc::kUcGucIdInvalid;
};

struct Xe2SubmissionCounters {
  uint64_t jobs = 0, completed = 0, failed = 0, timeouts = 0, bans = 0, resubmitted = 0, gt_resets_requested = 0;
  uint64_t unattributed_cat_errors = 0, golden_images = 0, queues_released = 0, wq_items = 0, group_syncs = 0;
};

class IntelXe2Submission final : public IXe2GtClient {
 public:
  IntelXe2Submission(const Xe2SubmissionParts& parts, const Xe2SubmissionConfig& config);
  ~IntelXe2Submission();
  IntelXe2Submission(const IntelXe2Submission&) = delete;
  IntelXe2Submission& operator=(const IntelXe2Submission&) = delete;

  // Starts the completion thread (false: there is none, and the work runs from poll() and the waits).
  [[nodiscard]] bool start_worker();
  // What a GT has, once its fuses are read (7.4) and its GuC's interface version is known (10.5): replaces the GT's part of
  // config.engines and its two per-GT flags. For the owner that builds the backend before every GT is probed (IntelXe2Stack); called
  // before the GT's first queue exists (its golden recording), so no queue was built from the old values.
  void set_gt_config(Gt gt, EngineMask gt_engines, bool indirect_ring_state, bool thread_group_preemption);

  [[nodiscard]] Xe2SubmitStatus create_queue(const Xe2QueueDesc& desc, uint64_t* token);
  // A kernel queue (kernel priority; its jobs may run batches from the GGTT, Xe2SubmitJob::batch_ppgtt false): one context, no
  // group, no parallel width. For the driver's own batches on an engine (13.2.3 step 7: the OA configuration).
  [[nodiscard]] Xe2SubmitStatus create_kernel_queue(const Xe2QueueDesc& desc, uint64_t* token);
  [[nodiscard]] Xe2SubmitStatus submit(uint64_t token, const Xe2SubmitJob& job, uint64_t* fence);
  // A kernel migration job (9.8, 10.6) on the GT's migration queue.
  [[nodiscard]] Xe2SubmitStatus submit_migration(Gt gt, const Xe2MigrationJob& job, uint64_t* fence);
  // The token of the GT's migration queue (0: none), as IXe2JobListener names its jobs.
  uint64_t migration_token(Gt gt);
  // The listener of every job's end (null: none). Before the first job is submitted.
  void set_listener(IXe2JobListener* listener) { __atomic_store_n(&parts_.listener, listener, __ATOMIC_RELEASE); }
  // Waits for `fence` of the queue (polling while it waits). TimedOut also for an unknown token.
  [[nodiscard]] driver::FenceStatus wait(uint64_t token, uint64_t fence, uint64_t timeout_us);
  [[nodiscard]] driver::FenceStatus wait_migration(Gt gt, uint64_t fence, uint64_t timeout_us);
  // Destroys the queue: running work is preempted, its unfinished jobs fail, and its memory goes once the GuC has let it go. The token
  // is invalid at once.
  void kill_queue(uint64_t token);
  [[nodiscard]] bool queue_state(uint64_t token, Xe2QueueState* out);
  // 10.5: changes policies of a queue (sent at once when it is registered, at registration otherwise).
  [[nodiscard]] Xe2SubmitStatus set_policies(uint64_t token, const intel_uc::UcContextPolicies& policies, uint8_t which);
  // 10.3, 10.8: the multi-queue priority of a group member (descriptor bits 10:9, 0 to 2). A secondary's new descriptor goes to the
  // group page with a sync when it is in the page; a registered primary cannot be changed (BadArgument: GuCHuC.md 10.8 updates only
  // secondary positions, see the status file).
  [[nodiscard]] Xe2SubmitStatus set_group_priority(uint64_t token, uint8_t priority);

  // An engine interrupt (IXe2InterruptSink::engine_interrupt or the memory-based pages). Interrupt context.
  void engine_interrupt(EngineId engine, uint16_t bits);
  // Runs the completion, timeout and teardown work in the caller (and reads the CT channels of GTs whose GuC runs).
  void poll();

  // The class's golden image (status page and image, 10.4) once recorded; empty before.
  ConstByteView golden_image(Gt gt, EngineClass engine_class) const;
  bool is_wedged(Gt gt) const { return __atomic_load_n(&gts_[index(gt)].wedged, __ATOMIC_ACQUIRE); }
  uint32_t queue_count();
  Xe2SubmissionCounters counters() const;
  // The GT's UcSubmission (null before the GuC's first load).
  intel_uc::UcSubmission* guc_submission(Gt gt) { return gts_[index(gt)].submission.has_value() ? &*gts_[index(gt)].submission : nullptr; }

  // IXe2GtClient
  [[nodiscard]] bool record_golden_contexts(Gt gt, intel_uc::UcAds& ads) override;
  [[nodiscard]] bool create_migration(Gt gt) override;
  void destroy_migration(Gt gt) override;
  void stop_scheduling(Gt gt) override;
  void guc_restarted(Gt gt) override;
  void wedged(Gt gt) override;
  bool on_guc_event(Gt gt, uint16_t action, uint32_t data0, ArrayView<const uint32_t> payload) override;
  bool on_fast_request_failed(Gt gt, uint16_t fence, uint16_t action, uint16_t error, uint16_t hint) override;

 private:
  struct Queue;
  struct PendingJob {
    uint64_t fence = 0;
    uint64_t submitted_us = 0;
    uint32_t ring_start = 0;     // bytes
    uint32_t ring_end = 0;
  };
  // The listener of one GT's UcSubmission.
  class GtListener final : public intel_uc::IUcSubmissionListener {
   public:
    IntelXe2Submission* owner = nullptr;
    Gt gt = Gt::Primary;
    void on_mode_done(intel_uc::UcGucContext& context, bool enabled) override;
    void on_deregistered(intel_uc::UcGucContext& context) override;
    void on_banned(intel_uc::UcGucContext& context, intel_uc::UcBanReason reason) override;
    void on_unattributed_cat_error(uint32_t error_type) override;
    void on_gt_reset(intel_uc::UcGtResetReason reason, uint32_t a, uint32_t b, uint32_t c) override;
    void on_group_synced(intel_uc::UcGucContext& primary) override;
  };
  struct GtState {
    // Made under mutex_ by ensure_submission(); paths that run without mutex_ (the worker's process() and poll(), the GuC's
    // events, kick and teardown under a queue's lock) test `ready`, never `submission.has_value()`: an object whose init failed is
    // emplaced and reset again under mutex_ and must not be seen.
    Optional<intel_uc::UcSubmission> submission;
    GtListener listener;
    bool ready = false;          // atomic: `submission` holds an initialised UcSubmission
    bool stopped = true;         // atomic: no GuC yet, or between stop_scheduling() and guc_restarted()
    bool wedged = false;         // atomic
    uint32_t irq_pending = 0;    // atomic: an engine of the GT interrupted
    Optional<ByteBuffer> golden[6];   // by hardware class
    uint64_t migration = 0;      // the migration queue's token (0: none)
  };

  static uint32_t index(Gt gt) { return gt == Gt::Media ? 1u : 0u; }
  static bool ready(const GtState& g) { return __atomic_load_n(&g.ready, __ATOMIC_ACQUIRE); }
  static bool stopped(const GtState& g) { return __atomic_load_n(&g.stopped, __ATOMIC_ACQUIRE); }
  EngineMask fused_engines() const { return __atomic_load_n(&config_.engines, __ATOMIC_ACQUIRE); }
  static void work_routine(void* context);
  void process();
  [[nodiscard]] Xe2SubmitStatus ensure_submission(Gt gt);
  [[nodiscard]] Xe2SubmitStatus make_queue(const Xe2QueueDesc& desc, bool kernel, SharedPointer<Queue>* out);
  [[nodiscard]] Xe2SubmitStatus insert_queue(const SharedPointer<Queue>& queue, uint64_t* token);
  SharedPointer<Queue> find_queue(uint64_t token);
  // One context buffer of a queue (10.2 to 10.4): the image (from the class's golden image when there is one), the workaround batch
  // and the first ring content; `*tail` is the ring's tail after it.
  [[nodiscard]] Xe2SubmitStatus build_lrc(const Xe2QueueDesc& desc, EngineId engine_id, const Xe2ContextLayout& layout,
                                          intel_uc::UcGgttAllocation& lrc, intel_uc::UcSharedDwords* ring, intel_uc::UcSharedDwords* image,
                                          intel_uc::UcSharedDwords* indirect, uint32_t* tail);
  // A new secondary takes a position in its primary's group.
  [[nodiscard]] Xe2SubmitStatus join_group(const SharedPointer<Queue>& queue, const SharedPointer<Queue>& primary);
  [[nodiscard]] Xe2SubmitStatus register_locked(Queue& q);
  // With the queue's mutex held.
  [[nodiscard]] Xe2SubmitStatus submit_locked(Queue& q, const Xe2Job* job, const Xe2MigrationJob* migration,
                                              ArrayView<const uint64_t> batches, uint64_t* fence);
  [[nodiscard]] Xe2SubmitStatus write_ring_locked(Queue& q, ArrayView<const uint32_t> dwords);
  [[nodiscard]] Xe2SubmitStatus kick_locked(Queue& q);
  // A secondary: its primary is registered and its own entry is in the group page (with the secondary's and the primary's mutexes).
  [[nodiscard]] Xe2SubmitStatus group_ready_locked(Queue& q, Queue& primary);
  [[nodiscard]] bool advance_secondary_teardown_locked(const SharedPointer<Queue>& queue);
  void retire_locked(Queue& q);
  void check_timeout_locked(Queue& q, uint64_t now);
  void begin_teardown_locked(Queue& q, Xe2BanCause cause);
  void fail_jobs_locked(Queue& q);
  void notify_listener(const Queue& q, uint64_t fence, bool failed);
  // Advances a dying queue; true when its memory may go now.
  [[nodiscard]] bool advance_teardown_locked(Queue& q);
  void release_queue_memory(Queue& q);
  void set_tail_locked(Queue& q);
  void set_head_locked(Queue& q, uint32_t head);
  [[nodiscard]] driver::FenceStatus wait_queue(const SharedPointer<Queue>& queue, uint64_t fence, uint64_t timeout_us);
  [[nodiscard]] bool record_class(Gt gt, EngineClass engine_class, EngineId first, intel_uc::UcAds& ads);
  uint32_t class_logical_mask(Gt gt, EngineClass engine_class) const;
  EngineId logical_engine(Gt gt, EngineClass engine_class, uint32_t logical) const;
  void count(uint64_t Xe2SubmissionCounters::*field, uint64_t n = 1);

  Xe2SubmissionParts parts_;
  Xe2SubmissionConfig config_;
  const Xe2Identity& identity_;
  allocators::IAllocator& allocator_;
  driver::ITimeSource& time_;
  GtState gts_[2];
  kernel::Mutex mutex_;           // the queue table, token numbering
  kernel::Mutex process_mutex_;   // one process() at a time
  Dictionary<uint64_t, SharedPointer<Queue>> queues_;
  uint64_t next_token_ = 1;
  driver::DeferredWork worker_;
  bool worker_started_ = false;
  Xe2SubmissionCounters counters_;   // atomics
};

}  // namespace hardware::intel_xe2
