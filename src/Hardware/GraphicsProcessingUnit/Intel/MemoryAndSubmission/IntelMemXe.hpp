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

// The xe driver interface of one device and its open files (docs/Hardware/Intel/MemoryAndSubmission.md 17.2, IoctlSemantics 2.1 to
// 2.6, the UapiXe companion): GEM_CREATE with the PXP extension, GEM_MMAP_OFFSET, VM_CREATE / VM_DESTROY, VM_BIND, EXEC_QUEUE_CREATE /
// DESTROY / GET_PROPERTY / SET_PROPERTY with every property, EXEC, WAIT_USER_FENCE, MADVISE, VM_QUERY_MEM_RANGE_ATTRS and VM_GET_PROPERTY.
// DEVICE_QUERY is IntelMemXeQuery.
//
// Model:
//  - IntelMemXeDevice is the device's part: the facts, the family unit's backend (IIntelMemXeBackend: buffer storage, page tables,
//    the scheduler), the fake-offset space of mmap(), the user-fence wake-ups, and the sync objects of the DRM core. It outlives every
//    file and object.
//  - IntelMemXeObject is a buffer object; handles of every file that holds it and the bindings in VMs share it (SharedPointer).
//  - IntelMemXeFile is one DRM file: GEM handles (from 1, the lowest free one reused), VMs and exec queues (ids from 1 likewise) and the
//    ioctls. Each VM keeps its mappings as a sorted list of VMAs, so that a bind replaces, splits and removes them exactly as the
//    operations say and the whole call can be undone before anything reaches the page tables.
//  - Every operation that runs on the GPU (a bind job, an exec job) goes to the backend with the fences it must wait for and returns
//    the fence of the job; the out-syncs are signalled with it, as the reference's scheduler fences are.
//  - Locks: the file's mutex, then the device's. User memory is read and written with the file's mutex held (as the reference holds
//    the VM lock); WAIT_USER_FENCE holds no lock while it sleeps.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSyncObj.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiXe.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemXeQuery.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_mem {

inline constexpr uint64_t kXePageSize = 4096;
inline constexpr uint32_t kXeMaxExtensions = 16;        // extension chains (E2BIG past it)
inline constexpr uint32_t kXeMaxJobsInFlight = 1000;    // EXEC: EAGAIN at this many jobs of a queue
inline constexpr uint32_t kXeMaxGroupQueues = 64;       // queues of one multi-queue group
inline constexpr uint32_t kXeMaxBindOps = 1u << 20;     // VM_BIND: an array longer than this cannot be allocated (ENOBUFS)
// The fake offset that GEM_MMAP_OFFSET's PCI-barrier flag returns (the reference's value; see the status file).
inline constexpr uint64_t kXePciBarrierOffset = uint64_t{0x50} << 12;
inline constexpr uint64_t kXeQueuePriorityLow = 0, kXeQueuePriorityNormal = 1, kXeQueuePriorityHigh = 2;

// One PAT index as the xe interface sees it (9.5): whether it exists, its coherency with the CPU cache, and compression.
struct XePatEntry {
  bool coherent = false;     // at least 1-way coherent
  bool two_way = false;
  bool compressed = false;
};
// False for an index beyond the platform's table or a reserved entry (Xe2 16 and 17 to 19, Xe3 17 to 19, Xe3p 17; 20.01 above 27).
[[nodiscard]] bool xe_pat_entry(const IntelMemDevice& device, uint32_t index, XePatEntry* out);

// What GEM_CREATE asks the backend for.
struct XeObjectDesc {
  uint64_t size = 0;
  uint32_t placement = 0;     // bit mask of region instances
  uint32_t flags = 0;         // DRM_XE_GEM_CREATE_FLAG_*
  uint16_t cpu_caching = 0;   // DRM_XE_GEM_CPU_CACHING_*
  bool pxp = false;           // created with PXP type HWDRM: the backend assigns the session key
  uint64_t vm_token = 0;      // private to this VM (0: shared)
};

