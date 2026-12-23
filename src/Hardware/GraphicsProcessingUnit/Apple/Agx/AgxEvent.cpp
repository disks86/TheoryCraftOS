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

#include "AgxEvent.hpp"
#include "Hardware/Driver/DmaMemory.hpp"

namespace hardware::agx {

using namespace event;

AgxEventSlots::AgxEventSlots(ByteView shared, uint64_t shared_gpu, ByteView firmware, uint64_t firmware_gpu)
    : shared_(shared), firmware_(firmware), shared_gpu_(shared_gpu), firmware_gpu_(firmware_gpu) {
  for (uint32_t slot = 0; slot < kSlots; ++slot) free_order_[slot] = static_cast<uint8_t>(slot);
  free_count_ = kSlots;
}

bool AgxEventSlots::valid() const {
  return shared_.size() >= kStampArrayBytes && firmware_.size() >= kStampArrayBytes && (driver::dma_bus_address(shared_.data()) & 3) == 0 &&
         ((shared_gpu_ | firmware_gpu_) & 3) == 0;
}

uint32_t* AgxEventSlots::shared_slot(uint32_t slot) const {
  return reinterpret_cast<uint32_t*>(shared_.subview(uint64_t{slot} * 4, 4).data());
}

void AgxEventSlots::initialize() {
  for (uint32_t slot = 0; slot < kSlots; ++slot) __atomic_store_n(shared_slot(slot), initial_value(slot), __ATOMIC_RELAXED);
  firmware_.first(kStampArrayBytes).fill(0);
  __atomic_thread_fence(__ATOMIC_SEQ_CST);
}

uint32_t AgxEventSlots::stamp(uint32_t slot) const {
  if (slot >= kSlots) [[unlikely]] return 0;
  return __atomic_load_n(shared_slot(slot), __ATOMIC_ACQUIRE);
}

Status AgxEventSlots::acquire(uint64_t owner, uint32_t preferred, uint32_t* slot) {
  *slot = kNoSlot;
  if (owner == 0) [[unlikely]] return Status::Invalid;
  kernel::ScopedMutex guard(lock_);
  if (free_count_ == 0) return Status::Busy;   // all in use: the caller waits for a queue to drain
  uint32_t position = 0;   // the least recently released
  if (preferred < kSlots && owners_[preferred] == 0) {
    for (uint32_t i = 0; i < free_count_; ++i) {
      if (free_order_[i] == preferred) {
        position = i;
        break;
      }
    }
  }
  const uint32_t taken = free_order_[position];
  for (uint32_t i = position; i + 1 < free_count_; ++i) free_order_[i] = free_order_[i + 1];
  --free_count_;
  owners_[taken] = owner;
  *slot = taken;
  return Status::Ok;
}

Status AgxEventSlots::release(uint32_t slot, uint64_t owner) {
  if (slot >= kSlots || owner == 0) [[unlikely]] return Status::Invalid;
  kernel::ScopedMutex guard(lock_);
  if (owners_[slot] != owner) [[unlikely]] return Status::Invalid;
  owners_[slot] = 0;
  free_order_[free_count_++] = static_cast<uint8_t>(slot);   // the most recently released goes last
  return Status::Ok;
}

uint64_t AgxEventSlots::owner(uint32_t slot) {
  if (slot >= kSlots) [[unlikely]] return 0;
  kernel::ScopedMutex guard(lock_);
  return owners_[slot];
}

uint32_t AgxEventSlots::free_count() {
  kernel::ScopedMutex guard(lock_);
  return free_count_;
}

}  // namespace hardware::agx
