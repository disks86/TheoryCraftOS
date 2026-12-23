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

// The job scheduler of one kernel ring (docs/Hardware/AMD/AmdgpuCore.md 10.6, 15.2, 15.4): submission contexts queue jobs on entities
// (one per context and ring, with a priority), the scheduler emits them to the ring in priority order with at most `hw_submissions`
// in flight, retires them as the ring's fences signal, and runs the time-out handler when the oldest job in flight has made no
// progress for the job time-out of the ring's type. The handler walks the recovery ladder (AmdCoreRecovery); the recovery calls back
// into the scheduler: stop(), mark_guilty() (the context's karma; past the hang limit the context is guilty and its jobs are
// cancelled), restart() with the innocent jobs resubmitted, or kill() when the device is lost.
//
// Every job finishes exactly once, in the order of its entity, through its entity's FenceTimeline (failed for any error) and
// ISchedulerRing::finished() with the error: 0, ECANCELED (guilty context or VRAM lost: the job was emitted without its IBs),
// ENODATA (stopped by soft recovery), ETIME (its queue was reset), ESRCH (its entity was destroyed before it ran) or ENODEV (the
// device was lost).
//
// A queued job whose dependency is another piece of work's AmdCoreFence (a job of another ring, a sync object) registers a callback on
// that fence: when it signals, ISchedulerWake::wake() tells the scheduler's owner to call run(), so the job does not wait for an
// unrelated completion or the poll. (A dependency on a FenceTimeline has no callback; it is seen at the next run().)
//
// Locking: one kernel::Mutex guards the scheduler; every public call takes it, so pushes, run(), check_timeout() and the recovery
// hooks may come from any thread (not from an interrupt handler: the completion interrupt wakes the scheduler thread, which calls
// run()). ISchedulerRing is called with the lock held and must not call back into the scheduler; ISchedulerTimeout is called without
// it.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRing.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Hive.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

namespace sched_err {
inline constexpr int kEsrch = -3, kEnomem = -12, kEacces = -13, kEnodev = -19, kEinval = -22, kEnodata = -61, kEtime = -62,
                     kEcanceled = -125;
}  // namespace sched_err

// Run queues, highest first.
enum class SchedPriority : uint8_t { kKernel = 0, kHigh = 1, kNormal = 2, kLow = 3 };
inline constexpr uint32_t kSchedPriorities = 4;
// Within one priority: the entity whose next job was pushed first (FIFO, the default) or the entities in turn (round robin).
enum class SchedPolicy : uint8_t { kFifo, kRoundRobin };

// AMDGPU_CTX_PRIORITY_* (17.1 CTX and SCHED) as a run queue: UNSET and NORMAL normal, VERY_LOW and LOW low, HIGH and VERY_HIGH high.
// Absent for any other value (EINVAL).
[[nodiscard]] Optional<SchedPriority> sched_priority_of_ctx(int32_t ctx_priority);
// A priority above NORMAL needs CAP_SYS_NICE or the DRM master: 0, kEacces, or kEinval for a value that is not a priority.
[[nodiscard]] int sched_check_ctx_priority(int32_t ctx_priority, bool privileged);

// The state a submission context shares between its entities on every ring (the CTX reset query of 17.1 reads it). Atomics only.
class SchedContext {
 public:
  // `vram_lost_counter`: the device's counter when the context was created (15.4). Kernel contexts are never blamed.
  SchedContext(uint32_t vram_lost_counter, bool kernel) : vram_lost_(vram_lost_counter), kernel_(kernel) {}
  bool guilty() const { return __atomic_load_n(&guilty_, __ATOMIC_ACQUIRE) != 0; }
  uint32_t karma() const { return __atomic_load_n(&karma_, __ATOMIC_ACQUIRE); }
  uint32_t vram_lost_counter() const { return vram_lost_; }
  bool kernel() const { return kernel_; }

 private:
  friend class AmdCoreScheduler;
  uint32_t guilty_ = 0, karma_ = 0;
  uint32_t vram_lost_;
  bool kernel_;
};

