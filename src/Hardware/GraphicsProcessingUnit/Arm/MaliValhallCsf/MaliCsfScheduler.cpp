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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfScheduler.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfRegisters.hpp"

namespace hardware::mali_csf {

namespace cr = reg::csg_req;
namespace rp = reg::ring_page;

const char* job_error_name(JobError error) {
  switch (error) {
    case JobError::None: return "none";
    case JobError::Invalid: return "EINVAL";
    case JobError::TimedOut: return "ETIMEDOUT";
    case JobError::Canceled: return "ECANCELED";
  }
  return "unknown";
}

namespace {
constexpr uint32_t kMinRingBytes = 64, kMaxRingBytes = 64u << 10;
constexpr uint32_t kTopCsgPriority = 15;
constexpr bool power_of_two(uint64_t value) { return value != 0 && (value & (value - 1)) == 0; }
constexpr uint32_t bit(uint32_t n) { return 1u << n; }
}  // namespace

MaliCsfScheduler::MaliCsfScheduler(allocators::IAllocator& allocator, MaliCsfCsgSlots& slots, const InterfaceLayout& layout,
                                   const RingEncoding& encoding, IMaliCsfSchedulerHost& host, driver::ITimeSource& time, uint32_t user_ases)
    : allocator_(allocator),
      slots_(slots),
      encoding_(encoding),
      host_(host),
      time_(time),
      user_ases_(user_ases),
      reg_count_(layout.group_num ? layout.stream(0, 0).work_registers() : 0),
      groups_(allocator),
      run_{List<Group*>(allocator), List<Group*>(allocator), List<Group*>(allocator), List<Group*>(allocator)},
      idle_{List<Group*>(allocator), List<Group*>(allocator), List<Group*>(allocator), List<Group*>(allocator)} {}

MaliCsfScheduler::~MaliCsfScheduler() {
  // Nothing may wait forever on a job that will never be looked at again (3.12).
  for (Group& g : groups_)
    if (!g.terminated) fail_all_jobs(g);
}

Status MaliCsfScheduler::flush_thunk(void* context) { return static_cast<MaliCsfScheduler*>(context)->host_.flush_caches(); }

MaliCsfScheduler::Group* MaliCsfScheduler::find(uint32_t handle) {
  if (handle == 0 || handle > kMaxGroups) [[unlikely]] return nullptr;
  return table_[handle - 1];
}

// --- Lists.

List<MaliCsfScheduler::Group*>& MaliCsfScheduler::list_of(Where where, GroupPriority priority) {
  const uint32_t p = static_cast<uint32_t>(priority) & 3;
  return where == Where::Idle ? idle_[p] : run_[p];
}

void MaliCsfScheduler::unlist(Group& g) {
  if (g.where != Where::Run && g.where != Where::Idle) return;
  List<Group*>& list = list_of(g.where, g.desc.priority);
  for (uint64_t i = 0; i < list.count(); ++i) {
    if (list[i] == &g) {
      (void)list.remove_at(i);
      break;
    }
  }
  g.where = Where::None;
}

bool MaliCsfScheduler::queue_runnable(const Queue& q) const { return q.jobs.count() != 0 && !q.sync_blocked; }

bool MaliCsfScheduler::group_has_work(const Group& g) const {
  for (uint32_t j = 0; j < g.queue_count; ++j)
    if (queue_runnable(*g.queues[j])) return true;
  return false;
}

void MaliCsfScheduler::place(Group& g) {
  unlist(g);
  if (!can_run(g) || g.where == Where::Resident) return;
  const Where where = group_has_work(g) ? Where::Run : Where::Idle;
  g.idle = where == Where::Idle;
  // (cannot fail: create_group reserved room for every group in every list)
  if (!list_of(where, g.desc.priority).push_back(&g)) [[unlikely]] return;
  g.where = where;
}

// --- Groups.

Status MaliCsfScheduler::create_group(const SchedulerGroup& desc, uint32_t* handle) {
  *handle = 0;
  const uint32_t streams = slots_.stream_count();
  if (desc.queues.empty() || desc.queues.size() > streams || desc.queues.size() > kMaxCsSlots) [[unlikely]] return Status::InvalidArgument;
  if (static_cast<uint32_t>(desc.priority) >= kGroupPriorities || desc.max_compute > 0xFF || desc.max_fragment > 0xFF || desc.max_tiler > 0xF)
    [[unlikely]] return Status::InvalidArgument;
  for (const SchedulerQueue& q : desc.queues) {
    if (q.priority > 15 || !power_of_two(q.ring.size()) || q.ring.size() < kMinRingBytes || q.ring.size() > kMaxRingBytes) [[unlikely]]
      return Status::InvalidArgument;
    if (!q.pointers || q.pointers->length() < 0x2000 || q.pointers_va == 0 || (q.pointers_va & 0xFFF) != 0) [[unlikely]] return Status::InvalidArgument;
    if (q.sync.size() < kSyncObject64Bytes || q.sync_va == 0 || (q.sync_va & 7) != 0 || q.ring_va == 0) [[unlikely]] return Status::InvalidArgument;
  }
  kernel::ScopedMutex guard(mutex_);
  uint32_t index = kMaxGroups;
  for (uint32_t i = 0; i < kMaxGroups; ++i) {
    if (!table_[i]) {
      index = i;
      break;
    }
  }
  if (index == kMaxGroups) [[unlikely]] return Status::Busy;
  const uint64_t total = groups_.count() + 1;
  for (uint32_t p = 0; p < kGroupPriorities; ++p)
    if (!run_[p].reserve(total) || !idle_[p].reserve(total)) [[unlikely]] return Status::OutOfMemory;
  Group* g = groups_.emplace();
  if (!g) [[unlikely]] return Status::OutOfMemory;
  g->handle = index + 1;
  g->desc = desc;
  g->desc.queues = ArrayView<const SchedulerQueue>();
  for (const SchedulerQueue& qd : desc.queues) {
    UniquePointer<Queue> q = UniquePointer<Queue>::make(allocator_, allocator_);
    if (!q) [[unlikely]] {
      groups_.erase(g);
      return Status::OutOfMemory;
    }
    q->desc = qd;
    q->timeline = SharedPointer<driver::FenceTimeline>::make(allocator_);
    if (!q->timeline) [[unlikely]] {
      groups_.erase(g);
      return Status::OutOfMemory;
    }
    q->insert = qd.pointers->read64(rp::kInsert);
    g->queues[g->queue_count++] = static_cast<UniquePointer<Queue>&&>(q);
  }
  table_[index] = g;
  place(*g);
  *handle = g->handle;
  return Status::Ok;
}

Status MaliCsfScheduler::destroy_group(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  if (!g) [[unlikely]] return Status::NotFound;
  if (g->where == Where::Resident) {
    const uint32_t slot = static_cast<uint32_t>(g->slot);
    uint32_t lost = 0;
    if (slots_.state(slot) != CsgState::Free) {
      if (slots_.terminate(bit(slot), &lost) != Status::Ok) [[unlikely]] ask_reset();
      ++counters_.terminations;
    }
    unbind_slot(*g);
  }
  unlist(*g);
  if (!g->terminated) fail_all_jobs(*g);
  table_[handle - 1] = nullptr;
  groups_.erase(g);
  return Status::Ok;
}

Status MaliCsfScheduler::group_state(uint32_t handle, uint32_t* state, uint32_t* fatal_queues) {
  kernel::ScopedMutex guard(mutex_);
  *state = 0;
  *fatal_queues = 0;
  Group* g = find(handle);
  if (!g) [[unlikely]] return Status::NotFound;
  *state = (g->timed_out ? kGroupStateTimedOut : 0u) | (g->fatal_queues ? kGroupStateFatalFault : 0u) | (g->innocent ? kGroupStateInnocent : 0u);
  *fatal_queues = g->fatal_queues;
  return Status::Ok;
}

// --- Jobs.

void MaliCsfScheduler::remember_failure(Queue& q, uint64_t fence, JobError error) {
  q.failures[q.failure_next % driver::FenceTimeline::kRememberedFailures] = FailedJob{fence, error};
  ++q.failure_next;
}

void MaliCsfScheduler::complete_job(Queue& q, const Job& job, bool failed, JobError error) {
  if (failed) {
    remember_failure(q, job.fence, error);
    ++counters_.failed;
  }
  ++counters_.completed;
  q.timeline->signal(job.fence, failed);
}

void MaliCsfScheduler::check_completions(Group& g) {
  const uint64_t now = time_.now_us();
  for (uint32_t j = 0; j < g.queue_count; ++j) {
    Queue& q = *g.queues[j];
    if (q.jobs.count() == 0) continue;
    driver::dma_invalidate(q.desc.sync);
    SyncObject sync;
    if (!read_sync_object(q.desc.sync, true, &sync)) [[unlikely]] continue;
    uint64_t done = 0;
    while (done < q.jobs.count()) {
      const Job& job = q.jobs[done];
      if (!sync_reached(sync.seqno, job.seqno)) break;
      // 10.8 step 5: a non-zero status is an error the CS propagated into the sync object.
      const JobError error = job.error != JobError::None ? job.error : (sync.status != 0 ? JobError::Invalid : JobError::None);
      complete_job(q, job, error != JobError::None, error);
      ++done;
    }
    for (uint64_t i = 0; i < done; ++i) (void)q.jobs.remove_at(0);
    if (done) timer_restart(g, q, now);
  }
}

JobError MaliCsfScheduler::termination_error(const Group& g, uint32_t queue) const {
  if ((g.fatal_queues >> queue) & 1) return JobError::Invalid;
  return g.timed_out ? JobError::TimedOut : JobError::Canceled;
}

void MaliCsfScheduler::fail_all_jobs(Group& g) {
  for (uint32_t j = 0; j < g.queue_count; ++j) {
    Queue& q = *g.queues[j];
    const JobError error = termination_error(g, j);
    for (const Job& job : q.jobs) complete_job(q, job, true, error);
    q.jobs.clear();
    q.timer_running = false;
    // 10.5: the sync object releases everything waiting on it.
    if (fail_sync_object(q.desc.sync, true, q.last_seqno)) driver::dma_clean(q.desc.sync);
  }
}

void MaliCsfScheduler::terminate_group(Group& g) {
  unlist(g);
  if (g.terminated) return;
  g.terminated = true;
  fail_all_jobs(g);
}

Status MaliCsfScheduler::submit(uint32_t handle, uint32_t queue, const SubmitRequest& request, SubmitResult* result) {
  *result = SubmitResult{};
  JobDescription job;
  job.cs_reg_count = reg_count_;
  job.latest_flush = request.latest_flush;
  job.stream_addr = request.stream_addr;
  job.stream_size = request.stream_size;
  job.profile = request.profile;
  job.profile_slot = request.profile_slot;
  if (check_submit(job) != Status::Ok) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  if (!g) [[unlikely]] return Status::NotFound;
  if (queue >= g->queue_count) [[unlikely]] return Status::InvalidArgument;
  if (!can_run(*g)) [[unlikely]] return Status::Lost;
  Queue& q = *g->queues[queue];
  if (q.jobs.count() >= kMaxJobsPerQueue) [[unlikely]] return Status::Busy;
  if (!q.jobs.reserve(q.jobs.count() + 1)) [[unlikely]] return Status::OutOfMemory;
  job.sync_address = q.desc.sync_va;
  Job entry;
  entry.ring_start = entry.ring_end = q.insert;
  entry.seqno = q.last_seqno;
  if (request.stream_size != 0) {
    // Steps 2, 3.
    JobSequence sequence;
    const Status built = build_job_sequence(encoding_, job, &sequence);
    if (built != Status::Ok) [[unlikely]] return built;
    const uint64_t extract = q.desc.pointers->read64(rp::kExtract);
    uint64_t insert = 0;
    const Status written = write_ring(q.desc.ring, q.insert, extract, sequence.words(), &insert);
    if (written != Status::Ok) return written;   // (Busy is ordinary: the ring is full until the CS moves on)
    const uint64_t size = q.desc.ring.size();
    const uint64_t at = q.insert & (size - 1), bytes = sequence.bytes();
    const uint64_t first = bytes < size - at ? bytes : size - at;
    driver::dma_clean(q.desc.ring.subview(at, first));
    if (first < bytes) driver::dma_clean(q.desc.ring.subview(0, bytes - first));
    __atomic_thread_fence(__ATOMIC_RELEASE);
    q.desc.pointers->write64(rp::kHostExtract, extract);
    q.desc.pointers->write64(rp::kInsert, insert);
    entry.ring_end = insert;
    entry.seqno = ++q.last_seqno;
    q.insert = insert;
  }
  entry.fence = q.timeline->create();
  (void)q.jobs.push_back(entry);   // (room reserved above)
  result->fence = entry.fence;
  result->seqno = entry.seqno;
  const uint64_t now = time_.now_us();
  if (request.stream_size == 0) check_completions(*g);   // it may be complete already
  // Step 4.
  if (g->where == Where::Resident) {
    const uint32_t slot = static_cast<uint32_t>(g->slot);
    if (request.stream_size != 0 && slots_.state(slot) == CsgState::Active) {
      if (slots_.kick(slot) != Status::Ok) [[unlikely]] ask_reset();
      g->idle = false;
      timer_resume(*g, q, now);
    }
    return Status::Ok;
  }
  place(*g);
  if (g->where != Where::Run) return Status::Ok;
  bool free_slot = false, resident_idle = false;
  for (uint32_t s = 0; s < slots_.slot_count(); ++s) {
    free_slot |= resident_[s] == nullptr;
    resident_idle |= resident_[s] != nullptr && resident_[s]->idle;
  }
  if (g->desc.priority == GroupPriority::Realtime || free_slot || resident_idle) tick_now_ = true;
  else if (next_tick_at_ == 0) next_tick_at_ = now + kTickPeriodUs;
  return Status::Ok;
}

Status MaliCsfScheduler::wait(uint32_t handle, uint32_t queue, uint64_t fence, uint64_t timeout_us, driver::FenceStatus* status) {
  *status = driver::FenceStatus::TimedOut;
  SharedPointer<driver::FenceTimeline> timeline;
  {
    kernel::ScopedMutex guard(mutex_);
    Group* g = find(handle);
    if (!g || queue >= g->queue_count) [[unlikely]] return Status::NotFound;
    timeline = g->queues[queue]->timeline;
  }
  *status = timeline->wait(fence, timeout_us);
  return Status::Ok;
}

SharedPointer<driver::FenceTimeline> MaliCsfScheduler::timeline(uint32_t handle, uint32_t queue) {
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  if (!g || queue >= g->queue_count) [[unlikely]] return SharedPointer<driver::FenceTimeline>();
  return g->queues[queue]->timeline;
}

JobError MaliCsfScheduler::job_error(uint32_t handle, uint32_t queue, uint64_t fence) {
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  if (!g || queue >= g->queue_count) [[unlikely]] return JobError::None;
  for (const FailedJob& f : g->queues[queue]->failures)
    if (f.fence == fence && fence != 0) return f.error;
  return JobError::None;
}

// --- Timers (10.6).

void MaliCsfScheduler::timer_resume(Group& g, Queue& q, uint64_t now) {
  if (q.timer_running || g.where != Where::Resident || q.jobs.count() == 0) return;
  q.timer_running = true;
  q.timer_since = now;
}

void MaliCsfScheduler::timer_pause(Queue& q, uint64_t now) {
  if (!q.timer_running) return;
  const uint64_t ran = now - q.timer_since;
  q.timer_left = ran >= q.timer_left ? 0 : q.timer_left - ran;
  q.timer_running = false;
}

void MaliCsfScheduler::timer_restart(Group& g, Queue& q, uint64_t now) {
  q.timer_running = false;
  q.timer_left = kJobTimeoutUs;
  timer_resume(g, q, now);
}

void MaliCsfScheduler::check_timeouts(uint64_t now) {
  for (Group* g : resident_) {
    if (!g || g->timed_out) continue;
    for (uint32_t j = 0; j < g->queue_count; ++j) {
      Queue& q = *g->queues[j];
      if (!q.timer_running || now - q.timer_since < q.timer_left) continue;
      timer_pause(q, now);
      g->timed_out = true;
      ++counters_.timeouts;
      tick_now_ = true;   // the tick terminates it
      break;
    }
  }
}

// --- The tick (10.6).

void MaliCsfScheduler::ask_reset() {
  if (!reset_asked_) {
    reset_asked_ = true;
    ++counters_.resets_requested;
    host_.request_reset();
  }
  tick_now_ = false;
  next_tick_at_ = 0;
}

void MaliCsfScheduler::unbind_slot(Group& g) {
  if (g.where != Where::Resident) return;
  const uint32_t slot = static_cast<uint32_t>(g.slot);
  if (slots_.unbind(slot) != Status::Ok) [[unlikely]] ask_reset();   // (still Active: only a reset can free it)
  host_.release_as(g.desc.vm);
  resident_[slot] = nullptr;
  g.slot = -1;
  g.where = Where::None;
  const uint64_t now = time_.now_us();
  for (uint32_t j = 0; j < g.queue_count; ++j) timer_pause(*g.queues[j], now);
}

void MaliCsfScheduler::evict(uint32_t suspend_mask, uint32_t terminate_mask) {
  if (terminate_mask) {
    uint32_t lost = 0;
    if (slots_.terminate(terminate_mask, &lost) != Status::Ok) [[unlikely]] ask_reset();
    for (uint32_t rest = terminate_mask; rest != 0; rest &= rest - 1) {
      Group& g = *resident_[__builtin_ctz(rest)];
      ++counters_.terminations;
      unbind_slot(g);
      terminate_group(g);
    }
  }
  if (suspend_mask == 0) return;
  // Can each still run, before a timeout marks it (10.5: such a group is also innocent).
  SuspendResult r;
  if (slots_.suspend(suspend_mask, FlushStep{&flush_thunk, this}, &r) != Status::Ok) [[unlikely]] ask_reset();
  for (uint32_t rest = suspend_mask; rest != 0; rest &= rest - 1) {
    const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
    Group& g = *resident_[slot];
    if ((r.timed_out >> slot) & 1) {
      g.innocent |= can_run(g);
      g.timed_out = true;
    }
    const bool suspended = (r.suspended >> slot) & 1;
    if (suspended) {
      ++counters_.suspends;
      g.has_saved_state = true;
      for (uint32_t j = 0; j < g.queue_count; ++j) {
        Queue& q = *g.queues[j];
        q.wait = slots_.wait(slot, j);
        q.sync_blocked = q.wait.known && q.wait.sync_wait;
      }
    }
    unbind_slot(g);
    if (!suspended) {
      ++counters_.terminations;
      terminate_group(g);
      continue;
    }
    check_completions(g);
    place(g);
  }
}

bool MaliCsfScheduler::bind_group(Group& g, uint32_t slot, uint32_t csg_priority) {
  uint32_t as = 0;
  const Status acquired = host_.acquire_as(g.desc.vm, &as);
  if (acquired != Status::Ok) [[unlikely]] {
    if (acquired == Status::MmuStuck) ask_reset();
    return false;
  }
  QueueBinding queues[kMaxCsSlots];
  for (uint32_t j = 0; j < g.queue_count; ++j) {
    const SchedulerQueue& d = g.queues[j]->desc;
    queues[j].cs = j;
    queues[j].ringbuf_base = d.ring_va;
    queues[j].ringbuf_size = static_cast<uint32_t>(d.ring.size());
    queues[j].pointers_va = d.pointers_va;
    queues[j].pointers = d.pointers;
    queues[j].priority = d.priority;
  }
  GroupBinding binding;
  binding.allow_compute = g.desc.allow_compute;
  binding.allow_fragment = g.desc.allow_fragment;
  binding.allow_other = g.desc.allow_other;
  binding.max_compute = g.desc.max_compute;
  binding.max_fragment = g.desc.max_fragment;
  binding.max_tiler = g.desc.max_tiler;
  binding.priority = csg_priority;
  binding.as = as;
  binding.suspend_buf = g.desc.suspend_buf;
  binding.protm_suspend_buf = g.desc.protm_suspend_buf;
  uint32_t with_work = 0;
  const Status bound = slots_.bind(slot, binding, ArrayView<const QueueBinding>(queues, g.queue_count), &with_work);
  if (bound != Status::Ok) [[unlikely]] {
    host_.release_as(g.desc.vm);
    if (bound == Status::InvalidArgument) {
      ++counters_.terminations;
      terminate_group(g);
    }
    return false;
  }
  unlist(g);
  resident_[slot] = &g;
  g.slot = static_cast<int32_t>(slot);
  g.where = Where::Resident;
  for (uint32_t j = 0; j < g.queue_count; ++j) g.queues[j]->sync_blocked = false;   // (the firmware evaluates the waits while resident)
  return true;
}

void MaliCsfScheduler::tick_locked() {
  tick_now_ = false;
  if (stopped_ || reset_asked_) return;
  const uint64_t now = time_.now_us();
  const bool early = ticked_ && now - last_tick_at_ < kTickPeriodUs;
  ticked_ = true;
  last_tick_at_ = now;
  ++counters_.ticks;
  counters_.early_ticks += early;
  const uint32_t slot_count = slots_.slot_count();

  // Step 1: STATUS_UPDATE on every resident slot.
  CsgBatch status;
  for (uint32_t s = 0; s < slot_count; ++s)
    if (resident_[s] && slots_.state(s) == CsgState::Active) status.request_events(s, cr::kStatusUpdate);
  if (status.slots()) {
    CsgBatchResult r;
    if (slots_.run(status, &r) != Status::Ok) [[unlikely]] {
      ask_reset();
      return;
    }
  }
  for (uint32_t s = 0; s < slot_count; ++s) {
    Group* g = resident_[s];
    if (!g) continue;
    if (host_.vm_faulty(g->desc.vm)) g->fatal_queues = g->queue_count >= 32 ? 0xFFFFFFFFu : bit(g->queue_count) - 1;
    check_completions(*g);
    g->idle = slots_.idle(s) || !group_has_work(*g);
  }

  // The resident groups of each priority, highest CSG priority first.
  Group* resident[kGroupPriorities][kMaxResidentSlots];
  uint32_t resident_count[kGroupPriorities] = {};
  for (uint32_t s = 0; s < slot_count; ++s) {
    Group* g = resident_[s];
    if (!g) continue;
    const uint32_t p = static_cast<uint32_t>(g->desc.priority);
    uint32_t at = resident_count[p]++;
    while (at > 0 && slots_.priority(static_cast<uint32_t>(resident[p][at - 1]->slot)) < slots_.priority(s)) {
      resident[p][at] = resident[p][at - 1];
      --at;
    }
    resident[p][at] = g;
  }

  Group* picked[kMaxResidentSlots];
  uint32_t count = 0;
  uint32_t vms[kMaxResidentSlots];
  uint32_t vm_count = 0;
  auto is_picked = [&](const Group* g) {
    for (uint32_t i = 0; i < count; ++i)
      if (picked[i] == g) return true;
    return false;
  };
  auto pick = [&](Group* g, bool allow_idle) {
    if (count >= slot_count || is_picked(g) || !can_run(*g) || (g->idle && !allow_idle)) return;
    bool vm_known = false;
    for (uint32_t i = 0; i < vm_count; ++i) vm_known |= vms[i] == g->desc.vm;
    if (!vm_known) {
      if (vm_count >= user_ases_) return;   // a new VM, and every user AS is taken by the picks
      vms[vm_count++] = g->desc.vm;
    }
    picked[count++] = g;
  };

  // Step 2: an early tick keeps the busy resident groups and lets runnable REALTIME groups in, by priority, so that REALTIME groups come before
  // the resident groups of lower priorities (they preempt them at once).
  if (early) {
    for (uint32_t p = kGroupPriorities; p-- > 0;) {
      if (p == static_cast<uint32_t>(GroupPriority::Realtime))
        for (Group* g : run_[p]) pick(g, false);
      for (uint32_t i = 0; i < resident_count[p]; ++i) pick(resident[p][i], false);
    }
  }
  // Step 3: by priority, rotating inside a priority.
  for (uint32_t p = kGroupPriorities; p-- > 0;) {
    for (uint32_t i = 1; i < resident_count[p]; ++i) pick(resident[p][i], false);
    for (Group* g : run_[p]) pick(g, false);
    if (resident_count[p]) pick(resident[p][0], false);
  }
  // Step 4: the slots left go to idle groups.
  for (uint32_t p = kGroupPriorities; p-- > 0;) {
    for (uint32_t i = 0; i < resident_count[p]; ++i) pick(resident[p][i], true);
    for (Group* g : idle_[p]) pick(g, true);
  }

  // Rotation is needed when non-idle groups of one priority competed and one of them was left out.
  bool rotate = false;
  for (uint32_t p = 0; p < kGroupPriorities; ++p) {
    uint32_t in = 0, out = 0;
    for (uint32_t i = 0; i < resident_count[p]; ++i) {
      Group* g = resident[p][i];
      if (!can_run(*g) || g->idle) continue;
      if (is_picked(g)) ++in;
      else ++out;
    }
    for (Group* g : run_[p]) {
      if (!can_run(*g)) continue;
      if (is_picked(g)) ++in;
      else ++out;
    }
    rotate |= in != 0 && out != 0;
  }

  // Step 5: phase 1.
  uint32_t suspend_mask = 0, terminate_mask = 0;
  for (uint32_t s = 0; s < slot_count; ++s) {
    Group* g = resident_[s];
    if (!g || is_picked(g)) continue;
    if (can_run(*g) && slots_.state(s) == CsgState::Active) suspend_mask |= bit(s);
    else terminate_mask |= bit(s);
  }
  evict(suspend_mask, terminate_mask);
  if (reset_asked_) [[unlikely]] return;
  CsgBatch priorities;
  for (uint32_t i = 0; i < count; ++i) {
    Group* g = picked[i];
    if (g->where != Where::Resident) continue;
    const uint32_t slot = static_cast<uint32_t>(g->slot), wanted = kTopCsgPriority - i;
    if (slots_.priority(slot) == wanted || slots_.state(slot) != CsgState::Active) continue;
    if (slots_.set_priority(slot, wanted) != Status::Ok) [[unlikely]] continue;
    priorities.request_events(slot, cr::kEndpointConfig);
    ++counters_.priority_changes;
  }
  if (priorities.slots()) {
    CsgBatchResult r;
    if (slots_.run(priorities, &r) != Status::Ok) [[unlikely]] {
      ask_reset();
      return;
    }
  }

  // Step 6: phase 2.
  CsgBatch start;
  for (uint32_t i = 0; i < count; ++i) {
    Group* g = picked[i];
    if (g->where == Where::Resident || !can_run(*g)) continue;
    uint32_t slot = slot_count;
    for (uint32_t s = 0; s < slot_count; ++s) {
      if (!resident_[s] && slots_.state(s) == CsgState::Free) {
        slot = s;
        break;
      }
    }
    if (slot == slot_count) [[unlikely]] break;   // (a slot that could not be freed: a reset is pending)
    if (!bind_group(*g, slot, kTopCsgPriority - i)) continue;
    start.request_state(slot, g->has_saved_state ? kCsgResume : kCsgStart);
    start.request_events(slot, cr::kEndpointConfig);
  }
  if (start.slots()) {
    CsgBatchResult r;
    const Status started = slots_.run(start, &r);
    for (uint32_t rest = r.acked; rest != 0; rest &= rest - 1) {
      const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
      Group& g = *resident_[slot];
      if (slots_.state(slot) != CsgState::Active) continue;
      if (g.has_saved_state) ++counters_.resumes;
      else ++counters_.starts;
      g.idle = !group_has_work(g);
      for (uint32_t j = 0; j < g.queue_count; ++j) timer_resume(g, *g.queues[j], time_.now_us());
    }
    if (started != Status::Ok || r.unknown_state) [[unlikely]] {
      ask_reset();
      return;
    }
  }

  // Step 7.
  bool all_idle = true;
  for (uint32_t i = 0; i < count; ++i) all_idle &= picked[i]->idle;
  host_.report_idle(all_idle);
  next_tick_at_ = rotate ? now + kTickPeriodUs : 0;
}

void MaliCsfScheduler::reevaluate_sync_waits() {
  reevaluate_ = false;
  ++counters_.sync_reevaluations;
  for (uint32_t p = 0; p < kGroupPriorities; ++p) {
    for (uint64_t i = 0; i < idle_[p].count();) {
      Group& g = *idle_[p][i];
      for (uint32_t j = 0; j < g.queue_count; ++j) {
        Queue& q = *g.queues[j];
        if (!q.sync_blocked) continue;
        uint64_t seqno = 0;
        if (!host_.read_sync_seqno(g.desc.vm, q.wait.sync_ptr, q.wait.sync64, &seqno)) [[unlikely]] continue;
        if (sync_wait_satisfied(q.wait.condition, q.wait.sync64, seqno, q.wait.reference)) q.sync_blocked = false;
      }
      if (!group_has_work(g)) {
        ++i;
        continue;
      }
      place(g);   // (removes it from this list: the same index now holds the next group)
      tick_now_ = true;
    }
  }
}

void MaliCsfScheduler::handle_pending() {
  for (uint32_t rest = sync_slots_; rest != 0; rest &= rest - 1)
    if (Group* g = resident_group(static_cast<uint32_t>(__builtin_ctz(rest)))) check_completions(*g);
  sync_slots_ = 0;
  for (uint32_t slot = 0; slot < kMaxResidentSlots; ++slot) {
    for (uint32_t rest = oom_[slot]; rest != 0; rest &= rest - 1) {
      const uint32_t cs = static_cast<uint32_t>(__builtin_ctz(rest));
      Group* g = resident_group(slot);
      if (!g || cs >= g->queue_count) continue;
      ++counters_.ooms;
      const Status answered = host_.tiler_oom(slots_, g->desc.vm, slot, cs);
      if (answered != Status::Ok && answered != Status::Lost) [[unlikely]] {
        g->fatal_queues |= bit(cs);
        tick_now_ = true;
      }
    }
    oom_[slot] = 0;
  }
  if (reevaluate_) reevaluate_sync_waits();
  if (tick_now_) tick_locked();
}

// --- Events (10.7).

void MaliCsfScheduler::global_idle() { tick_now_ = true; }

void MaliCsfScheduler::group_idle(uint32_t slot) {
  if (Group* g = resident_group(slot)) g->idle = true;
  tick_now_ = true;
}

void MaliCsfScheduler::progress_timeout(uint32_t slot, uint32_t) {
  Group* g = resident_group(slot);
  if (!g) [[unlikely]] return;
  g->timed_out = true;
  ++counters_.progress_timeouts;
  tick_now_ = true;
}

void MaliCsfScheduler::sync_update(uint32_t slot) {
  sync_slots_ |= bit(slot);
  reevaluate_ = true;
}

void MaliCsfScheduler::queue_fatal(uint32_t slot, uint32_t cs, const CsException& fatal) {
  ++counters_.fatals;
  if (Group* g = resident_group(slot)) g->fatal_queues |= bit(cs);
  if (fatal.unrecoverable()) ask_reset();
  else tick_now_ = !reset_asked_;
}

void MaliCsfScheduler::queue_fault(uint32_t slot, uint32_t cs, const CsException&) {
  ++counters_.faults;
  Group* g = resident_group(slot);
  if (!g || cs >= g->queue_count) [[unlikely]] return;
  const uint64_t extract = slots_.firmware_extract(slot, cs);
  for (Job& job : g->queues[cs]->jobs)
    if (job.ring_start <= extract && extract < job.ring_end) job.error = JobError::Invalid;
}

void MaliCsfScheduler::tiler_oom(uint32_t slot, uint32_t cs) {
  if (slot < kMaxResidentSlots && cs < kMaxCsSlots) oom_[slot] |= bit(cs);
}

void MaliCsfScheduler::protm_pending(uint32_t, uint32_t) { ++counters_.protm_pending; }

// --- Entry points.

void MaliCsfScheduler::handle_job_irq(uint32_t status) {
  kernel::ScopedMutex guard(mutex_);
  slots_.handle_job_irq(status, *this);
  handle_pending();
}

void MaliCsfScheduler::poll() {
  kernel::ScopedMutex guard(mutex_);
  if (stopped_) return;
  const uint64_t now = time_.now_us();
  check_timeouts(now);
  if (tick_now_ || (next_tick_at_ != 0 && now >= next_tick_at_)) tick_locked();
}

uint64_t MaliCsfScheduler::next_deadline_us() {
  kernel::ScopedMutex guard(mutex_);
  if (stopped_ || reset_asked_) return 0;   // (a pending reset: nothing runs until resume_all)
  const uint64_t now = time_.now_us();
  if (tick_now_) return now;
  uint64_t next = next_tick_at_;
  for (Group* g : resident_) {
    if (!g || g->timed_out) continue;
    for (uint32_t j = 0; j < g->queue_count; ++j) {
      const Queue& q = *g->queues[j];
      if (!q.timer_running) continue;
      const uint64_t at = q.timer_since + q.timer_left;
      next = next == 0 || at < next ? at : next;
    }
  }
  return next;
}

void MaliCsfScheduler::tick() {
  kernel::ScopedMutex guard(mutex_);
  tick_locked();
}

Status MaliCsfScheduler::suspend_all() {
  kernel::ScopedMutex guard(mutex_);
  stopped_ = true;
  tick_now_ = false;
  next_tick_at_ = 0;
  uint32_t active = 0, other = 0;
  for (uint32_t s = 0; s < kMaxResidentSlots; ++s) {
    if (!resident_[s]) continue;
    if (slots_.state(s) == CsgState::Active) active |= bit(s);
    else other |= bit(s);
  }
  Status result = Status::Ok;
  if (active) {
    SuspendResult r;
    result = slots_.suspend(active, FlushStep{&flush_thunk, this}, &r);
    for (uint32_t rest = active; rest != 0; rest &= rest - 1) {
      const uint32_t slot = static_cast<uint32_t>(__builtin_ctz(rest));
      Group& g = *resident_[slot];
      if ((r.timed_out >> slot) & 1) {
        g.innocent |= can_run(g);   // a victim of the hang (15.4 step 1)
        g.timed_out = true;
      }
      const bool suspended = (r.suspended >> slot) & 1;
      if (suspended) {
        ++counters_.suspends;
        g.has_saved_state = true;
        for (uint32_t j = 0; j < g.queue_count; ++j) {
          Queue& q = *g.queues[j];
          q.wait = slots_.wait(slot, j);
          q.sync_blocked = q.wait.known && q.wait.sync_wait;
        }
      }
      unbind_slot(g);
      if (!suspended) {
        ++counters_.terminations;
        terminate_group(g);
        continue;
      }
      check_completions(g);
      place(g);
    }
  }
  // Slots that never reached Active (a start that was not answered): nothing to save, the group starts again later.
  for (uint32_t rest = other; rest != 0; rest &= rest - 1) {
    Group& g = *resident_[__builtin_ctz(rest)];
    unbind_slot(g);
    place(g);
  }
  return result;
}

void MaliCsfScheduler::resume_all() {
  kernel::ScopedMutex guard(mutex_);
  stopped_ = false;
  reset_asked_ = false;
  for (Group& g : groups_) {
    if (g.where == Where::Resident) continue;   // (suspend_all was not called: leave them to the tick)
    if (!can_run(g)) {
      if (!g.terminated) ++counters_.terminations;
      terminate_group(g);
      continue;
    }
    place(g);
  }
  tick_locked();
}

void MaliCsfScheduler::abandon_all() {
  kernel::ScopedMutex guard(mutex_);
  stopped_ = true;
  tick_now_ = false;
  next_tick_at_ = 0;
  const uint64_t now = time_.now_us();
  for (Group& g : groups_) {
    if (g.where == Where::Resident) {
      // (no firmware to ask: the slot is only forgotten)
      host_.release_as(g.desc.vm);
      resident_[static_cast<uint32_t>(g.slot)] = nullptr;
      g.slot = -1;
      g.where = Where::None;
      for (uint32_t j = 0; j < g.queue_count; ++j) timer_pause(*g.queues[j], now);
    }
    if (!g.terminated) ++counters_.terminations;
    terminate_group(g);
  }
  slots_.reset_all();
}

SchedulerCounters MaliCsfScheduler::counters() {
  kernel::ScopedMutex guard(mutex_);
  return counters_;
}

int32_t MaliCsfScheduler::slot_of(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  return g ? g->slot : -1;
}

uint32_t MaliCsfScheduler::resident_count() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (Group* g : resident_) n += g != nullptr;
  return n;
}

bool MaliCsfScheduler::runnable(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  return g && g->where == Where::Run;
}

bool MaliCsfScheduler::idle_listed(uint32_t handle) {
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  return g && g->where == Where::Idle;
}

uint64_t MaliCsfScheduler::queue_timeout_left_us(uint32_t handle, uint32_t queue) {
  kernel::ScopedMutex guard(mutex_);
  Group* g = find(handle);
  if (!g || queue >= g->queue_count) [[unlikely]] return 0;
  const Queue& q = *g->queues[queue];
  if (!q.timer_running) return q.timer_left;
  const uint64_t ran = time_.now_us() - q.timer_since;
  return ran >= q.timer_left ? 0 : q.timer_left - ran;
}

}  // namespace hardware::mali_csf
