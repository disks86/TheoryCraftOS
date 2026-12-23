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

// The completion of one piece of GPU work as the buffers see it (AmdgpuCore.md 10.6, 17.1 GEM_WAIT_IDLE, GEM_VA, CS): an
// `AmdCoreFence` is signalled once, with an error or 0, by whoever finishes the work (a submission's job when the scheduler retires
// it, a page-table update when its writes and TLB flush are done), and any number of threads wait for it with a time-out. It is
// shared (SharedPointer) by every buffer reservation and sync object that waits for it, so it lives as long as its last waiter
// and never dangles when the scheduler's entity behind it is gone.
//
// An `AmdCoreReservation` is the fence list of one buffer: each fence with its usage (kernel moves and clears, writes, reads,
// bookkeeping), the signalled ones dropped as new ones come in. A wait for a usage waits for that usage and every stronger one
// (KERNEL < WRITE < READ < BOOKKEEP, as for Linux's dma_resv).
//
// Whoever must react to a fence without waiting for it (a job scheduler whose job depends on another ring's work, a wait for the
// first of several fences) registers an `AmdFenceCallback`, which the fence calls once when it signals.
//
// Locking: an AmdCoreFence and an AmdCoreReservation each take their own kernel::Mutex (a buffer is reached from several files,
// submissions and the memory manager at once). A fence calls its callbacks with its own lock held, so remove_callback() returning
// means the callback is not running and will not run: its owner may free it then.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::amd_core {

class AmdCoreFence;

// A callback node, owned and kept alive by whoever registers it until remove_callback() or until it ran. Called once, from the
// signalling thread with the fence's lock held: it must not call into that fence, must not block, and must not take a lock that its
// owner holds around add_callback() or remove_callback().
class AmdFenceCallback {
 public:
  virtual void fence_signaled(int error) = 0;
  bool registered() const { return fence_ != nullptr; }

 protected:
  constexpr AmdFenceCallback() = default;
  ~AmdFenceCallback() = default;

 private:
  friend class AmdCoreFence;
  AmdCoreFence* fence_ = nullptr;   // the fence it is registered with (null: not registered)
  AmdFenceCallback* prev_ = nullptr;
  AmdFenceCallback* next_ = nullptr;
};

// The 64-bit fence slot of a user queue (10.11, 9.10): the CP writes the queue's read pointer there, and every user-queue fence of the
// queue signals when the slot reaches its value. Shared by the queue, its fences and every queue that USERQ_WAIT told to poll it, so
// the slot is not handed to another queue while one of them may still read it. `context` names the queue's fences (unique on the
// device). The derived class (AmdCoreUserqManager's) gives the slot back when the last reference goes.
class AmdUserqFenceSlot {
 public:
  uint64_t context() const { return context_; }
  uint64_t va() const { return va_; }   // the slot's address in every process VM

 protected:
  AmdUserqFenceSlot(uint64_t context, uint64_t va) : context_(context), va_(va) {}
  ~AmdUserqFenceSlot() = default;

 private:
  uint64_t context_;
  uint64_t va_;
};
using AmdUserqSlotRef = SharedPointer<AmdUserqFenceSlot>;

class AmdCoreFence {
 public:
  AmdCoreFence() = default;
  AmdCoreFence(const AmdCoreFence&) = delete;
  AmdCoreFence& operator=(const AmdCoreFence&) = delete;

  // The first call counts; later ones are ignored. `error` 0 or a negative errno.
  void signal(int error = 0);
  bool signaled() const { return __atomic_load_n(&state_, __ATOMIC_ACQUIRE) != 0; }
  // The error it was signalled with (0 before it was signalled).
  int error() const { return signaled() ? __atomic_load_n(&error_, __ATOMIC_ACQUIRE) : 0; }
  // Waits until signalled, at most `timeout_us` (0: only look; kForever: no limit). True when signalled.
  static constexpr uint64_t kForever = ~uint64_t{0};
  [[nodiscard]] bool wait(uint64_t timeout_us, driver::ITimeSource& time);
  // Who signals it, for the submissions that wait for it (0: nobody said): a CS job's ring (its id + 1), so that a job that
  // depends on work of its own ring knows to add a pipeline sync (CS).
  // Registers `callback` (which must not be registered anywhere). False when the fence has already signalled: the callback is not
  // registered and will not be called.
  [[nodiscard]] bool add_callback(AmdFenceCallback& callback);
  // Unregisters `callback`. True when it was still registered (it has not run and now never will); false when it was not registered
  // with this fence (it ran, or was never added). Either way it is not running when this returns.
  bool remove_callback(AmdFenceCallback& callback);
  void set_origin(uint64_t origin) { __atomic_store_n(&origin_, origin, __ATOMIC_RELEASE); }
  uint64_t origin() const { return __atomic_load_n(&origin_, __ATOMIC_ACQUIRE); }
  // A user-queue fence (USERQ_SIGNAL): the slot it is written to and the value (the queue's write pointer) at which it signals. Set
  // once, by its creator, before the fence is shared with anyone; read-only afterwards.
  void set_user_queue(const AmdUserqSlotRef& slot, uint64_t value) {
    userq_slot_ = slot;
    userq_value_ = value;
  }
  // Null for every other fence.
  const AmdUserqSlotRef& user_queue_slot() const { return userq_slot_; }
  uint64_t user_queue_value() const { return userq_value_; }