// A job waits until each of these has finished (done or failed: a failed dependency does not cancel the job): a number on a
// timeline that outlives the job, or a shared fence (a job of another context or device, a sync object's fence), held until the
// job leaves the scheduler.
struct SchedDependency {
  const driver::FenceTimeline* timeline = nullptr;
  uint64_t value = 0;
  AmdFenceRef fence;   // used when `timeline` is null
};

// The ring as the scheduler drives it. Called with the scheduler's lock held: must not call back into the scheduler.
class ISchedulerRing {
 public:
  // Writes the job's frame (10.4) and returns the ring's fence sequence number for it; absent when the ring has no room or no free
  // fence slot now (the job stays queued and is tried again on the next run()). `cancelled`: the frame carries the fence only, no IBs.
  [[nodiscard]] virtual Optional<uint64_t> emit(uint64_t job, bool cancelled) = 0;
  // The ring's last signalled sequence number after reading its fence slot (AmdCoreFences::process()).
  virtual uint64_t signalled() = 0;
  // After a reset, before the jobs in flight are emitted again: every emitted sequence number is completed as failed
  // (AmdCoreFences::force_completion()), so the ring starts empty.
  virtual void force_completion() = 0;
  // The device's VRAM-lost counter now (15.4).
  virtual uint32_t vram_lost_counter() = 0;
  // The job left the scheduler with `error` (0 or a negative errno): its IBs and buffers may be released.
  virtual void finished(uint64_t job, int error) = 0;

 protected:
  constexpr ISchedulerRing() = default;
  ~ISchedulerRing() = default;
};

class AmdCoreScheduler;
struct SchedJob;

// Told that a fence a queued job waits for has signalled: the owner should call run() soon (from its scheduler thread). Called from
// the signalling thread with that fence's lock held, and perhaps with another scheduler's lock held: it must not call into any
// scheduler or fence, and must not block.
class ISchedulerWake {
 public:
  virtual void wake(AmdCoreScheduler& scheduler) = 0;

 protected:
  constexpr ISchedulerWake() = default;
  ~ISchedulerWake() = default;
};

// The callback a queued job registers on the fence it waits for.
class SchedDependencyWaiter final : public AmdFenceCallback {
 public:
  void fence_signaled(int error) override;

 private:
  friend class AmdCoreScheduler;
  AmdCoreScheduler* scheduler_ = nullptr;
  AmdCoreFence* watched_ = nullptr;   // the fence it was registered with (kept alive by the job's dependency list)
};

// One context's queue on one ring. Opaque to callers: they hold the pointer create_entity() returned.
class SchedEntity {
 public:
  SchedEntity(uint32_t id, SchedPriority priority, SchedContext* context) : id_(id), priority_(priority), context_(context) {}
  ~SchedEntity() = default;
  SchedEntity(const SchedEntity&) = delete;
  SchedEntity& operator=(const SchedEntity&) = delete;

 private:
  friend class AmdCoreScheduler;
  static constexpr uint32_t kRememberedErrors = 32;
  uint32_t id_;
  SchedPriority priority_;
  SchedContext* context_;      // null once destroy_entity() ran: the context may be freed while jobs are still in flight
  bool orphan_guilty_ = false; // the context's guilt when it let go of the entity (its jobs in flight stay cancelled on a resubmit)
  SchedJob* head_ = nullptr;   // queued jobs, oldest first
  SchedJob* tail_ = nullptr;
  uint32_t queued_ = 0;
  uint32_t outstanding_ = 0;   // pushed and not finished
  bool closing_ = false;       // destroy_entity() has begun: pushes are refused
  bool destroying_ = false;    // erased as soon as nothing is outstanding
  driver::FenceTimeline timeline_;
  uint64_t error_fence_[kRememberedErrors] = {};
  int error_[kRememberedErrors] = {};
  uint32_t error_next_ = 0;
};

