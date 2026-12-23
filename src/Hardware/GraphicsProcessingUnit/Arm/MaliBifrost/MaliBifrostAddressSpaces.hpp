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

// The hardware address spaces of a Bifrost GPU and the contexts bound to them (docs/Hardware/Arm/MaliBifrost.md sections 9 "Address spaces", "MMU
// command sequence", "Growable heap" and 14 "MMU"): binding on demand with least-recently-used stealing, the flush after a mapping change, the "mmu"
// interrupt line, and the fault handler that grows heaps or disables the address space.
//
//   uint32_t as = 0;
//   if (spaces.bind(vm, &as) != BindStatus::Ok) ...        // a job of `vm` is about to run: JS_CONFIG gets `as`
//   ... the job ends ...
//   spaces.put(as);
//   if (spaces.flush(vm, changed) != MmuStatus::Ok) ...   // after vm.create_buffer / destroy_buffer / grow_heap: the MMU hung, reset the GPU
//
// Who serializes what: everything except handle_interrupt() runs under the device's lock (the MMU lock of section 6 "Locking"). handle_interrupt() is the
// fast routine of the "mmu" line: it reads MMU_INT_STAT, masks the line and leaves the rest to service_faults() in the device's deferred work.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostMmu.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostVm.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kMaxAddressSpaces = reg::kAddressSpaceCount;   // 16

enum class BindStatus : uint8_t {
  Ok,
  NoAddressSpace,   // every address space present is referenced (cannot happen with the driver's limits: at most two chains per slot)
  Hung,             // an MMU command did not finish: reset the GPU
};

// What service_faults() did, for the device's statistics and its reaction.
struct FaultSummary {
  uint32_t heap_growths = 0;
  uint32_t already_backed = 0;
  uint32_t fatal = 0;                 // address spaces disabled
  uint32_t bus_errors = 0;
  uint32_t fatal_mask = 0;            // the address spaces disabled by this call
  bool hung = false;                  // an MMU command timed out: reset the GPU
  uint32_t last_status = 0;
  uint64_t last_address = 0;
  uint32_t last_as = 0;
};

class MaliBifrostAddressSpaces {
 public:
  MaliBifrostAddressSpaces(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), mmu_(registers, time) {}
  MaliBifrostAddressSpaces(const MaliBifrostAddressSpaces&) = delete;
  MaliBifrostAddressSpaces& operator=(const MaliBifrostAddressSpaces&) = delete;

  // AS_PRESENT of the GPU.
  void configure(uint32_t as_present) { present_ = as_present & ((uint64_t{1} << kMaxAddressSpaces) - 1); }
  uint32_t present() const { return present_; }

  // Section 7 step 12 and after every reset: MMU_INT_CLEAR = MMU_INT_MASK = all ones; every binding and fault mark forgotten.
  void reset();
  // Forgets the bindings without touching the hardware (the GPU is off: its address spaces are lost with it).
  void forget_all();

  // Section 9 "Address spaces" steps 1 to 3: the context's address space with one more reference.
  [[nodiscard]] BindStatus bind(MaliBifrostVm& vm, uint32_t* as);
  void put(uint32_t as);
  uint32_t references(uint32_t as) const { return as < kMaxAddressSpaces ? slots_[as].references : 0; }
  MaliBifrostVm* bound(uint32_t as) const { return as < kMaxAddressSpaces ? slots_[as].vm : nullptr; }
  uint32_t faulty() const { return faulty_; }

  // LOCK + FLUSH_PT over `range` if the context owns an address space and the GPU is powered (`powered`); else nothing (it gets a full flush when it is
  // enabled again). The address space's pending MMU interrupt bits are cleared first (section 9: the flush restarts stalled transactions).
  [[nodiscard]] MmuStatus flush(MaliBifrostVm& vm, VmRange range, bool powered);
  // The context goes away: its address space (references must be 0) is disabled and freed.
  [[nodiscard]] MmuStatus release(MaliBifrostVm& vm, bool powered);

  // --- The "mmu" line.
  // The fast part: true if MMU_INT_STAT had a cause (the line is then masked until service_faults() has run); false when quiet, when nothing is pending
  // (the line is shared) or when the window reads all ones (the GPU is off or gone).
  bool handle_interrupt();
  void set_quiet(bool quiet) { __atomic_store_n(&quiet_, quiet, __ATOMIC_RELEASE); }
  // Masks the line (runtime suspend, reset).
  void mask_interrupts() { registers_.write32(reg::kMmuIntMask, 0); }
  // The thread half (section 14 "MMU"): every pending fault, lowest address space first, heap growth or disable, until RAWSTAT shows none that is not
  // already faulty; then MMU_INT_MASK = all bits but the faulty address spaces'.
  [[nodiscard]] FaultSummary service_faults(bool powered);

  MaliBifrostMmuHw& hardware() { return mmu_; }

 private:
  struct Slot {
    MaliBifrostVm* vm = nullptr;
    uint32_t references = 0;
    uint64_t last_used = 0;
  };
  uint32_t interrupt_mask() const { return ~(faulty_ | faulty_ << 16); }
  void clear_pending(uint32_t as) { registers_.write32(reg::kMmuIntClear, (1u << as) | (1u << (as + 16))); }

  driver::IRegisterSpace& registers_;
  MaliBifrostMmuHw mmu_;
  Slot slots_[kMaxAddressSpaces];
  uint32_t present_ = 0;
  uint32_t faulty_ = 0;
  uint64_t clock_ = 0;
  bool quiet_ = true;
};

}  // namespace hardware::mali_bifrost
