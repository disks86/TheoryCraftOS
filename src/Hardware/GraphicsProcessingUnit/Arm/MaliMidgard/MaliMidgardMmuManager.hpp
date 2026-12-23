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

// The address spaces of a Midgard GPU as a shared resource (docs/Hardware/Arm/MaliMidgard.md 9.1, 9.4, 9.5, 14.3 and the MMU errata of 16):
// which context's page table is bound to which AS, the LRU eviction of idle contexts, the "faulty" set of the MMU interrupt, the FLUSH_PT of
// a bound space after its entries changed (this class is the IAddressSpaceFlush the spaces are given), the MMU interrupt's fast routine and
// bottom half with heap growth, and the kbase workarounds 9630, 6367, 8245 and 8316.
//
//   MaliMidgardMmuManager mmu(registers, time);
//   mmu.configure(identity, features.as_present, &cycles);   // after bring-up; set_powered(true) once the L2 is up
//   space.set_flush(&mmu);
//   uint32_t as = 0;
//   if (mmu.acquire(space, &as) != BindStatus::kOk) ...      // before a chain of the context is started; JS_CONFIG gets `as`
//   ... the chain completes ...
//   mmu.release(as);
//
// Locking: one kernel::Mutex (the device's "MMU lock") serializes every AS command sequence and the slot table (6, "Locking"). The fast routine
// (top_half) takes no lock: it reads MMU_IRQ_STATUS and writes MMU_IRQ_MASK only, and an atomic says whether the GPU is powered. The bottom
// half takes the lock for the registers and drops it around heap growth, which allocates and flushes through flush() (which takes it again).
// A space must stay alive while it is bound: unbind() it before destroying it. Lock order: MMU lock, then nothing (no call out under it).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardIdentity.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardMmu.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::mali_midgard {

// The GPU cycle counter as the device shares it (MaliMidgardControl's counted use, under the device's lock). Used by the 6367 drain.
class IMaliMidgardCycleSource {
 public:
  virtual void cycle_counter_get() = 0;
  virtual void cycle_counter_put() = 0;
  virtual uint64_t read_cycle_count() = 0;

 protected:
  constexpr IMaliMidgardCycleSource() = default;
  ~IMaliMidgardCycleSource() = default;
};

enum class BindStatus : uint8_t {
  kOk,
  kBusy,         // every present AS is held by a context with work on it (9.1 step 4: fail rather than wait)
  kTimeout,      // an AS command timed out: the GPU is hung and a full reset is pending
  kPoweredOff,   // the GPU is not powered: nothing can be bound
  kNotReady,     // configure() was not called, or the space has no page table
};
const char* bind_status_name(BindStatus status);

// One MMU fault, as the bottom half read it (14.3).
struct MmuFault {
  uint32_t as = 0;
  uint32_t fault_status = 0;   // AS_FAULTSTATUS: exception type [7:0], access type [9:8], decoder [10], source id [31:16]
  uint64_t address = 0;        // AS_FAULTADDRESS
  bool page_fault = false;     // MMU_IRQ bit as
  bool bus_fault = false;      // MMU_IRQ bit 16 + as
  bool handled = false;        // a heap grew (or the chunk was already backed): the access is retried
  uint8_t exception() const { return static_cast<uint8_t>(fault_status & 0xFF); }
  uint8_t access_type() const { return static_cast<uint8_t>((fault_status >> 8) & 3); }
  uint16_t source_id() const { return static_cast<uint16_t>(fault_status >> 16); }
};

// What the job manager needs of the address-space manager (MaliMidgardMmuManager; a fake in host tests): bind a context's space before a
// chain of it goes to a slot, drop the reference when the chain leaves the slot, and the 8316 UNLOCK ticks of a soft-stopped chain.
class IMaliMidgardAsBinder {
 public:
  [[nodiscard]] virtual BindStatus acquire(MaliMidgardAddressSpace& space, uint32_t* as) = 0;
  virtual void release(uint32_t as) = 0;
  virtual bool unlock_tick(uint32_t as) = 0;
  virtual void end_unlock_ticks(uint32_t as) = 0;

 protected:
  constexpr IMaliMidgardAsBinder() = default;
  ~IMaliMidgardAsBinder() = default;
};

class MaliMidgardMmuManager final : public IAddressSpaceFlush, public IMaliMidgardAsBinder {
 public:
  static constexpr uint32_t kMaxAs = 8;
  static constexpr uint64_t kErratum8316UnlockPeriodUs = 5'000;     // UNLOCK every 5 ms after a soft stop (8316)
  static constexpr uint64_t kErratum8316GranuleBytes = 4 * 4096;    // allocations in multiples of four pages (8316)
  static constexpr uint64_t kErratum6367DrainCycles = 1000;         // GPU cycles for the write buffer to drain after a flush (6367)
  static constexpr uint64_t kErratum6367DrainLimitUs = 10'000, kErratum6367DrainStepUs = 1;
  static constexpr uint32_t kFaultRecords = 8;

  MaliMidgardMmuManager(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time), hardware_(registers, time) {}
  MaliMidgardMmuManager(const MaliMidgardMmuManager&) = delete;
  MaliMidgardMmuManager& operator=(const MaliMidgardMmuManager&) = delete;

