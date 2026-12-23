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

// The panthor kernel-to-user interface, driver version 1.9 (docs/Hardware/Arm/MaliValhallCsf.md 17): the driver half of the render node's
// ioctls on one open file, its buffer objects and their mmap() offsets, and the user MMIO page (LATEST_FLUSH, 15.2).
//
//   - panthor_ioctl_plan(): how DRM copies an ioctl's argument (the caller's size and direction against the driver's), ioctl_user() runs a whole call
//     against the caller's memory; ioctl() runs the driver half on a kernel buffer.
//   - MaliCsfPanthorFile: the per-file objects of 17 (VM ids 1..32, group handles 1..128, BO handles from 1) over MaliCsfDevice, which owns the
//     hardware objects. Everything that belongs to the DRM core and not to panthor (syncobjs, user memory, the CPU clocks, GEM_CLOSE, mmap()
//     itself) comes from or goes to IPanthorHost / the caller.
//
// Facts the document leaves open, taken from panthor's uAPI header and driver (status file, "panthor facts"): obj_array elements shorter than the
// structure of 17 are EINVAL, longer ones must have zero excess (E2BIG); DEV_QUERY with pointer 0 returns the size, a user size below the structure
// is EINVAL, a larger one is zero-filled; TIMESTAMP_INFO flags 0 mean GPU | GPU_OFFSET | FREQ; a sync_op with unknown flags, an unknown handle type or
// a binary syncobj with a timeline value is EINVAL; a priority above MEDIUM without privilege is EACCES; BO_MMAP_OFFSET on a NO_MMAP BO is EPERM and
// on an unknown handle ENOENT; a full VM or group table is EBUSY; MAP_SPARSE needs NOEXEC and bo_handle = bo_offset = 0 and maps one dummy object
// cyclically; SYNC_ONLY needs ASYNC and at least one sync; syncs on a synchronous bind are EINVAL; a failed asynchronous bind makes the VM unusable
// (MAP refused, UNMAP still accepted, jobs on it fail); a wait sync may name a signal of an earlier job of the same GROUP_SUBMIT.
//
// Unit decisions (status file):
//   - Dependencies (wait syncs of GROUP_SUBMIT and of an asynchronous VM_BIND) are waited for in the ioctl, at most kDependencyTimeoutUs per job, then
//     the work is queued: the ioctl returns once every job is in the scheduler. A dependency that does not signal in time fails the call with
//     ETIMEDOUT; jobs before it stay submitted (and their signals are made). A failed dependency fence counts as signalled.
//   - An asynchronous VM_BIND runs in the ioctl; its signal syncs get an already-signalled fence of the VM's bind timeline (failed when the bind
//     failed, which also makes the VM unusable).
//   - A full ring (Busy from the scheduler) waits for the queue's oldest job and retries, within the same time budget.
//   - Tiler heap handles are (VM id << 16) | heap id.
//   - BO mmap() offsets are per file, page granular from 4 GiB, never reused; mmap() must fall inside one BO.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfDevice.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::mali_csf {