struct XeQueueDesc {
  uint64_t vm_token = 0;
  uint16_t engine_class = 0;
  uint16_t gt_id = 0;
  uint16_t width = 1;
  uint16_t num_placements = 1;
  uint32_t logical_mask = 0;  // the logical instances the scheduler may place each batch's first engine on
  uint32_t flags = 0;         // DRM_XE_EXEC_QUEUE_LOW_LATENCY_HINT
  uint64_t priority = kXeQueuePriorityNormal;
  uint64_t timeslice_us = 0;
  uint32_t pxp_type = 0;
  uint64_t hang_replay = 0;   // user address of the hang-replay state (0: none)
  bool disable_state_cache_fix = false;
  bool bind_queue = false;    // the VM-bind pseudo-class
  bool group_primary = false; // makes a multi-queue group
  uint64_t group_token = 0;   // a secondary queue: the primary's token
  uint64_t group_priority = kXeQueuePriorityNormal;
  bool long_running = false;  // the VM is in long-running mode
};

struct XeQueueStatus {
  uint32_t jobs_in_flight = 0;
  bool banned = false;        // after a hang or reset: the driver must recreate it (ECANCELED)
  bool reset = false;         // it was reset (WAIT_USER_FENCE EIO)
  uint64_t ban_reasons = 0;   // DRM_XE_EXEC_QUEUE_BAN_REASON_*
};

enum class XeStepOp : uint8_t { Map, Unmap, Prefetch };
enum class XeVmaKind : uint8_t { Object, Userptr, Null, Mirror };

// One page-table change of a bind job, in order.
struct XeBindStep {
  XeStepOp op = XeStepOp::Map;
  XeVmaKind kind = XeVmaKind::Object;
  uint64_t start = 0, end = 0;   // [start, end)
  uint64_t object_token = 0;
  uint64_t offset = 0;          // object offset, user address of a userptr range, CPU offset of a mirror range
  uint16_t pat_index = 0;
  uint32_t flags = 0;           // DRM_XE_VM_BIND_FLAG_*
  uint32_t region = 0;          // prefetch: the target region instance
};

struct XeUserFence {
  bool present = false;
  uint64_t address = 0;
  uint64_t value = 0;
};

struct XeBindJob {
  explicit XeBindJob(allocators::IAllocator& a) : steps(a), waits(a) {}
  uint64_t vm_token = 0;
  uint64_t queue_token = 0;    // 0: the VM's default bind queue
  List<XeBindStep> steps;
  List<SharedPointer<IntelMemDmaFence>> waits;
  XeUserFence user_fence;      // written by a CPU worker into the process's memory once the job is done
};

struct XeExecJob {
  explicit XeExecJob(allocators::IAllocator& a) : batches(a), waits(a) {}
  uint64_t queue_token = 0;
  uint64_t vm_token = 0;
  List<uint64_t> batches;      // GPU virtual addresses, one per width
  List<SharedPointer<IntelMemDmaFence>> waits;
  XeUserFence user_fence;      // written by the GPU at the job's end (a PPGTT address)
  bool long_running = false;
};

// One GPU page fault of an address space, as the family unit's page-fault handler decoded it from the GuC's report (GuCHuC.md).
// The values are those of the UapiXe companion's FAULT_* constants.
struct XeVmFaultRecord {
  uint64_t address = 0;              // GPU virtual address of the fault, not sign-extended
  uint32_t address_precision = 4096; // bytes the address is exact to
  uint8_t access_type = 0;           // FAULT_ACCESS_TYPE_READ / WRITE / ATOMIC
  uint8_t fault_type = 0;            // FAULT_TYPE_NOT_PRESENT / WRITE_ACCESS / ATOMIC_ACCESS
  uint8_t fault_level = 0;           // FAULT_LEVEL_PTE to FAULT_LEVEL_PML5
  uint8_t srcid = 0;                 // the reporting unit's source id
};

// The faults that VM_GET_PROPERTY(FAULTS) reports for one VM: the first kMaxFaults in arrival order; later ones are dropped (the
// reference keeps 50). Shared by the VM and the family unit's fault handler, which may add from any thread; closed (emptied, adds
// refused) when the VM is destroyed.
class IntelMemXeFaultLog {
 public:
  static constexpr uint32_t kMaxFaults = 50;
  explicit IntelMemXeFaultLog(allocators::IAllocator& allocator) : entries_(allocator) {}

  // False when the record was not kept: the log is full or closed, or there was no memory for it.
  [[nodiscard]] bool add(const XeVmFaultRecord& record);
  uint32_t count();
  // Copies the oldest min(count, out.size()) records into `out`; returns how many.
  uint32_t copy(ArrayView<XeVmFaultRecord> out);
  void close();

