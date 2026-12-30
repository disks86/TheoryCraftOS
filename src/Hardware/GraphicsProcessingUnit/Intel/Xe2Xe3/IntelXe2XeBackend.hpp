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

// The xe interface's backend of an Xe2/Xe3 device (IntelMem's IIntelMemXeBackend; docs/Hardware/Intel/Xe2Xe3.md 9, 10, 17): buffer
// objects in system memory and in local memory (IntelXe2Vram), address spaces over IntelXe2PageTable (9.3) with their TLB invalidation
// (9.4), bind jobs, exec queues on the GuC submission backend (IntelXe2Submission) and the fences of every job.
//
// Objects. System memory is allocated in zeroed chunks of up to 2 MiB (2 MiB aligned when they are that large, so 2 MiB pages can map
// them); local memory in power-of-two blocks of the buddy allocator, cleared on the GPU by kernel clear jobs on the primary GT's
// migration queue (9.8: MEM_SET, and the CCS with flat CCS) before anything can map them: the clear's fence is a dependency of every
// bind of the object. Placement takes local memory first when the placement allows it, then system memory; a full region falls back to
// the next one. With DEFER_BACKING the memory is allocated at the first map (or prefetch). Purgeable objects (DONTNEED) that no VM maps
// are purged when an allocation finds its region full: their memory is given back and object_purged() reports it; a purged object gets
// new, cleared memory at its next map.
//
// Moving memory (9.8). A backed object moves to the other region by kernel copy jobs on the same migration queue: new memory there,
// the contents copied chunk by chunk (with flat CCS the CCS goes with it: saved to system memory when leaving local memory, put back
// when it returns, cleared when nothing was saved), then every VM's mappings of the object pointed at the new memory with a TLB
// invalidation, and only then the old memory given back. An object moves only while it is idle: no exec job unfinished in a VM that
// maps it and no stale record of it. Moves happen for a PREFETCH to the other region (the bind waits for its VM's exec jobs like an
// unmap), when local memory is full (idle objects whose placement allows system memory are evicted to it, after the purgeable ones),
// and for suspend (15.3 step 4: every object in local memory goes to system memory whatever its placement, and comes back at resume
// step 6) through IXe2LocalMemoryClient.
//
// Address spaces. Each VM has its own page tables (scratch entries with SCRATCH_PAGE), an ASID for range invalidation, and the list of
// its mappings (one record per mapping, so a later unmap of a whole record never cuts a large page: an unmap that would is done by
// unmapping the records it touches and mapping their remaining parts again). Fault mode is refused: this unit has no page-fault
// handling (the xe config's page_faults is false), so XeDeviceConfig must not offer it.
//
// Ordering. Work runs in lanes: an exec queue's jobs in order, a bind queue's (or a VM's default bind lane's) jobs in order. A job runs
// when every fence it waits for has signalled; a bind that unmaps also waits for the exec jobs of its VM that were submitted before it
// (outside long-running mode, whose jobs need not end). A job that can run when it is submitted runs in the caller, so its errors
// reach the ioctl; later ones run on the backend's worker (poll()), and a failure there signals the job's fence as failed (a bind
// failure also bans the VM). Unmaps are followed by a range invalidation of the VM's ASID on every GT, and memory is given back only
// after it; new mappings make the VM's next exec job invalidate the TLB (10.6).
//
// Fences. Every job's fence is a standalone IntelMemDmaFence: exec jobs' are signalled from IntelXe2Submission's completion path
// (IXe2JobListener), binds' when they have been applied. User fences of binds and of user_fence_after() are written by the worker into
// the calling process's memory through IXe2UserProcesses, followed by IntelMemXeUserFenceEvents::notify().
//
// Locks: the backend's mutex (tables, lanes, page tables), held while it calls IntelXe2Submission; the in-flight table has its own mutex,
// which the listener takes, and which is never held while calling into the submission backend.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Migrate.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2PageTable.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Submission.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Tlb.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Vram.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_xe2 {

inline constexpr uint64_t kXeSystemChunkBytes = uint64_t{2} << 20;
inline constexpr uint32_t kXeMaxAsid = (1u << 20) - 1;     // 9.4: 20-bit ASIDs
inline constexpr uint64_t kXeWorkerPeriodUs = 1000;        // the worker looks at foreign fences this often
inline constexpr uint64_t kXeMoverWaitUs = 5'000'000;      // a kernel clear that takes longer than this has failed

