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

// One Mali Utgard MMU (GPMMU or PPMMUn; docs/Hardware/Arm/MaliUtgard.md 5.3, 7.6, 9.3, 14 and 15.3): two-level 4 KiB page tables, a TLB, a stall
// state in which DTE_ADDR may be changed, and a page-fault state the MMU stays in until it is reset.
//
//   MaliUtgardMmu mmu(window, time);
//   if (mmu.initialize(space.directory()) != MmuStatus::Ok) ...   // 7.6: hard reset, interrupts, directory, paging on
//   if (mmu.switch_to(other.directory()) != MmuStatus::Ok) ...    // 9.3, before a job of another address space
//   mmu.zap();                                                    // the same space again: ZAP_CACHE alone (vendor driver)
//
// Who serializes what: initialize(), hard_reset(), switch_to(), zap() and recover_fault() are called by the device with its pipe lock held (no job
// starts meanwhile); they busy-poll (100 us). handle_interrupt() is the fast routine of the MMU's (possibly shared) line: registers and atomics only, and
// it touches nothing while the MMU is not armed (its power may be off: a powered-off unit must not be read, 4.2).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardRegisters.hpp"

namespace hardware::mali_utgard {

enum class MmuStatus : uint8_t {
  Ok,
  ResetTimeout,     // DTE_ADDR did not read 0 after HARD_RESET
  EnableTimeout,    // STATUS PAGING_ENABLED did not come on
  StallTimeout,     // STALL_ACTIVE did not come on
  UnstallTimeout,   // STALL_ACTIVE did not go off
  NeedsReset,       // paging is off or a page fault is active: the MMU cannot be stalled, only reset (switch_to() then does nothing)
};
const char* mmu_status_name(MmuStatus status);

// What the fast routine last saw (14): the faulting address, the master (STATUS bits 10:6) and the direction (STATUS bit 5), or a read bus error.
struct MmuFault {
  uint32_t address = 0;
  uint8_t bus_id = 0;
  bool write = false;
  bool page_fault = false;
  bool bus_error = false;
};

class MaliUtgardMmu {
 public:
  static constexpr uint32_t kResetMarker = 0xCAFEBABE;   // written to DTE_ADDR before HARD_RESET, so the poll cannot see a stale 0 (7.6)
  static constexpr uint32_t kInterrupts = reg::kMmuIntPageFault | reg::kMmuIntReadBusError;
  static constexpr uint64_t kPollTimeoutUs = 100, kPollIntervalUs = 1;

  MaliUtgardMmu(driver::IRegisterSpace& mmu, driver::ITimeSource& time) : mmu_(mmu), time_(time) {}

  // 7.6 steps 1-2: the marker, one HARD_RESET, DTE_ADDR reads 0. The fast routine is disarmed first (the reset returns the MMU to its power-on state).
  // A translating MMU is stalled before the marker is written (the vendor's wrapping of 7.6; DTE_ADDR must not change under a running walk, 5.3).
  [[nodiscard]] MmuStatus hard_reset();
  // 7.6: hard_reset(), INT_MASK = PAGE_FAULT | READ_BUS_ERROR, DTE_ADDR = `directory`, ENABLE_PAGING and the wait for PAGING_ENABLED. Arms the fast routine.
  [[nodiscard]] MmuStatus initialize(uint32_t directory);
  // 5.3: ENABLE_STALL and the wait for STALL_ACTIVE set with STALL_NOT_ACTIVE clear. Not issued when paging is off or a page fault is active
  // (NeedsReset), and the wait ends early when one of the two appears (NeedsReset too).
  [[nodiscard]] MmuStatus stall();
  // DISABLE_STALL and the wait for STALL_ACTIVE clear.
  [[nodiscard]] MmuStatus unstall();
  // 9.3: stall, DTE_ADDR = `directory`, ZAP_CACHE, unstall. NeedsReset leaves DTE_ADDR as it was (the caller resets the MMU with initialize()).
  [[nodiscard]] MmuStatus switch_to(uint32_t directory);
  // ZAP_CACHE alone: the TLB after a mapping changed, or before a job of the address space already loaded (vendor driver, 9.3).
  void zap() { mmu_.write32(reg::kMmuCommand, reg::kMmuCommandZapCache); }
  // The vendor's recovery of a faulting MMU (15.3 steps 2-3): DTE_ADDR = the fault-flush directory (a faulting MMU cannot stall), PAGE_FAULT_DONE, so
  // the master's outstanding accesses complete against the dummy page. The MMU must be reset afterwards (initialize()).
  void release_fault(uint32_t flush_directory);

  bool paging_enabled() { return (mmu_.read32(reg::kMmuStatus) & reg::kMmuStatusPagingEnabled) != 0; }
  bool page_fault_active() { return (mmu_.read32(reg::kMmuStatus) & reg::kMmuStatusPageFaultActive) != 0; }
  uint32_t directory() { return mmu_.read32(reg::kMmuDteAddr); }

  // The fast routine (14): INT_STATUS zero (or not armed) = not this MMU's. Otherwise the fault is recorded (PAGE_FAULT_ADDR and STATUS), INT_MASK = 0
  // (no more interrupts until a reset), INT_CLEAR = the status, and true. The MMU stays stalled in the page-fault state until it is reset.
  bool handle_interrupt();
  // Disarms the fast routine and masks the MMU's interrupts (before its power goes off).
  void quiesce();
  bool armed() const { return __atomic_load_n(&armed_, __ATOMIC_ACQUIRE); }
  uint32_t fault_count() const { return __atomic_load_n(&faults_, __ATOMIC_ACQUIRE); }
  MmuFault last_fault() const;

 private:
  driver::IRegisterSpace& mmu_;
  driver::ITimeSource& time_;
  bool armed_ = false;
  uint32_t faults_ = 0;
  // address | bus_id << 32 | write << 37 | page_fault << 38 | bus_error << 39, in one word so that a reader never sees half of a record.
  uint64_t last_fault_ = 0;
};

}  // namespace hardware::mali_utgard
