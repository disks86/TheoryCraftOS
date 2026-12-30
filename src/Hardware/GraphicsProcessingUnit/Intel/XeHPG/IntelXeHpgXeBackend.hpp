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

// The family's side of the xe interface (docs/Hardware/Intel/XeHPG.md 17.2, 17.3; the wave 1 intel_mem::IIntelMemXeBackend): the
// ioctls of IntelMemXeFile reach the layers of this unit through it.
//
//  - Objects: GEM_CREATE's placement mask (bit 0 system memory, bit 1 the tile's local memory, 17.1) becomes an XeHpgObjects object,
//    local memory first when it is allowed (xe's placement order), CPU-visible local memory for NEEDS_VISIBLE_VRAM, deferred storage for
//    DEFER_BACKING. When local memory is full for an object that may live only there, purgeable objects are purged (their mappings go
//    to the scratch page first) and objects that may also live in system memory and are mapped nowhere are evicted (9.7, with their
//    CCS), oldest first, until it fits. An object is freed once no VM maps it and no TLB can reach it (XeHpgVms::object_busy); until
//    then it waits in a list that process() works through.
//  - Address spaces: one XeHpgVms VM per token. On 12.55 to 12.71 the copy engine's restore-time blit (10.5, Wa_16018031267 /
//    Wa_16018063123) needs "a reserved scratch page in the context's address space": the top 4 KiB below 2^48 of every VM holds a page
//    of the kernel's (as i915 reserves one at the top of each address space); binds that map or prefetch there are refused (EINVAL) and
//    unmaps are clipped below it.
//  - Binds go to XeHpgVms in order per bind queue (the VM's own for queue token 0). A bind's user fence is written by this backend from
//    process() once the bind's fence has signalled, into the memory of the process that made the bind (IXeHpgProcessMemory), and then
//    IntelMemXeUserFenceEvents::notify() wakes WAIT_USER_FENCE.
//  - Exec queues are XeHpgScheduler contexts on one engine: the logical instance of the placement mask with the fewest of this
//    backend's queues (virtual engines are balanced when the queue is made; a context then stays on its engine, as on the execlist
//    ports of 10.3). Priority low / normal / high, the timeslice, no job timeout for long-running VMs, the hang-replay state copied from
//    the caller's memory over the default image. Width above 1 (parallel submission), multi-queue groups and PXP need the GuC (G4b,
//    K2): refused with the errors the reference gives when the device has none.
//  - EXEC: the VM's mappings that are on the scratch page are mapped again (XeHpgVms::revalidate: after a MADVISE or a move), the TLB
//    is invalidated in the ring when the VM changed since the queue's last job (10.4), the job's user fence is written by the GPU at its
//    end (10.4 step 10), and notify() runs from process() once the job's fence has signalled.
//  - There is no engine-group mode switch: on this family no VM takes recoverable page faults (fault-mode VMs are refused), so
//    long-running and dma-fence jobs share the engines as xe's hardware engine groups allow them to without faulting queues.
//
// process() runs from the backend's worker (start_worker) or from the caller. Thread-safe: one kernel::Mutex for the backend's tables,
// held while it calls XeHpgVms, XeHpgObjects and XeHpgScheduler (lock order: this mutex, then theirs).
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgObjects.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgScheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/XeHPG/IntelXeHpgVm.hpp"
#include "Kernel/Sync.hpp"
#include "Kernel/Thread.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_xehpg {

// The VM page the copy engine's restore blit writes (10.5) on 12.55 to 12.71.
inline constexpr uint64_t kReservedVa = kVmAddressLimit - kUserPage;

// The memory of a user process, reached from a kernel thread (the reference's mmgrab / kthread_use_mm / copy_to_user): what the DRM
// layer gives (integration request 22). acquire_current() is called on the thread of the ioctl; read() and write() from any thread.
class IXeHpgProcessMemory {
 public:
  // A reference to the calling process's address space: Ok with `*process`, or OutOfMemory.
  [[nodiscard]] virtual XeHpgStatus acquire_current(uint64_t* process) = 0;
  // False when [address, address + size) is not mapped (readable, writable) in that process, or the process has exited.
  [[nodiscard]] virtual bool read(uint64_t process, uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool write(uint64_t process, uint64_t address, ConstByteView in) = 0;
  virtual void release(uint64_t process) = 0;

 protected:
  ~IXeHpgProcessMemory() = default;
};

// What the xe interface may offer on this family (intel_mem::XeDeviceConfig): no recoverable page faults, the scratch page in every
// VM (Wa_22014953428), no bind-time decompression (an Xe2 feature), no multi-queue groups and no parallel submission (both need the
// GuC, G4b).
intel_mem::XeDeviceConfig xe_device_config();

struct XeHpgXeBackendCounters {
  uint32_t user_fences_written = 0;   // by process(), into the process's memory
  uint32_t user_fences_lost = 0;      // the process's memory could not be written (gone, unmapped) or reached
  uint32_t notifies = 0;              // IntelMemXeUserFenceEvents::notify() calls
  uint32_t evictions = 0, purges = 0; // made room in local memory
};

class XeHpgXeBackend final : public intel_mem::IIntelMemXeBackend {
 public:
  // `process_memory` may be null: user fences of binds and of syncs without a job, and hang-replay states, are then refused.
  XeHpgXeBackend(IntelXeHpgDevice& device, XeHpgScheduler& scheduler, XeHpgObjects& objects, XeHpgVms& vms,
                 allocators::IAllocator& allocator, IXeHpgProcessMemory* process_memory);
  ~XeHpgXeBackend();
  XeHpgXeBackend(const XeHpgXeBackend&) = delete;
  XeHpgXeBackend& operator=(const XeHpgXeBackend&) = delete;

