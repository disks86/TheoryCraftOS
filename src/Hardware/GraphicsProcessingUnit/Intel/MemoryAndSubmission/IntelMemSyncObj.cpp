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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemSyncObj.hpp"

namespace hardware::intel_mem {

namespace sf = syncobj_flags;
using Fence = IntelMemDmaFence;
using FenceRef = SharedPointer<IntelMemDmaFence>;

namespace {
constexpr uint32_t kMaxHandle = 0x7fffffffu;   // the idr's limit (INT_MAX)
constexpr uint32_t kDmaBufSyncRw = sf::kDmaBufSyncRead | sf::kDmaBufSyncWrite;

// The relative time left until the absolute CLOCK_MONOTONIC time `timeout_nsec` (drm_timeout_abs_to_jiffies): 0 (poll once) for 0, a
// negative time, or a time already past.
uint64_t relative_timeout(int64_t timeout_nsec, uint64_t now) {
  if (timeout_nsec <= 0) return 0;
  const uint64_t absolute = static_cast<uint64_t>(timeout_nsec);
  return absolute <= now ? 0 : absolute - now;
}

// 64-bit words as their bytes, writable (the points arrays user memory is copied into). Safe: bytes may alias any object, a byte has no
// alignment to keep, and any byte pattern is a valid uint64_t.
ByteView qwords_as_writable_bytes(ArrayView<uint64_t> words) {
  return ByteView(reinterpret_cast<uint8_t*>(words.data()), words.size() * sizeof(uint64_t));
}
}  // namespace

// ---------------------------------------------------------------- sync files and objects

void IntelMemSyncFile::set_name(ConstByteView name) {
  ByteView out(name_, kNameBytes);
  out.fill(0);
  // strscpy: up to the first NUL, at most kNameBytes - 1 bytes.
  uint64_t length = 0;
  while (length < name.size() && length < kNameBytes - 1 && name[length] != 0) ++length;
  (void)out.first(length).copy_from(name.first(length));
}

SharedPointer<IntelMemDmaFence> IntelMemSyncObj::fence() const {
  kernel::ScopedMutex guard(mutex_);
  return fence_;
}

uint64_t IntelMemSyncObj::pending_waiters() const {
  kernel::ScopedMutex guard(mutex_);
  return waiters_.count();
}

// ---------------------------------------------------------------- device

SharedPointer<IntelMemSyncObj> IntelMemSyncObjects::create_object(bool signaled) {
  SharedPointer<IntelMemSyncObj> object = SharedPointer<IntelMemSyncObj>::make(allocator_, allocator_);
  if (!object) [[unlikely]] return object;
  if (signaled) {
    FenceRef fence = Fence::make_signaled(allocator_);
    if (!fence) [[unlikely]] return SharedPointer<IntelMemSyncObj>();
    object->fence_ = util::move(fence);
  }
  return object;
}

void IntelMemSyncObjects::wake_locked(IntelMemSyncObj& object) {
  if (!object.fence_) return;
  for (uint64_t i = 0; i < object.waiters_.count();) {
    IntelMemSyncObj::Waiter* waiter = object.waiters_[i];
    FenceRef found;
    if (!Fence::chain_find(object.fence_, waiter->point, &found)) {
      ++i;
      continue;
    }
    waiter->fence = util::move(found);
    waiter->filled = true;
    if (waiter->wake) (void)waiter->wake->signal();
    (void)object.waiters_.remove_at(i);
  }
  for (uint64_t i = 0; i < object.eventfds_.count();) {
    FenceRef found;
    if (!Fence::chain_find(object.fence_, object.eventfds_[i].point, &found)) {
      ++i;
      continue;
    }
    IntelMemSyncObj::EventfdEntry entry = util::move(object.eventfds_[i]);
    (void)object.eventfds_.remove_at(i);
    // Available now: with wait-for-available that is the event; otherwise the event is the fence signalling (a collected point has).
    if (entry.available || !found || found->signaled()) {
      entry.watch->signal_now();
    } else {
      entry.watch->arm(found);
    }
  }
}

void IntelMemSyncObjects::replace_fence(IntelMemSyncObj& object, SharedPointer<IntelMemDmaFence> fence) {
  FenceRef old;
  {
    kernel::ScopedMutex guard(object.mutex_);
    const bool changed = object.fence_.get() != fence.get();
    old = util::move(object.fence_);
    object.fence_ = util::move(fence);
    if (changed) wake_locked(object);
  }
  reaper_.release(util::move(old));
}

SharedPointer<IntelMemDmaFence> IntelMemSyncObjects::new_chain_node() {
  return FenceRef::make(allocator_, allocator_, Fence::ChainTag{}, &reaper_);
}

void IntelMemSyncObjects::add_point(IntelMemSyncObj& object, SharedPointer<IntelMemDmaFence> node, SharedPointer<IntelMemDmaFence> fence,
                                    uint64_t point) {
  if (!node || node->kind() != Fence::Kind::Chain) [[unlikely]] return;
  FenceRef prev;
  {
    kernel::ScopedMutex guard(object.mutex_);
    prev = object.fence_;
    // (An out-of-order point, at or below the last one, is accepted: chain_init gives it a context of its own.)
    node->chain_init(prev, util::move(fence), point);
    object.fence_ = util::move(node);
    wake_locked(object);
  }
  // Walk the previous chain once so that its signalled nodes are unlinked (they would otherwise pile up behind a busy timeline).
  FenceRef walk = prev;
  while (walk && walk->kind() == Fence::Kind::Chain) {
    FenceRef next = walk->chain_walk();
    reaper_.release(util::move(walk));
    walk = util::move(next);
  }
  reaper_.release(util::move(walk));
  reaper_.release(util::move(prev));
}

bool IntelMemSyncObjects::register_waiter(IntelMemSyncObj& object, IntelMemSyncObj::Waiter& waiter) {
  kernel::ScopedMutex guard(object.mutex_);
  if (object.fence_) {
    FenceRef found;
    if (Fence::chain_find(object.fence_, waiter.point, &found)) {
      waiter.fence = util::move(found);
      waiter.filled = true;
      if (waiter.wake) (void)waiter.wake->signal();
      return true;
    }
  }
  return object.waiters_.push_back(&waiter);
}

void IntelMemSyncObjects::unregister_waiter(IntelMemSyncObj& object, IntelMemSyncObj::Waiter& waiter) {
  kernel::ScopedMutex guard(object.mutex_);
  for (uint64_t i = 0; i < object.waiters_.count(); ++i) {
    if (object.waiters_[i] == &waiter) {
      (void)object.waiters_.remove_at(i);
      return;
    }
  }
}

int32_t IntelMemSyncObjects::find_fence(IntelMemSyncObj& object, uint64_t point, bool wait_for_submit, uint64_t timeout_ns,
                                        SharedPointer<IntelMemDmaFence>* out) {
  FenceRef found;
  bool submitted = false;
  {
    kernel::ScopedMutex guard(object.mutex_);
    if (object.fence_) submitted = Fence::chain_find(object.fence_, point, &found);
  }
  if (!submitted) {
    if (!wait_for_submit) [[unlikely]] return -err::kInval;
    IntelMemSyncObj::Waiter waiter;
    waiter.point = point;
    waiter.wake = FenceRef::make(allocator_, allocator_, false);
    if (!waiter.wake) [[unlikely]] return -err::kNoMem;
    if (!register_waiter(object, waiter)) [[unlikely]] return -err::kNoMem;
    const uint64_t start = waiter_.now_ns();
    for (;;) {
      {
        kernel::ScopedMutex guard(object.mutex_);
        if (waiter.filled) {
          found = util::move(waiter.fence);
          break;
        }
      }
      uint64_t left = IIntelMemFenceWaiter::kForeverNs;
      if (timeout_ns != IIntelMemFenceWaiter::kForeverNs) {
        const uint64_t spent = waiter_.now_ns() - start;
        left = spent >= timeout_ns ? 0 : timeout_ns - spent;
      }
      if (left == 0) [[unlikely]] {
        unregister_waiter(object, waiter);
        return -err::kTime;
      }
      if (waiter_.wait(*waiter.wake, left) == IIntelMemFenceWaiter::Result::Interrupted) [[unlikely]] {
        unregister_waiter(object, waiter);
        return -err::kRestartSys;
      }
    }
    unregister_waiter(object, waiter);
  }
  // A point that signalled and was collected: a fence that has signalled, so that the caller still gets one.
  if (!found) {
    found = Fence::make_signaled(allocator_);
    if (!found) [[unlikely]] return -err::kNoMem;
  }
  *out = util::move(found);
  return 0;
}

int32_t IntelMemSyncObjects::export_sync_file(SharedPointer<IntelMemDmaFence> fence, int32_t* fd) {
  int32_t number = -1;
  const int32_t reserved = files_.reserve_fd(&number);
  if (reserved != 0) [[unlikely]] return reserved;
  SharedPointer<IntelMemSyncFile> file = SharedPointer<IntelMemSyncFile>::make(allocator_, util::move(fence));
  if (!file) [[unlikely]] {
    files_.unreserve_fd(number);
    return -err::kNoMem;
  }
  files_.install_sync_file(number, util::move(file));
  *fd = number;
  return 0;
}

int32_t IntelMemSyncObjects::sync_merge(const IntelMemSyncFile& file, uapi_sync::SyncMergeData* arg) {
  int32_t number = -1;
  const int32_t reserved = files_.reserve_fd(&number);
  if (reserved != 0) [[unlikely]] return reserved;
  int32_t result = 0;
  SharedPointer<IntelMemSyncFile> other;
  SharedPointer<IntelMemSyncFile> merged_file;
  if ((arg->flags | arg->pad) != 0) [[unlikely]] {
    result = -err::kInval;
  } else if (!files_.sync_file(static_cast<int32_t>(arg->fd2), &other)) [[unlikely]] {
    result = -err::kNoEnt;
  } else {
    arg->name[IntelMemSyncFile::kNameBytes - 1] = 0;
    const FenceRef both[2] = {file.fence(), other->fence()};
    FenceRef merged = Fence::merge(allocator_, ArrayView<const FenceRef>(both));
    if (merged) merged_file = SharedPointer<IntelMemSyncFile>::make(allocator_, util::move(merged));
    if (!merged_file) [[unlikely]] result = -err::kNoMem;
  }
  if (result != 0) [[unlikely]] {
    files_.unreserve_fd(number);
    return result;
  }
  merged_file->set_name(bytes_of(arg->name));
  arg->fence = static_cast<uint32_t>(number);
  files_.install_sync_file(number, util::move(merged_file));
  return 0;
}

int32_t IntelMemSyncObjects::dma_buf_export_sync_file(IIntelMemReservation& reservation, uapi_sync::DmaBufExportSyncFile* arg) {
  if ((arg->flags & ~kDmaBufSyncRw) != 0 || (arg->flags & kDmaBufSyncRw) == 0) [[unlikely]] return -err::kInval;
  int32_t number = -1;
  const int32_t reserved = files_.reserve_fd(&number);
  if (reserved != 0) [[unlikely]] return reserved;
  // Writing must wait for every reader and writer; reading only for the writers.
  List<FenceRef> pending(allocator_);
  FenceRef fence;
  SharedPointer<IntelMemSyncFile> file;
  if (reservation.pending_fences((arg->flags & sf::kDmaBufSyncWrite) != 0, &pending)) {
    fence = Fence::merge(allocator_, pending.view());
    if (fence) file = SharedPointer<IntelMemSyncFile>::make(allocator_, util::move(fence));
  }
  if (!file) [[unlikely]] {
    files_.unreserve_fd(number);
    return -err::kNoMem;
  }
  arg->fd = static_cast<uint32_t>(number);
  files_.install_sync_file(number, util::move(file));
  return 0;
}

int32_t IntelMemSyncObjects::dma_buf_import_sync_file(IIntelMemReservation& reservation, const uapi_sync::DmaBufImportSyncFile& arg) {
  if ((arg.flags & ~kDmaBufSyncRw) != 0 || (arg.flags & kDmaBufSyncRw) == 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncFile> file;
  if (!files_.sync_file(static_cast<int32_t>(arg.fd), &file)) [[unlikely]] return -err::kInval;
  // Each component of the sync file's fence (dma_fence_unwrap) joins the reservation; what is already there stays.
  const FenceRef one[1] = {file->fence()};
  FenceRef merged = Fence::merge(allocator_, ArrayView<const FenceRef>(one));
  if (!merged) [[unlikely]] return -err::kNoMem;
  const bool write = (arg.flags & sf::kDmaBufSyncWrite) != 0;
  if (merged->signaled()) return 0;
  const bool array = merged->kind() == Fence::Kind::Array;
  const uint32_t count = array ? static_cast<uint32_t>(merged->members().count()) : 1u;
  // Room for all of them first (dma_resv_reserve_fences), so that the reservation gets every component or none.
  if (!reservation.reserve_fences(count)) [[unlikely]] return -err::kNoMem;
  if (!array) {
    if (!reservation.add_fence(merged, write)) [[unlikely]] return -err::kNoMem;
    return 0;
  }
  for (const FenceRef& member : merged->members())
    if (!reservation.add_fence(member, write)) [[unlikely]] return -err::kNoMem;
  return 0;
}

// ---------------------------------------------------------------- files

IntelMemSyncObjFile::IntelMemSyncObjFile(IntelMemSyncObjects& device, allocators::IAllocator& allocator)
    : device_(device), allocator_(allocator), handles_(allocator) {}

IntelMemSyncObjFile::~IntelMemSyncObjFile() {
  // Closing the file drops every handle; objects that an fd or another file also holds live on.
  handles_.clear();
}

uint32_t IntelMemSyncObjFile::handle_count() {
  kernel::ScopedMutex guard(mutex_);
  return static_cast<uint32_t>(handles_.count());
}

int32_t IntelMemSyncObjFile::add_handle(SharedPointer<IntelMemSyncObj> object, uint32_t* handle) {
  kernel::ScopedMutex guard(mutex_);
  uint32_t id = lowest_free_;
  while (id <= kMaxHandle && handles_.contains(id)) ++id;
  if (id > kMaxHandle) [[unlikely]] return -err::kNoSpc;
  if (!handles_.put(id, object)) [[unlikely]] return -err::kNoMem;
  lowest_free_ = id + 1;
  *handle = id;
  return 0;
}

int32_t IntelMemSyncObjFile::lookup(uint32_t handle, SharedPointer<IntelMemSyncObj>* out) {
  kernel::ScopedMutex guard(mutex_);
  const SharedPointer<IntelMemSyncObj>* found = handles_.find(handle);
  if (!found) [[unlikely]] return -err::kNoEnt;
  *out = *found;
  return 0;
}

int32_t IntelMemSyncObjFile::find_fence(uint32_t handle, uint64_t point, bool wait_for_submit, SharedPointer<IntelMemDmaFence>* out) {
  SharedPointer<IntelMemSyncObj> object;
  const int32_t found = lookup(handle, &object);
  if (found != 0) [[unlikely]] return found;
  return device_.find_fence(*object, point, wait_for_submit, kSyncobjSubmitWaitNs, out);
}

int32_t IntelMemSyncObjFile::find_array(uint64_t address, uint32_t count, IIntelMemUserMemory& user,
                                        List<SharedPointer<IntelMemSyncObj>>* out) {
  if (count > kSyncobjMaxHandles) [[unlikely]] return -err::kInval;
  List<uint32_t> handles(allocator_);
  if (!handles.resize(count)) [[unlikely]] return -err::kNoMem;
  ArrayView<uint32_t> view = handles.view();
  if (!user.read(address, words_as_writable_bytes(view))) [[unlikely]] return -err::kFault;
  if (!out->reserve(count)) [[unlikely]] return -err::kNoMem;
  kernel::ScopedMutex guard(mutex_);
  for (uint32_t handle : handles) {
    const SharedPointer<IntelMemSyncObj>* found = handles_.find(handle);
    if (!found) [[unlikely]] {
      out->clear();
      return -err::kNoEnt;
    }
    (void)out->push_back(*found);
  }
  return 0;
}

int32_t IntelMemSyncObjFile::read_points(uint64_t address, uint32_t count, IIntelMemUserMemory& user, List<uint64_t>* out) {
  if (!out->resize(count)) [[unlikely]] return -err::kNoMem;
  ArrayView<uint64_t> view = out->view();
  view.fill(0);
  if (address == 0) return 0;
  if (!user.read(address, qwords_as_writable_bytes(view))) [[unlikely]] return -err::kFault;
  return 0;
}

int32_t IntelMemSyncObjFile::create(uapi_sync::SyncobjCreate* arg) {
  if ((arg->flags & ~sf::kCreateSignaled) != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncObj> object = device_.create_object((arg->flags & sf::kCreateSignaled) != 0);
  if (!object) [[unlikely]] return -err::kNoMem;
  uint32_t handle = 0;
  const int32_t added = add_handle(util::move(object), &handle);
  if (added != 0) [[unlikely]] return added;
  arg->handle = handle;
  return 0;
}

int32_t IntelMemSyncObjFile::destroy(const uapi_sync::SyncobjDestroy& arg) {
  if (arg.pad != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncObj> object;
  {
    kernel::ScopedMutex guard(mutex_);
    SharedPointer<IntelMemSyncObj>* found = handles_.find(arg.handle);
    if (!found) [[unlikely]] return -err::kInval;
    object = util::move(*found);
    (void)handles_.remove(arg.handle);
    if (arg.handle < lowest_free_) lowest_free_ = arg.handle;
  }
  return 0;   // `object` is dropped here, outside the file's lock
}

int32_t IntelMemSyncObjFile::handle_to_fd(uapi_sync::SyncobjHandle* arg) {
  if (arg->pad != 0) [[unlikely]] return -err::kInval;
  if ((arg->flags & ~(sf::kHandleToFdExportSyncFile | sf::kHandleToFdTimeline)) != 0) [[unlikely]] return -err::kInval;
  const uint64_t point = (arg->flags & sf::kHandleToFdTimeline) != 0 ? arg->point : 0;
  IIntelMemSyncFiles& files = device_.files();
  if ((arg->flags & sf::kHandleToFdExportSyncFile) != 0) {
    // The descriptor is reserved before the lookup (EMFILE comes first), and given back on any failure.
    int32_t number = -1;
    const int32_t reserved = files.reserve_fd(&number);
    if (reserved != 0) [[unlikely]] return reserved;
    FenceRef fence;
    int32_t result = find_fence_no_wait(arg->handle, point, &fence);
    SharedPointer<IntelMemSyncFile> file;
    if (result == 0) {
      file = SharedPointer<IntelMemSyncFile>::make(allocator_, util::move(fence));
      if (!file) [[unlikely]] result = -err::kNoMem;
    }
    if (result != 0) [[unlikely]] {
      files.unreserve_fd(number);
      return result;
    }
    files.install_sync_file(number, util::move(file));
    arg->fd = number;
    return 0;
  }
  if (arg->point != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncObj> object;
  if (lookup(arg->handle, &object) != 0) [[unlikely]] return -err::kInval;   // (the opaque export says EINVAL, not ENOENT)
  int32_t number = -1;
  const int32_t reserved = files.reserve_fd(&number);
  if (reserved != 0) [[unlikely]] return reserved;
  files.install_syncobj(number, util::move(object));
  arg->fd = number;
  return 0;
}

int32_t IntelMemSyncObjFile::find_fence_no_wait(uint32_t handle, uint64_t point, SharedPointer<IntelMemDmaFence>* out) {
  SharedPointer<IntelMemSyncObj> object;
  const int32_t found = lookup(handle, &object);
  if (found != 0) [[unlikely]] return found;
  return device_.find_fence(*object, point, false, 0, out);
}

int32_t IntelMemSyncObjFile::fd_to_handle(uapi_sync::SyncobjHandle* arg) {
  if (arg->pad != 0) [[unlikely]] return -err::kInval;
  if ((arg->flags & ~(sf::kFdToHandleImportSyncFile | sf::kFdToHandleTimeline)) != 0) [[unlikely]] return -err::kInval;
  const uint64_t point = (arg->flags & sf::kFdToHandleTimeline) != 0 ? arg->point : 0;
  IIntelMemSyncFiles& files = device_.files();
  if ((arg->flags & sf::kFdToHandleImportSyncFile) != 0) {
    SharedPointer<IntelMemSyncFile> file;
    if (!files.sync_file(arg->fd, &file)) [[unlikely]] return -err::kInval;
    SharedPointer<IntelMemSyncObj> object;
    const int32_t found = lookup(arg->handle, &object);
    if (found != 0) [[unlikely]] return found;
    if (point != 0) {
      FenceRef node = device_.new_chain_node();
      if (!node) [[unlikely]] return -err::kNoMem;
      device_.add_point(*object, util::move(node), file->fence(), point);
    } else {
      device_.replace_fence(*object, file->fence());
    }
    return 0;
  }
  if (arg->point != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncObj> object;
  if (!files.syncobj(arg->fd, &object)) [[unlikely]] return -err::kInval;
  uint32_t handle = 0;
  const int32_t added = add_handle(util::move(object), &handle);
  if (added != 0) [[unlikely]] return added;
  arg->handle = handle;
  return 0;
}

int32_t IntelMemSyncObjFile::reset(const uapi_sync::SyncobjArray& arg, IIntelMemUserMemory& user) {
  if (arg.pad != 0 || arg.count_handles == 0) [[unlikely]] return -err::kInval;
  List<SharedPointer<IntelMemSyncObj>> objects(allocator_);
  const int32_t found = find_array(arg.handles, arg.count_handles, user, &objects);
  if (found != 0) [[unlikely]] return found;
  for (const SharedPointer<IntelMemSyncObj>& object : objects) device_.replace_fence(*object, FenceRef());
  return 0;
}

int32_t IntelMemSyncObjFile::signal(const uapi_sync::SyncobjArray& arg, IIntelMemUserMemory& user) {
  if (arg.pad != 0 || arg.count_handles == 0) [[unlikely]] return -err::kInval;
  List<SharedPointer<IntelMemSyncObj>> objects(allocator_);
  const int32_t found = find_array(arg.handles, arg.count_handles, user, &objects);
  if (found != 0) [[unlikely]] return found;
  // One signalled fence serves every object (it never changes).
  FenceRef stub = Fence::make_signaled(allocator_);
  if (!stub) [[unlikely]] return -err::kNoMem;
  for (const SharedPointer<IntelMemSyncObj>& object : objects) device_.replace_fence(*object, stub);
  return 0;
}

int32_t IntelMemSyncObjFile::timeline_signal(const uapi_sync::SyncobjTimelineArray& arg, IIntelMemUserMemory& user) {
  if (arg.flags != 0 || arg.count_handles == 0) [[unlikely]] return -err::kInval;
  List<SharedPointer<IntelMemSyncObj>> objects(allocator_);
  int32_t result = find_array(arg.handles, arg.count_handles, user, &objects);
  if (result != 0) [[unlikely]] return result;
  List<uint64_t> points(allocator_);
  result = read_points(arg.points, arg.count_handles, user, &points);
  if (result != 0) [[unlikely]] return result;
  // Every node is made before any point is added: the call adds all of them or none.
  List<FenceRef> nodes(allocator_);
  if (!nodes.reserve(arg.count_handles)) [[unlikely]] return -err::kNoMem;
  for (uint32_t i = 0; i < arg.count_handles; ++i) {
    FenceRef node = device_.new_chain_node();
    if (!node) [[unlikely]] return -err::kNoMem;
    (void)nodes.push_back(util::move(node));
  }
  FenceRef stub = Fence::make_signaled(allocator_);
  if (!stub) [[unlikely]] return -err::kNoMem;
  for (uint32_t i = 0; i < arg.count_handles; ++i) device_.add_point(*objects[i], util::move(nodes[i]), stub, points[i]);
  return 0;
}

int32_t IntelMemSyncObjFile::query(const uapi_sync::SyncobjTimelineArray& arg, IIntelMemUserMemory& user) {
  if ((arg.flags & ~sf::kQueryLastSubmitted) != 0 || arg.count_handles == 0) [[unlikely]] return -err::kInval;
  List<SharedPointer<IntelMemSyncObj>> objects(allocator_);
  const int32_t found = find_array(arg.handles, arg.count_handles, user, &objects);
  if (found != 0) [[unlikely]] return found;
  for (uint32_t i = 0; i < arg.count_handles; ++i) {
    const FenceRef fence = objects[i]->fence();
    uint64_t point = 0;
    if (fence && fence->kind() == Fence::Kind::Chain) {
      if ((arg.flags & sf::kQueryLastSubmitted) != 0) {
        point = fence->seqno();
      } else {
        // The oldest node of the head's timeline that is still linked: everything before it has signalled.
        FenceRef last = fence;
        FenceRef iter = fence;
        while (iter && iter->kind() == Fence::Kind::Chain && iter->context() == fence->context()) {
          last = iter;
          iter = iter->chain_walk();
        }
        point = last->signaled() ? last->seqno() : last->prev_seqno();
      }
    }
    const uint64_t address = arg.points + uint64_t{i} * sizeof(uint64_t);
    if (arg.points > ~uint64_t{0} - uint64_t{arg.count_handles} * sizeof(uint64_t) || !user_write(user, address, point)) [[unlikely]]
      return -err::kFault;
  }
  return 0;
}

int32_t IntelMemSyncObjFile::transfer(const uapi_sync::SyncobjTransfer& arg) {
  if (arg.pad != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncObj> destination;
  const int32_t found = lookup(arg.dst_handle, &destination);
  if (found != 0) [[unlikely]] return found;
  if ((arg.flags & ~sf::kWaitForSubmit) != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncObj> source;
  int32_t result = lookup(arg.src_handle, &source);
  if (result != 0) [[unlikely]] return result;
  FenceRef fence;
  result = device_.find_fence(*source, arg.src_point, (arg.flags & sf::kWaitForSubmit) != 0, kSyncobjSubmitWaitNs, &fence);
  if (result != 0) [[unlikely]] return result;
  if (arg.dst_point == 0) {
    device_.replace_fence(*destination, util::move(fence));
    return 0;
  }
  // To a timeline point: the source's chain is flattened into one fence first.
  const FenceRef one[1] = {fence};
  FenceRef flat = Fence::merge(allocator_, ArrayView<const FenceRef>(one));
  if (!flat) [[unlikely]] return -err::kNoMem;
  FenceRef node = device_.new_chain_node();
  if (!node) [[unlikely]] return -err::kNoMem;
  device_.add_point(*destination, util::move(node), util::move(flat), arg.dst_point);
  return 0;
}

int32_t IntelMemSyncObjFile::eventfd(const uapi_sync::SyncobjEventfd& arg) {
  if ((arg.flags & ~sf::kWaitAvailable) != 0 || arg.pad != 0) [[unlikely]] return -err::kInval;
  SharedPointer<IntelMemSyncObj> object;
  const int32_t found = lookup(arg.handle, &object);
  if (found != 0) [[unlikely]] return found;
  SharedPointer<IIntelMemEventfdWatch> watch;
  const int32_t looked = device_.files().eventfd_watch(static_cast<int32_t>(arg.fd), &watch);
  if (looked != 0) [[unlikely]] return looked;
  if (!watch) [[unlikely]] return -err::kNoMem;
  IntelMemSyncObj::EventfdEntry entry;
  entry.point = arg.point;
  entry.available = (arg.flags & sf::kWaitAvailable) != 0;
  entry.watch = util::move(watch);
  kernel::ScopedMutex guard(object->mutex_);
  if (!object->eventfds_.push_back(util::move(entry))) [[unlikely]] return -err::kNoMem;
  // Already there: the entry fires (and leaves the list) now.
  device_.wake_locked(*object);
  return 0;
}

int32_t IntelMemSyncObjFile::wait(uapi_sync::SyncobjWait* arg, IIntelMemUserMemory& user) {
  if ((arg->flags & ~(sf::kWaitAll | sf::kWaitForSubmit | sf::kWaitDeadline)) != 0) [[unlikely]] return -err::kInval;
  if (arg->count_handles == 0) return 0;
  return wait_common(arg->handles, 0, arg->timeout_nsec, arg->count_handles, arg->flags, false, &arg->first_signaled, user);
}

int32_t IntelMemSyncObjFile::timeline_wait(uapi_sync::SyncobjTimelineWait* arg, IIntelMemUserMemory& user) {
  if ((arg->flags & ~(sf::kWaitAll | sf::kWaitForSubmit | sf::kWaitAvailable | sf::kWaitDeadline)) != 0) [[unlikely]]
    return -err::kInval;
  if (arg->count_handles == 0) return 0;
  return wait_common(arg->handles, arg->points, static_cast<int64_t>(arg->timeout_nsec), arg->count_handles, arg->flags, true,
                     &arg->first_signaled, user);
}

int32_t IntelMemSyncObjFile::wait_common(uint64_t handles, uint64_t points_address, int64_t timeout_nsec, uint32_t count, uint32_t flags,
                                         bool timeline, uint32_t* first_signaled, IIntelMemUserMemory& user) {
  List<SharedPointer<IntelMemSyncObj>> objects(allocator_);
  int32_t result = find_array(handles, count, user, &objects);
  if (result != 0) [[unlikely]] return result;
  List<uint64_t> points(allocator_);
  result = read_points(timeline ? points_address : 0, count, user, &points);
  if (result != 0) [[unlikely]] return result;
  IIntelMemFenceWaiter& waiter = device_.waiter();
  const uint64_t start = waiter.now_ns();
  const uint64_t timeout = relative_timeout(timeout_nsec, start);
  const bool for_submit = (flags & (sf::kWaitForSubmit | sf::kWaitAvailable)) != 0;
  const bool available = (flags & sf::kWaitAvailable) != 0;
  const bool all = (flags & sf::kWaitAll) != 0;
  // (The deadline flag is a hint to the fences about when the result is needed; these fences take no hints.)

  struct Entry {
    bool submitted = false;
    bool registered = false;
    FenceRef fence;   // when submitted (null: a collected point, which has signalled)
    IntelMemSyncObj::Waiter waiter;
  };
  List<Entry> entries(allocator_);
  if (!entries.resize(count)) [[unlikely]] return -err::kNoMem;
  uint32_t first = ~0u;
  uint32_t done = 0;
  // Every entry is looked up first, so that an unsubmitted one fails the call before any waiting.
  for (uint32_t i = 0; i < count; ++i) {
    Entry& entry = entries[i];
    const FenceRef head = objects[i]->fence();
    if (!head || !Fence::chain_find(head, points[i], &entry.fence)) {
      if (!for_submit) [[unlikely]] return -err::kInval;
      continue;
    }
    entry.submitted = true;
    if (available || !entry.fence || entry.fence->signaled()) {
      if (done == 0) first = i;
      ++done;
    }
  }
  if (done == count || (done > 0 && !all)) {
    *first_signaled = first;
    return 0;
  }
  for (uint32_t i = 0; i < count && result == 0; ++i) {
    Entry& entry = entries[i];
    if (entry.submitted) continue;
    entry.waiter.point = points[i];
    entry.waiter.wake = FenceRef::make(allocator_, allocator_, false);
    if (!entry.waiter.wake || !device_.register_waiter(*objects[i], entry.waiter)) [[unlikely]] {
      result = -err::kNoMem;
      break;
    }
    entry.registered = true;
  }
  while (result == 0) {
    // Entries that a submission filled since the last look.
    for (uint32_t i = 0; i < count; ++i) {
      Entry& entry = entries[i];
      if (entry.submitted || !entry.registered) continue;
      kernel::ScopedMutex guard(objects[i]->mutex_);
      if (entry.waiter.filled) {
        entry.submitted = true;
        entry.fence = util::move(entry.waiter.fence);
      }
    }
    uint32_t finished = 0, pending = 0, target = count;
    bool any_done = false;
    for (uint32_t i = 0; i < count; ++i) {
      const Entry& entry = entries[i];
      const bool is_done = entry.submitted && (available || !entry.fence || entry.fence->signaled());
      if (is_done && !all) {
        first = i;
        any_done = true;
        break;
      }
      finished += is_done;
      if (!is_done) {
        if (target == count) target = i;
        ++pending;
      }
    }
    if (any_done || (all && finished == count)) {
      *first_signaled = first;
      break;
    }
    const uint64_t spent = waiter.now_ns() - start;
    const uint64_t left = spent >= timeout ? 0 : timeout - spent;
    if (left == 0) {
      result = -err::kTime;
      break;
    }
    // One thing to wait for (or all of them, in order): sleep on it for the whole time left. Any of several: sleep a tick at a time on
    // the first, looking at the others in between.
    uint64_t sleep = left;
    if (!all && pending > 1 && waiter.tick_ns() < sleep) sleep = waiter.tick_ns();
    const Entry& entry = entries[target];
    const Fence& on = entry.submitted ? *entry.fence : *entry.waiter.wake;
    if (waiter.wait(on, sleep) == IIntelMemFenceWaiter::Result::Interrupted) [[unlikely]] result = -err::kRestartSys;
  }
  for (uint32_t i = 0; i < count; ++i)
    if (entries[i].registered) device_.unregister_waiter(*objects[i], entries[i].waiter);
  return result;
}

}  // namespace hardware::intel_mem
