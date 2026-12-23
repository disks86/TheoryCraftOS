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

// Interrupts of Gen2/Gen3 (docs/Hardware/Intel/Gen3.md 14.1, 14.2): the disable-and-clear and enable sequences, the user interrupt
// unmasked only while something waits, the software copy of IMR shared with the display code, and the handler order (display sources
// acknowledged first, master error with the stuck-bit EMR sequence, IIR written back, then the user interrupt).
//
// The IIR/IMR/IER/EIR/EMR registers are shared by the render and the display sides on these chips. The display side reaches them only
// through the hooks below, so that IMR has exactly one software copy.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen3 {

// What the display code does in the shared interrupt path (DisplayLegacy.md: pipe status and hotplug).
class IIntelGen3DisplayInterrupts {
 public:
  // 14.1 disable step 1: mask and clear pipe status and hotplug.
  virtual void mask_and_clear() = 0;
  // 14.1 enable step 2: the display bits of IIR to keep unmasked (pipe events, ASLE where an OpRegion exists).
  virtual uint32_t always_unmasked() = 0;
  // 14.2 step 2: acknowledge the display sources of the IIR bits in `iir` (read and write back pipe status and hotplug status) and
  // remember the events for handle().
  virtual void acknowledge(uint32_t iir) = 0;
  // 14.2 step 6.
  virtual void handle() = 0;

 protected:
  constexpr IIntelGen3DisplayInterrupts() = default;
  ~IIntelGen3DisplayInterrupts() = default;
};

// 14.2 step 5: read the sequence number from the status page and complete requests.
class IIntelGen3Completion {
 public:
  virtual void complete() = 0;

 protected:
  constexpr IIntelGen3Completion() = default;
  ~IIntelGen3Completion() = default;
};

struct InterruptReport {
  bool ours = false;          // IIR was not 0
  uint32_t iir = 0;
  bool user = false;          // bit 1: look at the status page
  uint32_t eir = 0;           // master error: the EIR value read
  uint32_t stuck = 0;         // EIR bits that a write did not clear (now added to EMR)
  uint32_t pgtbl_er = 0;      // PGTBL_ER, read with a master error
};

class IntelGen3Interrupts {
 public:
  IntelGen3Interrupts(const Chip& chip, driver::IRegisterSpace& mmio, IIntelGen3DisplayInterrupts* display = nullptr)
      : chip_(chip), mmio_(mmio), display_(display) {}

  // 14.1 disable and clear (before installing the handler, and on shutdown).
  void disable_and_clear();
  // 14.1 enable steps 1 to 3 (after the handler is installed). The user interrupt starts masked.
  void enable();
  // The EMR value enable() writes: everything masked but the refresh timer error and, on chips without FBC page-table noise, the
  // page-table error.
  uint32_t error_mask() const;

  // 14.1 step 4: a waiter starts (the first unmasks IIR bit 1) or ends (the last masks it again).
  void add_waiter();
  void remove_waiter();
  // Display code changing its own IMR bits (`mask`: which bits; `value`: 1 = masked). The user interrupt bit is not the display's.
  void update_display_mask(uint32_t mask, uint32_t value);
  uint32_t imr() const;

  // 14.2 steps 1 to 6 (interrupt context: registers only, no lock), `completion` called for step 5 when the user interrupt is set.
  InterruptReport handle(IIntelGen3Completion* completion = nullptr);

 private:
  void clear_twice(uint32_t offset);
  void write_imr(uint32_t value);

  Chip chip_;
  driver::IRegisterSpace& mmio_;
  IIntelGen3DisplayInterrupts* display_;
  // The software IMR and the waiter count, changed from threads only (waiters, display code, setup); the interrupt routine (handle())
  // does not touch IMR. The mutex keeps each IMR write in the order of the copy it publishes.
  mutable kernel::Mutex mutex_;
  uint32_t imr_ = 0xFFFFFFFFu;
  uint32_t waiters_ = 0;
};

}  // namespace hardware::intel_gen3
