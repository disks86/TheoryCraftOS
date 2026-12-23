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

#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemDmaFence.hpp"

namespace hardware::intel_mem {

namespace {
// The longest single blocking wait of a "forever" wait (it is repeated): keeps the arithmetic of the timed waits below in range.
constexpr uint64_t kWaitSliceUs = 1000000;

// Chain contexts (dma_fence_context_alloc): device-independent numbers, never reused.
uint64_t g_chain_contexts = 0;
uint64_t next_chain_context() { return __atomic_add_fetch(&g_chain_contexts, 1u, __ATOMIC_RELAXED); }

// What is left of a timed wait that started at `start` (kForeverUs stays forever); 0 when the time is up.
uint64_t time_left(uint64_t timeout_us, uint64_t start, driver::ITimeSource& time) {
  if (timeout_us == IntelMemDmaFence::kForeverUs) return timeout_us;
  const uint64_t spent = time.now_us() - start;
  return spent >= timeout_us ? 0 : timeout_us - spent;
}
}  // namespace

void IntelMemDmaFence::chain_init(SharedPointer<IntelMemDmaFence> prev, SharedPointer<IntelMemDmaFence> fence, uint64_t point) {
  point_fence_ = util::move(fence);
  prev_ = util::move(prev);
  const IntelMemDmaFence* before = prev_.get();
  const bool after_chain = before && before->kind_ == Kind::Chain;
  if (after_chain && point > before->seqno_) {
    context_ = before->context_;
    prev_seqno_ = before->seqno_;
    seqno_ = point;
  } else {
    // A new timeline, or a point that is not later than the last one (accepted; lookups and queries then stop at this node).
    context_ = next_chain_context();
    prev_seqno_ = 0;
    seqno_ = after_chain && before->seqno_ > point ? before->seqno_ : point;
  }
}

IntelMemDmaFence::~IntelMemDmaFence() {
  if (kind_ != Kind::Chain || !reaper_) return;
  reaper_->release(util::move(prev_));
  reaper_->release(util::move(point_fence_));
}

SharedPointer<IntelMemDmaFence> IntelMemDmaFence::chain_prev() const {
  kernel::ScopedMutex guard(chain_mutex_);
  return prev_;
}

SharedPointer<IntelMemDmaFence> IntelMemDmaFence::chain_walk() const {
  for (;;) {
    SharedPointer<IntelMemDmaFence> prev = chain_prev();
    if (!prev) return prev;
    SharedPointer<IntelMemDmaFence> replacement;
    if (prev->kind_ == Kind::Chain) {
      if (prev->point_fence_ && !prev->point_fence_->signaled()) return prev;
      replacement = prev->chain_prev();
    } else if (!prev->signaled()) {
      return prev;
    }
    // Unlink the signalled node (unless another walker already changed the link), then look again.
    SharedPointer<IntelMemDmaFence> dropped;
    {
      kernel::ScopedMutex guard(chain_mutex_);
      if (prev_.get() == prev.get()) {
        dropped = util::move(prev_);
        prev_ = util::move(replacement);
      }
    }
    if (reaper_) {
      reaper_->release(util::move(dropped));
      reaper_->release(util::move(prev));
    }
  }
}

bool IntelMemDmaFence::chain_find(const SharedPointer<IntelMemDmaFence>& head, uint64_t point, SharedPointer<IntelMemDmaFence>* out) {
  if (point == 0) {
    *out = head;
    return true;
  }
  if (!head || head->kind_ != Kind::Chain || head->seqno_ < point) return false;
  SharedPointer<IntelMemDmaFence> node = head;
  while (node && node->kind_ == Kind::Chain && node->context_ == head->context_ && node->prev_seqno_ >= point) node = node->chain_walk();
  *out = util::move(node);
  return true;
}

SharedPointer<IntelMemDmaFence> IntelMemDmaFence::make_signaled(allocators::IAllocator& allocator) {
  SharedPointer<IntelMemDmaFence> fence = SharedPointer<IntelMemDmaFence>::make(allocator, allocator, false);
  if (fence) (void)fence->signal();
  return fence;
}

SharedPointer<IntelMemDmaFence> IntelMemDmaFence::merge(allocators::IAllocator& allocator,
                                                         ArrayView<const SharedPointer<IntelMemDmaFence>> fences) {
  // Open the containers with an explicit stack (they nest as deep as user space made them).
  List<SharedPointer<IntelMemDmaFence>> stack(allocator);
  List<SharedPointer<IntelMemDmaFence>> kept(allocator);
  for (const SharedPointer<IntelMemDmaFence>& fence : fences)
    if (fence && !stack.push_back(fence)) [[unlikely]] return SharedPointer<IntelMemDmaFence>();
  while (stack.count() != 0) {
    SharedPointer<IntelMemDmaFence> fence = util::move(stack[stack.count() - 1]);
    (void)stack.remove_at(stack.count() - 1);
    if (!fence) continue;
    if (fence->kind_ == Kind::Array) {
      for (const SharedPointer<IntelMemDmaFence>& member : fence->members_)
        if (member && !stack.push_back(member)) [[unlikely]] return SharedPointer<IntelMemDmaFence>();
      continue;
    }
    if (fence->kind_ == Kind::Chain) {
      SharedPointer<IntelMemDmaFence> prev = fence->chain_prev();
      if (prev && !stack.push_back(util::move(prev))) [[unlikely]] return SharedPointer<IntelMemDmaFence>();
      if (fence->point_fence_ && !stack.push_back(fence->point_fence_)) [[unlikely]] return SharedPointer<IntelMemDmaFence>();
      continue;
    }
    if (fence->signaled()) continue;
    bool merged = false;
    for (SharedPointer<IntelMemDmaFence>& have : kept) {
      if (have.get() == fence.get()) {
        merged = true;
        break;
      }
      // Requests of one engine timeline complete in order: the later one stands for both.
      if (have->kind_ == Kind::Request && fence->kind_ == Kind::Request && have->timeline_ == fence->timeline_) {
        if (fence->seqno_ > have->seqno_) have = fence;
        merged = true;
        break;
      }
    }
    if (!merged && !kept.push_back(util::move(fence))) [[unlikely]] return SharedPointer<IntelMemDmaFence>();
  }
  if (kept.count() == 0) return make_signaled(allocator);
  if (kept.count() == 1) return kept[0];
  SharedPointer<IntelMemDmaFence> array = SharedPointer<IntelMemDmaFence>::make(allocator, allocator, ArrayTag{});
  if (!array) [[unlikely]] return array;
  for (const SharedPointer<IntelMemDmaFence>& fence : kept)
    if (!array->add_member(fence)) [[unlikely]] return SharedPointer<IntelMemDmaFence>();
  return array;
}

bool IntelMemDmaFence::add_member(const SharedPointer<IntelMemDmaFence>& member) {
  if (kind_ != Kind::Array || !member) [[unlikely]] return false;
  if (!members_.push_back(member)) [[unlikely]] return false;
  // The array counts as this driver's only when every member is a composite request of it (GEM_BUSY looks inside only then).
  i915_ = i915_ && member->is_i915() && member->composite();
  return true;
}

bool IntelMemDmaFence::signaled() const {
  switch (kind_) {
    case Kind::Request: return timeline_->finished(seqno_);
    case Kind::Standalone: return done_.is_set();
    case Kind::Array:
      for (const SharedPointer<IntelMemDmaFence>& member : members_)
        if (member && !member->signaled()) return false;
      return true;
    case Kind::Chain: {
      // Back through the chain without recursion: this node's own fence, then each node before it.
      SharedPointer<IntelMemDmaFence> hold;
      const IntelMemDmaFence* node = this;
      for (;;) {
        if (node->point_fence_ && !node->point_fence_->signaled()) return false;
        SharedPointer<IntelMemDmaFence> prev = node->chain_prev();
        if (!prev) return true;
        if (prev->kind_ != Kind::Chain) return prev->signaled();
        hold = util::move(prev);
        node = hold.get();
      }
    }
  }
  return true;
}

bool IntelMemDmaFence::failed() const {
  switch (kind_) {
    case Kind::Request:
      // A finished request asks the timeline whether it was abandoned (it remembers the recent failures).
      return timeline_->finished(seqno_) && timeline_->wait(seqno_, 0) == driver::FenceStatus::Failed;
    case Kind::Standalone: return done_.is_set() && __atomic_load_n(&failed_, __ATOMIC_ACQUIRE);
    case Kind::Array:
      for (const SharedPointer<IntelMemDmaFence>& member : members_)
        if (member && member->failed()) return true;
      return false;
    case Kind::Chain: return false;
  }
  return false;
}

bool IntelMemDmaFence::signal(bool failed) {
  if (kind_ != Kind::Standalone) [[unlikely]] return false;
  if (done_.is_set()) return true;
  __atomic_store_n(&failed_, failed, __ATOMIC_RELEASE);
  done_.set();
  return true;
}

driver::FenceStatus IntelMemDmaFence::wait_us(uint64_t timeout_us, driver::ITimeSource& time) const {
  if (signaled()) return driver::FenceStatus::Done;
  if (timeout_us == 0) return driver::FenceStatus::TimedOut;
  switch (kind_) {
    case Kind::Request: {
      if (timeout_us != kForeverUs) {
        return timeline_->wait(seqno_, timeout_us) == driver::FenceStatus::TimedOut ? driver::FenceStatus::TimedOut
                                                                                    : driver::FenceStatus::Done;
      }
      while (timeline_->wait(seqno_, kWaitSliceUs) == driver::FenceStatus::TimedOut) {}
      return driver::FenceStatus::Done;
    }
    case Kind::Standalone: {
      // (kernel::Event::wait takes 0 as "forever")
      if (timeout_us == kForeverUs) {
        while (!done_.wait(kWaitSliceUs)) {}
        return driver::FenceStatus::Done;
      }
      return done_.wait(timeout_us) ? driver::FenceStatus::Done : driver::FenceStatus::TimedOut;
    }
    case Kind::Array: {
      const uint64_t start = time.now_us();
      for (const SharedPointer<IntelMemDmaFence>& member : members_) {
        if (!member) continue;
        uint64_t left = kForeverUs;
        if (timeout_us != kForeverUs) {
          const uint64_t spent = time.now_us() - start;
          if (spent >= timeout_us) return member->signaled() ? driver::FenceStatus::Done : driver::FenceStatus::TimedOut;
          left = timeout_us - spent;
        }
        if (member->wait_us(left, time) == driver::FenceStatus::TimedOut) return driver::FenceStatus::TimedOut;
      }
      return driver::FenceStatus::Done;
    }
    case Kind::Chain: {
      const uint64_t start = time.now_us();
      SharedPointer<IntelMemDmaFence> hold;
      const IntelMemDmaFence* node = this;
      for (;;) {
        if (node->point_fence_ && !node->point_fence_->signaled()) {
          const uint64_t left = time_left(timeout_us, start, time);
          if (left == 0 || node->point_fence_->wait_us(left, time) == driver::FenceStatus::TimedOut) return driver::FenceStatus::TimedOut;
        }
        SharedPointer<IntelMemDmaFence> prev = node->chain_prev();
        if (!prev) return driver::FenceStatus::Done;
        if (prev->kind_ != Kind::Chain) {
          if (prev->signaled()) return driver::FenceStatus::Done;
          const uint64_t left = time_left(timeout_us, start, time);
          if (left == 0) return driver::FenceStatus::TimedOut;
          return prev->wait_us(left, time) == driver::FenceStatus::TimedOut ? driver::FenceStatus::TimedOut : driver::FenceStatus::Done;
        }
        hold = util::move(prev);
        node = hold.get();
      }
    }
  }
  return driver::FenceStatus::Done;
}

void IntelMemFenceReaper::release(SharedPointer<IntelMemDmaFence>&& fence) {
  SharedPointer<IntelMemDmaFence> item(util::move(fence));
  if (!item) return;
  // Only chain nodes of this reaper go through the queue; anything else is dropped here (it holds no chain of its own).
  if (item->kind_ != IntelMemDmaFence::Kind::Chain || item->reaper_ != this) return;
  mutex_.lock();
  if (item->queued_) {
    // Already queued: the queue holds a reference, so this one is not the last.
    mutex_.unlock();
    return;
  }
  item->queued_ = true;
  item->reap_next_ = util::move(head_);
  head_ = util::move(item);
  if (draining_) {
    mutex_.unlock();
    return;
  }
  draining_ = true;
  for (;;) {
    SharedPointer<IntelMemDmaFence> next = util::move(head_);
    if (!next) {
      draining_ = false;
      mutex_.unlock();
      return;
    }
    head_ = util::move(next->reap_next_);
    next->queued_ = false;
    mutex_.unlock();
    next.reset();   // when it was the last reference, its destructor queues what it held (draining_ is set)
    mutex_.lock();
  }
}

IIntelMemFenceWaiter::Result IntelMemKernelFenceWaiter::wait(const IntelMemDmaFence& fence, uint64_t timeout_ns) {
  uint64_t timeout_us = IntelMemDmaFence::kForeverUs;
  if (timeout_ns != kForeverNs) {
    // Rounded up, so that a wait never ends before the time asked for; a request of under 1 us still sleeps once.
    timeout_us = timeout_ns / 1000u + (timeout_ns % 1000u != 0);
    if (timeout_us == IntelMemDmaFence::kForeverUs) --timeout_us;
  }
  return fence.wait_us(timeout_us, time_) == driver::FenceStatus::TimedOut ? Result::TimedOut : Result::Signaled;
}

}  // namespace hardware::intel_mem