namespace panthor {

// Negative Linux errno values (what the ioctls return).
inline constexpr int kEperm = -1, kEnoent = -2, kEio = -5, kE2big = -7, kEnomem = -12, kEacces = -13, kEfault = -14, kEbusy = -16, kEnodev = -19,
                     kEinval = -22, kEnotty = -25, kEnospc = -28, kEopnotsupp = -95, kEtimedout = -110, kEcanceled = -125;

inline constexpr uint32_t kVersionMajor = 1, kVersionMinor = 9, kVersionPatch = 0;

// The ioctl numbers of 17 (DRM_COMMAND_BASE + n) and the size of each argument structure.
enum Ioctl : uint32_t {
  kDevQuery, kVmCreate, kVmDestroy, kVmBind, kVmGetState, kBoCreate, kBoMmapOffset, kGroupCreate, kGroupDestroy, kGroupSubmit, kGroupGetState,
  kTilerHeapCreate, kTilerHeapDestroy, kBoSetLabel, kSetUserMmioOffset, kBoSync, kBoQueryInfo, kIoctlCount,
};
inline constexpr uint32_t kIoctlBytes[kIoctlCount] = {16, 16, 8, 24, 8, 24, 16, 56, 8, 24, 16, 40, 8, 16, 8, 16, 16};
inline constexpr uint32_t kDrmIoctlType = 'd', kDrmCommandBase = 0x40, kDrmCommandEnd = 0xA0;
inline constexpr uint32_t kIocWrite = 1, kIocRead = 2;   // _IOC_WRITE (caller to kernel), _IOC_READ (kernel to caller)

// The array elements of 17 and the DEV_QUERY structures.
inline constexpr uint32_t kSyncOpBytes = 16, kVmBindOpBytes = 48, kQueueCreateBytes = 8, kQueueSubmitBytes = 40, kBoSyncOpBytes = 24;
inline constexpr uint32_t kGpuInfoBytes = 112, kCsifInfoBytes = 24, kTimestampInfoBytes = 56, kPrioritiesInfoBytes = 4, kMmuInfoBytes = 8;
enum QueryType : uint32_t { kQueryGpuInfo, kQueryCsifInfo, kQueryTimestampInfo, kQueryGroupPrioritiesInfo, kQueryMmuInfo };

// sync_op flags.
inline constexpr uint32_t kSyncHandleTypeMask = 0xFF, kSyncHandleSyncobj = 0, kSyncHandleTimeline = 1, kSyncSignal = 1u << 31;
// vm_bind_op flags and types, vm_bind flags.
inline constexpr uint32_t kBindMapReadOnly = 1u << 0, kBindMapNoExec = 1u << 1, kBindMapUncached = 1u << 2, kBindMapSparse = 1u << 3;
inline constexpr uint32_t kBindTypeMask = 0xFu << 28, kBindTypeMap = 0u << 28, kBindTypeUnmap = 1u << 28, kBindTypeSyncOnly = 2u << 28;
inline constexpr uint32_t kBindAsync = 1u << 0;
// BO_CREATE flags, BO_SYNC types, BO_QUERY_INFO extra flags.
inline constexpr uint32_t kBoNoMmap = 1u << 0, kBoWbMmap = 1u << 1;
inline constexpr uint32_t kBoSyncFlush = 0, kBoSyncFlushInvalidate = 1;
inline constexpr uint32_t kBoImported = 1u << 0;
// TIMESTAMP_INFO flags.
inline constexpr uint32_t kTimeGpu = 1u << 0, kTimeCpuMask = 7u << 1, kTimeCpuMonotonic = 1u << 1, kTimeCpuMonotonicRaw = 2u << 1,
                          kTimeGpuOffset = 1u << 4, kTimeCycleCount = 1u << 5, kTimeFrequency = 1u << 6, kTimeDuration = 1u << 7;
inline constexpr uint32_t kTimeValid = kTimeGpu | kTimeCpuMask | kTimeGpuOffset | kTimeCycleCount | kTimeFrequency | kTimeDuration;
// GPU_INFO selected_coherency: kCoherencyAceLite / kCoherencyNone (MaliCsfGpuId.hpp, the same protocol numbers).
// The user MMIO mmap() offsets (17).
inline constexpr uint64_t kUserMmioOffset64 = uint64_t{1} << 56, kUserMmioOffset32 = uint64_t{1} << 43;
inline constexpr uint64_t kMmapOffsetStart = uint64_t{1} << 32;
inline constexpr uint32_t kMaxLabelBytes = 4096;

inline constexpr uint32_t kMaxFileVms = 32, kMaxFileGroups = 128;
inline constexpr uint64_t kDependencyTimeoutUs = 5'000'000;

// What DRM does with one request on the render node: the driver ioctl `nr` (0..kIoctlCount-1), the bytes copied in from the caller, out to it, and
// the size of the zero-filled kernel buffer. 0, kDrmCoreIoctl (a DRM core number below DRM_COMMAND_BASE: not the driver's), kEnotty (not a DRM
// request) or kEinval (a driver number panthor has no ioctl for).
inline constexpr int kDrmCoreIoctl = 1;
struct IoctlPlan {
  uint32_t nr = 0;
  uint32_t in_bytes = 0, out_bytes = 0, kernel_bytes = 0;
};
[[nodiscard]] int ioctl_plan(uint32_t request, IoctlPlan* out);
constexpr uint32_t ioctl_request(uint32_t direction, uint32_t size, uint32_t nr) {
  return direction << 30 | (size & 0x3FFF) << 16 | kDrmIoctlType << 8 | ((kDrmCommandBase + nr) & 0xFF);
}
// The request user space uses for ioctl `nr` (DRM_IOWR with the structure of 17).
constexpr uint32_t ioctl_request(uint32_t nr) { return ioctl_request(kIocRead | kIocWrite, nr < kIoctlCount ? kIoctlBytes[nr] : 0, nr); }

// The errno a unit status answers with.
int errno_of(Status status);

}  // namespace panthor

