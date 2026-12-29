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

#include "AgxSync.hpp"
#include "AgxUapi.hpp"

namespace hardware::agx {

void AgxFence::signal(Status error) {
  {
    kernel::ScopedMutex guard(lock_);
    if (done_) return;
    error_ = error;
    __atomic_store_n(&done_, true, __ATOMIC_RELEASE);
  }
  changed_.notify_all();
}

Status AgxFence::error() const {
  kernel::ScopedMutex guard(lock_);
  return error_;
}

Status AgxFence::wait(uint64_t timeout_us) {
  kernel::ScopedMutex guard(lock_);
  while (!done_) {
    // A spurious wake restarts the full timeout: the bound is the caller's job timeout, not an exact deadline.
    if (!changed_.wait(lock_, timeout_us) && !done_) return Status::TimedOut;
  }
  return Status::Ok;
}

AgxFenceRef agx_signalled_fence(allocators::IAllocator& allocator, Status error) {
  AgxFenceRef fence = AgxFenceRef::make(allocator);
  if (fence) fence->signal(error);
  return fence;
}

AgxSyncObjects::Object* AgxSyncObjects::find_locked(uint32_t handle) {
  Object* object = handle != 0 ? objects_.get(handle - 1) : nullptr;
  return object != nullptr && object->used ? object : nullptr;
}
const AgxSyncObjects::Object* AgxSyncObjects::find_locked(uint32_t handle) const {
  const Object* object = handle != 0 ? objects_.get(handle - 1) : nullptr;
  return object != nullptr && object->used ? object : nullptr;
}

Status AgxSyncObjects::create(bool signalled, uint32_t* handle) {
  *handle = 0;
  AgxFenceRef fence;
  if (signalled) {
    fence = agx_signalled_fence(allocator_, Status::Ok);
    if (!fence) [[unlikely]] return Status::OutOfMemory;
  }
  kernel::ScopedMutex guard(lock_);
  if (used_ >= kMaxObjects) [[unlikely]] return Status::OutOfMemory;
  uint32_t index = 0;
  for (; index < objects_.count(); ++index) {
    if (!objects_[index].used) break;
  }
  if (index == objects_.count() && objects_.emplace_back() == nullptr) [[unlikely]] return Status::OutOfMemory;
  Object& object = objects_[index];
  object.used = true;
  object.fence = fence;
  object.points.reset();
  ++used_;
  *handle = index + 1;
  return Status::Ok;
}

Status AgxSyncObjects::destroy(uint32_t handle) {
  AgxFenceRef fence;
  UniquePointer<List<Point>> points;
  {
    kernel::ScopedMutex guard(lock_);
    Object* object = find_locked(handle);
    if (object == nullptr) [[unlikely]] return Status::NotFound;
    object->used = false;
    fence = util::move(object->fence);
    points = util::move(object->points);
    --used_;
  }
  return Status::Ok;   // the references are dropped here, outside the lock
}

Status AgxSyncObjects::wait_fences(uint32_t handle, uint32_t type, uint64_t point, List<AgxFenceRef>& out) const {
  kernel::ScopedMutex guard(lock_);
  const Object* object = find_locked(handle);
  if (object == nullptr) [[unlikely]] return Status::NotFound;
  if (type == uapi::kSyncBinary) {
    if (!object->fence) [[unlikely]] return Status::Invalid;
    return out.push_back(object->fence) ? Status::Ok : Status::OutOfMemory;
  }
  if (type != uapi::kSyncTimeline || !object->points) [[unlikely]] return Status::Invalid;
  const List<Point>& points = *object->points;
  uint64_t chosen = points.count();
  for (uint64_t i = 0; i < points.count(); ++i) {
    if (points[i].value >= point) {
      chosen = i;
      break;
    }
  }
  if (chosen == points.count()) [[unlikely]] return Status::Invalid;   // the point has not been submitted
  for (uint64_t i = 0; i <= chosen; ++i) {
    if ((i == chosen || !points[i].fence->signalled()) && !out.push_back(points[i].fence)) [[unlikely]] return Status::OutOfMemory;
  }
  return Status::Ok;
}

Status AgxSyncObjects::check_attach(uint32_t handle, uint32_t type, uint64_t point) const {
  kernel::ScopedMutex guard(lock_);
  const Object* object = find_locked(handle);
  if (object == nullptr) [[unlikely]] return Status::NotFound;
  if (type == uapi::kSyncBinary) return Status::Ok;
  if (type != uapi::kSyncTimeline || point == 0) [[unlikely]] return Status::Invalid;
  if (object->points && object->points->count() != 0 && (*object->points)[object->points->count() - 1].value >= point) [[unlikely]] {
    return Status::Invalid;
  }
  return Status::Ok;
}

Status AgxSyncObjects::attach(uint32_t handle, uint32_t type, uint64_t point, const AgxFenceRef& fence) {
  if (!fence) [[unlikely]] return Status::Invalid;
  AgxFenceRef dropped;
  kernel::ScopedMutex guard(lock_);
  Object* object = find_locked(handle);
  if (object == nullptr) [[unlikely]] return Status::NotFound;
  if (type == uapi::kSyncBinary) {
    dropped = util::move(object->fence);
    object->fence = fence;
    return Status::Ok;
  }
  if (type != uapi::kSyncTimeline || point == 0) [[unlikely]] return Status::Invalid;
  if (!object->points) {
    object->points = UniquePointer<List<Point>>::make(allocator_, allocator_);
    if (!object->points) [[unlikely]] return Status::OutOfMemory;
  }
  List<Point>& points = *object->points;
  if (points.count() != 0 && points[points.count() - 1].value >= point) [[unlikely]] return Status::Invalid;
  // Drop the signalled points below the newest signalled one: a wait at or below it takes that one, which has signalled as well.
  uint64_t newest_signalled = points.count();
  for (uint64_t i = points.count(); i-- > 0;) {
    if (points[i].fence->signalled()) {
      newest_signalled = i;
      break;
    }
  }
  if (newest_signalled != points.count()) {
    for (uint64_t i = newest_signalled; i-- > 0;) {
      if (points[i].fence->signalled()) (void)points.remove_at(i);
    }
  }
  Point added;
  added.value = point;
  added.fence = fence;
  if (!points.push_back(util::move(added))) [[unlikely]] return Status::OutOfMemory;
  return Status::Ok;
}

Status AgxSyncObjects::reset(uint32_t handle) {
  AgxFenceRef dropped;
  kernel::ScopedMutex guard(lock_);
  Object* object = find_locked(handle);
  if (object == nullptr) [[unlikely]] return Status::NotFound;
  dropped = util::move(object->fence);
  return Status::Ok;
}

uint32_t AgxSyncObjects::count() const {
  kernel::ScopedMutex guard(lock_);
  return used_;
}

}  // namespace hardware::agx
