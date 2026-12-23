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

// The host-side scheduler of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 10.5, 10.6, 10.7, 10.8 steps 2..5, 15.3, 15.4 steps 1 and 7):
//
//   - groups (one VM, 1..stream_num queues, core masks, a priority LOW..REALTIME) kept in per-priority run lists and idle lists while they are not
//     resident, and in CSG slots while they are;
//   - submit(): the kernel sequence of 10.8 copied into the queue's ring, the pointer page updated, the doorbell rung for a resident group or a tick
//     asked for (at once for REALTIME, a free slot or a resident group that may be idle; else at the end of the 10 ms period);
//   - tick(): the seven steps of 10.6 (STATUS_UPDATE of the resident slots, the early-tick rule, the priority-ordered picking with rotation inside a
//     priority and the user-AS limit, the idle fill, phase 1 (suspend / terminate / priority change), phase 2 (bind and START / RESUME with the
//     CSG priorities 15, 14, ... in pick order), the idle report and the re-arming of the 10 ms tick);
//   - the JOB IRQ events of 10.7 as an IMaliCsfEventSink: completed jobs on SYNC_UPDATE and the sync-wait re-evaluation of evicted groups, fatal and
//     faulting queues, the progress timeout, the OOM work, the idle events;
//   - the 5 s job timeout of each queue (running only while the group is resident and the queue has jobs, restarted when a job completes);
//   - fences: one FenceTimeline per queue, signalled in order when the sync object's seqno reaches the job (failed when its status is non-zero or
//     the job was failed); a terminated group's jobs fail with EINVAL (fatal queue), ETIMEDOUT (timed-out group) or ECANCELED, and its sync objects
//     get status ~0 and the last seqno issued;
//   - suspend_all() / resume_all(): 15.2 step 2 and 15.4 steps 1 and 7 (the timed-out and innocent flags of groups caught in a hang).
//
// The scheduler does not run by itself: the device calls handle_job_irq() from its JOB IRQ work and poll() from that work and from its timer, and
// sleeps until next_deadline_us().
//
// Unit decisions:
//   - Phase 1 of a tick issues its requests as up to three batches (TERMINATE, then SUSPEND with its fallbacks and flush, then the ENDPOINT_CONFIG
//     priority changes) instead of one: the firmware sees the same requests, and the suspend fallbacks of 10.5 stay in one place
//     (MaliCsfCsgSlots::suspend).
//   - A job is failed (EINVAL) when its sync object's status is non-zero at completion (10.8 step 5, the error propagated by SYNC_ADD64), or when a
//     FAULT reported the CS's extract pointer inside its ring range (10.7).
//   - The job timeout pauses while a group is not resident, so it can only expire for a resident group; the document's "terminated directly" case
//     (a group that left its slot between the expiry and its handling) cannot arise under the scheduler's one lock.
//   - A group whose bind is refused or whose AS cannot be had is left in its run list for the next tick, except a bind refused as InvalidArgument
//     (its queues are inconsistent), which terminates it.
//   - At most kMaxGroups groups and kMaxJobsPerQueue jobs in flight per queue (Busy beyond).
//
// Locking: one kernel::Mutex. Lock order: the scheduler, then whatever the host takes (the AS pool, the VM, the MMU). Not for an interrupt routine.
// wait() looks the queue's timeline up under the lock and waits without it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfCsg.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRing.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_csf {

// Group priorities (17: LOW 0, MEDIUM 1, HIGH 2, REALTIME 3).
enum class GroupPriority : uint8_t { Low = 0, Medium = 1, High = 2, Realtime = 3 };
inline constexpr uint32_t kGroupPriorities = 4;

inline constexpr uint64_t kTickPeriodUs = 10'000;        // 10.6
inline constexpr uint64_t kJobTimeoutUs = 5'000'000;     // 10.6, 15.3
inline constexpr uint32_t kMaxGroups = 512;
inline constexpr uint32_t kMaxJobsPerQueue = 1024;

// Why a job failed: the Linux errno values panthor reports through the job's fence (10.5).
enum class JobError : uint8_t { None = 0, Invalid = 22, TimedOut = 110, Canceled = 125 };
const char* job_error_name(JobError error);

// GROUP_GET_STATE state bits (17).
inline constexpr uint32_t kGroupStateTimedOut = 1u << 0, kGroupStateFatalFault = 1u << 1, kGroupStateInnocent = 1u << 2;

