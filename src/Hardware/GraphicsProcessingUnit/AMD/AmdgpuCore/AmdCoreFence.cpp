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

#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreFence.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_core {

void AmdCoreFence::signal(int error) {
  {
    kernel::ScopedMutex hold(mutex_);
    if (state_ != 0) return;
    __atomic_store_n(&error_, error, __ATOMIC_RELEASE);
    __atomic_store_n(&state_, 1u, __ATOMIC_RELEASE);
    // Each callback is unlinked before it runs, so it may be freed by its owner as soon as it returns (remove_callback() of a callback
    // that ran takes this lock and so waits for it).
    AmdFenceCallback* callback = callbacks_;
    callbacks_ = nullptr;
    while (callback != nullptr) {
      AmdFenceCallback* next = callback->next_;
      callback->fence_ = nullptr;
      callback->prev_ = callback->next_ = nullptr;
      callback->fence_signaled(error);
      callback = next;
    }
  }
  changed_.notify_all();
}

bool AmdCoreFence::add_callback(AmdFenceCallback& callback) {
  kernel::ScopedMutex hold(mutex_);
  if (state_ != 0) return false;
  callback.fence_ = this;
  callback.prev_ = nullptr;
  callback.next_ = callbacks_;
  if (callbacks_ != nullptr) callbacks_->prev_ = &callback;
  callbacks_ = &callback;
  return true;
}

bool AmdCoreFence::remove_callback(AmdFenceCallback& callback) {
  kernel::ScopedMutex hold(mutex_);
  if (callback.fence_ != this) return false;
  if (callback.prev_ != nullptr) {
    callback.prev_->next_ = callback.next_;
  } else {
    callbacks_ = callback.next_;
  }
  if (callback.next_ != nullptr) callback.next_->prev_ = callback.prev_;
  callback.fence_ = nullptr;
  callback.prev_ = callback.next_ = nullptr;
  return true;
}

bool AmdCoreFence::wait(uint64_t timeout_us, driver::ITimeSource& time) {
  if (signaled()) return true;
  if (timeout_us == 0) return false;
  const uint64_t start = time.now_us();
  const bool forever = timeout_us == kForever || timeout_us > kForever - start;
  const uint64_t deadline = forever ? kForever : start + timeout_us;
  kernel::ScopedMutex hold(mutex_);
  while (state_ == 0) {
    if (forever) {
      (void)changed_.wait(mutex_, 0);
      continue;
    }
    const uint64_t now = time.now_us();
    if (now >= deadline) return false;
    (void)changed_.wait(mutex_, deadline - now);
  }
  return true;
}

AmdFenceRef amd_signaled_fence(allocators::IAllocator& allocator, int error) {
  AmdFenceRef fence = AmdFenceRef::make(allocator);
  if (fence) fence->signal(error);
  return fence;
}

void AmdCoreReservation::prune() {
  kernel::ScopedMutex hold(lock_);
  prune_locked();
}

uint32_t AmdCoreReservation::count() const {
  kernel::ScopedMutex hold(lock_);
  return static_cast<uint32_t>(fences_.count());
}

void AmdCoreReservation::prune_locked() {
  uint64_t kept = 0;
  const ArrayView<Entry> all = fences_.view();
  for (uint64_t i = 0; i < all.size(); ++i) {
    if (all[i].fence->signaled()) continue;
    if (kept != i) all[kept] = all[i];
    ++kept;
  }
  (void)fences_.resize(kept);   // shrinking never allocates
}

bool AmdCoreReservation::add(const AmdFenceRef& fence, FenceUsage usage, uint64_t owner) {
  if (!fence) [[unlikely]] return false;
  kernel::ScopedMutex hold(lock_);
  prune_locked();
  if (fence->signaled()) return true;
  for (Entry& e : fences_.view()) {
    if (e.fence.get() == fence.get()) {
      e.usage = static_cast<uint8_t>(usage) < static_cast<uint8_t>(e.usage) ? usage : e.usage;
      return true;
    }
  }
  Entry entry;
  entry.fence = fence;
  entry.usage = usage;
  entry.owner = owner;
  return fences_.push_back(static_cast<Entry&&>(entry));
}

