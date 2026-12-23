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

// The fences that GEM objects, sync objects and sync files hold (docs/Hardware/Intel/MemoryAndSubmission.md 17, IoctlSemantics 1.6):
// the model of the Linux dma_fence the i915 and xe interfaces are defined in terms of.
//
// Three kinds:
//  - Request: a request of this driver on an engine, the point `seqno` of that engine's driver::FenceTimeline (signalled by the
//    execlist or ring completion path). It knows the user-visible engine class (I915_ENGINE_CLASS_*; kNoClass for an engine without
//    one) and whether it is one member of a parallel submission ("composite").
//  - Standalone: a fence that something else signals with signal(): another driver's fence brought in with an imported dma-buf or
//    sync file, or a stub fence. `i915` says whether it counts as one of this driver's (GEM_BUSY looks only at those).
//  - Array: the fence of a parallel submission, or a merge of several fences (sync files), signalled when every member is.
//  - Chain: one point of a timeline sync object (the Linux dma_fence_chain, MesaSubmission 3.1): the point's own fence, its value, and
//    the node before it (another chain node, an ordinary fence, or none). It is signalled when its own fence and everything before it
//    are. Nodes of one timeline share a "context" number; a node keeps the previous node's value (`prev_seqno`) so that a lookup can
//    find the node that covers a point. Walking a chain drops the nodes whose own fence has signalled (they no longer matter), so a
//    timeline that keeps advancing keeps only its pending points.
//
// A fence is shared (SharedPointer) by everything that waits for it; it never changes kind, and once signalled it stays signalled.
// Waiting goes through IIntelMemFenceWaiter so that the ioctls' timeout arithmetic can be checked with a test clock.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/Driver/Fence.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Sync.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/SharedPointer.hpp"

namespace hardware::intel_mem {

class IntelMemFenceReaper;

class IntelMemDmaFence {
 public:
  static constexpr uint16_t kNoClass = 0xffff;   // (u16)I915_ENGINE_CLASS_INVALID
  enum class Kind : uint8_t { Request, Standalone, Array, Chain };

  // A request: `seqno` on `timeline` (which outlives the fence: engine timelines live as long as the device).
  IntelMemDmaFence(allocators::IAllocator& allocator, driver::FenceTimeline& timeline, uint64_t seqno, uint16_t engine_class,
                   bool composite = false)
      : kind_(Kind::Request), i915_(true), composite_(composite), engine_class_(engine_class), timeline_(&timeline), seqno_(seqno),
        members_(allocator) {}
  // A standalone fence, unsignalled.
  IntelMemDmaFence(allocators::IAllocator& allocator, bool i915, uint16_t engine_class = kNoClass)
      : kind_(Kind::Standalone), i915_(i915), engine_class_(engine_class), members_(allocator) {}
  // An array: members are added with add_member() before the fence is shared. An empty array is signalled at once.
  struct ArrayTag {};
  IntelMemDmaFence(allocators::IAllocator& allocator, ArrayTag) : kind_(Kind::Array), i915_(true), members_(allocator) {}
  // False when out of memory, or for a fence that is not an array.
  [[nodiscard]] bool add_member(const SharedPointer<IntelMemDmaFence>& member);
  // A chain node, allocated before it is known where it goes (dma_fence_chain_alloc: so that adding a point after a submission cannot
  // fail) and set up with chain_init() before it is shared. `reaper` (which outlives the node) releases the nodes behind it without
  // recursion; null releases them directly.
  struct ChainTag {};
  IntelMemDmaFence(allocators::IAllocator& allocator, ChainTag, IntelMemFenceReaper* reaper)
      : kind_(Kind::Chain), members_(allocator), reaper_(reaper) {}
  // dma_fence_chain_init: point `point` with its own `fence` (not null) after `prev`. When `prev` is a chain node of a lower value the
  // node continues its timeline (same context, prev_seqno = prev's value); otherwise it starts a new context with prev_seqno 0 and,
  // after a chain node, the value max(prev's value, point) (an out-of-order point). Only on a node nobody else holds yet.
  void chain_init(SharedPointer<IntelMemDmaFence> prev, SharedPointer<IntelMemDmaFence> fence, uint64_t point);
  ~IntelMemDmaFence();
  IntelMemDmaFence(const IntelMemDmaFence&) = delete;
  IntelMemDmaFence& operator=(const IntelMemDmaFence&) = delete;