  // The device's wake-ups of WAIT_USER_FENCE (IntelMemXeDevice::user_fence_events(): the device is made with this backend, so the
  // events come after it). Null: nobody is woken.
  void attach_user_fence_events(intel_mem::IntelMemXeUserFenceEvents* events);
  // Writes the user fences whose fences have signalled, notifies for finished jobs with user fences, frees the objects that wait for
  // their TLBs.
  void process();
  [[nodiscard]] bool start_worker();
  void stop_worker();
  // Every queue goes, every VM, every object; pending user fences are dropped (their processes released).
  void stop();

  // The storage of an object, for mmap() by the DRM layer (a deferred object gets its storage). BadArgument for an unknown token.
  [[nodiscard]] XeHpgStatus object_backing(uint64_t token, XeHpgBacking* out);
  // The scheduler context and the XeHpgVms VM behind tokens (for tests and fault reports). False for an unknown token.
  [[nodiscard]] bool queue_context(uint64_t token, uint32_t* context);
  [[nodiscard]] bool vm_id(uint64_t token, uint32_t* vm);
  uint32_t pending_user_fences();
  uint32_t doomed_objects();
  XeHpgXeBackendCounters counters();

  // intel_mem::IIntelMemXeBackend.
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

 private:
  struct Object {
    uint64_t token = 0;
    bool local_only = false;            // its placements are local memory alone
    bool may_move = false;              // local and system memory both allowed
  };
  struct Vm {
    uint32_t id = 0;
    uint32_t flags = 0;
    uint64_t generation = 1;            // changes with every bind, MADVISE, repin and revalidation
    uint64_t reserved_object = 0;       // the page at kReservedVa (0: none)
    SharedPointer<intel_mem::IntelMemXeFaultLog> faults;
  };
  struct Queue {
    bool bind_queue = false;
    uint64_t vm = 0;                    // the VM token
    uint32_t context = 0;               // exec queues
    uint32_t engine = 0;                // the scheduler's engine index
    uint64_t seen_generation = 0;       // the VM's generation at the last job
    bool long_running = false;
  };
  // A value to write into a process's memory once `fence` has signalled (process 0: the GPU writes it; only notify()).
  struct UserFence {
    SharedPointer<intel_mem::IntelMemDmaFence> fence;
    uint64_t process = 0;
    uint64_t address = 0;
    uint64_t value = 0;
    bool cpu_write = false;
  };

  [[nodiscard]] XeHpgStatus make_room();
  void free_doomed();
  [[nodiscard]] bool reserve_doomed(uint64_t more);
  [[nodiscard]] int32_t reserve_page(Vm& vm);
  [[nodiscard]] bool clip_steps(ArrayView<const intel_mem::XeBindStep> steps, List<intel_mem::XeBindStep>& out) const;
  [[nodiscard]] bool pick_engine(const intel_mem::XeQueueDesc& desc, uint32_t* index, uint32_t* instance);
  [[nodiscard]] int32_t add_user_fence(UserFence&& f);
  bool reserved_page_needed() const;
  Vm* find_vm(uint64_t token);
  static void worker_main(void* context);

  IntelXeHpgDevice& device_;
  XeHpgScheduler& scheduler_;
  XeHpgObjects& objects_;
  XeHpgVms& vms_;
  allocators::IAllocator& allocator_;
  IXeHpgProcessMemory* process_memory_;
  kernel::Mutex mutex_;
  intel_mem::IntelMemXeUserFenceEvents* events_ = nullptr;
  Dictionary<uint64_t, Object> objects_by_token_;
  List<uint64_t> object_order_;         // creation order (eviction: oldest first)
  List<uint64_t> doomed_;               // destroyed, waiting until no TLB can reach them
  Dictionary<uint64_t, Vm> vms_by_token_;
  Dictionary<uint64_t, Queue> queues_;
  uint32_t engine_queues_[2 * kMaxEngines] = {};
  List<UserFence> user_fences_;
  uint64_t next_token_ = 0;
  XeHpgXeBackendCounters counters_;
  kernel::Thread* worker_ = nullptr;
  kernel::Event wake_{true};
  bool stopping_ = false;
};

}  // namespace hardware::intel_xehpg