 private:
  kernel::Mutex mutex_;
  List<XeVmFaultRecord> entries_;
  bool closed_ = false;
};

// The family unit's side.
class IIntelMemXeBackend {
 public:
  // Buffer storage: 0 with a token, or ENOMEM / ENOSPC / E2BIG; ENODEV when PXP is asked for and no session exists.
  [[nodiscard]] virtual int32_t create_object(const XeObjectDesc& desc, uint64_t* token) = 0;
  virtual void destroy_object(uint64_t token) = 0;
  // The object's pages were purged (after DONTNEED advice under memory pressure): its contents are gone.
  virtual bool object_purged(uint64_t token) = 0;
  // Purgeable advice changed for the object (DONTNEED: it may be purged; WILLNEED: it must not be).
  virtual void set_purgeable(uint64_t token, bool purgeable) = 0;
  // A protected object's PXP key is still the current session's.
  virtual bool pxp_key_valid(uint64_t token) = 0;
  // Page tables of a new address space (flags DRM_XE_VM_CREATE_FLAG_*): 0 with a token, or ENOMEM.
  [[nodiscard]] virtual int32_t create_vm(uint32_t flags, uint64_t* token) = 0;
  // The address space is gone (every mapping was unmapped first).
  virtual void destroy_vm(uint64_t token) = 0;
  // The fault log of the address space `token` (given once, right after create_vm): the page-fault handler adds every fault the GuC
  // reports for it, from any VM mode, except faults of engines reserved for the kernel. Kept until destroy_vm.
  virtual void attach_fault_log(uint64_t token, const SharedPointer<IntelMemXeFaultLog>& log) = 0;
  // Applies `job.steps` after `job.waits`; 0 with the job's fence, or a negated errno (nothing was changed).
  [[nodiscard]] virtual int32_t bind(const XeBindJob& job, SharedPointer<IntelMemDmaFence>* fence) = 0;
  // MADVISE: drops the page-table entries of [start, end) so that the next access refaults with the new attributes.
  virtual void invalidate_range(uint64_t vm_token, uint64_t start, uint64_t end) = 0;
  // Userptr ranges of the VM whose CPU pages changed are pinned again (EXEC step 4): 0 or a negated errno (EFAULT).
  [[nodiscard]] virtual int32_t repin_userptrs(uint64_t vm_token) = 0;
  // An exec queue on the scheduler: 0 with a token, or a negated errno (ENOMEM).
  [[nodiscard]] virtual int32_t create_queue(const XeQueueDesc& desc, uint64_t* token) = 0;
  // EXEC_QUEUE_DESTROY: running work is stopped; the queue goes when its jobs are done.
  virtual void kill_queue(uint64_t token) = 0;
  virtual XeQueueStatus queue_status(uint64_t token) = 0;
  // EXEC_QUEUE_SET_PROPERTY's multi-queue priority: 0 or a negated errno.
  [[nodiscard]] virtual int32_t set_group_priority(uint64_t token, uint64_t priority) = 0;
  // Validates and rebinds what was evicted from the VM (protected objects against the current PXP session), switches the engine group
  // to the job's mode (dma-fence or long-running work, which do not share an engine group at once), then submits the job: 0 with its
  // fence, or a negated errno (ECANCELED for a VM banned meanwhile, ENOEXEC for a stale PXP key).
  [[nodiscard]] virtual int32_t submit(const XeExecJob& job, SharedPointer<IntelMemDmaFence>* fence) = 0;
  // A user fence without a job of its own (an EXEC without batches): a worker writes `value` to `address` in the calling process's
  // memory once `fence` has signalled (at once if it has), then calls IntelMemXeUserFenceEvents::notify().
  virtual void user_fence_after(const SharedPointer<IntelMemDmaFence>& fence, uint64_t address, uint64_t value) = 0;

 protected:
  ~IIntelMemXeBackend() = default;
};