// One queue of a group being created. The memory stays the caller's and must outlive the group (destroy_group()).
struct SchedulerQueue {
  uint32_t priority = 0;                        // CS priority 0..15
  ByteView ring;                                // the host's view of the ring buffer: a power of two, 64 bytes..64 KiB (17: 4 KiB..64 KiB from user space)
  uint64_t ring_va = 0;                         // its GPU VA in the group's VM
  driver::IRegisterSpace* pointers = nullptr;   // the 8 KiB ring pointer page (10.2)
  uint64_t pointers_va = 0;                     // its MCU VA (4 KiB aligned)
  ByteView sync;                                // the host's view of the queue's 64-bit sync object (16 bytes)
  uint64_t sync_va = 0;                         // its GPU VA in the group's VM (8-byte aligned)
};

struct SchedulerGroup {
  uint32_t vm = 0;                              // the host's name of the group's VM (acquire_as, read_sync_seqno, tiler_oom)
  GroupPriority priority = GroupPriority::Low;
  uint64_t allow_compute = 0, allow_fragment = 0;
  uint32_t allow_other = 0;
  uint32_t max_compute = 0, max_fragment = 0, max_tiler = 0;
  uint64_t suspend_buf = 0, protm_suspend_buf = 0;   // MCU VAs of the suspend buffers (10.5), 0 if none
  ArrayView<const SchedulerQueue> queues;       // queue j runs on CS j
};

struct SubmitRequest {
  uint64_t stream_addr = 0;
  uint32_t stream_size = 0;                     // 0 with address 0: only orders (completes with the queue's previous job)
  uint32_t latest_flush = 0;
  uint32_t profile = 0;                         // kProfile* bits (10.8)
  uint64_t profile_slot = 0;
};

struct SubmitResult {
  uint64_t fence = 0;                           // wait(group, queue, fence)
  uint64_t seqno = 0;                           // the sync object's seqno at completion
};

// What the scheduler needs of the device. Called under the scheduler's lock.
class IMaliCsfSchedulerHost {
 public:
  // MaliCsfAsPool::acquire / release for the group's VM (9.2). Busy: no AS free.
  [[nodiscard]] virtual Status acquire_as(uint32_t vm, uint32_t* as) = 0;
  virtual void release_as(uint32_t vm) = 0;
  // The VM has an unhandled MMU fault (9.5): the group's queues become fatal at the next tick.
  virtual bool vm_faulty(uint32_t vm) = 0;
  // GPU_CMD 0x1104, L2 and LSC clean (10.5, after the suspends).
  [[nodiscard]] virtual Status flush_caches() = 0;
  // The seqno of a sync object at GPU VA `va` of the VM (10.6 re-evaluation): 64-bit (wide) or 32-bit. False when it cannot be read.
  [[nodiscard]] virtual bool read_sync_seqno(uint32_t vm, uint64_t va, bool wide, uint64_t* seqno) = 0;
  // The OOM work of 10.10 (handle_tiler_oom with the VM's heap pool). Ok or Lost: done; anything else: the queue is fatal.
  [[nodiscard]] virtual Status tiler_oom(MaliCsfCsgSlots& slots, uint32_t vm, uint32_t slot, uint32_t cs) = 0;
  // 15.3 / 15.4: a full reset is needed (the device runs it outside the scheduler's lock, with suspend_all() and resume_all()).
  virtual void request_reset() = 0;
  // 10.6 step 7: every picked group is idle (DVFS idle, the runtime-PM reference may be dropped), or some group is busy.
  virtual void report_idle(bool idle) = 0;

 protected:
  constexpr IMaliCsfSchedulerHost() = default;
  ~IMaliCsfSchedulerHost() = default;
};

struct SchedulerCounters {
  uint32_t ticks = 0, early_ticks = 0;
  uint32_t starts = 0, resumes = 0, suspends = 0, terminations = 0, priority_changes = 0;
  uint32_t completed = 0, failed = 0, timeouts = 0, progress_timeouts = 0, faults = 0, fatals = 0, ooms = 0, protm_pending = 0;
  uint32_t resets_requested = 0, sync_reevaluations = 0;
};

class MaliCsfScheduler final : private IMaliCsfEventSink {
 public:
  // `slots` is the CSG slot state of the booted firmware, `encoding` resolved for the GPU (RingEncoding::resolve), `user_ases` = user_as_count().
  MaliCsfScheduler(allocators::IAllocator& allocator, MaliCsfCsgSlots& slots, const InterfaceLayout& layout, const RingEncoding& encoding,
                   IMaliCsfSchedulerHost& host, driver::ITimeSource& time, uint32_t user_ases);
  ~MaliCsfScheduler();
  MaliCsfScheduler(const MaliCsfScheduler&) = delete;
  MaliCsfScheduler& operator=(const MaliCsfScheduler&) = delete;

