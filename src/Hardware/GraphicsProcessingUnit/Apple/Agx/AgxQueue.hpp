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

// User VMs, user queues and the building of a submit (Agx.md 9.1.2, 9.1.6, 10.2, 10.10 to 10.16, 17.3 to 17.5).
//
// AgxUserVm is a VM_CREATE address space (AgxVm) plus what the kernel keeps for it: the buffer objects ever bound in it (kept alive until
// the VM goes, so a GPU mapping never outlives its pages), the number of submits in flight on it and its user context. The context table
// (AgxContextTable) gives a VM one of the 63 user contexts when it gets work (9.1.2, 10.10): a free one, else that of the VM idle longest;
// the binding is written under the handoff lock and stays until the context is taken for another VM or the VM is destroyed.
//
// AgxUserQueue is a QUEUE_CREATE queue: the shared context objects (AgxQueueContext), the vertex, fragment and compute work queues at the
// firmware priority 3 - priority, and the tiler heap. Its teardown (the last reference gone, so no submit uses it) retires the
// GpuContextData, has the firmware destroy the context (DestroyContext, waited for), and only then frees the work queues and the heap; when
// the firmware cannot be reached the memory stays allocated rather than being freed under a firmware that may still read it.
//
// agx_build_submit() turns a parsed plan into firmware work (17.5 item 7): per render a tiler-heap binding (10.13), a scene, the RenderJob,
// the user barriers of 10.10 on the vertex work queue, the fragment pass then the vertex pass queued; per compute command the ComputeJob
// with its user barriers on the compute work queue. Everything it allocated is listed in the AgxSubmitWork, which the device releases once
// the submit's fence signalled.
#pragma once
#include <stdint.h>
#include "AgxCompute.hpp"
#include "AgxGpu.hpp"
#include "AgxObjects.hpp"
#include "AgxRender.hpp"
#include "AgxSubmit.hpp"
#include "AgxSync.hpp"
#include "AgxTilerHeap.hpp"
#include "AgxUapi.hpp"
#include "AgxVm.hpp"
#include "AgxWorkQueue.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::agx {

class AgxContextTable;

class AgxUserVm {
 public:
  AgxUserVm(allocators::IAllocator& allocator, AgxGpu& gpu, AgxContextTable& contexts, uint32_t id);
  // Unbinds the context (if any) and frees the address space. Only once no submit uses the VM (they hold references).
  ~AgxUserVm();
  AgxUserVm(const AgxUserVm&) = delete;
  AgxUserVm& operator=(const AgxUserVm&) = delete;

  [[nodiscard]] Status create(uint64_t kernel_start, uint64_t kernel_end);
  // One bind operation. A bind keeps `gem` alive while any page of it stays mapped in this VM (a later bind over the range or an unbind
  // that covers its last mapped page lets it go: the TLB was invalidated by then). Invalid when a VM-private object of another VM is named.
  [[nodiscard]] Status bind(const AgxBindOp& op, const SharedPointer<AgxGemObject>& gem);
  // Objects the VM keeps alive (for the tests).
  uint32_t kept_objects() const;

  uint32_t id() const { return id_; }
  AgxVm& vm() { return vm_; }
  uint32_t in_flight() const { return __atomic_load_n(&in_flight_, __ATOMIC_ACQUIRE); }

 private:
  friend class AgxContextTable;
  AgxGpu& gpu_;
  AgxContextTable& contexts_;
  AgxVm vm_;
  // A mapped range [start, end) of one kept object, and the objects with how many ranges map them.
  struct Mapping {
    uint64_t start = 0, end = 0;
    const AgxGemObject* gem = nullptr;
  };
  struct Kept {
    SharedPointer<AgxGemObject> gem;
    uint64_t ranges = 0;
  };
  // Takes [start, end) out of the mappings (splitting one that covers it on both sides) and drops the objects no range maps any more.
  void forget_locked(uint64_t start, uint64_t end);
  void count_locked(const AgxGemObject* gem, int64_t delta);

  mutable kernel::Mutex lock_;
  List<Mapping> mappings_;
  List<Kept> kept_;
  uint32_t id_;
  uint32_t in_flight_ = 0;   // submits holding the VM's context (AgxContextTable::acquire / release)
};

class AgxContextTable {
 public:
  static constexpr uint32_t kContexts = 64;   // 0 is the firmware's
  explicit AgxContextTable(AgxGpu& gpu) : gpu_(gpu) {}
  AgxContextTable(const AgxContextTable&) = delete;
  AgxContextTable& operator=(const AgxContextTable&) = delete;

  // Binds `vm` to a context if it has none and counts one submit on it. Busy when all 63 contexts belong to VMs with work in flight (or
  // the firmware is running the one chosen): the caller waits for completions. TimedOut when the handoff lock cannot be taken.
  [[nodiscard]] Status acquire(AgxUserVm& vm);
  // A submit on `vm` is done with its context.
  void release(AgxUserVm& vm);
  // `vm` is being destroyed: its context is unbound. Busy while submits are in flight on it.
  [[nodiscard]] Status forget(AgxUserVm& vm);
  uint32_t owner_id(uint32_t context) const;

