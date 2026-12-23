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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfAsPool.hpp"

namespace hardware::mali_csf {

int32_t MaliCsfAsPool::find_locked(const MaliCsfVm& vm) const {
  for (uint32_t as = 1; as < MaliCsfMmu::kMaxAs; ++as)
    if (slots_[as].vm == &vm) return static_cast<int32_t>(as);
  return -1;
}

Status MaliCsfAsPool::acquire(MaliCsfVm& vm, uint32_t* as) {
  if (vm.is_mcu() || !vm.ready()) [[unlikely]] return Status::InvalidArgument;
  kernel::ScopedMutex guard(mutex_);
  const uint32_t present = mmu_.as_present() & ~1u;
  int32_t chosen = find_locked(vm);
  if (chosen < 0) {
    // The lowest free AS above 0, else the idle VM released longest ago.
    int32_t victim = -1;
    for (uint32_t n = 1; n < MaliCsfMmu::kMaxAs; ++n) {
      if ((present >> n & 1u) == 0) continue;
      const Slot& slot = slots_[n];
      if (slot.vm == nullptr) {
        chosen = static_cast<int32_t>(n);
        break;
      }
      if (slot.resident == 0 && (victim < 0 || slot.released_at < slots_[victim].released_at)) victim = static_cast<int32_t>(n);
    }
    if (chosen < 0) {
      if (victim < 0) [[unlikely]] return Status::Busy;
      chosen = victim;
      Slot& slot = slots_[chosen];
      if (slot.vm->active_as() == chosen) {
        const Status s = mmu_.disable(static_cast<uint32_t>(chosen));
        if (s != Status::Ok) [[unlikely]] return s;   // (MmuStuck: the reset is requested; the slot stays the old VM's)
      }
      slot = Slot{};
    }
  }
  Slot& slot = slots_[chosen];
  if (vm.active_as() != chosen) {
    // A new assignment, or the VM's AS was disabled by a fault (9.5): enabling clears the fault flag and the pending bit (9.4).
    const Status s = mmu_.enable(static_cast<uint32_t>(chosen), vm);
    if (s != Status::Ok) [[unlikely]] {
      if (slot.vm == nullptr) slot = Slot{};
      return s;
    }
  }
  slot.vm = &vm;
  ++slot.resident;
  *as = static_cast<uint32_t>(chosen);
  return Status::Ok;
}

void MaliCsfAsPool::release(const MaliCsfVm& vm) {
  kernel::ScopedMutex guard(mutex_);
  const int32_t as = find_locked(vm);
  if (as < 0) return;
  Slot& slot = slots_[as];
  if (slot.resident == 0) [[unlikely]] return;
  if (--slot.resident == 0) slot.released_at = ++clock_;
}

Status MaliCsfAsPool::remove(MaliCsfVm& vm) {
  kernel::ScopedMutex guard(mutex_);
  const int32_t as = find_locked(vm);
  if (as < 0) return Status::Ok;
  Slot& slot = slots_[as];
  if (slot.resident != 0) [[unlikely]] return Status::InvalidArgument;
  Status result = Status::Ok;
  if (vm.active_as() == as) result = mmu_.disable(static_cast<uint32_t>(as));
  slot = Slot{};
  return result;
}

void MaliCsfAsPool::forget_all() {
  kernel::ScopedMutex guard(mutex_);
  for (Slot& slot : slots_) slot = Slot{};
}

int32_t MaliCsfAsPool::as_of(const MaliCsfVm& vm) const {
  kernel::ScopedMutex guard(mutex_);
  return find_locked(vm);
}

uint32_t MaliCsfAsPool::resident(const MaliCsfVm& vm) const {
  kernel::ScopedMutex guard(mutex_);
  const int32_t as = find_locked(vm);
  return as < 0 ? 0 : slots_[as].resident;
}

uint32_t MaliCsfAsPool::held() const {
  kernel::ScopedMutex guard(mutex_);
  uint32_t count = 0;
  for (const Slot& slot : slots_) count += slot.vm != nullptr;
  return count;
}

}  // namespace hardware::mali_csf