  // What the part needs: AS_PRESENT, and the errata of `identity` (9630: UNLOCK twice after flushes; 6367: drain after a flush, through
  // `cycles`, which may be null only on parts without 6367; 8245; 8316). Forgets every binding.
  void configure(const Identity& identity, uint32_t as_present, IMaliMidgardCycleSource* cycles = nullptr);
  // The GPU's power state: commands are issued only while it is powered (9.4: skip FLUSH_PT while off), and the fast routine ignores the line
  // while it is off (4).
  void set_powered(bool powered) { __atomic_store_n(&powered_, powered, __ATOMIC_RELEASE); }
  bool powered() const { return __atomic_load_n(&powered_, __ATOMIC_ACQUIRE); }
  // After a reset or a resume (7, 15.3, 15.5): the reset left every AS inactive and the MMU interrupts cleared; every binding is forgotten,
  // the faulty set emptied and the slots' references dropped. Contexts are rebound on their next acquire().
  void forget_all();

  // 9.1: bind `space` to an AS (reuse its own, the lowest free one, or the least recently used idle one) and take a reference on it, held
  // until release(). A faulty AS is cleared and enabled again first (14.3 step 4). The AS number goes into JS_CONFIG / PRFCNT_CONFIG.
  [[nodiscard]] BindStatus acquire(MaliMidgardAddressSpace& space, uint32_t* as) override;
  void release(uint32_t as) override;
  // The context of `space` goes away: its AS is disabled (when powered) and freed. False while a reference is held (nothing changed).
  [[nodiscard]] bool unbind(MaliMidgardAddressSpace& space);
  // The AS `space` is bound to, or -1.
  int32_t as_of(const MaliMidgardAddressSpace& space);
  uint32_t references(uint32_t as);

  // IAddressSpaceFlush: FLUSH_PT over the range on the space's AS, if it is bound and the GPU powered (with the 9630 UNLOCKs and the 6367
  // drain). False: the command timed out and a full reset is pending.
  [[nodiscard]] bool flush(const MaliMidgardAddressSpace& space, uint64_t va, uint64_t bytes) override;

  // --- The MMU interrupt (14.3).
  // Fast routine: false when the GPU is off or MMU_IRQ_STATUS reads 0 (not ours); otherwise MMU_IRQ_MASK = 0 and true (signal the bottom half).
  bool top_half();
  // Bottom half: handles every pending fault (lowest AS first): heap growth for translation faults in growable buffers, otherwise the AS is
  // marked faulty, its space faulted, and the AS disabled (8245 parts: a reset is requested first instead). Ends with MMU_IRQ_MASK = NOT
  // faulty. Returns the number of faults it saw. Not from interrupt context (growth allocates).
  uint32_t bottom_half();
  uint32_t faulty() const { return __atomic_load_n(&faulty_, __ATOMIC_ACQUIRE); }
  // Set when an AS command timed out or 8245 asks for a reset before a faulting AS is switched to unmapped. The device runs the full reset
  // (15.5) and calls forget_all().
  bool reset_pending() const { return __atomic_load_n(&reset_pending_, __ATOMIC_ACQUIRE); }
  void clear_reset_pending() { __atomic_store_n(&reset_pending_, false, __ATOMIC_RELEASE); }
  // The faults seen so far (the last kFaultRecords).
  uint32_t fault_count() const { return __atomic_load_n(&fault_count_, __ATOMIC_ACQUIRE); }
  [[nodiscard]] bool fault(uint32_t nth_latest, MmuFault* out);

  // --- Erratum 8316: the job manager calls this between a soft stop of a chain on `as` and that chain's completion; it issues AS_COMMAND =
  // UNLOCK on the AS at most every 5 ms (returns whether it did).
  bool unlock_tick(uint32_t as) override;
  // The soft-stopped chain on `as` completed: the next unlock_tick() starts a new period.
  void end_unlock_ticks(uint32_t as) override;
  bool needs_8316() const { return erratum_8316_; }
  uint64_t allocation_granule() const { return erratum_8316_ ? kErratum8316GranuleBytes : MaliMidgardAddressSpace::kPageBytes; }

  MaliMidgardMmuHardware& hardware() { return hardware_; }

 private:
  struct Slot {
    MaliMidgardAddressSpace* space = nullptr;
    uint64_t last_use = 0;
    uint32_t references = 0;
    uint64_t last_unlock_us = 0;
    bool unlock_started = false;
  };
  int32_t find_locked(const MaliMidgardAddressSpace& space) const;
  void clear_faulty_locked(uint32_t as);
  [[nodiscard]] bool flush_locked(uint32_t as, uint64_t va, uint64_t bytes);
  [[nodiscard]] bool drain_6367_locked();
  void record(const MmuFault& fault);
  void request_reset() { __atomic_store_n(&reset_pending_, true, __ATOMIC_RELEASE); }

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  MaliMidgardMmuHardware hardware_;
  kernel::Mutex lock_;
  IMaliMidgardCycleSource* cycles_ = nullptr;
  Slot slots_[kMaxAs];
  MmuFault faults_[kFaultRecords];
  uint64_t use_clock_ = 0;
  uint32_t as_present_ = 0;
  uint32_t faulty_ = 0;
  uint32_t fault_count_ = 0;
  bool powered_ = false;
  bool reset_pending_ = false;
  bool configured_ = false;
  bool erratum_6367_ = false, erratum_8245_ = false, erratum_8316_ = false;
};

}  // namespace hardware::mali_midgard