 private:
  uint64_t origin_ = 0;
  AmdUserqSlotRef userq_slot_;
  uint64_t userq_value_ = 0;
  AmdFenceCallback* callbacks_ = nullptr;   // registered callbacks, newest first (under mutex_)
  uint32_t state_ = 0;
  int error_ = 0;
  kernel::Mutex mutex_;
  kernel::ConditionVariable changed_;
};
using AmdFenceRef = SharedPointer<AmdCoreFence>;

// A fence that is already signalled with `error` (null when memory ran out).
AmdFenceRef amd_signaled_fence(allocators::IAllocator& allocator, int error = 0);

enum class FenceUsage : uint8_t { kKernel = 0, kWrite = 1, kRead = 2, kBookkeep = 3 };

class AmdCoreReservation {
 public:
  explicit AmdCoreReservation(allocators::IAllocator& allocator) : fences_(allocator) {}
  AmdCoreReservation(const AmdCoreReservation&) = delete;
  AmdCoreReservation& operator=(const AmdCoreReservation&) = delete;

  // Adds `fence` (a fence already in the list keeps the stronger of the two usages). The signalled fences are dropped first.
  // `owner`: the VM whose submission signals it (0: the kernel's own work, such as moves and clears). False when memory ran out
  // (nothing changed but the dropping).
  [[nodiscard]] bool add(const AmdFenceRef& fence, FenceUsage usage, uint64_t owner = 0);
  // Whether every fence of `usage` and the stronger usages has signalled.
  bool idle(FenceUsage usage) const;
  // The fences a wait for `usage` waits for, appended to `out`. False when memory ran out.
  [[nodiscard]] bool collect(FenceUsage usage, List<AmdFenceRef>& out) const;
  // The implicit synchronization of a submission by `owner` (CS): every fence of another owner and every kernel fence (`explicit_sync`
  // buffers: the kernel fences only), appended to `out`. False when memory ran out.
  [[nodiscard]] bool collect_for_submission(uint64_t owner, bool explicit_sync, List<AmdFenceRef>& out) const;
  uint32_t count() const;
  void prune();

 private:
  void prune_locked();
  mutable kernel::Mutex lock_;
  struct Entry {
    AmdFenceRef fence;
    FenceUsage usage = FenceUsage::kBookkeep;
    uint64_t owner = 0;
  };
  List<Entry> fences_;
};

// Waits for every fence in `fences` until `deadline_us` of `time` (kForever: no limit; a deadline already past: only look).
// True when all have signalled.
[[nodiscard]] bool amd_wait_all(ArrayView<const AmdFenceRef> fences, uint64_t deadline_us, driver::ITimeSource& time);

// Waits until the first of `fences` signals, until `deadline_us` of `time` (kForever: no limit; a deadline already past: only look),
// sleeping on all of them at once (a callback on each). `index`: the first fence found signalled (the lowest index among those
// already signalled when the wait starts or when it wakes); `signalled` false on time-out; `out_of_memory` when the callbacks could
// not be allocated (nothing was waited for).
struct AmdWaitAnyResult {
  bool signalled = false;
  uint32_t index = 0;
  bool out_of_memory = false;
};
[[nodiscard]] AmdWaitAnyResult amd_wait_any(allocators::IAllocator& allocator, ArrayView<const AmdFenceRef> fences, uint64_t deadline_us,
                                            driver::ITimeSource& time);

}  // namespace hardware::amd_core
