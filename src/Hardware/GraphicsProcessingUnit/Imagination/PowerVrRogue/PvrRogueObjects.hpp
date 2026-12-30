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

// The firmware-visible objects of one PowerVR Rogue device and the jobs in flight on it (docs/Hardware/Imagination/PowerVrRogue.md section 10, the
// destruction rules of contexts, HWRT data sets and free lists; section 15, hard-reset steps 4 and 8; section 17, the objects user space creates):
//
//   live objects     every context, HWRT data set, free list and partial-render buffer the device created, so that a hard reset writes them all again (step 4) and restarts
//                    the queues (step 8: timelines set to the last issued number, contexts with jobs pending faulted, their fences failed), and so that
//                    a lost device fails every fence.
//   jobs in flight   each submitted job holds its context, its HWRT data set and the contexts it waits on until its sequence number signals (the
//                    firmware reads their objects until then); retire_jobs() reads the timelines and lets the finished ones go.
//   destruction      destroy_*() takes the object off the live list onto the list of objects to clean up; collect() (the device's housekeeping)
//                    sends CLEANUP for those no job and no other object holds any more: Ok frees it, CLEANUP_BUSY (or a KCCB that does not take
//                    the command) leaves it for the next run. A free list is cleaned while it is still in the device's registry, so that a grow
//                    request the firmware still has outstanding is answered (PvrRogueFreeList::cleanup drains the FWCCB between its two tries).
//
// Locking: one mutex over the lists. Lists are copied out (SharedPointer copies) before any firmware command is sent, so no KCCB wait, FWCCB drain or
// fence signal happens inside it except the timeline reads and fence signals of retire_jobs, which take no other lock of this unit. During a hard
// reset (begin_reset .. end_reset) retire_jobs does nothing, so the timeline words the reset rewrites are never read as completions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueFreeListRegistry.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueJob.hpp"
#include "Hardware/GraphicsProcessingUnit/Imagination/PowerVrRogue/PvrRogueZsBuffer.hpp"
#include "ObjectContainer/List.hpp"

namespace hardware::pvr_rogue {

class PvrRogueObjects {
 public:
  explicit PvrRogueObjects(allocators::IAllocator& allocator)
      : contexts_(allocator), hwrt_(allocator), free_lists_(allocator), zs_buffers_(allocator), dead_contexts_(allocator), dead_hwrt_(allocator),
        dead_free_lists_(allocator), dead_zs_buffers_(allocator), jobs_(allocator), references_(allocator), scratch_contexts_(allocator),
        scratch_hwrt_(allocator), scratch_free_lists_(allocator), scratch_zs_buffers_(allocator) {}
  ~PvrRogueObjects() { clear(); }
  PvrRogueObjects(const PvrRogueObjects&) = delete;
  PvrRogueObjects& operator=(const PvrRogueObjects&) = delete;

  // A server_common_context_id unique per device (never 0).
  uint32_t allocate_context_id();

  [[nodiscard]] bool add_context(const SharedPointer<PvrRogueContext>& context);
  [[nodiscard]] bool add_hwrt(const SharedPointer<PvrRogueHwrtSet>& set);
  [[nodiscard]] bool add_free_list(const SharedPointer<PvrRogueFreeList>& list);
  [[nodiscard]] bool add_zs_buffer(const SharedPointer<PvrRogueZsBuffer>& buffer);
  // Destruction: NotFound if the object is not a live object of this device; NoMemory if it cannot be put on the cleanup list (it stays live).
  [[nodiscard]] GpuStatus destroy_context(const PvrRogueContext* context);
  [[nodiscard]] GpuStatus destroy_hwrt(const PvrRogueHwrtSet* set);
  [[nodiscard]] GpuStatus destroy_free_list(const PvrRogueFreeList* list);
  [[nodiscard]] GpuStatus destroy_zs_buffer(const PvrRogueZsBuffer* buffer);
  uint32_t live_count();
  uint32_t pending_cleanups();

