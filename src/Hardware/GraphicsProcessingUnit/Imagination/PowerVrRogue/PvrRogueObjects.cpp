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

#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueObjects.hpp"
#include "Utility/Move.hpp"

namespace hardware::pvr_rogue {
namespace {

template <class T>
void remove_object(List<SharedPointer<T>>& list, const T* object) {
  for (uint64_t i = 0; i < list.count(); ++i) {
    if (list[i].get() == object) {
      (void)list.remove_at(i);
      return;
    }
  }
}

// Keeps the elements `keep` says to keep, in order, and drops the rest; returns the number dropped.
template <class T, class F>
uint32_t compact(List<T>& list, F&& keep) {
  uint64_t kept = 0;
  const uint64_t count = list.count();
  for (uint64_t i = 0; i < count; ++i) {
    if (!keep(list[i])) continue;
    if (kept != i) list[kept] = util::move(list[i]);
    ++kept;
  }
  for (uint64_t i = count; i > kept; --i) (void)list.remove_at(i - 1);
  return static_cast<uint32_t>(count - kept);
}

}  // namespace

uint32_t PvrRogueObjects::allocate_context_id() {
  kernel::ScopedMutex guard(mutex_);
  // IDs in use are skipped once the counter wraps (every live and destroyed context has one).
  for (uint64_t tries = 0; tries <= contexts_.count() + dead_contexts_.count(); ++tries) {
    const uint32_t id = next_context_id_;
    next_context_id_ = next_context_id_ == UINT32_MAX ? 1 : next_context_id_ + 1;
    bool used = false;
    for (const SharedPointer<PvrRogueContext>& c : contexts_) used |= c->id() == id;
    for (const SharedPointer<PvrRogueContext>& c : dead_contexts_) used |= c->id() == id;
    if (!used) return id;
  }
  return next_context_id_;   // (not reached: more IDs than objects)
}

bool PvrRogueObjects::add_context(const SharedPointer<PvrRogueContext>& context) {
  if (!context || !context->ready()) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  return contexts_.push_back(context);
}

bool PvrRogueObjects::add_hwrt(const SharedPointer<PvrRogueHwrtSet>& set) {
  if (!set || !set->ready()) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  return hwrt_.push_back(set);
}

bool PvrRogueObjects::add_free_list(const SharedPointer<PvrRogueFreeList>& list) {
  if (!list || !list->ready()) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  return free_lists_.push_back(list);
}

bool PvrRogueObjects::add_zs_buffer(const SharedPointer<PvrRogueZsBuffer>& buffer) {
  if (!buffer || !buffer->ready()) [[unlikely]] return false;
  kernel::ScopedMutex guard(mutex_);
  return zs_buffers_.push_back(buffer);
}

template <class T>
GpuStatus PvrRogueObjects::move_to_dead(List<SharedPointer<T>>& live, List<SharedPointer<T>>& dead, const T* object) {
  for (uint64_t i = 0; i < live.count(); ++i) {
    if (live[i].get() != object) continue;
    if (!dead.push_back(live[i])) [[unlikely]] return GpuStatus::NoMemory;
    (void)live.remove_at(i);
    return GpuStatus::Ok;
  }
  return GpuStatus::NotFound;
}

GpuStatus PvrRogueObjects::destroy_context(const PvrRogueContext* context) {
  kernel::ScopedMutex guard(mutex_);
  return move_to_dead(contexts_, dead_contexts_, context);
}

GpuStatus PvrRogueObjects::destroy_hwrt(const PvrRogueHwrtSet* set) {
  kernel::ScopedMutex guard(mutex_);
  return move_to_dead(hwrt_, dead_hwrt_, set);
}

GpuStatus PvrRogueObjects::destroy_free_list(const PvrRogueFreeList* list) {
  kernel::ScopedMutex guard(mutex_);
  return move_to_dead(free_lists_, dead_free_lists_, list);
}

GpuStatus PvrRogueObjects::destroy_zs_buffer(const PvrRogueZsBuffer* buffer) {
  kernel::ScopedMutex guard(mutex_);
  return move_to_dead(zs_buffers_, dead_zs_buffers_, buffer);
}

uint32_t PvrRogueObjects::live_count() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(contexts_.count() + hwrt_.count() + free_lists_.count() + zs_buffers_.count());
}

uint32_t PvrRogueObjects::pending_cleanups() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(dead_contexts_.count() + dead_hwrt_.count() + dead_free_lists_.count() + dead_zs_buffers_.count());
}

// --- Jobs.