// One queued or running job (owned by its scheduler's Hive: the pointer stays valid until the job finishes).
struct SchedJob {
  explicit SchedJob(allocators::IAllocator& allocator) : dependencies(allocator) {}
  SchedJob(const SchedJob&) = delete;
  SchedJob& operator=(const SchedJob&) = delete;
  SchedEntity* entity = nullptr;
  uint64_t cookie = 0;         // the caller's job value
  uint64_t fence = 0;          // on the entity's timeline
  uint64_t stamp = 0;          // push order (FIFO policy)
  uint64_t hw_sequence = 0;    // the ring's fence, once emitted
  List<SchedDependency> dependencies;
  SchedDependencyWaiter waiter;  // on the first unsignalled dependency fence while the job heads its entity's queue
  SchedJob* next = nullptr;    // the entity's queue, then the pending list
  uint32_t vram_lost_counter = 0;
  int error = 0;
  bool emitted = false;        // on the ring (counted in flight)
  bool finished_early = false; // finished without the ring (killed before it ran): waits only for the jobs before it
};

enum class TimeoutOutcome : uint8_t {
  kRecovered,    // the ring runs again (the handler restarted the scheduler)
  kDeviceLost,   // recovery failed: the handler killed the scheduler (or the scheduler kills itself with ENODEV)
};
// The time-out handler (10.6 to 15.2). Called without the scheduler's lock: it calls stop(), mark_guilty(), restart() or kill().
class ISchedulerTimeout {
 public:
  // `job` is the oldest job in flight on `scheduler`'s ring; `context` its context (null for kernel work and for a context that has
  // already let go of its entity). It names the context only: the context's owner may free it during the call, so it is compared,
  // never dereferenced (blame goes through mark_guilty(), which reads it under the scheduler's lock).
  [[nodiscard]] virtual TimeoutOutcome timed_out(AmdCoreScheduler& scheduler, uint64_t job, const SchedContext* context) = 0;

 protected:
  constexpr ISchedulerTimeout() = default;
  ~ISchedulerTimeout() = default;
};

class AmdCoreScheduler {
 public:
  // amdgpu's hang limit: a context is guilty once its karma is above it.
  static constexpr uint32_t kDefaultHangLimit = 0;

  struct Config {
    uint32_t hw_submissions = 2;   // jobs in flight (10.1)
    uint64_t timeout_us = 0;       // 0: no time-out (a negative module value, 10.6)
    uint32_t hang_limit = kDefaultHangLimit;
    SchedPolicy policy = SchedPolicy::kFifo;
  };
  // The configuration for a ring of `type` with the module's time-outs (10.6): hw_submissions of the type, time-out in microseconds.
  static Config config_for(RingType type, const JobTimeouts& timeouts);

  using Entity = SchedEntity;

  AmdCoreScheduler(allocators::IAllocator& allocator, ISchedulerRing& ring, ISchedulerTimeout* timeout, driver::ITimeSource& time,
                   const Config& config);
  ~AmdCoreScheduler();
  AmdCoreScheduler(const AmdCoreScheduler&) = delete;
  AmdCoreScheduler& operator=(const AmdCoreScheduler&) = delete;

  // An entity of `context` (may be null: kernel work) at `priority`. Null when memory ran out or the scheduler is dead.
  Entity* create_entity(SchedPriority priority, SchedContext* context);
  // Waits up to `wait_us` for the entity's queued jobs to be emitted, then finishes the ones still queued with ESRCH. Jobs already
  // in flight complete normally; the entity's memory goes once the last of them has retired. The pointer is not valid afterwards.
  void destroy_entity(Entity* entity, uint64_t wait_us);
  // The SCHED ioctl's override: the entity's next jobs are taken from the run queue of `priority`.
  void set_priority(Entity* entity, SchedPriority priority);
  // Whether the entity has nothing queued and nothing on the ring (it may then move to another scheduler: CS load balancing).
  bool entity_idle(const Entity* entity) const;
  // Who is told when a dependency fence of a queued job signals (null: nobody; run() then sees it at the next call).
  void set_wake(ISchedulerWake* wake);

