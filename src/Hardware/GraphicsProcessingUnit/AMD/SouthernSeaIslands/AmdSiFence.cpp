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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiFence.hpp"

namespace hardware::amd_si {
namespace {

constexpr uint32_t bit(FenceRing ring) { return 1u << static_cast<uint32_t>(ring); }
constexpr uint32_t kComputeBits = bit(FenceRing::Compute0) | bit(FenceRing::Compute1);
constexpr uint32_t kGfx6Rings = bit(FenceRing::Cp0) | bit(FenceRing::Cp1) | bit(FenceRing::Cp2) | bit(FenceRing::Dma0) | bit(FenceRing::Dma1);
constexpr uint32_t kGfx7Rings = bit(FenceRing::Cp0) | kComputeBits | bit(FenceRing::Dma0) | bit(FenceRing::Dma1);

}  // namespace

const char* fence_ring_name(FenceRing ring) {
  static constexpr const char* kNames[kFenceRingCount] = {"cp0", "cp1", "cp2", "compute0", "compute1", "dma0", "dma1"};
  const uint32_t index = static_cast<uint32_t>(ring);
  return index < kFenceRingCount ? kNames[index] : "?";
}

bool fence_ring_exists(Generation generation, FenceRing ring) {
  if (static_cast<uint32_t>(ring) >= kFenceRingCount) [[unlikely]] return false;
  return ((generation == Generation::Gfx6 ? kGfx6Rings : kGfx7Rings) & bit(ring)) != 0;
}

uint32_t fence_rings_of(Generation generation, const IhEvent& event) {
  const bool gfx7 = generation == Generation::Gfx7;
  switch (event.source) {
    case IhSource::CpRing:
      return gfx7 ? bit(FenceRing::Cp0) : (event.ring <= 2 ? 1u << event.ring : 0);
    case IhSource::EndOfPipe:
      if (!gfx7) return event.ring <= 2 ? 1u << event.ring : 0;
      // 14.2 GFX7: engine 0 the graphics ring, 1 and 2 the MECs (whichever queue: both compute timelines are looked at).
      return event.engine == 0 ? bit(FenceRing::Cp0) : (event.engine <= 2 ? kComputeBits : 0);
    case IhSource::DmaTrap:
      return event.engine <= 1 ? bit(event.engine == 0 ? FenceRing::Dma0 : FenceRing::Dma1) : 0;
    default:
      return 0;
  }
}

bool AmdSiFences::init(Generation generation, AmdSiWriteback& writeback, uint32_t first_slot) {
  if (!writeback.ready() || first_slot > AmdSiWriteback::kFenceSlots || AmdSiWriteback::kFenceSlots - first_slot < kSlotsUsed) [[unlikely]] {
    return false;
  }
  generation_ = generation;
  first_slot_ = first_slot;
  for (uint32_t i = 0; i < kSlotsUsed; ++i) {
    writeback.write32(AmdSiWriteback::kFenceOffset + 8 * (first_slot + i), 0);
    writeback.write32(AmdSiWriteback::kFenceOffset + 8 * (first_slot + i) + 4, 0);
  }
  __atomic_store_n(&semaphores_, 0u, __ATOMIC_RELEASE);
  writeback_ = &writeback;
  return true;
}

uint64_t AmdSiFences::address(FenceRing ring) const {
  if (!writeback_ || !fence_ring_exists(generation_, ring)) [[unlikely]] return 0;
  return writeback_->fence_gpu(slot(ring));
}

uint64_t AmdSiFences::next(FenceRing ring) {
  if (!writeback_ || !fence_ring_exists(generation_, ring)) [[unlikely]] return 0;
  return timelines_[static_cast<uint32_t>(ring)].create();
}

uint64_t AmdSiFences::process(FenceRing ring) {
  if (!writeback_ || !fence_ring_exists(generation_, ring)) [[unlikely]] return 0;
  driver::FenceTimeline& timeline = timelines_[static_cast<uint32_t>(ring)];
  const uint64_t last = timeline.last_signalled();
  const uint64_t created = timeline.last_created();
  const uint32_t word = writeback_->fence(slot(ring));
  // Widen the 32-bit word: the number at or above `last` whose low half it is.
  uint64_t value = (last & ~uint64_t{0xFFFFFFFF}) | word;
  if (value < last) value += uint64_t{1} << 32;
  // A word beyond what was created is not one of ours (garbage, or a reset that left another value): ignore it.
  if (value <= last || value > created) return last;
  timeline.signal(value);
  return value;
}

void AmdSiFences::process_mask(uint32_t mask) {
  for (uint32_t i = 0; i < kFenceRingCount; ++i) {
    if ((mask & (1u << i)) != 0) (void)process(static_cast<FenceRing>(i));
  }
}

bool AmdSiFences::finished(FenceRing ring, uint64_t fence) const {
  if (static_cast<uint32_t>(ring) >= kFenceRingCount) [[unlikely]] return false;
  return timelines_[static_cast<uint32_t>(ring)].finished(fence);
}

driver::FenceStatus AmdSiFences::status(FenceRing ring, uint64_t fence) {
  if (static_cast<uint32_t>(ring) >= kFenceRingCount) [[unlikely]] return driver::FenceStatus::Failed;
  return timelines_[static_cast<uint32_t>(ring)].wait(fence, 0);
}

driver::FenceStatus AmdSiFences::wait(FenceRing ring, uint64_t fence, uint64_t timeout_us) {
  if (!fence_ring_exists(generation_, ring)) [[unlikely]] return driver::FenceStatus::Failed;
  return timelines_[static_cast<uint32_t>(ring)].wait(fence, timeout_us);
}

uint64_t AmdSiFences::last_created(FenceRing ring) const {
  return static_cast<uint32_t>(ring) < kFenceRingCount ? timelines_[static_cast<uint32_t>(ring)].last_created() : 0;
}

uint64_t AmdSiFences::last_signalled(FenceRing ring) const {
  return static_cast<uint32_t>(ring) < kFenceRingCount ? timelines_[static_cast<uint32_t>(ring)].last_signalled() : 0;
}

void AmdSiFences::abandon(FenceRing ring) {
  if (static_cast<uint32_t>(ring) >= kFenceRingCount) [[unlikely]] return;
  driver::FenceTimeline& timeline = timelines_[static_cast<uint32_t>(ring)];
  // What finished before the abandonment keeps its result; the rest fails.
  (void)process(ring);
  const uint64_t created = timeline.last_created();
  if (created > timeline.last_signalled()) timeline.signal(created, true);
}

void AmdSiFences::abandon_all() {
  for (uint32_t i = 0; i < kFenceRingCount; ++i) abandon(static_cast<FenceRing>(i));
}

Optional<AmdSiFences::Semaphore> AmdSiFences::acquire_semaphore() {
  if (!writeback_) [[unlikely]] return Optional<Semaphore>();
  uint32_t taken = __atomic_load_n(&semaphores_, __ATOMIC_ACQUIRE);
  for (;;) {
    const uint32_t free_bits = ~taken & ((1u << kSemaphores) - 1);
    if (free_bits == 0) return Optional<Semaphore>();   // all in use: an ordinary outcome
    const uint32_t index = static_cast<uint32_t>(__builtin_ctz(free_bits));
    if (__atomic_compare_exchange_n(&semaphores_, &taken, taken | (1u << index), false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
      const uint32_t s = first_slot_ + kFenceRingCount + index;
      // A semaphore starts at 0: a wait blocks until a signal raised it (10.4).
      writeback_->write32(AmdSiWriteback::kFenceOffset + 8 * s, 0);
      writeback_->write32(AmdSiWriteback::kFenceOffset + 8 * s + 4, 0);
      Semaphore out;
      out.index = index;
      out.address = writeback_->fence_gpu(s);
      return Optional<Semaphore>(out);
    }
  }
}

bool AmdSiFences::release_semaphore(const Semaphore& semaphore) {
  if (!writeback_ || semaphore.index >= kSemaphores || semaphore.address != writeback_->fence_gpu(first_slot_ + kFenceRingCount + semaphore.index))
      [[unlikely]] {
    return false;
  }
  const uint32_t mask = 1u << semaphore.index;
  const uint32_t before = __atomic_fetch_and(&semaphores_, ~mask, __ATOMIC_ACQ_REL);
  return (before & mask) != 0;
}

}  // namespace hardware::amd_si
