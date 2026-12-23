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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmuManager.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardRegisters.hpp"

namespace hardware::mali_midgard {

const char* bind_status_name(BindStatus status) {
  switch (status) {
    case BindStatus::kOk: return "ok";
    case BindStatus::kBusy: return "every address space is busy";
    case BindStatus::kTimeout: return "an address-space command timed out";
    case BindStatus::kPoweredOff: return "the GPU is powered off";
    case BindStatus::kNotReady: return "not configured";
  }
  return "unknown";
}

void MaliMidgardMmuManager::configure(const Identity& identity, uint32_t as_present, IMaliMidgardCycleSource* cycles) {
  kernel::ScopedMutex guard(lock_);
  as_present_ = as_present & ((1u << kMaxAs) - 1);
  hardware_.set_present(as_present_);
  hardware_.set_unlock_after_flush(identity.has(Issue::kI9630));
  erratum_6367_ = identity.has(Issue::kI6367);
  erratum_8245_ = identity.has(Issue::kI8245);
  erratum_8316_ = identity.has(Issue::kI8316);
  cycles_ = cycles;
  for (Slot& slot : slots_) slot = Slot{};
  __atomic_store_n(&faulty_, 0u, __ATOMIC_RELEASE);
  configured_ = true;
}

void MaliMidgardMmuManager::forget_all() {
  kernel::ScopedMutex guard(lock_);
  for (Slot& slot : slots_) slot = Slot{};
  __atomic_store_n(&faulty_, 0u, __ATOMIC_RELEASE);
}

int32_t MaliMidgardMmuManager::find_locked(const MaliMidgardAddressSpace& space) const {
  for (uint32_t as = 0; as < kMaxAs; ++as) {
    if (slots_[as].space == &space) return static_cast<int32_t>(as);
  }
  return -1;
}

int32_t MaliMidgardMmuManager::as_of(const MaliMidgardAddressSpace& space) {
  kernel::ScopedMutex guard(lock_);
  return find_locked(space);
}

uint32_t MaliMidgardMmuManager::references(uint32_t as) {
  kernel::ScopedMutex guard(lock_);
  return as < kMaxAs ? slots_[as].references : 0;
}

void MaliMidgardMmuManager::clear_faulty_locked(uint32_t as) {
  // 9.1 step 1 / 14.3 step 4: clear the AS's interrupt bits, drop it from the faulty set, unmask the rest.
  const uint32_t mask = (1u << as) | (1u << (16 + as));
  if ((faulty_ & mask) == 0) return;
  registers_.write32(reg::kMmuIrqClear, mask);
  const uint32_t faulty = faulty_ & ~mask;
  __atomic_store_n(&faulty_, faulty, __ATOMIC_RELEASE);
  registers_.write32(reg::kMmuIrqMask, ~faulty);
}

BindStatus MaliMidgardMmuManager::acquire(MaliMidgardAddressSpace& space, uint32_t* as) {
  if (!as || !space.ready()) [[unlikely]] return BindStatus::kNotReady;
  kernel::ScopedMutex guard(lock_);
  if (!configured_) [[unlikely]] return BindStatus::kNotReady;
  if (!powered()) [[unlikely]] return BindStatus::kPoweredOff;
  int32_t chosen = find_locked(space);
  if (chosen >= 0) {
    Slot& slot = slots_[chosen];
    const uint32_t bits = (1u << chosen) | (1u << (16 + chosen));
    if ((faulty_ & bits) != 0) {
      // A faulty AS of this context: clear it and enable it again before reuse.
      clear_faulty_locked(static_cast<uint32_t>(chosen));
      if (hardware_.enable(static_cast<uint32_t>(chosen), space.transtab()) != AsStatus::kOk) [[unlikely]] {
        request_reset();
        return BindStatus::kTimeout;
      }
    }
    ++slot.references;
    slot.last_use = ++use_clock_;
    *as = static_cast<uint32_t>(chosen);
    return BindStatus::kOk;
  }
  // The lowest AS that is present and unallocated.
  for (uint32_t n = 0; n < kMaxAs && chosen < 0; ++n) {
    if (((as_present_ >> n) & 1) != 0 && slots_[n].space == nullptr) chosen = static_cast<int32_t>(n);
  }
  // Otherwise the least recently used AS that no job (and no counter session) holds.
  if (chosen < 0) {
    uint64_t oldest = ~uint64_t{0};
    for (uint32_t n = 0; n < kMaxAs; ++n) {
      const Slot& slot = slots_[n];
      if (((as_present_ >> n) & 1) == 0 || slot.references != 0) continue;
      if (slot.last_use < oldest) {
        oldest = slot.last_use;
        chosen = static_cast<int32_t>(n);
      }
    }
  }
  if (chosen < 0) return BindStatus::kBusy;   // 9.1 step 4: every AS is held
  const uint32_t n = static_cast<uint32_t>(chosen);
  Slot& slot = slots_[n];
  // (The evicted context is simply unbound: the enable sequence starts with FLUSH_MEM, so none of its state survives.)
  slot = Slot{};
  clear_faulty_locked(n);
  if (hardware_.enable(n, space.transtab()) != AsStatus::kOk) [[unlikely]] {
    request_reset();
    return BindStatus::kTimeout;
  }
  slot.space = &space;
  slot.references = 1;
  slot.last_use = ++use_clock_;
  *as = n;
  return BindStatus::kOk;
}

void MaliMidgardMmuManager::release(uint32_t as) {
  kernel::ScopedMutex guard(lock_);
  if (as >= kMaxAs || slots_[as].references == 0) [[unlikely]] return;
  if (--slots_[as].references == 0) slots_[as].unlock_started = false;
}

bool MaliMidgardMmuManager::unbind(MaliMidgardAddressSpace& space) {
  kernel::ScopedMutex guard(lock_);
  const int32_t found = find_locked(space);
  if (found < 0) return true;
  Slot& slot = slots_[found];
  if (slot.references != 0) [[unlikely]] return false;
  const uint32_t as = static_cast<uint32_t>(found);
  if (powered() && (faulty_ & ((1u << as) | (1u << (16 + as)))) == 0) {
    // (A faulty AS is disabled already. A timeout leaves the AS to the pending reset, which leaves it inactive.)
    if (hardware_.disable(as) != AsStatus::kOk) [[unlikely]] request_reset();
  }
  slot = Slot{};
  return true;
}

bool MaliMidgardMmuManager::drain_6367_locked() {
  // Erratum 6367: after a synchronous flush let about 1000 GPU cycles pass so the write buffer drains before memory is reused.
  if (!cycles_) [[unlikely]] return false;
  cycles_->cycle_counter_get();
  const uint64_t start = cycles_->read_cycle_count();
  const uint64_t begun = time_.now_us();
  bool drained = false;
  for (;;) {
    if (cycles_->read_cycle_count() - start >= kErratum6367DrainCycles) {
      drained = true;
      break;
    }
    if (time_.now_us() - begun >= kErratum6367DrainLimitUs) [[unlikely]] break;
    time_.delay_us(kErratum6367DrainStepUs);
  }
  cycles_->cycle_counter_put();
  return drained;
}

bool MaliMidgardMmuManager::flush_locked(uint32_t as, uint64_t va, uint64_t bytes) {
  if (hardware_.flush_range(as, va, bytes) != AsStatus::kOk) [[unlikely]] {
    request_reset();
    return false;
  }
  if (erratum_6367_ && !drain_6367_locked()) [[unlikely]] {
    // The cycle counter did not move for 10 ms: the GPU is not running; a reset recovers it.
    request_reset();
    return false;
  }
  return true;
}

bool MaliMidgardMmuManager::flush(const MaliMidgardAddressSpace& space, uint64_t va, uint64_t bytes) {
  kernel::ScopedMutex guard(lock_);
  const int32_t as = find_locked(space);
  // Not bound, or the GPU is off: nothing to flush (the AS is programmed afresh when it is bound or powered up, 9.4).
  if (as < 0 || !powered()) return true;
  if ((faulty_ & (1u << as)) != 0) return true;   // disabled after a fault: re-enabled (with FLUSH_MEM) before it is used again
  return flush_locked(static_cast<uint32_t>(as), va, bytes);
}

bool MaliMidgardMmuManager::top_half() {
  if (!powered()) return false;   // registers may not answer while suspended; the line may be shared
  const uint32_t status = registers_.read32(reg::kMmuIrqStatus);
  if (status == 0) return false;
  registers_.write32(reg::kMmuIrqMask, 0);
  return true;
}

void MaliMidgardMmuManager::record(const MmuFault& fault) {
  const uint32_t n = __atomic_load_n(&fault_count_, __ATOMIC_ACQUIRE);
  faults_[n % kFaultRecords] = fault;
  __atomic_store_n(&fault_count_, n + 1, __ATOMIC_RELEASE);
}

bool MaliMidgardMmuManager::fault(uint32_t nth_latest, MmuFault* out) {
  kernel::ScopedMutex guard(lock_);
  const uint32_t n = fault_count_;
  if (!out || nth_latest >= n || nth_latest >= kFaultRecords) return false;
  *out = faults_[(n - 1 - nth_latest) % kFaultRecords];
  return true;
}

uint32_t MaliMidgardMmuManager::bottom_half() {
  uint32_t seen = 0;
  kernel::ScopedMutex guard(lock_);
  if (!powered()) return 0;
  uint32_t status = registers_.read32(reg::kMmuIrqRawstat);
  while (status != 0) {
    const uint32_t pending = (status | (status >> 16)) & 0xFFFFu;
    if (pending == 0) [[unlikely]] break;
    const uint32_t as = static_cast<uint32_t>(__builtin_ctz(pending));
    const uint32_t mask = (1u << as) | (1u << (16 + as));
    MmuFault fault;
    fault.as = as;
    if (as < kMaxAs) {
      fault.fault_status = registers_.read32(reg::as_base(as) + reg::kAsFaultstatus);
      fault.address = registers_.read64_split(reg::as_base(as) + reg::kAsFaultaddressLo);
    }
    fault.page_fault = (status & (1u << as)) != 0;
    fault.bus_fault = (status & (1u << (16 + as))) != 0;
    registers_.write32(reg::kMmuIrqClear, mask);
    ++seen;
    MaliMidgardAddressSpace* space = as < kMaxAs ? slots_[as].space : nullptr;
    if (space && fault.page_fault && !fault.bus_fault && exception_is_translation_fault(fault.exception())) {
      // 9.5: grow a heap. The slot is pinned while the lock is dropped (growth allocates and flushes through flush()).
      ++slots_[as].references;
      lock_.unlock();
      const MaliMidgardAddressSpace::GrowStatus grown = space->grow(fault.address);
      lock_.lock();
      --slots_[as].references;
      fault.handled = grown == MaliMidgardAddressSpace::GrowStatus::kGrown || grown == MaliMidgardAddressSpace::GrowStatus::kAlreadyBacked;
      // (kFlushFailed: mapped, a reset is pending already; the access is retried after the reset.)
      fault.handled |= grown == MaliMidgardAddressSpace::GrowStatus::kFlushFailed;
    }
    record(fault);
    if (!fault.handled) {
      // Fatal for the context: the AS is faulty, disabled so its jobs fault out, and the fault is reported.
      __atomic_store_n(&faulty_, faulty_ | mask, __ATOMIC_RELEASE);
      if (space) space->set_faulted(true);
      if (as < kMaxAs) {
        if (erratum_8245_ && fault.bus_fault) {
          // 8245: switching an AS to unmapped needs a GPU reset afterwards; kbase starts the soft reset first, which itself leaves the AS
          // inactive. The device's reset path does it.
          request_reset();
        } else if (hardware_.disable(as) != AsStatus::kOk) [[unlikely]] {
          request_reset();
        }
      }
    }
    status = registers_.read32(reg::kMmuIrqRawstat) & ~faulty_;
  }
  registers_.write32(reg::kMmuIrqMask, ~faulty_);
  return seen;
}

bool MaliMidgardMmuManager::unlock_tick(uint32_t as) {
  if (!erratum_8316_ || as >= kMaxAs) return false;
  kernel::ScopedMutex guard(lock_);
  Slot& slot = slots_[as];
  if (!slot.space || !powered()) return false;
  const uint64_t now = time_.now_us();
  if (slot.unlock_started && now - slot.last_unlock_us < kErratum8316UnlockPeriodUs) return false;
  slot.unlock_started = true;
  slot.last_unlock_us = now;
  if (hardware_.unlock(as) != AsStatus::kOk) [[unlikely]] request_reset();
  return true;
}

void MaliMidgardMmuManager::end_unlock_ticks(uint32_t as) {
  if (as >= kMaxAs) return;
  kernel::ScopedMutex guard(lock_);
  slots_[as].unlock_started = false;
}

}  // namespace hardware::mali_midgard