  // A new group, not resident until a tick picks it. InvalidArgument: a rule broken (no queue, more than stream_num, a ring that is not a power of
  // two in 64 bytes..64 KiB, a sync object shorter than 16 bytes or misaligned, a priority above 15, a missing pointer page, max cores above the
  // fields); Busy: kMaxGroups groups exist; OutOfMemory.
  [[nodiscard]] Status create_group(const SchedulerGroup& group, uint32_t* handle);
  // Terminates the group if it is resident, fails its jobs (ECANCELED unless fatal or timed out) and forgets it. NotFound for an unknown handle.
  [[nodiscard]] Status destroy_group(uint32_t handle);
  // 10.8 steps 1..4. InvalidArgument (check_submit, a bad queue), NotFound, Lost (the group can no longer run), Busy (no room in the ring, or
  // kMaxJobsPerQueue jobs in flight: retry after completions).
  [[nodiscard]] Status submit(uint32_t handle, uint32_t queue, const SubmitRequest& request, SubmitResult* result);
  // Waits for a job's fence (without the scheduler's lock). NotFound: no such group or queue.
  [[nodiscard]] Status wait(uint32_t handle, uint32_t queue, uint64_t fence, uint64_t timeout_us, driver::FenceStatus* status);
  // The queue's fence timeline (shared: it outlives the group for whoever holds it, as a syncobj does). Null for an unknown group or queue.
  SharedPointer<driver::FenceTimeline> timeline(uint32_t handle, uint32_t queue);
  // Why job `fence` failed (None: it did not, or it is older than the last 32 failures of the queue).
  [[nodiscard]] JobError job_error(uint32_t handle, uint32_t queue, uint64_t fence);
  // GROUP_GET_STATE (17): kGroupState* bits and the fatal queues. NotFound for an unknown handle.
  [[nodiscard]] Status group_state(uint32_t handle, uint32_t* state, uint32_t* fatal_queues);

  // The JOB IRQ bits the interrupt routine read and cleared (10.7), then the work they ask for.
  void handle_job_irq(uint32_t status);
  // Runs what is due: an early tick asked for by an event or a submit, the 10 ms tick, the job timeouts.
  void poll();
  // When poll() has something to do next (0: nothing scheduled).
  uint64_t next_deadline_us();
  // A tick now (after a resume, and for tests).
  void tick();

  // 15.2 step 2 and 15.4 step 1: the tick stopped, every resident group suspended (TERMINATE for slots that do not answer; those groups are timed
  // out and, if they could otherwise still run, innocent), the flush, every group unbound. Ok, or the first failure (the caller schedules a reset).
  [[nodiscard]] Status suspend_all();
  // 15.2 step 6 and 15.4 step 7: after the firmware was restarted (`slots` forgotten by the caller with reset_all() when it was a reset), groups
  // that cannot run are terminated and the others go back to the run lists; the tick runs again at once.
  void resume_all();
  // 15.4 (the firmware could not be restarted: the device is unusable): the scheduler stops for good, every slot is forgotten without asking the
  // firmware, and every group is terminated (its jobs fail with ECANCELED, or ETIMEDOUT / EINVAL as it was marked; its sync objects get status ~0).
  void abandon_all();
  bool stopped() { return stopped_; }

  // For tests and the status text.
  SchedulerCounters counters();
  int32_t slot_of(uint32_t handle);           // -1: not resident (or unknown)
  uint32_t resident_count();
  bool runnable(uint32_t handle);             // in a run list
  bool idle_listed(uint32_t handle);          // in an idle list
  uint64_t queue_timeout_left_us(uint32_t handle, uint32_t queue);

