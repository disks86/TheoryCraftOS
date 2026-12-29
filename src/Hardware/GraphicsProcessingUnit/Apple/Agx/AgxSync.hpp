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

// Fences and the sync objects SUBMIT names (Agx.md 10.8, 17.4).
//
// AgxFence is one submit's completion: signalled once, with the first error of its commands (Ok when all completed). Any number of threads
// wait for it; the submit's tracker signals it from the dispatcher.
//
// AgxSyncObjects is the table of DRM sync objects a file owns. A binary object (type 0) holds at most one fence: waiting takes the fence it
// holds when the submit is made, signalling replaces it. A timeline object (type 1) holds points in increasing order, each with its fence:
// waiting for point v takes the fence of the first point at or above v (and of the unsignalled points before it), signalling adds a point above the last. A point the timeline has
// not reached yet, or a binary object holding no fence, is Invalid to wait for (there is nothing to wait on: the caller must submit the
// work that signals it first). Signalled points below the newest signalled one are dropped as new points arrive.
//
// Thread-safe: one mutex guards the table; fences have their own.
#pragma once
#include <stdint.h>
#include "AgxStatus.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/Move.hpp"
#include "Utility/SharedPointer.hpp"
#include "Utility/UniquePointer.hpp"

namespace hardware::agx {

class AgxFence {
 public:
  AgxFence() = default;
  AgxFence(const AgxFence&) = delete;
  AgxFence& operator=(const AgxFence&) = delete;

  // The first call wins; later ones are ignored.
  void signal(Status error);
  bool signalled() const { return __atomic_load_n(&done_, __ATOMIC_ACQUIRE); }
  // The error it was signalled with (Ok before it is signalled).
  Status error() const;
  // Ok once signalled (whatever the error), TimedOut after `timeout_us` (0: wait without limit).
  [[nodiscard]] Status wait(uint64_t timeout_us);

 private:
  mutable kernel::Mutex lock_;
  kernel::ConditionVariable changed_;
  bool done_ = false;
  Status error_ = Status::Ok;
};

using AgxFenceRef = SharedPointer<AgxFence>;
// A fence already signalled with `error` (a sync object signalled from the CPU). Empty on allocation failure.
AgxFenceRef agx_signalled_fence(allocators::IAllocator& allocator, Status error);

class AgxSyncObjects {
 public:
  static constexpr uint32_t kMaxObjects = 4096;
  explicit AgxSyncObjects(allocators::IAllocator& allocator) : allocator_(allocator), objects_(allocator) {}
  AgxSyncObjects(const AgxSyncObjects&) = delete;
  AgxSyncObjects& operator=(const AgxSyncObjects&) = delete;

  // A new object (handle never 0), holding a signalled fence when `signalled`. OutOfMemory at kMaxObjects or when allocation fails.
  [[nodiscard]] Status create(bool signalled, uint32_t* handle);
  // NotFound for an unknown handle. Fences other threads took stay valid.
  [[nodiscard]] Status destroy(uint32_t handle);

  // The fences a wait on (`handle`, type, `point`) takes, appended to `out`: a binary object's fence; for a timeline the fence of the first
  // point at or above `point` and those of every earlier point not yet signalled (a timeline point is reached only once all points before
  // it are). NotFound for an unknown handle, Invalid when there is nothing to wait for, OutOfMemory when `out` cannot grow.
  [[nodiscard]] Status wait_fences(uint32_t handle, uint32_t type, uint64_t point, List<AgxFenceRef>& out) const;
  // Attaches `fence`: a binary object's fence is replaced; a timeline gets point `point`, which must be above its last (Invalid otherwise,
  // and for point 0). NotFound for an unknown handle, OutOfMemory when the point cannot be stored.
  [[nodiscard]] Status attach(uint32_t handle, uint32_t type, uint64_t point, const AgxFenceRef& fence);
  // A binary object without a fence again (DRM syncobj reset). NotFound for an unknown handle.
  [[nodiscard]] Status reset(uint32_t handle);
  // Is (`handle`, `point`) known? Used to check a whole submit's out-syncs before anything runs.
  [[nodiscard]] Status check_attach(uint32_t handle, uint32_t type, uint64_t point) const;
  uint32_t count() const;

 private:
  struct Point {
    uint64_t value = 0;
    AgxFenceRef fence;
  };
  struct Object {
    bool used = false;
    AgxFenceRef fence;   // binary
    UniquePointer<List<Point>> points;   // timeline, created on first use
  };
  Object* find_locked(uint32_t handle);
  const Object* find_locked(uint32_t handle) const;

  allocators::IAllocator& allocator_;
  mutable kernel::Mutex lock_;
  List<Object> objects_;   // handle = index + 1
  uint32_t used_ = 0;
};

}  // namespace hardware::agx