  Kind kind() const { return kind_; }
  bool is_i915() const { return i915_; }
  bool composite() const { return composite_; }
  uint16_t engine_class() const { return engine_class_; }
  uint64_t seqno() const { return seqno_; }   // a request's number on its timeline; a chain node's point value
  const List<SharedPointer<IntelMemDmaFence>>& members() const { return members_; }
  const driver::FenceTimeline* timeline() const { return timeline_; }

  // Chain nodes.
  uint64_t context() const { return context_; }
  uint64_t prev_seqno() const { return prev_seqno_; }
  const SharedPointer<IntelMemDmaFence>& chain_fence() const { return point_fence_; }
  SharedPointer<IntelMemDmaFence> chain_prev() const;
  // dma_fence_chain_walk: the first node before this one whose own fence has not signalled (a chain node, or the ordinary fence the
  // chain started from), unlinking the signalled ones on the way; null when none is left.
  SharedPointer<IntelMemDmaFence> chain_walk() const;
  // dma_fence_chain_find_seqno on a sync object's fence `head`: point 0 is the whole fence. Otherwise `head` must be a chain node of a
  // value of at least `point` (false: the point is not submitted); the result is the node covering `point` (the oldest node of the
  // head's context whose prev_seqno is below it), or null when that node has signalled and been unlinked.
  [[nodiscard]] static bool chain_find(const SharedPointer<IntelMemDmaFence>& head, uint64_t point, SharedPointer<IntelMemDmaFence>* out);

  // A fence that has already signalled (dma_fence_get_stub; not this driver's). Null when out of memory.
  static SharedPointer<IntelMemDmaFence> make_signaled(allocators::IAllocator& allocator);
  // dma_fence_unwrap_merge: one fence for all of `fences` (arrays and chains opened up, signalled fences dropped, requests of one
  // engine timeline reduced to the latest): a signalled fence when nothing is pending, the one fence when one is, else an array.
  // Null when out of memory.
  static SharedPointer<IntelMemDmaFence> merge(allocators::IAllocator& allocator, ArrayView<const SharedPointer<IntelMemDmaFence>> fences);

  // Without waiting.
  bool signaled() const;
  // Signalled as failed (the request was abandoned by a reset, or the standalone fence was signalled with an error). Meaningful once
  // signalled.
  bool failed() const;
  // Standalone fences only: signals (once; later calls are ignored). False for any other kind.
  bool signal(bool failed = false);
  // An array or chain node is never "failed" by itself (the Linux containers carry no error); a request or standalone fence may be.

  // Waits up to `timeout_us` (0: only looks; kForeverUs: no limit). Arrays wait for each member in turn within the one limit. Done also
  // for a failed fence (waiting ends either way); TimedOut when it is still pending.
  static constexpr uint64_t kForeverUs = ~uint64_t{0};
  [[nodiscard]] driver::FenceStatus wait_us(uint64_t timeout_us, driver::ITimeSource& time) const;

