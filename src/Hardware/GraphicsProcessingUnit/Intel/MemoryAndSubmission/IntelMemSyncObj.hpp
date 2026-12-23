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

// DRM sync objects, sync files and the dma-buf sync-file ioctls (docs/Hardware/Intel/MemoryAndSubmission.MesaSubmission.md section 3;
// main document 17.3). They belong to the DRM core and dma-buf, not to i915 or xe, but neither interface runs without them, and the
// execbuffer and xe exec paths wait for and signal them.
//
// Model (3.1):
//  - IntelMemSyncObj holds at most one fence. Binary use replaces it; timeline use links IntelMemDmaFence chain nodes in front of it
//    (Kind::Chain). Shared (SharedPointer) by the handles of every file that holds one and by the opaque fds.
//  - IntelMemSyncObjects is the device's part: the reaper of chain nodes, the waiter, and the file-descriptor side the DRM layer
//    provides (IIntelMemSyncFiles). It outlives every file, sync object and sync file.
//  - IntelMemSyncObjFile is one DRM file's handle table (handles from 1, the lowest free one reused) and its ioctls.
//  - IntelMemSyncFile is the object behind a sync-file descriptor: one fence and the name SYNC_IOC_MERGE gave it.
//  - Waiting for a fence that is not submitted yet (wait-for-submit, wait-for-available, TRANSFER) registers a waiter on the object
//    that the next replace or add_point fills, as the Linux callback list does. Waiting for any of several fences sleeps in slices of
//    the scheduler tick and looks at all of them between slices (the fences have no callbacks); waiting for one, or for all, sleeps on
//    each fence for the whole time left.
//  - Locks: a file's mutex, then an object's mutex, then the chain and reaper locks of IntelMemDmaFence. No lock is held while waiting
//    or while user memory is accessed.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapi.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUapiSync.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/Dictionary.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_mem {

// The flag values of MemoryAndSubmission.MesaSubmission.md 3.2 (given there in prose, not as a table).
namespace syncobj_flags {
inline constexpr uint32_t kCreateSignaled = 1u << 0;
inline constexpr uint32_t kHandleToFdExportSyncFile = 1u << 0, kHandleToFdTimeline = 1u << 1;
inline constexpr uint32_t kFdToHandleImportSyncFile = 1u << 0, kFdToHandleTimeline = 1u << 1;
inline constexpr uint32_t kWaitAll = 1u << 0, kWaitForSubmit = 1u << 1, kWaitAvailable = 1u << 2, kWaitDeadline = 1u << 3;
inline constexpr uint32_t kQueryLastSubmitted = 1u << 0;
inline constexpr uint32_t kDmaBufSyncRead = 1u << 0, kDmaBufSyncWrite = 1u << 1;   // DMA_BUF_SYNC_READ, DMA_BUF_SYNC_WRITE
}  // namespace syncobj_flags

// The most handles one array argument may name (3.3).
inline constexpr uint32_t kSyncobjMaxHandles = 1048576;
// How long TRANSFER with wait-for-submit waits for the source point to be submitted (3.3 item 9).
inline constexpr uint64_t kSyncobjSubmitWaitNs = 5000000000ull;

class IntelMemSyncObj;

// The object behind a sync-file descriptor.
class IntelMemSyncFile {
 public:
  static constexpr uint32_t kNameBytes = 32;
  explicit IntelMemSyncFile(SharedPointer<IntelMemDmaFence> fence) : fence_(util::move(fence)) {}
  const SharedPointer<IntelMemDmaFence>& fence() const { return fence_; }
  // NUL-terminated (the last byte is always 0).
  ConstByteView name() const { return ConstByteView(name_, kNameBytes); }
  void set_name(ConstByteView name);

 private:
  SharedPointer<IntelMemDmaFence> fence_;
  uint8_t name_[kNameBytes] = {};
};

// What SYNCOBJ_EVENTFD hands the eventfd to: signal_now() increments the eventfd once; arm(fence) increments it once when `fence`
// signals (at once if it has). Made when the ioctl runs, so that arming later cannot fail.
class IIntelMemEventfdWatch {
 public:
  virtual void signal_now() = 0;
  virtual void arm(const SharedPointer<IntelMemDmaFence>& fence) = 0;

 protected:
  ~IIntelMemEventfdWatch() = default;
};