bool PvrRogueObjects::reserve_jobs(uint32_t jobs, uint32_t references) {
  kernel::ScopedMutex guard(mutex_);
  return jobs_.reserve(jobs_.count() + jobs) && references_.reserve(references_.count() + references);
}

void PvrRogueObjects::track(const JobDesc& job, const SubmittedJob& submitted) {
  kernel::ScopedMutex guard(mutex_);
  // (room was reserved: these cannot fail)
  (void)jobs_.push_back(Job{job.context, submitted.queue, submitted.sequence, job.hwrt, {job.pr_buffers[0], job.pr_buffers[1]}});
  for (const JobDependency& dependency : job.dependencies) {
    if (dependency.context && dependency.context.get() != job.context.get()) {
      (void)references_.push_back(Reference{dependency.context, submitted.queue, submitted.sequence});
    }
  }
  __atomic_add_fetch(&in_flight_, 1u, __ATOMIC_ACQ_REL);
}

uint32_t PvrRogueObjects::retire_locked() {
  if (resetting_ || jobs_.count() == 0) return 0;
  for (Job& job : jobs_) (void)job.queue->update_completed();
  // The references first: the queues they name belong to jobs still on the list.
  (void)compact(references_, [](const Reference& r) { return !r.queue->fences().finished(r.sequence); });
  const uint32_t retired = compact(jobs_, [](const Job& j) { return !j.queue->fences().finished(j.sequence); });
  if (retired != 0) __atomic_sub_fetch(&in_flight_, retired, __ATOMIC_ACQ_REL);
  return retired;
}

uint32_t PvrRogueObjects::retire_jobs() {
  kernel::ScopedMutex guard(mutex_);
  return retire_locked();
}

// --- Destruction.

uint32_t PvrRogueObjects::collect(PvrRogueFwRuntime& runtime, IFwccbHandler& drain, PvrRogueFreeListRegistry& registry,
                                  PvrRogueZsBufferRegistry& zs_registry, IMmuFlusher& flusher) {
  kernel::ScopedMutex collecting(collect_mutex_);
  // Contexts and HWRT data sets nothing holds but this list (a job in flight holds its own).
  {
    kernel::ScopedMutex guard(mutex_);
    for (const SharedPointer<PvrRogueContext>& c : dead_contexts_) {
      if (c.use_count() == 1) (void)scratch_contexts_.push_back(c);
    }
    for (const SharedPointer<PvrRogueHwrtSet>& s : dead_hwrt_) {
      if (s.use_count() == 1) (void)scratch_hwrt_.push_back(s);
    }
  }
  for (const SharedPointer<PvrRogueContext>& c : scratch_contexts_) {
    if (c->cleanup(runtime) != GpuStatus::Ok) continue;   // busy or not answered: the next run tries again
    c->release();
    kernel::ScopedMutex guard(mutex_);
    remove_object(dead_contexts_, c.get());
  }
  for (const SharedPointer<PvrRogueHwrtSet>& s : scratch_hwrt_) {
    if (s->cleanup(runtime) != GpuStatus::Ok) continue;
    s->release();
    kernel::ScopedMutex guard(mutex_);
    remove_object(dead_hwrt_, s.get());
  }
  scratch_contexts_.clear();
  scratch_hwrt_.clear();   // (the HWRT data sets freed here let go of their free lists)
  // Free lists no HWRT data set holds any more (the registry's reference aside).
  {
    kernel::ScopedMutex guard(mutex_);
    for (const SharedPointer<PvrRogueFreeList>& l : dead_free_lists_) {
      if (unheld(l, registry)) (void)scratch_free_lists_.push_back(l);
    }
  }
  for (const SharedPointer<PvrRogueFreeList>& l : scratch_free_lists_) {
    if (l->cleanup(runtime, drain) != GpuStatus::Ok) continue;
    registry.remove(l.get());
    l->release();
    kernel::ScopedMutex guard(mutex_);
    remove_object(dead_free_lists_, l.get());
  }
  scratch_free_lists_.clear();
  // Partial-render buffers no job holds any more (the registry's reference aside).
  {
    kernel::ScopedMutex guard(mutex_);
    for (const SharedPointer<PvrRogueZsBuffer>& b : dead_zs_buffers_) {
      if (unheld(b, zs_registry)) (void)scratch_zs_buffers_.push_back(b);
    }
  }
  for (const SharedPointer<PvrRogueZsBuffer>& b : scratch_zs_buffers_) {
    if (b->cleanup(runtime) != GpuStatus::Ok) continue;
    zs_registry.remove(b.get());
    b->release(&flusher);
    kernel::ScopedMutex guard(mutex_);
    remove_object(dead_zs_buffers_, b.get());
  }
  scratch_zs_buffers_.clear();
  return pending_cleanups();
}

