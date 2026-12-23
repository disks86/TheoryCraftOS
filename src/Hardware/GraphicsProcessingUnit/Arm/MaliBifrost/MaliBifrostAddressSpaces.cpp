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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostAddressSpaces.hpp"

namespace hardware::mali_bifrost {

namespace {
// Rounds of RAWSTAT re-reads in one service_faults() call; what is still pending then raises the line again once the mask is restored.
constexpr uint32_t kMaxFaultRounds = 64;
}  // namespace

void MaliBifrostAddressSpaces::reset() {
  forget_all();
  registers_.write32(reg::kMmuIntClear, 0xFFFFFFFFu);
  registers_.write32(reg::kMmuIntMask, 0xFFFFFFFFu);
}

void MaliBifrostAddressSpaces::forget_all() {
  for (Slot& slot : slots_) {
    if (slot.vm) slot.vm->bound_as = -1;
    slot = Slot();
  }
  faulty_ = 0;
}

BindStatus MaliBifrostAddressSpaces::bind(MaliBifrostVm& vm, uint32_t* as) {
  if (vm.bound_as >= 0) {
    const uint32_t n = static_cast<uint32_t>(vm.bound_as);
    Slot& slot = slots_[n];
    ++slot.references;
    slot.last_used = ++clock_;
    if (faulty_ & (1u << n)) {
      // Disabled by a fatal fault: clear its interrupt bits, unmask every address space that is not still faulty, and enable it again.
      clear_pending(n);
      faulty_ &= ~(1u << n);
      registers_.write32(reg::kMmuIntMask, interrupt_mask());
      if (mmu_.enable(n, vm.setup()) != MmuStatus::Ok) [[unlikely]] {
        --slot.references;
        return BindStatus::Hung;
      }
    }
    *as = n;
    return BindStatus::Ok;
  }
  // The lowest free address space AS_PRESENT allows, else the least recently used one nobody references.
  int32_t chosen = -1;
  for (uint32_t n = 0; n < kMaxAddressSpaces && chosen < 0; ++n)
    if ((present_ & (1u << n)) && !slots_[n].vm) chosen = static_cast<int32_t>(n);
  if (chosen < 0) {
    uint64_t oldest = UINT64_MAX;
    for (uint32_t n = 0; n < kMaxAddressSpaces; ++n) {
      const Slot& slot = slots_[n];
      if ((present_ & (1u << n)) && slot.references == 0 && slot.last_used < oldest) {
        oldest = slot.last_used;
        chosen = static_cast<int32_t>(n);
      }
    }
  }
  if (chosen < 0) [[unlikely]] return BindStatus::NoAddressSpace;
  const uint32_t n = static_cast<uint32_t>(chosen);
  Slot& slot = slots_[n];
  if (slot.vm) slot.vm->bound_as = -1;   // stolen: that context gets an address space again with its next job
  slot = Slot();
  if (faulty_ & (1u << n)) {
    clear_pending(n);
    faulty_ &= ~(1u << n);
    registers_.write32(reg::kMmuIntMask, interrupt_mask());
  }
  if (mmu_.enable(n, vm.setup()) != MmuStatus::Ok) [[unlikely]] return BindStatus::Hung;
  slot.vm = &vm;
  slot.references = 1;
  slot.last_used = ++clock_;
  vm.bound_as = chosen;
  *as = n;
  return BindStatus::Ok;
}

void MaliBifrostAddressSpaces::put(uint32_t as) {
  if (as < kMaxAddressSpaces && slots_[as].references > 0) --slots_[as].references;
}

MmuStatus MaliBifrostAddressSpaces::flush(MaliBifrostVm& vm, VmRange range, bool powered) {
  if (range.empty() || vm.bound_as < 0 || !powered) return MmuStatus::Ok;
  const uint32_t n = static_cast<uint32_t>(vm.bound_as);
  clear_pending(n);
  return mmu_.flush_range(n, range.start, range.bytes, reg::kAsCommandFlushPt);
}

MmuStatus MaliBifrostAddressSpaces::release(MaliBifrostVm& vm, bool powered) {
  if (vm.bound_as < 0) return MmuStatus::Ok;
  const uint32_t n = static_cast<uint32_t>(vm.bound_as);
  MmuStatus status = MmuStatus::Ok;
  if (powered) status = mmu_.disable(n);
  slots_[n] = Slot();
  if (faulty_ & (1u << n)) {
    faulty_ &= ~(1u << n);
    if (powered) {
      clear_pending(n);
      registers_.write32(reg::kMmuIntMask, interrupt_mask());
    }
  }
  vm.bound_as = -1;
  return status;
}

bool MaliBifrostAddressSpaces::handle_interrupt() {
  if (__atomic_load_n(&quiet_, __ATOMIC_ACQUIRE)) return false;
  const uint32_t status = registers_.read32(reg::kMmuIntStat);
  if (status == 0 || status == 0xFFFFFFFFu) return false;
  registers_.write32(reg::kMmuIntMask, 0);
  return true;
}

FaultSummary MaliBifrostAddressSpaces::service_faults(bool powered) {
  FaultSummary summary;
  if (!powered) return summary;
  for (uint32_t round = 0; round < kMaxFaultRounds; ++round) {
    const uint32_t raw = registers_.read32(reg::kMmuIntRawstat);
    if (raw == 0xFFFFFFFFu) [[unlikely]] break;   // (the window reads all ones: the GPU is gone; the device's reset path finds out)
    uint32_t status = raw & ~(faulty_ | faulty_ << 16);
    if (status == 0) break;
    while (status != 0) {
      const uint32_t n = static_cast<uint32_t>(__builtin_ctz(status | status >> 16));
      const MaliBifrostMmuHw::Fault fault = mmu_.read_fault(n);
      const bool bus_error = (status & (1u << (n + 16))) != 0;
      clear_pending(n);
      status &= ~((1u << n) | (1u << (n + 16)));
      summary.last_status = fault.status;
      summary.last_address = fault.address;
      summary.last_as = n;
      summary.bus_errors += bus_error;
      MaliBifrostVm* vm = slots_[n].vm;
      if (!bus_error && fault.translation() && vm) {
        VmRange changed;
        const MaliBifrostVm::Grow grow = vm->grow_heap(fault.address, &changed);
        if (grow == MaliBifrostVm::Grow::Grown) {
          ++summary.heap_growths;
          if (mmu_.flush_range(n, changed.start, changed.bytes, reg::kAsCommandFlushPt) != MmuStatus::Ok) [[unlikely]] summary.hung = true;
          continue;
        }
        if (grow == MaliBifrostVm::Grow::AlreadyBacked) {
          ++summary.already_backed;
          continue;
        }
      }
      // Fatal (section 9 step 3): the address space is disabled and stays masked until a new job binds it again; the job sees the fault and fails.
      faulty_ |= 1u << n;
      ++summary.fatal;
      summary.fatal_mask |= 1u << n;
      if (vm) {
        ++vm->fatal_faults;
        vm->last_fault_status = fault.status;
        vm->last_fault_address = fault.address;
      }
      if (mmu_.disable(n) != MmuStatus::Ok) [[unlikely]] summary.hung = true;
    }
  }
  registers_.write32(reg::kMmuIntMask, interrupt_mask());
  return summary;
}

}  // namespace hardware::mali_bifrost