// The file-descriptor side, which the DRM layer provides (the calling process's descriptor table).
class IIntelMemSyncFiles {
 public:
  // Reserves the lowest free descriptor number (close-on-exec) for a file installed later: 0, or a negated errno (EMFILE).
  [[nodiscard]] virtual int32_t reserve_fd(int32_t* fd) = 0;
  // Gives a reserved number back unused.
  virtual void unreserve_fd(int32_t fd) = 0;
  // Installs a file at a reserved number (cannot fail).
  virtual void install_sync_file(int32_t fd, SharedPointer<IntelMemSyncFile> file) = 0;
  virtual void install_syncobj(int32_t fd, SharedPointer<IntelMemSyncObj> object) = 0;
  // The file behind `fd`: false when `fd` is not open or is another kind of file.
  [[nodiscard]] virtual bool sync_file(int32_t fd, SharedPointer<IntelMemSyncFile>* out) = 0;
  [[nodiscard]] virtual bool syncobj(int32_t fd, SharedPointer<IntelMemSyncObj>* out) = 0;
  // A watch on the eventfd behind `fd`: 0, the eventfd lookup's error (EBADF: not open; EINVAL: not an eventfd), or ENOMEM.
  [[nodiscard]] virtual int32_t eventfd_watch(int32_t fd, SharedPointer<IIntelMemEventfdWatch>* out) = 0;

 protected:
  ~IIntelMemSyncFiles() = default;
};

class IntelMemSyncObj {
 public:
  explicit IntelMemSyncObj(allocators::IAllocator& allocator) : waiters_(allocator), eventfds_(allocator) {}
  IntelMemSyncObj(const IntelMemSyncObj&) = delete;
  IntelMemSyncObj& operator=(const IntelMemSyncObj&) = delete;

  // The current fence (null: unsubmitted).
  SharedPointer<IntelMemDmaFence> fence() const;
  // Waits registered for a point that is not submitted yet.
  uint64_t pending_waiters() const;

 private:
  friend class IntelMemSyncObjects;
  friend class IntelMemSyncObjFile;
  // A wait for a point that is not submitted yet; filled (and woken) by the next replace or add_point that submits it.
  struct Waiter {
    uint64_t point = 0;
    bool filled = false;
    SharedPointer<IntelMemDmaFence> fence;   // when filled: the fence at the point (null: it had signalled and been collected)
    SharedPointer<IntelMemDmaFence> wake;    // a standalone fence signalled when filled
  };
  struct EventfdEntry {
    uint64_t point = 0;
    bool available = false;   // wait-for-available
    SharedPointer<IIntelMemEventfdWatch> watch;
  };

  mutable kernel::Mutex mutex_;
  SharedPointer<IntelMemDmaFence> fence_;
  List<Waiter*> waiters_;          // registered by waits in progress (they unregister before they return)
  List<EventfdEntry> eventfds_;
};

class IntelMemSyncObjects {
 public:
  IntelMemSyncObjects(IIntelMemFenceWaiter& waiter, IIntelMemSyncFiles& files, allocators::IAllocator& allocator)
      : waiter_(waiter), files_(files), allocator_(allocator) {}
  IntelMemSyncObjects(const IntelMemSyncObjects&) = delete;
  IntelMemSyncObjects& operator=(const IntelMemSyncObjects&) = delete;

  allocators::IAllocator& allocator() { return allocator_; }
  IIntelMemFenceWaiter& waiter() { return waiter_; }
  IIntelMemSyncFiles& files() { return files_; }
  IntelMemFenceReaper& reaper() { return reaper_; }

  // A new sync object, without a fence or (`signaled`) with a signalled one. Null when out of memory.
  SharedPointer<IntelMemSyncObj> create_object(bool signaled);
  // drm_syncobj_replace_fence: the object's fence becomes `fence` (null: none); waiters it submits are woken.
  void replace_fence(IntelMemSyncObj& object, SharedPointer<IntelMemDmaFence> fence);
  // A chain node for add_point, made before the submission so that adding the point cannot fail. Null when out of memory.
  SharedPointer<IntelMemDmaFence> new_chain_node();
  // drm_syncobj_add_point: links `node` (from new_chain_node, not shared yet) for point `point` with its own `fence` in front of the
  // object's fence, wakes the waiters it submits, and unlinks the signalled nodes behind it.
  void add_point(IntelMemSyncObj& object, SharedPointer<IntelMemDmaFence> node, SharedPointer<IntelMemDmaFence> fence, uint64_t point);
  // drm_syncobj_find_fence: the fence at `point` (0: the whole fence; a collected point: a signalled fence). An unsubmitted point is
  // EINVAL, unless `wait_for_submit`: then it is waited for (`timeout_ns`, kForeverNs for no limit), ETIME after that, ERESTARTSYS
  // when interrupted. ENOMEM.
  [[nodiscard]] int32_t find_fence(IntelMemSyncObj& object, uint64_t point, bool wait_for_submit, uint64_t timeout_ns,
                                   SharedPointer<IntelMemDmaFence>* out);