// What the device allows (beyond XeDeviceFacts, which DEVICE_QUERY reports).
struct XeDeviceConfig {
  bool page_faults = false;               // the GT can take recoverable page faults (fault-mode VMs)
  bool scratch_with_faults = false;       // fault-mode VMs may have a scratch page on this part
  bool force_scratch = false;             // Wa_22014953428: every VM gets the scratch page
  bool has_flat_ccs = false;              // discrete Xe2 and later with flat CCS: bind-time decompression
  bool l2_flush_opt = false;              // imported dma-bufs need PAT 19 or a 2-way coherent entry
  bool multi_queue = false;               // multi-queue groups exist
  bool has_uc = true;                     // a microcontroller (GuC) that multi-queue groups need
  uint32_t parallel_class_mask = 0;       // bit per class that takes width > 1
  uint32_t max_class_instances = 9;       // width x placements above this: EINVAL
  // Timeslice limits per class in microseconds (sysfs), the fixed Kconfig limits, and whether CAP_SYS_NICE callers are held to them.
  uint64_t timeslice_min_us[kXeEngineClassCount] = {1, 1, 1, 1, 1};
  uint64_t timeslice_max_us[kXeEngineClassCount] = {10000000, 10000000, 10000000, 10000000, 10000000};
  uint64_t timeslice_fixed_min_us = 1, timeslice_fixed_max_us = 10000000;
  bool schedtimeout_limit = true;
  uint64_t timeslice_default_us = 1000;
};

class IntelMemXeVm;
class IntelMemXeDevice;

class IntelMemXeObject {
 public:
  IntelMemXeObject(IntelMemXeDevice& device, allocators::IAllocator& allocator) : fences(allocator), device_(device) {}
  ~IntelMemXeObject();
  IntelMemXeObject(const IntelMemXeObject&) = delete;
  IntelMemXeObject& operator=(const IntelMemXeObject&) = delete;

  uint64_t token = 0;
  uint64_t size = 0;
  uint32_t placement = 0;
  uint32_t flags = 0;
  uint16_t cpu_caching = 0;     // 0: an imported dma-buf (unknown CPU caching)
  bool pxp = false;
  bool imported = false;
  // PRIME export (the DRM layer's): an object private to one VM shares that VM's reservation and cannot be exported.
  bool exportable() const { return vm_serial == 0; }

  uint64_t vm_serial = 0;       // private: the serial number of the VM it belongs to (0: shared)
  uint64_t mmap_page = 0;       // first page of its fake offset (0: none yet), under the device mutex
  // Bookkeeping fences of the jobs that used it (EXEC step 8), under the device mutex.
  List<SharedPointer<IntelMemDmaFence>> fences;

 private:
  IntelMemXeDevice& device_;
};

struct XeVma {
  uint64_t start = 0, end = 0;
  XeVmaKind kind = XeVmaKind::Object;
  SharedPointer<IntelMemXeObject> object;
  uint64_t offset = 0;
  uint16_t pat_index = 0;
  uint32_t flags = 0;
  // MADVISE attributes.
  int32_t preferred_fd = 0;       // DRM_XE_PREFERRED_LOC_DEFAULT_DEVICE
  uint16_t migration_policy = 0;
  uint16_t preferred_region = 0;
  uint32_t atomic = 0;            // DRM_XE_ATOMIC_UNDEFINED
  bool purgeable = false;
};

class IntelMemXeVm {
 public:
  IntelMemXeVm(IIntelMemXeBackend& backend, allocators::IAllocator& allocator)
      : vmas(allocator), kernel_fences(allocator), fences(allocator), backend_(backend) {}
  ~IntelMemXeVm();
  IntelMemXeVm(const IntelMemXeVm&) = delete;
  IntelMemXeVm& operator=(const IntelMemXeVm&) = delete;

  bool long_running() const { return (flags & uapi_xe::kDrmXeVmCreateFlagLrMode) != 0; }

  uint64_t token = 0;
  uint64_t serial = 0;          // unique on the device (private objects name their VM by it)
  uint32_t flags = 0;
  uint64_t size = 0;            // 1 << va_bits
  bool closed = false;
  bool banned = false;
  List<XeVma> vmas;             // sorted by start, never overlapping
  SharedPointer<IntelMemDmaFence> last_bind;   // the default bind queue's last fence
  // Fences with kernel usage in the VM's reservation: the bind jobs still pending (EXEC step 7 waits for them).
  List<SharedPointer<IntelMemDmaFence>> kernel_fences;
  // Bookkeeping fences of exec jobs on this VM (the reservation that VM-private objects share), under the file's mutex.
  List<SharedPointer<IntelMemDmaFence>> fences;
  // The page faults reported for this VM (VM_GET_PROPERTY); shared with the backend's fault handler.
  SharedPointer<IntelMemXeFaultLog> faults;