  // Jobs. reserve_jobs() makes room so that track() cannot fail once the jobs are in the firmware's hands.
  [[nodiscard]] bool reserve_jobs(uint32_t jobs, uint32_t references);
  void track(const JobDesc& job, const SubmittedJob& submitted);
  // Signals what the timelines show finished and lets those jobs go; returns the number let go.
  uint32_t retire_jobs();
  uint32_t jobs_in_flight() const { return __atomic_load_n(&in_flight_, __ATOMIC_ACQUIRE); }

  // CLEANUP for every destroyed object nothing holds any more; returns the number still waiting. A partial-render buffer is cleaned while still in
  // `zs_registry` (a backing request may still be answered), then taken out of it, unbacked through `flusher` and freed.
  uint32_t collect(PvrRogueFwRuntime& runtime, IFwccbHandler& drain, PvrRogueFreeListRegistry& registry, PvrRogueZsBufferRegistry& zs_registry,
                   IMmuFlusher& flusher);
  // The destroyed objects collect() would send CLEANUP for now (nothing holds them).
  uint32_t collectable(PvrRogueFreeListRegistry& registry, PvrRogueZsBufferRegistry& zs_registry);

  // Hard reset: begin (before step 4: completions read one last time, then no more), step 4 (every context and HWRT set written again; the free lists
  // are written by the registry), end (step 8: the queues restarted, then the jobs let go).
  void begin_reset();
  void write_objects();
  void end_reset();
  // The device is lost: every context faulted and its fences failed, the jobs let go, the destroyed objects freed without CLEANUP.
  void abandon();
  // The device stops: every object's firmware memory freed (an owner still holding one holds an empty object), every list emptied.
  void clear();

 private:
  struct Job {
    SharedPointer<PvrRogueContext> context;
    PvrRogueQueue* queue = nullptr;   // inside `context`
    uint64_t sequence = 0;
    SharedPointer<PvrRogueHwrtSet> hwrt;
    SharedPointer<PvrRogueZsBuffer> pr_buffers[kPrBufferKinds];
  };
  // A context a job waits on, held while that job is in flight (its queue lives as long as the job's own entry).
  struct Reference {
    SharedPointer<PvrRogueContext> context;
    const PvrRogueQueue* queue = nullptr;
    uint64_t sequence = 0;
  };

  uint32_t retire_locked();
  static bool unheld(const SharedPointer<PvrRogueFreeList>& list, PvrRogueFreeListRegistry& registry);
  static bool unheld(const SharedPointer<PvrRogueZsBuffer>& buffer, PvrRogueZsBufferRegistry& registry);
  template <class T>
  [[nodiscard]] static GpuStatus move_to_dead(List<SharedPointer<T>>& live, List<SharedPointer<T>>& dead, const T* object);
  template <class F>
  void for_each_context(F&& f);

  kernel::Mutex mutex_;
  List<SharedPointer<PvrRogueContext>> contexts_;
  List<SharedPointer<PvrRogueHwrtSet>> hwrt_;
  List<SharedPointer<PvrRogueFreeList>> free_lists_;
  List<SharedPointer<PvrRogueZsBuffer>> zs_buffers_;
  List<SharedPointer<PvrRogueContext>> dead_contexts_;
  List<SharedPointer<PvrRogueHwrtSet>> dead_hwrt_;
  List<SharedPointer<PvrRogueFreeList>> dead_free_lists_;
  List<SharedPointer<PvrRogueZsBuffer>> dead_zs_buffers_;
  List<Job> jobs_;
  List<Reference> references_;
  // collect()'s copies (only collect() uses them, under collect_mutex_).
  kernel::Mutex collect_mutex_;
  List<SharedPointer<PvrRogueContext>> scratch_contexts_;
  List<SharedPointer<PvrRogueHwrtSet>> scratch_hwrt_;
  List<SharedPointer<PvrRogueFreeList>> scratch_free_lists_;
  List<SharedPointer<PvrRogueZsBuffer>> scratch_zs_buffers_;
  uint32_t next_context_id_ = 1;
  uint32_t in_flight_ = 0;
  bool resetting_ = false;
};

}  // namespace hardware::pvr_rogue