bool PvrRogueObjects::unheld(const SharedPointer<PvrRogueZsBuffer>& buffer, PvrRogueZsBufferRegistry& registry) {
  uint32_t registered = 0;
  {
    const SharedPointer<PvrRogueZsBuffer> found = registry.find(buffer->id());
    registered = found.get() == buffer.get() ? 1 : 0;
  }
  return buffer.use_count() == 1 + registered;
}

bool PvrRogueObjects::unheld(const SharedPointer<PvrRogueFreeList>& list, PvrRogueFreeListRegistry& registry) {
  uint32_t registered = 0;
  {
    const SharedPointer<PvrRogueFreeList> found = registry.find(list->id());
    registered = found.get() == list.get() ? 1 : 0;
  }
  return list.use_count() == 1 + registered;
}

uint32_t PvrRogueObjects::collectable(PvrRogueFreeListRegistry& registry, PvrRogueZsBufferRegistry& zs_registry) {
  kernel::ScopedMutex guard(mutex_);
  uint32_t n = 0;
  for (const SharedPointer<PvrRogueContext>& c : dead_contexts_) n += c.use_count() == 1;
  for (const SharedPointer<PvrRogueHwrtSet>& s : dead_hwrt_) n += s.use_count() == 1;
  for (const SharedPointer<PvrRogueFreeList>& l : dead_free_lists_) n += unheld(l, registry);
  for (const SharedPointer<PvrRogueZsBuffer>& b : dead_zs_buffers_) n += unheld(b, zs_registry);
  return n;
}

// --- Hard reset and loss.

template <class F>
void PvrRogueObjects::for_each_context(F&& f) {
  for (const SharedPointer<PvrRogueContext>& c : contexts_) f(*c);
  for (const SharedPointer<PvrRogueContext>& c : dead_contexts_) f(*c);
}

void PvrRogueObjects::begin_reset() {
  kernel::ScopedMutex guard(mutex_);
  (void)retire_locked();   // what finished before the core stopped counts as done
  for_each_context([](PvrRogueContext& c) {
    for (uint32_t q = 0; q < c.queue_count(); ++q) (void)c.queue(q)->update_completed();
  });
  resetting_ = true;
}

void PvrRogueObjects::write_objects() {
  kernel::ScopedMutex guard(mutex_);
  for_each_context([](PvrRogueContext& c) { c.write_objects(); });
  for (const SharedPointer<PvrRogueHwrtSet>& s : hwrt_) s->write_objects();
  for (const SharedPointer<PvrRogueHwrtSet>& s : dead_hwrt_) s->write_objects();
}

void PvrRogueObjects::end_reset() {
  kernel::ScopedMutex guard(mutex_);
  for_each_context([](PvrRogueContext& c) { c.restart_after_reset(); });
  resetting_ = false;
  (void)retire_locked();   // every job was finished or failed by the restart
}

void PvrRogueObjects::abandon() {
  kernel::ScopedMutex guard(mutex_);
  for_each_context([](PvrRogueContext& c) { c.abandon(); });
  references_.clear();
  jobs_.clear();
  __atomic_store_n(&in_flight_, 0u, __ATOMIC_RELEASE);
  resetting_ = false;
  // The firmware runs no more: the destroyed objects need no CLEANUP.
  for (const SharedPointer<PvrRogueContext>& c : dead_contexts_) c->release();
  for (const SharedPointer<PvrRogueHwrtSet>& s : dead_hwrt_) s->release();
  for (const SharedPointer<PvrRogueFreeList>& l : dead_free_lists_) l->release();
  for (const SharedPointer<PvrRogueZsBuffer>& b : dead_zs_buffers_) b->release(nullptr);   // (their pages go with the VM context's mappings)
  dead_contexts_.clear();
  dead_hwrt_.clear();
  dead_free_lists_.clear();
  dead_zs_buffers_.clear();
}

void PvrRogueObjects::clear() {
  abandon();
  kernel::ScopedMutex guard(mutex_);
  for (const SharedPointer<PvrRogueContext>& c : contexts_) c->release();
  for (const SharedPointer<PvrRogueHwrtSet>& s : hwrt_) s->release();
  for (const SharedPointer<PvrRogueFreeList>& l : free_lists_) l->release();
  for (const SharedPointer<PvrRogueZsBuffer>& b : zs_buffers_) b->release(nullptr);
  contexts_.clear();
  hwrt_.clear();
  free_lists_.clear();
  zs_buffers_.clear();
}

}  // namespace hardware::pvr_rogue