 private:
  IIntelMemXeBackend& backend_;
};

class IntelMemXeQueue {
 public:
  explicit IntelMemXeQueue(IIntelMemXeBackend& backend) : backend_(backend) {}
  ~IntelMemXeQueue() { kill(); }
  IntelMemXeQueue(const IntelMemXeQueue&) = delete;
  IntelMemXeQueue& operator=(const IntelMemXeQueue&) = delete;

  // EXEC_QUEUE_DESTROY: stopped now, whoever still holds it.
  void kill() {
    if (token != 0 && !killed) backend_.kill_queue(token);
    killed = true;
  }

  uint64_t token = 0;
  uint32_t id = 0;
  bool killed = false;
  XeQueueDesc desc;
  SharedPointer<IntelMemXeVm> vm;
  SharedPointer<IntelMemDmaFence> last_fence;
  uint32_t group_primary_id = 0;   // in a group: the primary queue's id (itself for the primary)
  uint32_t group_members = 0;      // the primary: queues in its group (itself included)

 private:
  IIntelMemXeBackend& backend_;
};

// What wakes WAIT_USER_FENCE: notify() is called by the family unit's user-fence interrupt (and by the bind worker after it writes a
// user fence); waiters re-read their value then.
class IntelMemXeUserFenceEvents {
 public:
  explicit IntelMemXeUserFenceEvents(allocators::IAllocator& allocator) : allocator_(allocator) {}
  void notify();
  // The fence the next notify() signals (null when out of memory).
  SharedPointer<IntelMemDmaFence> current();

 private:
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  SharedPointer<IntelMemDmaFence> generation_;
};

class IntelMemXeDevice {
 public:
  IntelMemXeDevice(const XeDeviceFacts& facts, const XeDeviceConfig& config, IIntelMemXeBackend& backend, IntelMemSyncObjects& sync,
                   allocators::IAllocator& allocator)
      : facts_(facts), config_(config), backend_(backend), sync_(sync), allocator_(allocator), events_(allocator), nodes_(allocator) {}
  IntelMemXeDevice(const IntelMemXeDevice&) = delete;
  IntelMemXeDevice& operator=(const IntelMemXeDevice&) = delete;

  const XeDeviceFacts& facts() const { return facts_; }
  const XeDeviceConfig& config() const { return config_; }
  IIntelMemXeBackend& backend() { return backend_; }
  IntelMemSyncObjects& sync() { return sync_; }
  allocators::IAllocator& allocator() { return allocator_; }
  IntelMemXeUserFenceEvents& user_fence_events() { return events_; }

  // An object brought in from a dma-buf of another device (PRIME import by the DRM layer): no CPU caching known.
  SharedPointer<IntelMemXeObject> make_imported(uint64_t backend_token, uint64_t size);
  uint64_t next_vm_serial() { return __atomic_add_fetch(&vm_serial_, 1, __ATOMIC_RELAXED); }

 private:
  friend class IntelMemXeFile;
  friend class IntelMemXeObject;
  struct MmapNode {
    uint64_t start_page = 0, pages = 0;
    IntelMemXeObject* object = nullptr;
  };
  // The fake offset of `object` (allocated at the first call): 0 with the byte offset, or ENOMEM / ENOSPC.
  int32_t mmap_offset(IntelMemXeObject& object, uint64_t* offset);
  void drop_mmap_offset(IntelMemXeObject& object);
  uint64_t find_node_locked(uint64_t page) const;

  const XeDeviceFacts& facts_;
  const XeDeviceConfig& config_;
  IIntelMemXeBackend& backend_;
  IntelMemSyncObjects& sync_;
  allocators::IAllocator& allocator_;
  IntelMemXeUserFenceEvents events_;
  kernel::Mutex mutex_;
  List<MmapNode> nodes_;   // sorted by start page
  uint64_t vm_serial_ = 0;
};

class IntelMemXeFile {
 public:
  IntelMemXeFile(IntelMemXeDevice& device, IntelMemSyncObjFile& syncobjs, allocators::IAllocator& allocator)
      : device_(device), syncobjs_(syncobjs), allocator_(allocator), handles_(allocator), vms_(allocator), queues_(allocator) {}
  ~IntelMemXeFile();
  IntelMemXeFile(const IntelMemXeFile&) = delete;
  IntelMemXeFile& operator=(const IntelMemXeFile&) = delete;