  // Queues `job` (an opaque value passed back to the ring) after `dependencies`. `fence` gets the job's number on the entity's
  // timeline. 0, kEnomem, kEsrch (the entity is being destroyed), kEnodev (the scheduler is dead), kEinval (a null entity or
  // dependency without a timeline or a fence).
  [[nodiscard]] int push(Entity* entity, uint64_t job, ArrayView<const SchedDependency> dependencies, uint64_t* fence);
  driver::FenceTimeline& timeline(Entity* entity);
  // The error of a finished job on the entity, while it is among the entity's last 32 (0 also when unknown).
  int error_of(const Entity* entity, uint64_t fence) const;

  // The scheduler's work (its thread, after a push, the completion interrupt, a dependency that signalled, or the 500 ms poll): retire
  // the jobs whose ring fences signalled, then emit runnable jobs while fewer than hw_submissions are in flight. Nothing is emitted
  // while stopped.
  void run();
  // The time-out check: when the oldest job in flight has passed its deadline (the time-out after it was emitted or the ring last made
  // progress), the fences are read once more and, if it is still in flight, the handler runs (without one the scheduler is killed with
  // ENODEV). True when the handler ran.
  bool check_timeout();
  // The deadline of the oldest job in flight (absent: none in flight, no time-out, or stopped).
  [[nodiscard]] Optional<uint64_t> deadline_us() const;

  // --- recovery hooks (15.2, 15.4).
  // No more emission and no time-out checks; jobs in flight are kept.
  void stop();
  // Blames the oldest job in flight: its context's karma goes up (not for kernel contexts) and above the hang limit the context is
  // guilty. True when a context was blamed.
  bool mark_guilty();
  // The error the oldest job in flight finishes with (soft recovery: kEnodata; queue reset: kEtime), whatever its fence then says.
  void set_guilty_error(int error);
  // After the reset: the ring's emitted fences are completed (ISchedulerRing::force_completion()), then with `resubmit` every job
  // in flight is emitted again in its order, cancelled (fence only) when its context is guilty or lost its VRAM; without `resubmit`
  // they finish with kEcanceled. Emission and time-outs resume.
  void restart(bool resubmit);
  // The device is lost: every job in flight and queued finishes with `error`; later pushes get kEnodev.
  void kill(int error);

  uint32_t in_flight() const;
  uint32_t queued() const;
  bool stopped() const;
  bool dead() const;
  uint32_t entities() const;

 private:
  void retire_locked();
  void emit_locked();
  SchedJob* pick_locked();
  bool ready_locked(SchedJob& job);
  void unwatch_locked(SchedJob& job);
  bool guilty_locked(const Entity& entity) const;
  void dependency_signalled();
  friend class SchedDependencyWaiter;
  void finish_locked(SchedJob* job, int error);
  void arm_locked();
  void retire_and_emit_locked();
  SchedJob* oldest_emitted_locked() const;
  void finish_early_locked(SchedJob* job, int error);
  void erase_entity_if_idle_locked(Entity* entity);
  void append_pending_locked(SchedJob* job);
  void unlink_head_locked(Entity& entity);

  allocators::IAllocator& allocator_;
  ISchedulerRing& ring_;
  ISchedulerTimeout* timeout_;
  ISchedulerWake* wake_ = nullptr;   // (read by fence callbacks without the lock: atomic)
  driver::ITimeSource& time_;
  Config config_;
  mutable kernel::Mutex lock_;
  Hive<Entity> entities_;
  Hive<SchedJob> jobs_;
  SchedJob* pending_head_ = nullptr;        // ring order: emitted jobs, and jobs finished early that wait for the ones before them
  SchedJob* pending_tail_ = nullptr;
  uint32_t in_flight_ = 0, queued_ = 0;
  uint64_t submit_stamp_ = 0;
  uint32_t next_entity_id_ = 1;
  uint32_t rr_last_[kSchedPriorities] = {};
  uint64_t deadline_ = 0;              // 0: not armed
  SchedJob* guilty_job_ = nullptr;     // set_guilty_error(): the job and the error it finishes with
  int guilty_error_ = 0;
  bool stopped_ = false, dead_ = false;
  int dead_error_ = sched_err::kEnodev;
};

}  // namespace hardware::amd_core
