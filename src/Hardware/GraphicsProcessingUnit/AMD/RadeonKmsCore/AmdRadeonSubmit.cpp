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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonSubmit.hpp"

namespace hardware::amd_radeon {

bool uvd_segment_ok(uint64_t start, uint64_t bytes, uint64_t firmware_address) {
  if (bytes == 0 || bytes - 1 > ~uint64_t{0} - start) [[unlikely]] return false;
  const uint64_t last = start + bytes - 1;
  return (start >> 28) == (last >> 28) && (start >> 28) == (firmware_address >> 28);
}

// --- IB pool

bool AmdRadeonIbPool::init(ArrayView<uint32_t> memory, uint64_t gpu_address) {
  kernel::ScopedMutex guard(lock_);
  if (memory.size_bytes() != ib_pool::kBytes || (gpu_address & (ib_pool::kAlignment - 1)) != 0) [[unlikely]] return false;
  if (!pending_.reserve(kPieces)) [[unlikely]] return false;   // release() then never needs memory
  if (!space_.reset(0, ib_pool::kBytes)) [[unlikely]] return false;
  pending_.clear();
  memory_ = memory;
  gpu_address_ = gpu_address;
  return true;
}

PoolStatus AmdRadeonIbPool::allocate(uint64_t bytes, uint64_t alignment, PoolAllocation* out) {
  kernel::ScopedMutex guard(lock_);
  if (memory_.empty()) [[unlikely]] return PoolStatus::NotReady;
  if (bytes == 0 || bytes > ib_pool::kBytes || (bytes & 3) != 0 || alignment < 4 || alignment > ib_pool::kAlignment ||
      (alignment & (alignment - 1)) != 0) [[unlikely]] {
    return PoolStatus::BadSize;
  }
  const Optional<uint64_t> offset = space_.allocate(bytes, alignment);
  if (!offset.has_value()) return PoolStatus::Full;   // ordinary: the caller reclaims or waits for a fence
  PoolAllocation piece;
  piece.offset = offset.value();
  piece.bytes = bytes;
  piece.gpu_address = gpu_address_ + piece.offset;
  piece.vm_address = vm::kIbPoolAddress + piece.offset;
  piece.words = memory_.subview(piece.offset / 4, bytes / 4);
  *out = piece;
  return PoolStatus::Ok;
}

void AmdRadeonIbPool::release(const PoolAllocation& piece, const RingFence& fence) {
  if (!piece.valid()) return;
  kernel::ScopedMutex guard(lock_);
  if (!fence.valid()) {
    (void)space_.release(piece.offset);
    return;
  }
  Pending entry;
  entry.offset = piece.offset;
  entry.fence = fence;
  // Capacity for every live piece was reserved in init(): at most kPieces pieces exist at once.
  if (!pending_.push_back(entry)) [[unlikely]] (void)space_.release(piece.offset);
}

uint32_t AmdRadeonIbPool::reclaim(IAmdRadeonFenceQuery& fences) {
  // The fence query may take a fence ring's lock; never call it under ours. Copy, ask, then free.
  Pending snapshot[64];
  uint32_t freed = 0;
  for (;;) {
    uint32_t taken = 0;
    {
      kernel::ScopedMutex guard(lock_);
      for (uint64_t i = 0; i < pending_.count() && taken < 64; ++i) snapshot[taken++] = pending_[i];
    }
    if (taken == 0) return freed;
    bool done[64] = {};
    uint32_t signalled = 0;
    for (uint32_t i = 0; i < taken; ++i) {
      done[i] = fences.fence_signalled(snapshot[i].fence);
      signalled += done[i] ? 1u : 0u;
    }
    if (signalled == 0) return freed;
    kernel::ScopedMutex guard(lock_);
    for (uint32_t i = 0; i < taken; ++i) {
      if (!done[i]) continue;
      for (uint64_t j = 0; j < pending_.count(); ++j) {
        if (pending_[j].offset != snapshot[i].offset) continue;
        (void)space_.release(snapshot[i].offset);
        (void)pending_.remove_at(j);
        ++freed;
        break;
      }
    }
    if (taken < 64) return freed;
  }
}

uint32_t AmdRadeonIbPool::pending() const {
  kernel::ScopedMutex guard(lock_);
  return static_cast<uint32_t>(pending_.count());
}

void AmdRadeonIbPool::release_all_pending() {
  kernel::ScopedMutex guard(lock_);
  for (const Pending& entry : pending_) (void)space_.release(entry.offset);
  pending_.clear();
}

// --- Sync

void AmdRadeonSync::need(const RingFence& fence) {
  if (!fence.valid()) return;
  RingFence& slot = needed_[static_cast<uint32_t>(fence.ring)];
  if (!slot.valid() || fence.seq > slot.seq) slot = fence;
}

// --- Scheduler

const char* schedule_status_name(ScheduleStatus status) {
  switch (status) {
    case ScheduleStatus::Ok: return "ok";
    case ScheduleStatus::NotReady: return "ring not ready";
    case ScheduleStatus::TooBig: return "too big";
    case ScheduleStatus::NoRoom: return "no room on the ring";
    case ScheduleStatus::NoMemory: return "out of memory";
    case ScheduleStatus::Deadlock: return "deadlock";
    case ScheduleStatus::TimedOut: return "timed out";
    case ScheduleStatus::Invalid: return "invalid";
  }
  return "?";
}

void AmdRadeonScheduler::attach(RingIndex index, AmdRadeonRing& ring, AmdRadeonFenceRing& fences) {
  kernel::ScopedMutex guard(lock_);
  Slot& slot = slots_[static_cast<uint32_t>(index)];
  slot.ring = &ring;
  slot.fences = &fences;
}

void AmdRadeonScheduler::detach(RingIndex index) {
  kernel::ScopedMutex guard(lock_);
  slots_[static_cast<uint32_t>(index)] = Slot{};
}

bool AmdRadeonScheduler::ready(RingIndex index) const {
  const Slot& slot = slots_[static_cast<uint32_t>(index)];
  return slot.ring != nullptr && slot.ring->ready();
}

bool AmdRadeonScheduler::fence_signalled(const RingFence& fence) {
  if (!fence.valid()) return true;
  AmdRadeonFenceRing* fences = slots_[static_cast<uint32_t>(fence.ring)].fences;
  if (fences == nullptr) return true;   // a stopped ring: its fences were completed when it stopped
  if (fences->last_complete() >= fence.seq) return true;
  return fences->process() >= fence.seq;
}

ScheduleStatus AmdRadeonScheduler::wait(const RingFence& fence, uint64_t timeout_us) {
  if (!fence.valid()) return ScheduleStatus::Ok;
  AmdRadeonFenceRing* fences = slots_[static_cast<uint32_t>(fence.ring)].fences;
  if (fences == nullptr) return ScheduleStatus::Ok;
  switch (fences->wait(fence.seq, timeout_us)) {
    case FenceWait::Done: return ScheduleStatus::Ok;
    case FenceWait::TimedOut: return ScheduleStatus::TimedOut;
    case FenceWait::Deadlock: return ScheduleStatus::Deadlock;
  }
  return ScheduleStatus::Deadlock;
}

ScheduleStatus AmdRadeonScheduler::wait_locked(const RingFence& fence) { return wait(fence, wait_timeout_us_); }

ScheduleStatus AmdRadeonScheduler::allocate_locked(RingIndex index, uint32_t words) {
  Slot& slot = slots_[static_cast<uint32_t>(index)];
  if (slot.ring == nullptr || !slot.ring->ready()) [[unlikely]] return ScheduleStatus::NotReady;
  for (;;) {
    switch (slot.ring->try_allocate(words)) {
      case RingStatus::Ok: return ScheduleStatus::Ok;
      case RingStatus::TooBig: return ScheduleStatus::TooBig;
      case RingStatus::NotReady: return ScheduleStatus::NotReady;
      case RingStatus::Overrun:
      case RingStatus::NoRoom: break;
    }
    // Full: wait for the next fence of this ring, then read the read pointer again.
    (void)slot.fences->process();
    const uint64_t next = slot.fences->last_complete() + 1;
    if (next > slot.fences->last_emitted()) [[unlikely]] return ScheduleStatus::NoRoom;   // nothing will free room
    const ScheduleStatus status = wait_locked(RingFence{next, index});
    if (status != ScheduleStatus::Ok) [[unlikely]] return status;
  }
}

ScheduleStatus AmdRadeonScheduler::sync_rings_locked(AmdRadeonSync& sync, RingIndex target) {
  Slot& waiter = slots_[static_cast<uint32_t>(target)];
  for (uint32_t i = 0; i < kRingCount; ++i) {
    const RingIndex other = static_cast<RingIndex>(i);
    const RingFence fence = sync.needed_[i];
    if (other == target || !fence.valid()) continue;   // a ring's own fences are ordered by the ring
    if (!ready(other)) [[unlikely]] return ScheduleStatus::Invalid;   // syncing to a ring that does not run
    if (fence_signalled(fence)) continue;
    bool by_semaphore = packets_.semaphores() && sync.semaphore_count_ < AmdRadeonSync::kSlots;
    PoolAllocation semaphore;
    if (by_semaphore && pool_.allocate(ib_pool::kSemaphoreBytes, ib_pool::kSemaphoreBytes, &semaphore) != PoolStatus::Ok) by_semaphore = false;
    if (by_semaphore) {
      semaphore.words.fill(0);
      Slot& signaller = slots_[i];
      bool emitted = allocate_locked(other, kSemaphoreRingWords) == ScheduleStatus::Ok;
      if (emitted && !packets_.emit_semaphore(*signaller.ring, other, semaphore.gpu_address, false)) {
        signaller.ring->undo();
        emitted = false;
      }
      // The waiter's room is the caller's allocation (kIbRingWords covers the semaphores).
      if (emitted && !packets_.emit_semaphore(*waiter.ring, target, semaphore.gpu_address, true)) {
        signaller.ring->undo();
        emitted = false;
      }
      if (emitted) {
        signaller.ring->commit(false);
        sync.signallers_[sync.semaphore_count_] = other;
        sync.semaphores_[sync.semaphore_count_++] = semaphore;
        continue;
      }
      pool_.release(semaphore, RingFence{});
    }
    // No semaphores, no slot left, or the emission failed: wait on the CPU.
    ++sync.cpu_waits_;
    const ScheduleStatus status = wait_locked(fence);
    if (status != ScheduleStatus::Ok) [[unlikely]] return status;
  }
  return ScheduleStatus::Ok;
}

ScheduleStatus AmdRadeonScheduler::schedule(const IbSubmission& submission, AmdRadeonSync& sync, RingFence* fence) {
  kernel::ScopedMutex guard(lock_);
  const RingIndex index = submission.ring;
  Slot& slot = slots_[static_cast<uint32_t>(index)];
  if (slot.ring == nullptr || !slot.ring->ready()) [[unlikely]] return ScheduleStatus::NotReady;
  if (submission.words == 0) [[unlikely]] return ScheduleStatus::Invalid;
  if (submission.vm != nullptr && vm_ids_ == nullptr) [[unlikely]] return ScheduleStatus::Invalid;
  if (submission.vm != nullptr && (submission.words > 65536 || submission.const_words > 65536)) [[unlikely]] return ScheduleStatus::TooBig;
  if (submission.const_words != 0 && !chip_.at_least(Family::Tahiti)) [[unlikely]] return ScheduleStatus::Invalid;

  ScheduleStatus status = allocate_locked(index, kIbRingWords);
  if (status != ScheduleStatus::Ok) [[unlikely]] return status;
  uint32_t vm_id = 0;
  if (submission.vm != nullptr) {
    const AmdRadeonVmIds::Grab grab = vm_ids_->grab(*submission.vm, index);
    vm_id = grab.id;
    sync.need(grab.wait);   // a stolen ID: its last user must be done first
  }
  const uint32_t semaphores_before = sync.semaphore_count_;
  status = sync_rings_locked(sync, index);
  if (status != ScheduleStatus::Ok) [[unlikely]] {
    slot.ring->undo();
    // Semaphores signalled on other rings by this call and never waited for: the signal still lands, so a semaphore is reused only after
    // the next fence of its signalling ring (emitted after the signal).
    for (uint32_t i = semaphores_before; i < sync.semaphore_count_; ++i) {
      const RingIndex signaller = sync.signallers_[i];
      AmdRadeonFenceRing* fences = slots_[static_cast<uint32_t>(signaller)].fences;
      pool_.release(sync.semaphores_[i], fences ? RingFence{fences->last_emitted() + 1, signaller} : RingFence{});
    }
    sync.semaphore_count_ = semaphores_before;
    return status;
  }
  if (submission.vm != nullptr && vm_ids_->needs_flush(*submission.vm, index, submission.directory_address, submission.vm_generation)) {
    packets_.emit_vm_flush(*slot.ring, index, vm_id, submission.directory_address);
  }
  if (submission.const_words != 0) {
    IbCall call;
    call.address = submission.const_address;
    call.words = submission.const_words;
    call.vm_id = vm_id;
    call.constant = true;
    packets_.emit_ib(*slot.ring, index, call);
  }
  IbCall call;
  call.address = submission.address;
  call.words = submission.words;
  call.vm_id = vm_id;
  packets_.emit_ib(*slot.ring, index, call);
  const RingFence done{slot.fences->next(), index};
  packets_.emit_fence(*slot.ring, index, done.seq);
  slot.ring->commit(true);
  if (submission.vm != nullptr) vm_ids_->used(*submission.vm, index, done);
  for (uint32_t i = 0; i < sync.semaphore_count_; ++i) pool_.release(sync.semaphores_[i], done);
  sync.semaphore_count_ = 0;
  *fence = done;
  return ScheduleStatus::Ok;
}

// --- Tests (10.6)

RingTestStatus run_ring_test(AmdRadeonRing& ring, IAmdRadeonScratchTest& scratch, driver::ITimeSource& time) {
  scratch.write_scratch(ring_test::kInitial);
  if (ring.try_allocate(scratch.scratch_write_words()) != RingStatus::Ok) [[unlikely]] return RingTestStatus::NoRoom;
  scratch.emit_scratch_write(ring, ring_test::kWritten);
  ring.commit(false);
  const bool written = driver::IRegisterSpace::poll(time, ring_test::kRingTimeoutUs, 1, [&]() { return scratch.read_scratch() == ring_test::kWritten; });
  return written ? RingTestStatus::Passed : RingTestStatus::TimedOut;
}

RingTestStatus run_ib_test(AmdRadeonScheduler& scheduler, AmdRadeonIbPool& pool, RingIndex ring, IAmdRadeonScratchTest& scratch) {
  scratch.write_scratch(ring_test::kInitial);
  PoolAllocation piece;
  if (pool.allocate(ib_pool::kAlignment, ib_pool::kAlignment, &piece) != PoolStatus::Ok) [[unlikely]] return RingTestStatus::NoMemory;
  const uint32_t words = scratch.ib_scratch_write(piece.words, ring_test::kWritten);
  if (words == 0 || words > piece.words.size()) [[unlikely]] {
    pool.release(piece, RingFence{});
    return RingTestStatus::Failed;
  }
  IbSubmission submission;
  submission.ring = ring;
  submission.address = piece.gpu_address;
  submission.words = words;
  AmdRadeonSync sync;
  RingFence fence;
  const ScheduleStatus status = scheduler.schedule(submission, sync, &fence);
  if (status != ScheduleStatus::Ok) [[unlikely]] {
    pool.release(piece, RingFence{});
    return status == ScheduleStatus::NoRoom ? RingTestStatus::NoRoom : RingTestStatus::Failed;
  }
  const ScheduleStatus waited = scheduler.wait(fence, ring_test::kIbTimeoutUs);
  pool.release(piece, fence);
  if (waited == ScheduleStatus::TimedOut) [[unlikely]] return RingTestStatus::TimedOut;
  if (waited != ScheduleStatus::Ok) [[unlikely]] return RingTestStatus::Failed;
  return scratch.read_scratch() == ring_test::kWritten ? RingTestStatus::Passed : RingTestStatus::Failed;
}

}  // namespace hardware::amd_radeon
