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

// The user address spaces of a Mali CSF GPU as a pool for the VMs of resident groups (docs/Hardware/Arm/MaliValhallCsf.md 9.2):
//
//   - AS0 is the MCU's; the pool hands out the other present ASes.
//   - A VM gets an AS when a group using it is placed in a CSG slot: the AS it still holds if it has one, else the lowest free AS above 0, else
//     the AS of the least recently released idle VM (AS disable, then enable for the new VM). An AS a resident group uses is never taken.
//   - When the VM's last resident group leaves, the VM keeps its AS and goes to the tail of the LRU list.
//   - After a reset or resume every assignment is forgotten (forget_all()); VMs get an AS again when next used.
//
//   MaliCsfAsPool pool(mmu);
//   uint32_t as;
//   if (pool.acquire(vm, &as) != Status::Ok) ...      // a group of `vm` goes on a slot; `as` goes into the CSG config (10.5)
//   pool.release(vm);                                  // that group left its slot
//   (void)pool.remove(vm);                             // before the VM is destroyed
//
// Locking: one mutex; lock order pool, then the VM's, then the MMU's (acquire() enables and disables ASes while it holds its own). Not for an
// interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::mali_csf {

class MaliCsfAsPool {
 public:
  explicit MaliCsfAsPool(MaliCsfMmu& mmu) : mmu_(mmu) {}
  MaliCsfAsPool(const MaliCsfAsPool&) = delete;
  MaliCsfAsPool& operator=(const MaliCsfAsPool&) = delete;

  // A group of `vm` (a user VM) becomes resident. The VM's AS (enabled again if a fault disabled it), a free one, or the LRU idle VM's. Busy when
  // every user AS is held by resident groups (the scheduler never asks for more distinct VMs than there are user ASes, 10.6); InvalidArgument for
  // the MCU VM or an uninitialised VM; MmuStuck when an AS command failed (a reset is requested).
  [[nodiscard]] Status acquire(MaliCsfVm& vm, uint32_t* as);
  // A resident group of `vm` left its slot. The last one moves the VM to the LRU tail (it keeps its AS). Nothing for a VM the pool does not hold.
  void release(const MaliCsfVm& vm);
  // Before `vm` is destroyed: its AS is disabled and freed. InvalidArgument while groups of it are resident.
  [[nodiscard]] Status remove(MaliCsfVm& vm);
  // 9.2 / 15.4 step 5: every assignment forgotten (call after MaliCsfMmu::forget_all(); the hardware state is gone).
  void forget_all();

  // The AS `vm` holds (-1: none) and how many of its groups are resident.
  int32_t as_of(const MaliCsfVm& vm) const;
  uint32_t resident(const MaliCsfVm& vm) const;
  // How many user ASes are held (resident or idle).
  uint32_t held() const;

 private:
  struct Slot {
    MaliCsfVm* vm = nullptr;
    uint32_t resident = 0;
    uint64_t released_at = 0;   // the LRU order: smaller = released longer ago
  };
  int32_t find_locked(const MaliCsfVm& vm) const;

  MaliCsfMmu& mmu_;
  Slot slots_[MaliCsfMmu::kMaxAs];
  uint64_t clock_ = 0;
  mutable kernel::Mutex mutex_;
};

}  // namespace hardware::mali_csf
