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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreScheduler.hpp"

namespace hardware::amd_core {

using namespace sched_err;

namespace {

// AMDGPU_CTX_PRIORITY_* (AmdgpuCore.Uapi.md).
constexpr int32_t kCtxUnset = -2048, kCtxVeryLow = -1023, kCtxLow = -512, kCtxNormal = 0, kCtxHigh = 512, kCtxVeryHigh = 1023;

// Waiting for an entity's queue to drain: the poll step.
constexpr uint64_t kDrainPollUs = 1000;

}  // namespace

Optional<SchedPriority> sched_priority_of_ctx(int32_t ctx_priority) {
  switch (ctx_priority) {
    case kCtxUnset:
    case kCtxNormal: return SchedPriority::kNormal;
    case kCtxVeryLow:
    case kCtxLow: return SchedPriority::kLow;
    case kCtxHigh:
    case kCtxVeryHigh: return SchedPriority::kHigh;
    default: return {};
  }
}

int sched_check_ctx_priority(int32_t ctx_priority, bool privileged) {
  if (!sched_priority_of_ctx(ctx_priority)) [[unlikely]] return kEinval;
  if (ctx_priority > kCtxNormal && !privileged) [[unlikely]] return kEacces;
  return 0;
}

AmdCoreScheduler::Config AmdCoreScheduler::config_for(RingType type, const JobTimeouts& timeouts) {
  Config config;
  config.hw_submissions = ring_defaults(type).hw_submissions;
  const Optional<uint32_t> ms = job_timeout_ms(timeouts, type);
  config.timeout_us = ms ? uint64_t{*ms} * 1000 : 0;
  return config;
}

AmdCoreScheduler::AmdCoreScheduler(allocators::IAllocator& allocator, ISchedulerRing& ring, ISchedulerTimeout* timeout,
                                   driver::ITimeSource& time, const Config& config)
    : allocator_(allocator), ring_(ring), timeout_(timeout), time_(time), config_(config), entities_(allocator), jobs_(allocator) {
  if (config_.hw_submissions == 0) config_.hw_submissions = 1;
}

AmdCoreScheduler::~AmdCoreScheduler() {
  // Nothing may stay unfinished: waiters and the ring's owner are told (the device is going away).
  kill(kEnodev);
}

// --- entities ---------------------------------------------------------------------------------------------------------------------------

AmdCoreScheduler::Entity* AmdCoreScheduler::create_entity(SchedPriority priority, SchedContext* context) {
  kernel::ScopedMutex guard(lock_);
  if (dead_) [[unlikely]] return nullptr;
  Entity* entity = entities_.emplace(next_entity_id_, priority, context);
  if (entity == nullptr) [[unlikely]] return nullptr;
  ++next_entity_id_;
  return entity;
}

void AmdCoreScheduler::set_priority(Entity* entity, SchedPriority priority) {
  if (entity == nullptr) [[unlikely]] return;
  kernel::ScopedMutex guard(lock_);
  entity->priority_ = priority;
}

bool AmdCoreScheduler::entity_idle(const Entity* entity) const {
  if (entity == nullptr) [[unlikely]] return true;
  kernel::ScopedMutex guard(lock_);
  return entity->outstanding_ == 0;
}

void AmdCoreScheduler::set_wake(ISchedulerWake* wake) { __atomic_store_n(&wake_, wake, __ATOMIC_RELEASE); }

void SchedDependencyWaiter::fence_signaled(int) {
  if (scheduler_ != nullptr) scheduler_->dependency_signalled();
}

void AmdCoreScheduler::dependency_signalled() {
  ISchedulerWake* wake = __atomic_load_n(&wake_, __ATOMIC_ACQUIRE);
  if (wake != nullptr) wake->wake(*this);
}

void AmdCoreScheduler::destroy_entity(Entity* entity, uint64_t wait_us) {
  if (entity == nullptr) [[unlikely]] return;
  const uint64_t start = time_.now_us();
  {
    kernel::ScopedMutex guard(lock_);
    entity->closing_ = true;
  }
  // Give the queued jobs the chance to reach the ring (the entity flush).
  for (;;) {
    {
      kernel::ScopedMutex guard(lock_);
      retire_and_emit_locked();
      if (entity->queued_ == 0 || dead_) break;
    }
    const uint64_t spent = time_.now_us() - start;
    if (spent >= wait_us) break;
    const uint64_t left = wait_us - spent;
    time_.delay_us(left < kDrainPollUs ? left : kDrainPollUs);
  }
  kernel::ScopedMutex guard(lock_);
  // The jobs still queued are killed; they finish (ESRCH) after the entity's jobs on the ring, in their order.
  while (entity->head_ != nullptr) {
    SchedJob* job = entity->head_;
    unlink_head_locked(*entity);
    job->finished_early = true;
    job->error = kEsrch;
    append_pending_locked(job);
  }
  entity->destroying_ = true;
  // The context may be freed as soon as this returns; the jobs still in flight keep only its guilt.
  if (entity->context_ != nullptr) entity->orphan_guilty_ = entity->context_->guilty();
  entity->context_ = nullptr;
  if (entity->outstanding_ == 0) {
    (void)entities_.erase(entity);
    return;
  }
  retire_and_emit_locked();   // erases the entity once its last job has finished
}

driver::FenceTimeline& AmdCoreScheduler::timeline(Entity* entity) { return entity->timeline_; }

int AmdCoreScheduler::error_of(const Entity* entity, uint64_t fence) const {
  if (entity == nullptr) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  for (uint32_t i = 0; i < Entity::kRememberedErrors; ++i)
    if (entity->error_fence_[i] == fence && fence != 0) return entity->error_[i];
  return 0;
}

// --- queueing ---------------------------------------------------------------------------------------------------------------------------

int AmdCoreScheduler::push(Entity* entity, uint64_t job, ArrayView<const SchedDependency> dependencies, uint64_t* fence) {
  if (entity == nullptr) [[unlikely]] return kEinval;
  for (const SchedDependency& dependency : dependencies)
    if (dependency.timeline == nullptr && !dependency.fence) [[unlikely]] return kEinval;
  kernel::ScopedMutex guard(lock_);
  if (dead_) [[unlikely]] return kEnodev;
  if (entity->closing_) [[unlikely]] return kEsrch;
  SchedJob* added = jobs_.emplace(allocator_);
  if (added == nullptr) [[unlikely]] return kEnomem;
  if (!dependencies.empty() && !added->dependencies.append(dependencies)) [[unlikely]] {
    (void)jobs_.erase(added);
    return kEnomem;
  }
  added->entity = entity;
  added->cookie = job;
  added->fence = entity->timeline_.create();
  added->stamp = ++submit_stamp_;
  added->vram_lost_counter = ring_.vram_lost_counter();
  if (entity->tail_ != nullptr) {
    entity->tail_->next = added;
  } else {
    entity->head_ = added;
  }
  entity->tail_ = added;
  ++entity->queued_;
  ++entity->outstanding_;
  ++queued_;
  if (fence != nullptr) *fence = added->fence;
  emit_locked();
  return 0;
}

void AmdCoreScheduler::unlink_head_locked(Entity& entity) {
  SchedJob* job = entity.head_;
  if (job == nullptr) [[unlikely]] return;
  entity.head_ = job->next;
  if (entity.head_ == nullptr) entity.tail_ = nullptr;
  job->next = nullptr;
  --entity.queued_;
  --queued_;
}

void AmdCoreScheduler::append_pending_locked(SchedJob* job) {
  job->next = nullptr;
  if (pending_tail_ != nullptr) {
    pending_tail_->next = job;
  } else {
    pending_head_ = job;
  }
  pending_tail_ = job;
}

bool AmdCoreScheduler::ready_locked(SchedJob& job) {
  for (const SchedDependency& dependency : job.dependencies) {
    if (dependency.timeline != nullptr) {
      if (!dependency.timeline->finished(dependency.value)) return false;
      continue;
    }
    AmdCoreFence* fence = dependency.fence.get();
    if (fence->signaled()) continue;
    // Watch this fence (one at a time: the first unsignalled one); a fence that signalled meanwhile is passed over.
    if (job.waiter.watched_ != fence) {
      unwatch_locked(job);
      job.waiter.scheduler_ = this;
      if (!fence->add_callback(job.waiter)) continue;
      job.waiter.watched_ = fence;
    }
    return false;
  }
  unwatch_locked(job);
  return true;
}

void AmdCoreScheduler::unwatch_locked(SchedJob& job) {
  if (job.waiter.watched_ == nullptr) return;
  (void)job.waiter.watched_->remove_callback(job.waiter);
  job.waiter.watched_ = nullptr;
}

SchedJob* AmdCoreScheduler::pick_locked() {
  for (uint32_t level = 0; level < kSchedPriorities; ++level) {
    Entity* best = nullptr;
    Entity* first = nullptr;   // round robin: the lowest ID, when none follows the last one picked
    for (Entity& entity : entities_) {
      if (static_cast<uint32_t>(entity.priority_) != level || entity.head_ == nullptr || !ready_locked(*entity.head_)) continue;
      if (config_.policy == SchedPolicy::kFifo) {
        if (best == nullptr || entity.head_->stamp < best->head_->stamp) best = &entity;
        continue;
      }
      if (first == nullptr || entity.id_ < first->id_) first = &entity;
      if (entity.id_ > rr_last_[level] && (best == nullptr || entity.id_ < best->id_)) best = &entity;
    }
    if (best == nullptr) best = first;
    if (best != nullptr) return best->head_;
  }
  return nullptr;
}

void AmdCoreScheduler::emit_locked() {
  if (stopped_ || dead_) return;
  while (in_flight_ < config_.hw_submissions) {
    SchedJob* job = pick_locked();
    if (job == nullptr) return;
    const bool cancelled = guilty_locked(*job->entity) || job->vram_lost_counter != ring_.vram_lost_counter();
    const Optional<uint64_t> sequence = ring_.emit(job->cookie, cancelled);
    if (!sequence) return;   // no room on the ring now: tried again on the next run()
    rr_last_[static_cast<uint32_t>(job->entity->priority_)] = job->entity->id_;   // (only once it really went to the ring)
    unlink_head_locked(*job->entity);
    job->hw_sequence = *sequence;
    job->emitted = true;
    if (cancelled) job->error = kEcanceled;
    ++in_flight_;
    append_pending_locked(job);
    if (in_flight_ == 1) arm_locked();
  }
}

bool AmdCoreScheduler::guilty_locked(const Entity& entity) const {
  return entity.context_ != nullptr ? entity.context_->guilty() : entity.orphan_guilty_;
}

// --- completion -------------------------------------------------------------------------------------------------------------------------

void AmdCoreScheduler::finish_locked(SchedJob* job, int error) {
  Entity* entity = job->entity;
  entity->timeline_.signal(job->fence, error != 0);
  if (error != 0) {
    const uint32_t at = entity->error_next_ % Entity::kRememberedErrors;
    entity->error_fence_[at] = job->fence;
    entity->error_[at] = error;
    ++entity->error_next_;
  }
  --entity->outstanding_;
  if (job == guilty_job_) guilty_job_ = nullptr;
  ring_.finished(job->cookie, error);
  unwatch_locked(*job);   // (the callback is not running once this returns)
  (void)jobs_.erase(job);
  erase_entity_if_idle_locked(entity);
}

void AmdCoreScheduler::erase_entity_if_idle_locked(Entity* entity) {
  if (entity->destroying_ && entity->outstanding_ == 0) (void)entities_.erase(entity);
}

void AmdCoreScheduler::finish_early_locked(SchedJob* job, int error) {
  if (job->emitted) {
    job->emitted = false;
    --in_flight_;
  }
  job->finished_early = true;
  job->error = error;
}

void AmdCoreScheduler::retire_locked() {
  bool progressed = false;
  bool have_done = false;
  uint64_t done = 0;
  while (pending_head_ != nullptr) {
    SchedJob* job = pending_head_;
    if (job->emitted) {
      if (!have_done) {
        done = ring_.signalled();   // read only when a job on the ring is reached (never on a dead device's killed jobs)
        have_done = true;
      }
      if (job->hw_sequence > done) break;
      --in_flight_;
      progressed = true;
    }
    pending_head_ = job->next;
    if (pending_head_ == nullptr) pending_tail_ = nullptr;
    int error = job->error;
    if (job == guilty_job_ && error == 0) error = guilty_error_;
    finish_locked(job, error);
  }
  if (progressed) arm_locked();   // the ring made progress: the next job in flight gets a whole time-out
}

void AmdCoreScheduler::arm_locked() {
  deadline_ = (config_.timeout_us != 0 && in_flight_ != 0 && !stopped_) ? time_.now_us() + config_.timeout_us : 0;
}

void AmdCoreScheduler::retire_and_emit_locked() {
  retire_locked();
  emit_locked();
}

void AmdCoreScheduler::run() {
  kernel::ScopedMutex guard(lock_);
  retire_and_emit_locked();
}

SchedJob* AmdCoreScheduler::oldest_emitted_locked() const {
  for (SchedJob* job = pending_head_; job != nullptr; job = job->next)
    if (job->emitted) return job;
  return nullptr;
}

Optional<uint64_t> AmdCoreScheduler::deadline_us() const {
  kernel::ScopedMutex guard(lock_);
  if (deadline_ == 0 || stopped_ || dead_ || in_flight_ == 0) return {};
  return deadline_;
}

bool AmdCoreScheduler::check_timeout() {
  uint64_t cookie = 0;
  const SchedContext* context = nullptr;
  {
    kernel::ScopedMutex guard(lock_);
    if (stopped_ || dead_ || deadline_ == 0 || time_.now_us() < deadline_) return false;
    retire_and_emit_locked();   // the fences once more: the job may have finished since the last interrupt
    if (in_flight_ == 0 || deadline_ == 0 || time_.now_us() < deadline_) return false;
    const SchedJob* job = oldest_emitted_locked();
    if (job == nullptr) [[unlikely]] return false;
    cookie = job->cookie;
    context = job->entity->context_;
  }
  if (timeout_ == nullptr) [[unlikely]] {
    kill(kEnodev);
    return true;
  }
  const TimeoutOutcome outcome = timeout_->timed_out(*this, cookie, context);
  if (outcome == TimeoutOutcome::kDeviceLost) [[unlikely]] {
    if (!dead()) kill(kEnodev);
    return true;
  }
  kernel::ScopedMutex guard(lock_);
  if (!stopped_ && !dead_) {
    retire_and_emit_locked();
    arm_locked();   // a recovery that did not restart the scheduler (soft recovery) gives the remaining jobs a new time-out
  }
  return true;
}

// --- recovery hooks ---------------------------------------------------------------------------------------------------------------------

void AmdCoreScheduler::stop() {
  kernel::ScopedMutex guard(lock_);
  stopped_ = true;
  deadline_ = 0;
}

bool AmdCoreScheduler::mark_guilty() {
  kernel::ScopedMutex guard(lock_);
  const SchedJob* job = oldest_emitted_locked();
  if (job == nullptr || job->entity->context_ == nullptr || job->entity->context_->kernel()) return false;
  SchedContext& context = *job->entity->context_;
  const uint32_t karma = __atomic_add_fetch(&context.karma_, 1u, __ATOMIC_ACQ_REL);
  if (karma > config_.hang_limit) __atomic_store_n(&context.guilty_, 1u, __ATOMIC_RELEASE);
  return true;
}

void AmdCoreScheduler::set_guilty_error(int error) {
  kernel::ScopedMutex guard(lock_);
  guilty_job_ = oldest_emitted_locked();
  guilty_error_ = error;
}

void AmdCoreScheduler::restart(bool resubmit) {
  kernel::ScopedMutex guard(lock_);
  if (dead_) [[unlikely]] return;
  ring_.force_completion();
  const uint32_t lost = ring_.vram_lost_counter();
  for (SchedJob* job = pending_head_; job != nullptr; job = job->next) {
    if (!job->emitted) continue;
    if (!resubmit) {
      finish_early_locked(job, kEcanceled);
      continue;
    }
    if (job == guilty_job_ && guilty_error_ != 0) {   // a queue reset: the guilty job is not run again
      finish_early_locked(job, guilty_error_);
      continue;
    }
    const bool cancelled = guilty_locked(*job->entity) || job->vram_lost_counter != lost;
    const Optional<uint64_t> sequence = ring_.emit(job->cookie, cancelled);
    if (!sequence) [[unlikely]] {
      finish_early_locked(job, kEcanceled);
      continue;
    }
    job->hw_sequence = *sequence;
    if (cancelled) job->error = kEcanceled;
  }
  stopped_ = false;
  retire_and_emit_locked();
  arm_locked();
}

void AmdCoreScheduler::kill(int error) {
  kernel::ScopedMutex guard(lock_);
  if (!dead_) {
    dead_ = true;
    dead_error_ = error;
  }
  stopped_ = true;
  deadline_ = 0;
  for (SchedJob* job = pending_head_; job != nullptr; job = job->next)
    if (job->emitted) finish_early_locked(job, dead_error_);
  for (Entity& entity : entities_) {
    while (entity.head_ != nullptr) {
      SchedJob* job = entity.head_;
      unlink_head_locked(entity);
      job->finished_early = true;
      job->error = dead_error_;
      append_pending_locked(job);
    }
  }
  retire_locked();
}

uint32_t AmdCoreScheduler::in_flight() const {
  kernel::ScopedMutex guard(lock_);
  return in_flight_;
}
uint32_t AmdCoreScheduler::queued() const {
  kernel::ScopedMutex guard(lock_);
  return queued_;
}
bool AmdCoreScheduler::stopped() const {
  kernel::ScopedMutex guard(lock_);
  return stopped_;
}
bool AmdCoreScheduler::dead() const {
  kernel::ScopedMutex guard(lock_);
  return dead_;
}
uint32_t AmdCoreScheduler::entities() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(entities_.count());
}

}  // namespace hardware::amd_core
