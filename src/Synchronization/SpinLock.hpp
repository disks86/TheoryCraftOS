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

#pragma once
#include "Hardware/CentralProcessingUnit/ICentralProcessingUnit.hpp"
#include "Kernel/Interrupts.hpp"

// A mutual-exclusion lock for the cores of this machine. A waiting core spins,
// calling the CPU's pause() between looks so it does not hammer the cache line
// the lock lives on (and so a hyperthread sibling can run).
//
// Keep critical sections short and never wait on anything inside one. The lock
// is not re-entrant: taking it again on the core that holds it, e.g. by calling
// back into the same concurrent container from inside a callback, deadlocks.
// There is no fairness guarantee. Masking interrupts while held is what
// makes spinning safe with preemptive threads.
class SpinLock {
 public:
  explicit SpinLock(const hardware::ICentralProcessingUnit& cpu) : cpu_(cpu) {}
  SpinLock(const SpinLock&) = delete;
  SpinLock& operator=(const SpinLock&) = delete;

  // Interrupts are masked while the lock is held, so a thread cannot be preempted
  // inside a critical section (another thread on this core would then spin on the
  // lock for its whole time slice) and an interrupt handler can never find the
  // lock held by the code it interrupted.
  void lock() {
    const uint64_t flags = kernel::irq_save();
    // Check for recursive locking attempt. locked_ and owner_core_ are also touched by other
    // cores, so read them atomically (plain reads would be a data race with their atomic ops).
    if (__atomic_load_n(&locked_, __ATOMIC_ACQUIRE) &&
        __atomic_load_n(&owner_core_, __ATOMIC_ACQUIRE) == cpu_.current_core()) [[unlikely]] {
      // Recursive lock attempt - this would deadlock!
      kernel::panic("Recursive spinlock attempt detected", nullptr);
    }

    while (__atomic_exchange_n(&locked_, 1, __ATOMIC_ACQUIRE)) {
      // Wait with plain loads until it looks free; only then retry the exchange.
      while (__atomic_load_n(&locked_, __ATOMIC_RELAXED)) cpu_.pause();
    }
    set_owner(cpu_.current_core());
    saved_flags_ = flags;
  }
  bool try_lock() {
    const uint64_t flags = kernel::irq_save();
    if (__atomic_exchange_n(&locked_, 1, __ATOMIC_ACQUIRE)) {
      kernel::irq_restore(flags);
      return false;
    }
    set_owner(cpu_.current_core());
    saved_flags_ = flags;
    return true;
  }
  void unlock() {
    const uint64_t flags = saved_flags_;
    // Verify that the unlocking core is the same one that locked it (atomic read).
    if (__atomic_load_n(&owner_core_, __ATOMIC_ACQUIRE) != cpu_.current_core()) [[unlikely]] {
      kernel::panic("Unlocking from wrong core", nullptr);
    }
    // Forget the owner BEFORE letting go: once the lock is free another core can take it and record itself as the owner, and clearing the field after
    // that would wipe its entry (and its own unlock would then panic with "Unlocking from wrong core").
    set_owner(0xFFFFFFFFu);  // Invalid core id
    __atomic_store_n(&locked_, 0, __ATOMIC_RELEASE);
    kernel::irq_restore(flags);
  }

 private:
  // Atomically record the owning core. Both locked_ and owner_core_ are touched by more than one
  // core over the lock's life, so every access to them goes through atomic builtins (never plain).
  void set_owner(uint32_t core) { __atomic_store_n(&owner_core_, core, __ATOMIC_RELEASE); }

  const hardware::ICentralProcessingUnit& cpu_;
  uint32_t locked_ = 0;
  uint32_t owner_core_ = 0xFFFFFFFF;  // Track which core owns the lock, 0xFFFFFFFF = invalid
  uint64_t saved_flags_ = 0;  // interrupt state of the holder, restored on unlock
};

// Holds a SpinLock for the lifetime of the object.
class ScopedLock {
 public:
  explicit ScopedLock(SpinLock& lock) : lock_(lock) { lock_.lock(); }
  ~ScopedLock() { lock_.unlock(); }
  ScopedLock(const ScopedLock&) = delete;
  ScopedLock& operator=(const ScopedLock&) = delete;

 private:
  SpinLock& lock_;
};