 private:
  [[nodiscard]] Status unbind_locked(uint32_t context);
  AgxGpu& gpu_;
  mutable kernel::Mutex lock_;
  AgxUserVm* owners_[kContexts] = {};
  uint64_t last_use_[kContexts] = {};
  uint64_t clock_ = 0;
};

class AgxUserQueue {
 public:
  AgxUserQueue(allocators::IAllocator& allocator, AgxGpu& gpu, AgxBufferManager& manager, const SharedPointer<AgxUserVm>& vm, uint32_t queue_id);
  ~AgxUserQueue();
  AgxUserQueue(const AgxUserQueue&) = delete;
  AgxUserQueue& operator=(const AgxUserQueue&) = delete;

  // The user priority (0 low, 1 medium) and the USC base. OutOfMemory leaves nothing allocated.
  [[nodiscard]] Status create(uint32_t user_priority, uint64_t usc_exec_base);
  // Teardown as in the header: Ok when the memory was freed, the DestroyContext status otherwise (the memory is then kept).
  [[nodiscard]] Status teardown();

  uint32_t id() const { return queue_id_; }
  uint32_t firmware_priority() const { return firmware_priority_; }
  uint64_t usc_exec_base() const { return usc_exec_base_; }
  AgxUserVm& user_vm() { return *vm_; }
  AgxQueueContext& context() { return context_; }
  AgxWorkQueue& work_queue(uint32_t pipe) { return pipe == wq::kPipeVertex ? vertex_ : pipe == wq::kPipeFragment ? fragment_ : compute_; }
  AgxTilerHeap& heap() { return heap_; }
  // The last completion of a subqueue's work before a submit, when it still has work pending (10.10 barrier index 0).
  bool previous(uint32_t subqueue, AgxBarrierWait* out) const;
  // One submit is built at a time per queue.
  kernel::Mutex& submit_lock() { return submit_lock_; }

 private:
  AgxGpu& gpu_;
  SharedPointer<AgxUserVm> vm_;
  AgxQueueContext context_;
  AgxWorkQueue vertex_, fragment_, compute_;
  AgxTilerHeap heap_;
  kernel::Mutex submit_lock_;
  uint32_t queue_id_;
  uint32_t firmware_priority_ = 0;
  uint64_t usc_exec_base_ = 0;
  bool created_ = false;
};

// Everything one submit allocated, released once all its commands completed or failed.
struct AgxSubmitWork {
  explicit AgxSubmitWork(allocators::IAllocator& a)
      : allocator(a), renders(a), scenes(a), computes(a), barriers(a), timestamps(a) {}
  allocators::IAllocator& allocator;
  uint64_t id = 0;
  uint64_t cookie = 0;                  // the tracker's
  SharedPointer<AgxUserQueue> queue;
  AgxFenceRef fence;
  List<UniquePointer<AgxRenderJob>> renders;
  List<UniquePointer<AgxScene>> scenes;
  List<UniquePointer<AgxComputeJob>> computes;
  List<AgxAllocation> barriers;         // user barriers (GPU read-only heap)
  List<SharedPointer<AgxTimestampObject>> timestamps;
  uint32_t heap_renders = 0;            // prepare_render() calls to match with render_retired()
  bool context_held = false;            // AgxContextTable::acquire() done
  bool kicked = false;                  // Globals pending_submissions incremented
  bool done = false;                    // the tracker reported it finished (under the device's works lock)
};

// What a submit build needs from the device.
class IAgxSubmitHost {
 public:
  // A resource was busy (ring, slot, context, tiler-heap slot): let completions happen. TimedOut ends the build.
  [[nodiscard]] virtual Status wait_for_progress() = 0;
  // A (handle, offset) timestamp pair of the command's file: the firmware address and a reference kept with the submit. NotFound for an
  // unknown handle, Range for offset + 8 beyond the object.
  [[nodiscard]] virtual Status timestamp(uint32_t handle, uint32_t offset, uint64_t* address, SharedPointer<AgxTimestampObject>* keep) = 0;
  virtual AgxEventRouter& router() = 0;
  virtual AgxContextTable& contexts() = 0;
  // Globals pending_submissions + 1 and KICKFW (10.10), before the submit's commands are queued.
  [[nodiscard]] virtual Status kick() = 0;

 protected:
  constexpr IAgxSubmitHost() = default;
  ~IAgxSubmitHost() = default;
};

// Builds and queues `plan` (validated by agx_parse_submit) on `queue`, recording what it allocated in `work`. The commands report
// `work.cookie` to the completion sink (two completions per render, one per compute command). On failure the commands not queued are
// returned through `*queued_completions` (those queued run and complete normally) and everything not queued is released.
[[nodiscard]] Status agx_build_submit(AgxGpu& gpu, AgxUserQueue& queue, const AgxSubmitPlan& plan, IAgxSubmitHost& host, AgxSubmitWork& work,
                                      uint32_t* queued_completions);
// Releases what a submit allocated (its fence has signalled, or it never queued anything).
void agx_release_submit(AgxGpu& gpu, AgxContextTable& contexts, AgxSubmitWork& work);

}  // namespace hardware::agx