// A fence a syncobj holds: job `value` of `timeline`. A null timeline is a fence that has signalled already (the DRM stub fence).
struct PanthorFence {
  SharedPointer<driver::FenceTimeline> timeline;
  uint64_t value = 0;
};

// What the DRM core of the calling process gives the driver.
class IPanthorHost {
 public:
  // The caller's memory; false when a byte of the range cannot be read (written): EFAULT.
  [[nodiscard]] virtual bool copy_from_user(uint64_t address, ByteView out) = 0;
  [[nodiscard]] virtual bool copy_to_user(uint64_t address, ConstByteView in) = 0;
  // The syncobjs of the file. exists(): drm_syncobj_find. find_fence(): the fence at `point` (0 for a binary syncobj); 0, or a negative errno (the
  // DRM core's: no such syncobj, no fence at that point). signal(): attaches `fence` (point 0: replaces the binary fence; else adds a timeline point).
  [[nodiscard]] virtual bool syncobj_exists(uint32_t handle) = 0;
  [[nodiscard]] virtual int syncobj_find_fence(uint32_t handle, uint64_t point, PanthorFence* out) = 0;
  [[nodiscard]] virtual int syncobj_signal(uint32_t handle, uint64_t point, const PanthorFence& fence) = 0;
  // CLOCK_MONOTONIC (raw: CLOCK_MONOTONIC_RAW) in nanoseconds.
  virtual uint64_t monotonic_ns(bool raw) = 0;

 protected:
  constexpr IPanthorHost() = default;
  ~IPanthorHost() = default;
};

struct PanthorFileConfig {
  MaliCsfDevice* device = nullptr;
  IPanthorHost* host = nullptr;
  bool privileged = false;   // CAP_SYS_NICE or DRM master: HIGH and REALTIME groups
  bool compat32 = false;     // a 32-bit process: the user MMIO offset starts as kUserMmioOffset32
};

// What an mmap() of the file maps (MaliCsfPanthorFile::mmap_target).
struct PanthorMmapTarget {
  uint64_t physical = 0, bytes = 0;
  bool device_memory = false;   // the LATEST_FLUSH register page: uncached device memory
  bool write_back = false;      // a BO mapped write-back (coherent GPU, or WB_MMAP); otherwise non-cacheable
  bool read_only = false;
  bool user_mmio = false;       // the user MMIO page (re-ask after IMaliCsfUserMmioListener::unmap_user_mmio)
};

class MaliCsfPanthorFile {
 public:
  // `config.device` and `config.host` must outlive the file.
  explicit MaliCsfPanthorFile(const PanthorFileConfig& config);
  // postclose: every group, VM and BO of the file goes.
  ~MaliCsfPanthorFile();
  MaliCsfPanthorFile(const MaliCsfPanthorFile&) = delete;
  MaliCsfPanthorFile& operator=(const MaliCsfPanthorFile&) = delete;

  // A whole ioctl(fd, request, argument): the plan, the copy in, the driver's call, the copy out (whatever the call returned, as DRM does).
  [[nodiscard]] int ioctl_user(uint32_t request, uint64_t argument);
  // The driver half: `argument` is the kernel's buffer (at least kIoctlBytes[nr], zero past what the caller gave).
  [[nodiscard]] int ioctl(uint32_t nr, ByteView argument);
  // DRM_IOCTL_GEM_CLOSE. kEinval for an unknown handle. The memory stays while a VM maps it.
  [[nodiscard]] int close_bo(uint32_t handle);
  // mmap(fd, offset, bytes): a BO's range (bytes within it), or the user MMIO page (exactly one page, not writable: kEinval).
  [[nodiscard]] int mmap_target(uint64_t offset, uint64_t bytes, bool writable, PanthorMmapTarget* out);
  uint64_t user_mmio_offset() const { return user_mmio_offset_; }

  // For tests.
  uint32_t device_vm(uint32_t vm_id);
  uint32_t device_group(uint32_t group_handle);
  uint64_t bo_bus_address(uint32_t handle);
  uint32_t mapping_count(uint32_t vm_id);
  uint32_t bo_count();