// The processes whose memory the backend writes (user fences) and maps (userptr ranges). Provided by the kernel's DRM layer.
class IXe2UserProcesses {
 public:
  // The calling thread's process, held (0: no process, a kernel thread). Every handle returned is given back with release().
  virtual uint64_t acquire_current() = 0;
  virtual void release(uint64_t process) = 0;
  // Writes the 8 bytes at `address` (false: not mapped writable, or the process has gone).
  [[nodiscard]] virtual bool write_u64(uint64_t process, uint64_t address, uint64_t value) = 0;
  // Pins pages.size() pages from the page-aligned `address` and stores each page's bus address; false (nothing pinned) when one is not
  // mapped (or not writable when `writable`).
  [[nodiscard]] virtual bool pin_pages(uint64_t process, uint64_t address, bool writable, ArrayView<uint64_t> pages) = 0;
  virtual void unpin_pages(uint64_t process, ArrayView<const uint64_t> pages) = 0;
  // Bumped whenever a CPU mapping of the process changes (the MMU-notifier sequence): pins taken under an older value may be stale.
  virtual uint64_t mapping_generation(uint64_t process) = 0;

 protected:
  ~IXe2UserProcesses() = default;
};

// TLB invalidation of one address space on every GT (9.4).
class IXe2VmTlb {
 public:
  [[nodiscard]] virtual bool invalidate_vm(uint32_t asid, uint64_t start, uint64_t end) = 0;

 protected:
  ~IXe2VmTlb() = default;
};

// IXe2VmTlb over IntelXe2Tlb: a range request on each GT whose GuC runs, and the wait for its done message. A GT whose GuC does not run
// needs none: its TLBs are emptied by the reset or resume that starts it again (15.3, 15.4).
class Xe2GucVmTlb final : public IXe2VmTlb {
 public:
  explicit Xe2GucVmTlb(IntelXe2Tlb& tlb) : tlb_(tlb) {}
  [[nodiscard]] bool invalidate_vm(uint32_t asid, uint64_t start, uint64_t end) override;

 private:
  IntelXe2Tlb& tlb_;
};

// The memory side of 15.3 for the stack (IntelXe2Stack::set_local_memory_client): suspend step 4 and resume step 6.
class IXe2LocalMemoryClient {
 public:
  // Every buffer in local memory to system memory. 0, or a negated errno with what could not move still in local memory.
  [[nodiscard]] virtual int32_t evict_local_memory() = 0;
  // What evict_local_memory() moved, back into local memory. 0, or the first negated errno (those objects stay valid in system memory).
  [[nodiscard]] virtual int32_t restore_local_memory() = 0;
  // Bytes of local memory the objects hold (the D3cold threshold of runtime suspend).
  virtual uint64_t local_memory_in_use() = 0;

 protected:
  ~IXe2LocalMemoryClient() = default;
};

struct Xe2XeBackendParts {
  const Xe2Identity* identity = nullptr;
  IntelXe2Submission* submission = nullptr;
  allocators::IAllocator* allocator = nullptr;
  driver::ITimeSource* time = nullptr;
  IXe2VmTlb* tlb = nullptr;
  IXe2UserProcesses* processes = nullptr;
  IntelXe2Vram* vram = nullptr;              // local memory (null on integrated parts)
  IntelXe2Vram* visible_vram = nullptr;      // the CPU-visible part on a small-BAR part (null: `vram` is all visible, see config)
  IntelXe2Migrate* migrate = nullptr;        // the primary GT's migration VM with batch slots (needed with local memory)
};

struct Xe2XeBackendConfig {
  uint8_t table_pat_index = 3;       // 9.5: the uncached index for table entries
  uint8_t null_pat_index = 0;        // 9.5: the write-back index for null entries
  bool coherent_walker = false;      // 9.4.2 (IntelXe2Device::page_tables_cached)
  bool flat_ccs = false;             // local memory clears include the CCS (9.1, 9.8)
  bool vram_all_visible = true;      // the whole of `vram` is reachable through BAR 2 (9.1: no small BAR)
  uint32_t system_region = 0;        // region instances (XeDeviceFacts::regions): system memory 0, local memory 1
  uint32_t local_region = 1;
};

struct Xe2XeBackendCounters {
  uint64_t objects = 0, purged = 0, vms = 0, binds = 0, bind_failures = 0, execs = 0, exec_failures = 0, tlb_invalidations = 0;
  uint64_t tlb_failures = 0, clears = 0, user_fences = 0, user_fence_failures = 0, deferred = 0, remaps = 0;
  uint64_t moves = 0, move_failures = 0, copies = 0, evictions = 0, suspend_evictions = 0, suspend_restores = 0;
};