 private:
  Kind kind_;
  bool i915_ = false;
  bool composite_ = false;
  bool failed_ = false;             // standalone
  uint16_t engine_class_ = kNoClass;
  driver::FenceTimeline* timeline_ = nullptr;
  uint64_t seqno_ = 0;
  mutable kernel::Event done_;      // standalone (manual reset); waiting does not change the fence
  List<SharedPointer<IntelMemDmaFence>> members_;
  // Chain nodes. prev_ changes only to unlink signalled nodes (under chain_mutex_); the rest is fixed at construction.
  uint64_t context_ = 0;
  uint64_t prev_seqno_ = 0;
  SharedPointer<IntelMemDmaFence> point_fence_;
  mutable kernel::Mutex chain_mutex_;
  mutable SharedPointer<IntelMemDmaFence> prev_;
  IntelMemFenceReaper* reaper_ = nullptr;
  // The reaper's queue (under its mutex).
  friend class IntelMemFenceReaper;
  SharedPointer<IntelMemDmaFence> reap_next_;
  bool queued_ = false;
};

// The fences a buffer carries for implicit synchronisation (a dma-buf's reservation object): what the dma-buf sync-file ioctls read
// and add to.
class IIntelMemReservation {
 public:
  // The fences still pending: every one (`all`), or only the writers'. False when out of memory.
  [[nodiscard]] virtual bool pending_fences(bool all, List<SharedPointer<IntelMemDmaFence>>* out) = 0;
  // Makes room for `count` more fences, so that that many add_fence calls after it cannot fail. False when out of memory.
  [[nodiscard]] virtual bool reserve_fences(uint32_t count) = 0;
  // Adds `fence` as a reader's fence (or, with `write`, a writer's); the fences already there stay. False when out of memory.
  [[nodiscard]] virtual bool add_fence(const SharedPointer<IntelMemDmaFence>& fence, bool write) = 0;

 protected:
  ~IIntelMemReservation() = default;
};

// Releases chain nodes without recursion. Dropping the last reference to the newest node of a long chain would otherwise free each
// node from inside the destructor of the one after it, one stack frame per node. A node's destructor hands the nodes it refers to to
// its reaper instead; the outermost release drops them one at a time, and the releases that its drops cause only queue theirs. The
// queue is linked through the nodes themselves, so releasing never allocates. One per device, outliving every chain node made with it.
class IntelMemFenceReaper {
 public:
  IntelMemFenceReaper() = default;
  IntelMemFenceReaper(const IntelMemFenceReaper&) = delete;
  IntelMemFenceReaper& operator=(const IntelMemFenceReaper&) = delete;
  void release(SharedPointer<IntelMemDmaFence>&& fence);

 private:
  kernel::Mutex mutex_;
  SharedPointer<IntelMemDmaFence> head_;
  bool draining_ = false;
};

// How the ioctls wait for fences. now_ns() is the monotonic clock the timeouts are measured on; wait() waits for one fence for at most
// `timeout_ns` (0: look only; kForeverNs: no limit) and can be ended early by a signal to the calling thread (Interrupted: the ioctl
// returns ERESTARTSYS for the DRM layer to restart or turn into EINTR). tick_ns() is the granularity of the scheduler timer that
// sleeps are measured in (GEM_WAIT's EAGAIN rule).
class IIntelMemFenceWaiter {
 public:
  enum class Result : uint8_t { Signaled, TimedOut, Interrupted };
  static constexpr uint64_t kForeverNs = ~uint64_t{0};

  virtual uint64_t now_ns() = 0;
  virtual uint64_t tick_ns() = 0;
  [[nodiscard]] virtual Result wait(const IntelMemDmaFence& fence, uint64_t timeout_ns) = 0;

 protected:
  ~IIntelMemFenceWaiter() = default;
};

// The kernel's waiter: the driver time source's clock, the fences' own blocking waits. The kernel threads it runs in take no signals,
// so it never reports Interrupted; `tick_us` is the scheduler tick.
class IntelMemKernelFenceWaiter final : public IIntelMemFenceWaiter {
 public:
  IntelMemKernelFenceWaiter(driver::ITimeSource& time, uint64_t tick_us) : time_(time), tick_us_(tick_us ? tick_us : 1) {}
  uint64_t now_ns() override { return time_.now_us() * 1000u; }
  uint64_t tick_ns() override { return tick_us_ * 1000u; }
  [[nodiscard]] Result wait(const IntelMemDmaFence& fence, uint64_t timeout_ns) override;

 private:
  driver::ITimeSource& time_;
  uint64_t tick_us_;
};

}  // namespace hardware::intel_mem