  // A new sync-file descriptor for `fence` (close-on-exec): 0 with `fd`, EMFILE, ENOMEM.
  [[nodiscard]] int32_t export_sync_file(SharedPointer<IntelMemDmaFence> fence, int32_t* fd);
  // SYNC_IOC_MERGE on `file`.
  [[nodiscard]] int32_t sync_merge(const IntelMemSyncFile& file, uapi_sync::SyncMergeData* arg);
  // DMA_BUF_IOCTL_EXPORT_SYNC_FILE / IMPORT_SYNC_FILE on a dma-buf whose reservation is `reservation`.
  [[nodiscard]] int32_t dma_buf_export_sync_file(IIntelMemReservation& reservation, uapi_sync::DmaBufExportSyncFile* arg);
  [[nodiscard]] int32_t dma_buf_import_sync_file(IIntelMemReservation& reservation, const uapi_sync::DmaBufImportSyncFile& arg);

 private:
  friend class IntelMemSyncObjFile;
  // The fence at `point` of `head` as a lookup sees it (true; `*out` null-free: a collected point becomes a signalled fence), or false
  // when the point is not submitted. False with `*oom` when a signalled fence could not be made.
  bool lookup_locked(const SharedPointer<IntelMemDmaFence>& head, uint64_t point, SharedPointer<IntelMemDmaFence>* out, bool* oom);
  // Fills the waiters and eventfd entries the object's current fence submits (under its mutex).
  void wake_locked(IntelMemSyncObj& object);
  // Registers `waiter` (filled at once when its point is already there). False when out of memory.
  [[nodiscard]] bool register_waiter(IntelMemSyncObj& object, IntelMemSyncObj::Waiter& waiter);
  void unregister_waiter(IntelMemSyncObj& object, IntelMemSyncObj::Waiter& waiter);

  IIntelMemFenceWaiter& waiter_;
  IIntelMemSyncFiles& files_;
  allocators::IAllocator& allocator_;
  IntelMemFenceReaper reaper_;
};

class IntelMemSyncObjFile {
 public:
  IntelMemSyncObjFile(IntelMemSyncObjects& device, allocators::IAllocator& allocator);
  ~IntelMemSyncObjFile();
  IntelMemSyncObjFile(const IntelMemSyncObjFile&) = delete;
  IntelMemSyncObjFile& operator=(const IntelMemSyncObjFile&) = delete;

  // The ioctls of 3.2, with the rules of 3.3. The argument structure is the one the DRM layer copied in (and copies back out).
  [[nodiscard]] int32_t create(uapi_sync::SyncobjCreate* arg);
  [[nodiscard]] int32_t destroy(const uapi_sync::SyncobjDestroy& arg);
  [[nodiscard]] int32_t handle_to_fd(uapi_sync::SyncobjHandle* arg);
  [[nodiscard]] int32_t fd_to_handle(uapi_sync::SyncobjHandle* arg);
  [[nodiscard]] int32_t wait(uapi_sync::SyncobjWait* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t timeline_wait(uapi_sync::SyncobjTimelineWait* arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t reset(const uapi_sync::SyncobjArray& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t signal(const uapi_sync::SyncobjArray& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t timeline_signal(const uapi_sync::SyncobjTimelineArray& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t query(const uapi_sync::SyncobjTimelineArray& arg, IIntelMemUserMemory& user);
  [[nodiscard]] int32_t transfer(const uapi_sync::SyncobjTransfer& arg);
  [[nodiscard]] int32_t eventfd(const uapi_sync::SyncobjEventfd& arg);

  // For the submission paths: the object behind `handle` (ENOENT), and drm_syncobj_find_fence by handle (ENOENT for an unknown
  // handle, then IntelMemSyncObjects::find_fence).
  [[nodiscard]] int32_t lookup(uint32_t handle, SharedPointer<IntelMemSyncObj>* out);
  [[nodiscard]] int32_t find_fence(uint32_t handle, uint64_t point, bool wait_for_submit, SharedPointer<IntelMemDmaFence>* out);
  uint32_t handle_count();

 private:
  int32_t add_handle(SharedPointer<IntelMemSyncObj> object, uint32_t* handle);
  int32_t find_fence_no_wait(uint32_t handle, uint64_t point, SharedPointer<IntelMemDmaFence>* out);
  // Reads `count` handles at `address` and looks every one up (3.3: more than kSyncobjMaxHandles EINVAL, unreadable EFAULT, any
  // unknown ENOENT).
  int32_t find_array(uint64_t address, uint32_t count, IIntelMemUserMemory& user, List<SharedPointer<IntelMemSyncObj>>* out);
  // Reads `count` points (address 0: all zero).
  int32_t read_points(uint64_t address, uint32_t count, IIntelMemUserMemory& user, List<uint64_t>* out);
  int32_t wait_common(uint64_t handles, uint64_t points, int64_t timeout_nsec, uint32_t count, uint32_t flags, bool timeline,
                      uint32_t* first_signaled, IIntelMemUserMemory& user);

  IntelMemSyncObjects& device_;
  allocators::IAllocator& allocator_;
  kernel::Mutex mutex_;
  Dictionary<uint32_t, SharedPointer<IntelMemSyncObj>> handles_;
  uint32_t lowest_free_ = 1;
};

}  // namespace hardware::intel_mem