bool AmdCoreReservation::idle(FenceUsage usage) const {
  kernel::ScopedMutex hold(lock_);
  for (const Entry& e : fences_.view()) {
    if (static_cast<uint8_t>(e.usage) <= static_cast<uint8_t>(usage) && !e.fence->signaled()) return false;
  }
  return true;
}

bool AmdCoreReservation::collect(FenceUsage usage, List<AmdFenceRef>& out) const {
  kernel::ScopedMutex hold(lock_);
  for (const Entry& e : fences_.view()) {
    if (static_cast<uint8_t>(e.usage) > static_cast<uint8_t>(usage) || e.fence->signaled()) continue;
    if (!out.push_back(e.fence)) [[unlikely]] return false;
  }
  return true;
}

bool AmdCoreReservation::collect_for_submission(uint64_t owner, bool explicit_sync, List<AmdFenceRef>& out) const {
  kernel::ScopedMutex hold(lock_);
  for (const Entry& e : fences_.view()) {
    if (e.fence->signaled()) continue;
    const bool kernel = e.owner == 0;
    if (!kernel && (explicit_sync || e.owner == owner)) continue;
    if (!out.push_back(e.fence)) [[unlikely]] return false;
  }
  return true;
}

bool amd_wait_all(ArrayView<const AmdFenceRef> fences, uint64_t deadline_us, driver::ITimeSource& time) {
  for (const AmdFenceRef& fence : fences) {
    if (fence->signaled()) continue;
    uint64_t timeout = AmdCoreFence::kForever;
    if (deadline_us != AmdCoreFence::kForever) {
      const uint64_t now = time.now_us();
      timeout = deadline_us > now ? deadline_us - now : 0;
    }
    if (!fence->wait(timeout, time)) return false;
  }
  return true;
}

namespace {

// The shared state of one amd_wait_any(): the callbacks note the first fence and wake the waiter.
struct AnyWait {
  kernel::Mutex mutex;
  kernel::ConditionVariable woken;
  uint32_t fired = 0;
};

struct AnyNode final : AmdFenceCallback {
  AnyWait* wait = nullptr;
  void fence_signaled(int) override {
    {
      kernel::ScopedMutex hold(wait->mutex);
      wait->fired = 1;
    }
    wait->woken.notify_all();
  }
};

Optional<uint32_t> first_signalled(ArrayView<const AmdFenceRef> fences) {
  for (uint32_t i = 0; i < fences.size(); ++i)
    if (fences[i]->signaled()) return i;
  return {};
}

}  // namespace

AmdWaitAnyResult amd_wait_any(allocators::IAllocator& allocator, ArrayView<const AmdFenceRef> fences, uint64_t deadline_us,
                              driver::ITimeSource& time) {
  AmdWaitAnyResult result;
  if (const Optional<uint32_t> at = first_signalled(fences)) {
    result.signalled = true;
    result.index = *at;
    return result;
  }
  if (fences.empty()) return result;
  if (deadline_us != AmdCoreFence::kForever && time.now_us() >= deadline_us) return result;
  AnyWait wait;
  List<AnyNode> nodes(allocator);
  if (!nodes.resize(fences.size())) [[unlikely]] {
    result.out_of_memory = true;
    return result;
  }
  // The nodes do not move from here on (the list is not resized again).
  const ArrayView<AnyNode> all = nodes.view();
  bool already = false;
  for (uint32_t i = 0; i < fences.size(); ++i) {
    all[i].wait = &wait;
    already |= !fences[i]->add_callback(all[i]);
  }
  if (!already) {
    kernel::ScopedMutex hold(wait.mutex);
    while (wait.fired == 0) {
      if (deadline_us == AmdCoreFence::kForever) {
        (void)wait.woken.wait(wait.mutex, 0);
        continue;
      }
      const uint64_t now = time.now_us();
      if (now >= deadline_us) break;
      (void)wait.woken.wait(wait.mutex, deadline_us - now);
    }
  }
  // Every callback is unregistered (or has run) before the nodes go.
  for (uint32_t i = 0; i < fences.size(); ++i) (void)fences[i]->remove_callback(all[i]);
  if (const Optional<uint32_t> at = first_signalled(fences)) {
    result.signalled = true;
    result.index = *at;
  }
  return result;
}

}  // namespace hardware::amd_core
