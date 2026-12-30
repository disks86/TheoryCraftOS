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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xRecovery.hpp"

namespace hardware::amd_navi4x {

namespace sched_err = amd_core::sched_err;

Optional<uint32_t> AmdNavi4xRingRecovery::index_of_scheduler(const amd_core::AmdCoreScheduler& scheduler) const {
  for (uint32_t i = 0; i < cs_.scheduler_count(); ++i) {
    if (cs_.scheduler(i) == &scheduler) return i;
  }
  return {};
}

Optional<uint32_t> AmdNavi4xRingRecovery::index_of_ring(const AmdNavi4xCpRing* ring) const {
  for (uint32_t i = 0; i < cs_.scheduler_count(); ++i) {
    const AmdNavi4xJobRing* job_ring = cs_.job_ring(i);
    if (job_ring && &job_ring->cp_ring() == ring) return i;
  }
  return {};
}

RingRecoveryResult AmdNavi4xRingRecovery::last() const {
  kernel::ScopedMutex guard(lock_);
  return last_;
}

amd_core::TimeoutOutcome AmdNavi4xRingRecovery::fail(amd_core::AmdCoreScheduler& scheduler,
                                                     ArrayView<amd_core::AmdCoreScheduler* const> stopped, RingRecoveryResult& result) {
  // 15.4: the chip needs the full reset. The hung context is blamed (its later CTX query reports a guilty reset), and everything held by
  // the hung scheduler and by the pipe's schedulers stopped for the pipe reset ends with ENODEV: their rings are not mapped any more.
  (void)scheduler.mark_guilty();
  scheduler.kill(sched_err::kEnodev);
  for (amd_core::AmdCoreScheduler* other : stopped) other->kill(sched_err::kEnodev);
  result.level = RingRecoveryLevel::kFailed;
  last_ = result;
  __atomic_fetch_add(&failures_, 1u, __ATOMIC_RELAXED);
  host_.recovery_failed();
  return amd_core::TimeoutOutcome::kDeviceLost;
}

amd_core::TimeoutOutcome AmdNavi4xRingRecovery::timed_out(amd_core::AmdCoreScheduler& scheduler, uint64_t job,
                                                          const amd_core::SchedContext* context) {
  (void)context;   // blame goes through mark_guilty(), which reads the context under the scheduler's lock
  kernel::ScopedMutex guard(lock_);
  // Another thread's recovery may have reset this ring with its pipe while this call waited for the lock: the scheduler then runs
  // again with a new time-out, and its jobs are innocent. Nothing more to do (check_timeout() re-arms).
  if (scheduler.dead()) [[unlikely]] return amd_core::TimeoutOutcome::kDeviceLost;
  const Optional<uint64_t> deadline = scheduler.deadline_us();
  if (!deadline.has_value() || cs_.time().now_us() < deadline.value()) return amd_core::TimeoutOutcome::kRecovered;
  RingRecoveryResult result;
  result.job = job;
  const Optional<uint32_t> index = index_of_scheduler(scheduler);
  if (!index) [[unlikely]] return fail(scheduler, {}, result);   // not one of this device's schedulers: nothing to reset
  AmdNavi4xJobRing* job_ring = cs_.job_ring(*index);
  if (job_ring == nullptr) [[unlikely]] return fail(scheduler, {}, result);
  AmdNavi4xCpRing& ring = job_ring->cp_ring();
  result.ring_id = job_ring->config().ring_id;

  // Step 1: no more emission on the ring; the job that timed out ends with ETIME whatever its fence later says.
  scheduler.stop();
  scheduler.set_guilty_error(sched_err::kEtime);

  // Step 2: the queue alone.
  result.queue = host_.recovery_reset_queue(ring);
  if (result.queue == QueueResetStatus::kOk) {
    result.level = RingRecoveryLevel::kQueue;
    __atomic_fetch_add(&queue_recoveries_, 1u, __ATOMIC_RELAXED);
    host_.recovery_succeeded();
    scheduler.restart(true);
    scheduler.set_guilty_error(0);   // the hung job is gone: no later restart may take another job for it
    last_ = result;
    return amd_core::TimeoutOutcome::kRecovered;
  }

  // Step 3: the pipe. The other rings of the pipe are reset with it, so their schedulers stop first (their jobs in flight are emitted
  // again after the reset: they are innocent, so no error is set on them).
  AmdNavi4xCpRing* pipe_rings[kMaxRingsPerPipe] = {};
  const uint32_t count = host_.recovery_pipe_rings(ring, ArrayView<AmdNavi4xCpRing*>(pipe_rings, kMaxRingsPerPipe));
  amd_core::AmdCoreScheduler* others[kMaxRingsPerPipe] = {};
  uint32_t stopped = 0;
  for (uint32_t i = 0; i < count && i < kMaxRingsPerPipe; ++i) {
    if (pipe_rings[i] == &ring) continue;
    const Optional<uint32_t> other = index_of_ring(pipe_rings[i]);
    amd_core::AmdCoreScheduler* sched = other ? cs_.scheduler(*other) : nullptr;
    if (sched == nullptr || sched->dead()) continue;   // a ring without submissions (or already lost) has nothing to resume
    sched->stop();
    sched->set_guilty_error(0);
    others[stopped++] = sched;
  }
  const ArrayView<amd_core::AmdCoreScheduler* const> stopped_view(others, stopped);
  if (count == 0) [[unlikely]] {
    result.pipe = QueueResetStatus::kBadQueue;
    return fail(scheduler, stopped_view, result);
  }
  result.pipe = host_.recovery_reset_pipe(ring);
  if (result.pipe != QueueResetStatus::kOk) [[unlikely]] return fail(scheduler, stopped_view, result);
  result.level = RingRecoveryLevel::kPipe;
  __atomic_fetch_add(&pipe_recoveries_, 1u, __ATOMIC_RELAXED);
  host_.recovery_succeeded();
  scheduler.restart(true);
  scheduler.set_guilty_error(0);
  for (amd_core::AmdCoreScheduler* other : stopped_view) other->restart(true);
  last_ = result;
  return amd_core::TimeoutOutcome::kRecovered;
}

}  // namespace hardware::amd_navi4x
