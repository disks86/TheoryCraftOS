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

#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonRing.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::amd_radeon {

bool ring_present(const AmdRadeonChip& chip, RingIndex ring) {
  switch (ring) {
    case RingIndex::Gfx: return true;
    case RingIndex::Cp1:
    case RingIndex::Cp2:
    case RingIndex::Dma1: return chip.at_least(Family::Cayman);
    case RingIndex::Dma0: return chip.at_least(Family::R600);
    case RingIndex::Uvd: return chip.has_uvd();
    case RingIndex::Vce1:
    case RingIndex::Vce2: return chip.has_vce();
  }
  return false;
}

namespace writeback {

bool rptr_offset(RingIndex ring, uint32_t* offset) {
  switch (ring) {
    case RingIndex::Gfx: *offset = kCpRptr; return true;
    case RingIndex::Cp1: *offset = kCp1Rptr; return true;
    case RingIndex::Cp2: *offset = kCp2Rptr; return true;
    case RingIndex::Dma0: *offset = kDma0Rptr; return true;
    case RingIndex::Dma1: *offset = kDma1Rptr; return true;
    default: return false;
  }
}

bool read(ConstByteView page, uint32_t offset, uint32_t* value) {
  ConstByteView word;
  if ((offset & 3) != 0 || !page.try_subview(offset, 4, &word)) [[unlikely]] return false;
  if ((reinterpret_cast<uintptr_t>(word.data()) & 3) != 0) [[unlikely]] return false;
  // The chip writes the slot while the CPU reads it: one aligned 32-bit load, never torn. Safe: the four bytes lie in the page (checked
  // above), the address is 4-byte aligned (checked above), and the page lives as long as the view.
  *value = __atomic_load_n(reinterpret_cast<const uint32_t*>(word.data()), __ATOMIC_ACQUIRE);
  return true;
}

}  // namespace writeback

bool AmdRadeonRing::init(ArrayView<uint32_t> words, uint32_t nop, uint32_t align_words) {
  const uint64_t size = words.size();
  if (size < 16 || size > (1ull << 31) || (size & (size - 1)) != 0) [[unlikely]] return false;
  if (align_words == 0 || (align_words & (align_words - 1)) != 0 || align_words > size) [[unlikely]] return false;
  buffer_ = words;
  nop_ = nop;
  align_mask_ = align_words - 1;
  wptr_ = wptr_old_ = 0;
  allocated_ = 0;
  for (uint32_t& word : buffer_) word = nop;
  return true;
}

uint32_t AmdRadeonRing::free_words(uint32_t rptr) const {
  const uint32_t free = (rptr + size_words() - wptr_) & mask();
  return free == 0 ? size_words() : free;   // equal pointers: the ring is empty
}

RingStatus AmdRadeonRing::try_allocate(uint32_t words) {
  if (!ready()) [[unlikely]] return RingStatus::NotReady;
  if (words > size_words()) [[unlikely]] return RingStatus::TooBig;
  const uint32_t rounded = (words + align_mask_) & ~align_mask_;
  if (rounded >= size_words()) [[unlikely]] return RingStatus::TooBig;
  const uint32_t free = free_words(hardware_.read_rptr() & mask());
  if (rounded > free - 1) return RingStatus::NoRoom;   // (a full ring is normal operation: the caller waits for a fence)
  wptr_old_ = wptr_;
  allocated_ = rounded;
  return RingStatus::Ok;
}

void AmdRadeonRing::write(uint32_t word) {
  if (allocated_ == 0) [[unlikely]] {
    ++overruns_;
    return;
  }
  buffer_[wptr_] = word;
  wptr_ = (wptr_ + 1) & mask();
  --allocated_;
}