 private:
  struct Bo {
    explicit Bo(allocators::IAllocator& allocator) : label(allocator) {}
    driver::DmaBuffer memory;
    uint32_t flags = 0;
    uint32_t exclusive_vm = 0;   // file VM id (0: any)
    uint64_t mmap_offset = 0;    // 0: none yet
    ByteBuffer label;
  };
  struct Mapping {
    uint64_t va = 0, size = 0, bo_offset = 0;
    SharedPointer<Bo> bo;        // null: sparse
    uint64_t flags = 0;          // kMap* flags
  };
  struct Vm {
    explicit Vm(allocators::IAllocator& allocator) : mappings(allocator) {}
    uint32_t device = 0;
    List<Mapping> mappings;      // sorted by va, not overlapping
    bool unusable = false;
    SharedPointer<driver::FenceTimeline> binds;
  };
  struct Group {
    uint32_t device = 0, device_vm = 0, queue_count = 0;
  };
  struct SyncOp {
    uint32_t flags = 0, handle = 0;
    uint64_t point = 0;
    bool signal() const { return (flags & panthor::kSyncSignal) != 0; }
  };
  struct BindOp {
    uint32_t flags = 0, bo_handle = 0;
    uint64_t bo_offset = 0, va = 0, size = 0;
    uint32_t sync_first = 0, sync_count = 0;
  };
  struct Job {
    uint32_t queue = 0, stream_size = 0, latest_flush = 0;
    uint64_t stream_addr = 0;
    uint32_t sync_first = 0, sync_count = 0;
  };
  struct Dependency {
    PanthorFence fence;
    int32_t job = -1;            // >= 0: the fence of that earlier job of the same submit
  };

  int dev_query(ByteView argument);
  int query_timestamp(uint64_t pointer, uint32_t size);
  int vm_create(ByteView argument);
  int vm_destroy(ByteView argument);
  int vm_bind(ByteView argument);
  int vm_get_state(ByteView argument);
  int bo_create(ByteView argument);
  int bo_mmap_offset(ByteView argument);
  int group_create(ByteView argument);
  int group_destroy(ByteView argument);
  int group_submit(ByteView argument);
  int group_get_state(ByteView argument);
  int heap_create(ByteView argument);
  int heap_destroy(ByteView argument);
  int bo_set_label(ByteView argument);
  int set_user_mmio_offset(ByteView argument);
  int bo_sync(ByteView argument);
  int bo_query_info(ByteView argument);

  // panthor's object copies: an obj_array of `count` elements of `stride` user bytes into `out` (elements of `element` bytes).
  int read_array(uint32_t stride, uint32_t count, uint64_t address, uint32_t element, ByteBuffer& out);
  int read_syncs(ConstByteView obj_array, List<SyncOp>& out, uint32_t* first, uint32_t* count);
  int write_query(uint64_t pointer, uint32_t user_size, ConstByteView value);
  int wait_dependencies(ArrayView<const Dependency> dependencies, ArrayView<const PanthorFence> jobs, uint64_t deadline);
  int signal_syncs(ArrayView<const SyncOp> syncs, const PanthorFence& fence);

  // VM bookkeeping (under mutex_).
  Vm* file_vm(uint32_t id);
  int bind_map(Vm& vm, const BindOp& op);
  int bind_unmap(Vm& vm, uint64_t va, uint64_t size);
  [[nodiscard]] Status map_range(MaliCsfVm& vm, const Mapping& m);
  [[nodiscard]] Status sparse_page(uint64_t* bus);
  void release_vm(uint32_t index);
  void drop_device_vm_if_unused(uint32_t device_vm);
  SharedPointer<Bo> bo(uint32_t handle);

  MaliCsfDevice& device_;
  IPanthorHost& host_;
  allocators::IAllocator& allocator_;
  bool privileged_;
  uint64_t user_mmio_offset_;
  uint64_t next_mmap_offset_ = panthor::kMmapOffsetStart;

  UniquePointer<Vm> vms_[panthor::kMaxFileVms];
  Group groups_[panthor::kMaxFileGroups];
  List<SharedPointer<Bo>> bos_;            // handle - 1 -> BO (null: free)
  uint32_t zombie_vms_[panthor::kMaxFileVms] = {};   // device VMs destroyed by VM_DESTROY while a group still used them
  List<SharedPointer<Bo>> stale_;          // BOs an unmap could not flush from the GPU's TLBs (MmuStuck): kept until the file closes
  driver::DmaBuffer sparse_;               // the dummy object MAP_SPARSE maps cyclically (one 2 MiB block)
  kernel::Mutex mutex_;
};

}  // namespace hardware::mali_csf