  [[nodiscard]] int32_t gem_create(uapi_xe::XeGemCreate* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t gem_mmap_offset(uapi_xe::XeGemMmapOffset* arg);
  [[nodiscard]] int32_t vm_create(uapi_xe::XeVmCreate* arg);
  [[nodiscard]] int32_t vm_destroy(const uapi_xe::XeVmDestroy& arg);
  [[nodiscard]] int32_t vm_bind(const uapi_xe::XeVmBind& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t exec_queue_create(uapi_xe::XeExecQueueCreate* arg, const IntelMemCaller& caller, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t exec_queue_destroy(const uapi_xe::XeExecQueueDestroy& arg);
  [[nodiscard]] int32_t exec_queue_get_property(uapi_xe::XeExecQueueGetProperty* arg);
  [[nodiscard]] int32_t exec_queue_set_property(const uapi_xe::XeExecQueueSetProperty& arg);
  [[nodiscard]] int32_t exec(const uapi_xe::XeExec& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t wait_user_fence(uapi_xe::XeWaitUserFence* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t madvise(const uapi_xe::XeMadvise& arg, IIntelMemUserMemory& user);
  // VM_QUERY_MEM_RANGE_ATTRS: the mappings overlapping [start, start + range) with their attributes; with num_mem_ranges 0, their
  // number and the entry size only.
  [[nodiscard]] int32_t vm_query_mem_range_attrs(uapi_xe::XeVmQueryMemRangeAttr* arg, IIntelMemUserMemory& user);
  // VM_GET_PROPERTY: FAULTS (the VM's fault log; with size 0, its size in bytes only).
  [[nodiscard]] int32_t vm_get_property(uapi_xe::XeVmGetProperty* arg, IIntelMemUserMemory& user);

  // The DRM core's handle calls: GEM_CLOSE (EINVAL for an unknown handle), and PRIME / flink handles of an existing object.
  [[nodiscard]] int32_t close(uint32_t handle);
  [[nodiscard]] int32_t add_handle(const SharedPointer<IntelMemXeObject>& object, uint32_t* handle);
  [[nodiscard]] int32_t lookup(uint32_t handle, SharedPointer<IntelMemXeObject>* out);
  // mmap() of a fake offset: the object (held by a handle of this file) and the byte offset into it; EINVAL / EACCES.
  [[nodiscard]] int32_t mmap_lookup(uint64_t offset, uint64_t size, SharedPointer<IntelMemXeObject>* out, uint64_t* object_offset);

  uint32_t vm_count();
  uint32_t queue_count();
  // The VMAs of a VM, copied (for tests and the coredump path); false for an unknown VM.
  [[nodiscard]] bool vmas(uint32_t vm_id, List<XeVma>* out);

 private:
  struct SyncEntry;
  struct QueueProps;
  int32_t lookup_vm_locked(uint32_t id, SharedPointer<IntelMemXeVm>* out);
  int32_t queue_property(QueueProps& props, const uapi_xe::XeExtSetProperty& ext, const IntelMemCaller& caller, IntelMemXeQueue& queue);
  int32_t parse_syncs(uint64_t address, uint32_t count, bool long_running, bool user_fence_allowed, IIntelMemUserMemory& user,
                      List<SyncEntry>* out, uint32_t* user_fences);
  void signal_syncs(List<SyncEntry>& syncs, const SharedPointer<IntelMemDmaFence>& fence, XeUserFence* user_fence);
  int32_t check_bind_op(const uapi_xe::XeVmBindOp& op);
  int32_t check_bind_object(const uapi_xe::XeVmBindOp& op, const IntelMemXeVm& vm, const IntelMemXeObject& object);
  int32_t plan_bind(IntelMemXeVm& vm, const uapi_xe::XeVmBindOp& op, const SharedPointer<IntelMemXeObject>& object, List<XeVma>& vmas,
                    List<XeBindStep>& steps);

  IntelMemXeDevice& device_;
  IntelMemSyncObjFile& syncobjs_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  Dictionary<uint32_t, SharedPointer<IntelMemXeObject>> handles_;
  Dictionary<uint32_t, SharedPointer<IntelMemXeVm>> vms_;
  Dictionary<uint32_t, SharedPointer<IntelMemXeQueue>> queues_;
};

}  // namespace hardware::intel_mem