class IntelXe2XeBackend final : public intel_mem::IIntelMemXeBackend, public IXe2JobListener, public IXe2LocalMemoryClient {
 public:
  IntelXe2XeBackend(const Xe2XeBackendParts& parts, const Xe2XeBackendConfig& config);
  ~IntelXe2XeBackend();
  IntelXe2XeBackend(const IntelXe2XeBackend&) = delete;
  IntelXe2XeBackend& operator=(const IntelXe2XeBackend&) = delete;

  // The user-fence wake-ups of the IntelMemXeDevice built over this backend (it is made after the backend). Before the first job.
  void set_events(intel_mem::IntelMemXeUserFenceEvents* events) { __atomic_store_n(&events_, events, __ATOMIC_RELEASE); }
  // Starts the worker thread (false: there is none, and poll() must be called).
  [[nodiscard]] bool start_worker();
  void stop_worker();
  // Runs the deferred work in the caller: jobs whose fences have signalled, user fences, finished jobs and dead VMs.
  void poll();

  // IIntelMemXeBackend
  [[nodiscard]] int32_t create_object(const intel_mem::XeObjectDesc& desc, uint64_t* token) override;
  void destroy_object(uint64_t token) override;
  bool object_purged(uint64_t token) override;
  void set_purgeable(uint64_t token, bool purgeable) override;
  bool pxp_key_valid(uint64_t token) override;
  [[nodiscard]] int32_t create_vm(uint32_t flags, uint64_t* token) override;
  void destroy_vm(uint64_t token) override;
  void attach_fault_log(uint64_t token, const SharedPointer<intel_mem::IntelMemXeFaultLog>& log) override;
  [[nodiscard]] int32_t bind(const intel_mem::XeBindJob& job, SharedPointer<intel_mem::IntelMemDmaFence>* fence) override;
  void invalidate_range(uint64_t vm_token, uint64_t start, uint64_t end) override;
  [[nodiscard]] int32_t repin_userptrs(uint64_t vm_token) override;
  [[nodiscard]] int32_t create_queue(const intel_mem::XeQueueDesc& desc, uint64_t* token) override;
  void kill_queue(uint64_t token) override;
  intel_mem::XeQueueStatus queue_status(uint64_t token) override;
  [[nodiscard]] int32_t set_group_priority(uint64_t token, uint64_t priority) override;
  [[nodiscard]] int32_t submit(const intel_mem::XeExecJob& job, SharedPointer<intel_mem::IntelMemDmaFence>* fence) override;
  void user_fence_after(const SharedPointer<intel_mem::IntelMemDmaFence>& fence, uint64_t address, uint64_t value) override;

  // IXe2JobListener
  void job_signalled(uint64_t token, uint64_t fence, bool failed) override;

  // IXe2LocalMemoryClient
  [[nodiscard]] int32_t evict_local_memory() override;
  [[nodiscard]] int32_t restore_local_memory() override;
  uint64_t local_memory_in_use() override;

  // For tests and the status of the device.
  struct ObjectInfo {
    bool backed = false, local = false, purged = false, evicted = false;
    uint64_t size = 0;
    uint32_t ccs_buffers = 0;     // saved CCS chunks (flat CCS, while in system memory)
    uint32_t mappings = 0;
  };
  [[nodiscard]] bool object_info(uint64_t token, ObjectInfo* out);
  // The kernel's view of an object in system memory, for a client inside the kernel (the 3D device, IntelXe2RenderQueue): its
  // chunks in order, kXeSystemChunkBytes each (the last one shorter). Only for an object whose placement is system memory alone
  // and that is never made purgeable: such an object is never moved or purged, so the views stay valid until destroy_object().
  // False (and `out` emptied) for an unknown or unbacked object, one that may live in local memory, or when `out` cannot grow.
  [[nodiscard]] bool kernel_chunks(uint64_t token, List<ByteView>& out);
  struct VmInfo {
    uint32_t asid = 0;
    uint64_t root = 0;            // the root table's bus address
    uint32_t mappings = 0;
    bool banned = false, tlb_dirty = false;
  };
  [[nodiscard]] bool vm_info(uint64_t token, VmInfo* out);
  // The submission backend's token of an exec queue (0: none, or a bind queue).
  uint64_t hardware_queue(uint64_t token);
  uint32_t live_vms();     // VMs not yet released (destroyed ones whose jobs are still running included)
  uint32_t pending_work(); // jobs waiting in lanes, user fences waiting
  Xe2XeBackendCounters counters();