void AmdRadeonRing::commit(bool hdp_flush) {
  if (!ready()) [[unlikely]] return;
  const bool by_packet = hardware_.hdp_flush_by_packet();
  if (hdp_flush && by_packet) hardware_.emit_hdp_flush(*this);
  while ((wptr_ & align_mask_) != 0 && allocated_ != 0) write(nop_);
  allocated_ = 0;
  __atomic_thread_fence(__ATOMIC_SEQ_CST);   // the words before the pointer that makes the chip fetch them
  if (hdp_flush && !by_packet) hardware_.hdp_flush_register();
  hardware_.write_wptr(wptr_);
}

void AmdRadeonRing::undo() {
  wptr_ = wptr_old_;
  allocated_ = 0;
}

bool AmdRadeonRing::restart_at(uint32_t wptr) {
  if (!ready() || allocated_ != 0) [[unlikely]] return false;
  wptr_ = wptr_old_ = wptr & mask();
  return true;
}

void AmdRadeonRing::lockup_reset(uint32_t rptr, uint64_t now_us) {
  last_rptr_ = rptr;
  last_activity_us_ = now_us;
}

bool AmdRadeonRing::lockup_check(uint32_t rptr, uint64_t now_us, uint64_t timeout_us, bool fences_outstanding) {
  if (!fences_outstanding || rptr != last_rptr_) {
    lockup_reset(rptr, now_us);
    return false;
  }
  return now_us - last_activity_us_ >= timeout_us;
}

uint64_t extend_fence(uint32_t value, uint64_t last_known, uint64_t last_emitted) {
  constexpr uint64_t kHigh = 0xffffffff00000000ull;
  uint64_t number = (last_known & kHigh) | value;
  if (number < last_known) number = (last_emitted & kHigh) | value;
  // Not beyond what is known (nothing new) or beyond what was emitted (a stale or garbage value): the last known number stands.
  return number <= last_known || number > last_emitted ? last_known : number;
}

uint64_t AmdRadeonFenceRing::process() {
  kernel::ScopedMutex guard(process_lock_);
  const uint32_t value = source_.read_fence_slot();
  const uint64_t number = extend_fence(value, timeline_.last_signalled(), timeline_.last_created());
  timeline_.signal(number);
  return timeline_.last_signalled();
}

FenceWait AmdRadeonFenceRing::wait(uint64_t fence, uint64_t timeout_us, uint64_t check_us) {
  if (check_us == 0) check_us = 1;
  uint64_t left = timeout_us;
  for (;;) {
    if (timeline_.finished(fence)) {
      // A fence completed by force_complete_failed() is not done: the work was lost in the reset.
      return timeline_.wait(fence, 0) == driver::FenceStatus::Failed ? FenceWait::Deadlock : FenceWait::Done;
    }
    if (needs_reset()) [[unlikely]] return FenceWait::Deadlock;
    if (left == 0) return FenceWait::TimedOut;
    const uint64_t slice = left < check_us ? left : check_us;
    const driver::FenceStatus status = timeline_.wait(fence, slice);
    if (status == driver::FenceStatus::Done) return FenceWait::Done;
    if (status == driver::FenceStatus::Failed) [[unlikely]] return FenceWait::Deadlock;
    left -= slice;
    // The periodic check: a lost interrupt, or a hung ring.
    if (process() >= fence) continue;
    if (source_.locked_up()) [[unlikely]] {
      __atomic_store_n(&needs_reset_, true, __ATOMIC_RELEASE);
      return FenceWait::Deadlock;
    }
  }
}

void AmdRadeonFenceRing::force_complete_failed() {
  // Each outstanding number is signalled as failed on its own, so that its waiter learns the work was lost. The timeline remembers the
  // last kRememberedFailures failures; the ones before them (only with more outstanding fences than that) answer Done.
  const uint64_t emitted = timeline_.last_created();
  uint64_t number = timeline_.last_signalled();
  if (emitted - number > driver::FenceTimeline::kRememberedFailures) number = emitted - driver::FenceTimeline::kRememberedFailures;
  while (number < emitted) timeline_.signal(++number, true);
}

}  // namespace hardware::amd_radeon