 private:
  struct Job {
    uint64_t fence = 0, seqno = 0;
    uint64_t ring_start = 0, ring_end = 0;      // monotonic byte offsets of its sequence in the ring
    JobError error = JobError::None;
  };
  struct FailedJob {
    uint64_t fence = 0;
    JobError error = JobError::None;
  };
  struct Queue {
    explicit Queue(allocators::IAllocator& allocator) : jobs(allocator) {}
    SchedulerQueue desc;
    SharedPointer<driver::FenceTimeline> timeline;
    List<Job> jobs;                              // in flight, oldest first
    uint64_t insert = 0, last_seqno = 0;
    // The job timeout (10.6).
    bool timer_running = false;
    uint64_t timer_since = 0, timer_left = kJobTimeoutUs;
    // The sync wait saved at the last suspend (10.5).
    bool sync_blocked = false;
    CsWait wait;
    FailedJob failures[driver::FenceTimeline::kRememberedFailures];
    uint32_t failure_next = 0;
  };
  enum class Where : uint8_t { None, Run, Idle, Resident };
  struct Group {
    uint32_t handle = 0;
    SchedulerGroup desc;                          // (desc.queues is not used after creation)
    uint32_t queue_count = 0;
    UniquePointer<Queue> queues[kMaxCsSlots];
    Where where = Where::None;
    int32_t slot = -1;
    bool has_saved_state = false;                 // suspended at least once: RESUME instead of START
    bool timed_out = false, innocent = false, terminated = false;
    uint32_t fatal_queues = 0;
    bool idle = false;
  };

  // IMaliCsfEventSink (10.7), called inside slots_.handle_job_irq().
  void global_idle() override;
  void group_idle(uint32_t slot) override;
  void progress_timeout(uint32_t slot, uint32_t endpoint) override;
  void sync_update(uint32_t slot) override;
  void queue_fatal(uint32_t slot, uint32_t cs, const CsException& fatal) override;
  void queue_fault(uint32_t slot, uint32_t cs, const CsException& fault) override;
  void tiler_oom(uint32_t slot, uint32_t cs) override;
  void protm_pending(uint32_t slot, uint32_t cs) override;

  static Status flush_thunk(void* context);
  Group* find(uint32_t handle);
  Group* resident_group(uint32_t slot) { return slot < kMaxResidentSlots ? resident_[slot] : nullptr; }
  static bool can_run(const Group& g) { return !g.terminated && !g.timed_out && g.fatal_queues == 0; }
  bool queue_runnable(const Queue& q) const;
  bool group_has_work(const Group& g) const;

  // Lists.
  void unlist(Group& g);
  void place(Group& g);                           // into its run or idle list (tail), from its state
  List<Group*>& list_of(Where where, GroupPriority priority);

  // Jobs.
  void check_completions(Group& g);
  void complete_job(Queue& q, const Job& job, bool failed, JobError error);
  void remember_failure(Queue& q, uint64_t fence, JobError error);
  JobError termination_error(const Group& g, uint32_t queue) const;
  void fail_all_jobs(Group& g);
  void terminate_group(Group& g);                 // not resident: its jobs failed, its state terminated

  // Timers.
  void timer_resume(Group& g, Queue& q, uint64_t now);
  void timer_pause(Queue& q, uint64_t now);
  void timer_restart(Group& g, Queue& q, uint64_t now);
  void check_timeouts(uint64_t now);

  // The tick.
  void tick_locked();
  void reevaluate_sync_waits();
  void unbind_slot(Group& g);
  void evict(uint32_t suspend_mask, uint32_t terminate_mask);
  [[nodiscard]] bool bind_group(Group& g, uint32_t slot, uint32_t csg_priority);
  void ask_reset();
  void handle_pending();

  allocators::IAllocator& allocator_;
  MaliCsfCsgSlots& slots_;
  const RingEncoding& encoding_;
  IMaliCsfSchedulerHost& host_;
  driver::ITimeSource& time_;
  uint32_t user_ases_;
  uint32_t reg_count_;

  kernel::Mutex mutex_;
  Hive<Group> groups_;
  Group* table_[kMaxGroups] = {};
  Group* resident_[kMaxResidentSlots] = {};
  List<Group*> run_[kGroupPriorities];
  List<Group*> idle_[kGroupPriorities];
  bool stopped_ = false;
  bool tick_now_ = false;
  bool reset_asked_ = false;
  uint64_t next_tick_at_ = 0;                     // 0: no periodic tick armed
  uint64_t last_tick_at_ = 0;                     // a tick within kTickPeriodUs of the last one is early (10.6 step 2)
  bool ticked_ = false;
  // Work the events asked for (10.7), done after slots_.handle_job_irq() returns.
  uint32_t sync_slots_ = 0;
  uint32_t oom_[kMaxResidentSlots] = {};
  bool reevaluate_ = false;
  SchedulerCounters counters_;
};

}  // namespace hardware::mali_csf