 private:
  struct Object;
  struct Pin;
  struct Mapping;
  struct Vm;
  struct Queue;
  struct Work;
  struct Lane;
  struct Inflight;
  struct Retired;

  static void worker_main(void* context);
  [[nodiscard]] int32_t back_object_locked(const SharedPointer<Object>& object, uint32_t region);
  [[nodiscard]] int32_t allocate_system_locked(Object& object);
  [[nodiscard]] int32_t allocate_local_locked(const SharedPointer<Object>& object);
  [[nodiscard]] int32_t allocate_local_blocks_locked(Object& object);
  [[nodiscard]] bool evict_for_locked(const Object& wanted);
  [[nodiscard]] int32_t move_object_locked(const SharedPointer<Object>& held, bool to_local, bool wait);
  [[nodiscard]] int32_t object_busy_locked(const Object& object) const;
  template <typename Build>
  [[nodiscard]] int32_t submit_mover_locked(const SharedPointer<Object>& keep, Build&& build,
                                            SharedPointer<intel_mem::IntelMemDmaFence>* out);
  [[nodiscard]] int32_t wait_mover_locked(const List<SharedPointer<intel_mem::IntelMemDmaFence>>& fences);
  [[nodiscard]] bool purge_locked(bool local);
  [[nodiscard]] int32_t clear_local_locked(const SharedPointer<Object>& object);
  [[nodiscard]] bool take_slot_locked(uint32_t* slot);
  [[nodiscard]] int32_t run_work_locked(Work& work, bool caller);
  [[nodiscard]] int32_t run_bind_locked(Work& work);
  [[nodiscard]] int32_t run_exec_locked(Work& work);
  [[nodiscard]] bool ready_locked(const Work& work) const;
  void run_lanes_locked();
  void finish_work_locked(Work& work, bool failed);
  [[nodiscard]] int32_t map_locked(Vm& vm, Mapping& mapping);
  [[nodiscard]] int32_t unmap_locked(Vm& vm, uint64_t start, uint64_t end, bool* touched);
  void drop_stale_locked(Vm& vm, uint64_t from);
  static void remove_unfinished(Vm& vm, uint64_t exec_seq);
  void track_inflight(uint64_t hw_token, uint64_t number, const SharedPointer<intel_mem::IntelMemDmaFence>& fence,
                      const SharedPointer<Vm>& vm, const SharedPointer<Object>& object, uint32_t slot, uint64_t exec_seq,
                      bool user_fence);
  void retire_finished();
  void release_dead_vms_locked();
  void write_user_fence(uint64_t process, uint64_t address, uint64_t value);
  SharedPointer<Lane> lane_locked(uint64_t key);
  void count(uint64_t Xe2XeBackendCounters::*field, uint64_t n = 1);
  uint64_t next_token_locked() { return next_token_++; }

  Xe2XeBackendParts parts_;
  Xe2XeBackendConfig config_;
  allocators::IAllocator& allocator_;
  intel_mem::IntelMemXeUserFenceEvents* events_ = nullptr;
  kernel::Mutex mutex_;
  Dictionary<uint64_t, SharedPointer<Object>> objects_;
  Dictionary<uint64_t, SharedPointer<Vm>> vms_;
  Dictionary<uint64_t, SharedPointer<Queue>> queues_;
  Dictionary<uint64_t, SharedPointer<Lane>> lanes_;
  Dictionary<uint32_t, uint8_t> asids_;
  List<SharedPointer<Vm>> dying_vms_;
  uint32_t next_asid_ = 1;
  uint64_t next_token_ = 1;
  uint32_t slots_used_ = 0;   // bit per batch slot of the migration VM
  // Jobs on the hardware, by submission token; and what the listener moved out of it, for the worker.
  kernel::Mutex inflight_mutex_;
  Dictionary<uint64_t, SharedPointer<Inflight>> inflight_;
  List<Retired> retired_;
  uint64_t inflight_entries_ = 0;
  // The worker.
  kernel::Event wake_;
  kernel::Thread* worker_ = nullptr;
  bool stopping_ = false;   // atomic
  Xe2XeBackendCounters counters_;   // atomics
};

}  // namespace hardware::intel_xe2
