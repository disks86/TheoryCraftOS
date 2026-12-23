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

// The interrupt registers of docs/Hardware/Intel/Gen4Gen5.md section 14, both schemes:
//
//  - 965 and G4X (14.1, registers of 5.3): IER/IIR/IMR with the render user interrupt (bit 1), the G4X video user interrupt (bit 25) and
//    the master error (bit 15), the error registers EIR/EMR (EMR ~0x12 on the 965, ~0x3A on G4X), the stuck-error toggle through EMR;
//  - Ironlake (14.2, registers of 5.4): GT and DE registers, GTIER bits 0 and 5, the PCU event (DE bit 25) on mobile parts for DRPS,
//    the master enable DEIER bit 31 set last and cleared while the handler runs.
//
// Why not the library's IntelMemInterrupts: its I9xx scheme keeps the user interrupt unmasked from enable() on and knows neither EMR, the
// master error bit nor the display bits that share IIR; its Ironlake scheme leaves DEIER to the family unit. 14.1 and 14.2 need all of
// these in one place, so this unit has its own object (the library's is not used for these chips).
//
// User interrupts start masked; a ring's bit is unmasked while at least one waiter exists (14.1, last paragraph; 14.2 "Enable").
//
// Threads: handle() is the fast routine (register accesses and atomics only, no lock, no wait); reset(), enable(), add_waiter() and
// remove_waiter() run in threads and serialize on one mutex. The EMR copy is shared between the two sides through atomics.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen4Gen5/IntelGen4Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen4 {

using intel_mem::MemStatus;

// The display side of the shared interrupt registers (DisplayLegacy). It is called from the fast routine with the display identity bits
// (965/G4X: the IIR bits of the display; Ironlake: DEIIR without the PCU and GSE bits) before IIR is acknowledged (14.1 step 3), and must
// follow the same rules (register accesses only).
class IIntelGen4DisplayInterrupts {
 public:
  virtual void service(uint32_t identity) = 0;

 protected:
  ~IIntelGen4DisplayInterrupts() = default;
};

// What one run of the handler found.
struct InterruptEvents {
  bool ours = false;               // anything of this device was pending
  bool dead = false;               // the identity register read all-ones
  bool render_user = false;
  bool video_user = false;
  bool pipe_control_notify = false;
  bool error = false;              // 965/G4X master error (IIR bit 15)
  uint32_t eir = 0;                // EIR as first read
  uint32_t stuck = 0;              // EIR bits that stayed set after the write-back (now masked in EMR)
  bool page_table_error = false;   // EIR's page-table bit (bit 4 on the 965, bit 5 on G4X)
  uint32_t pgtbl_er = 0;           // PGTBL_ER, recorded when the page-table bit was set
  uint32_t display = 0;            // display identity bits handed to the display side
  bool pcu_event = false;          // Ironlake DE bit 25 (DRPS, 15.3)
  bool gse_event = false;          // Ironlake DE bit 18
  uint32_t rounds = 0;             // identity reads (IIR holds a second event while the first is pending)
};

class IntelGen4Interrupts {
 public:
  static constexpr uint32_t kAllOnes = 0xFFFFFFFFu;
  static constexpr uint32_t kEmr965 = ~0x12u;   // report page table (4) and memory refresh (1)
  static constexpr uint32_t kEmrG4x = ~0x3Au;   // report 5, 4, 3 and 1
  static constexpr uint32_t kMaxRounds = 4;     // identity reads per handler run

  IntelGen4Interrupts(IntelGen4Mmio& mmio, Group group, bool mobile);
  IntelGen4Interrupts(const IntelGen4Interrupts&) = delete;
  IntelGen4Interrupts& operator=(const IntelGen4Interrupts&) = delete;

  // 14.1 "Reset" / 14.2 "Reset". Also used before a GPU reset and before suspend (everything masked and disabled). Dead if the device
  // answers all-ones.
  [[nodiscard]] MemStatus reset();
  // 14.1 "Enable" / 14.2 "Enable". `display_bits`: the display sources to enable (965/G4X: IER/IIR bits; Ironlake: DE bits), handed to
  // `display` (may be null when there are none). BadArgument when the display bits overlap the render bits, or are given without a
  // display side. Dead if the device answers all-ones.
  [[nodiscard]] MemStatus enable(uint32_t display_bits, IIntelGen4DisplayInterrupts* display);

  // The fast routine (14.1 "Handler" / 14.2 "Handler"). False if nothing of this device was pending (shared INTx line) or it is dead.
  bool handle(InterruptEvents* events);

  // 14.3: a waiter for a request on `engine` exists (the ring's user bit is unmasked while the count is above zero). BadArgument for an
  // engine the group lacks.
  [[nodiscard]] MemStatus add_waiter(Engine engine);
  [[nodiscard]] MemStatus remove_waiter(Engine engine);
  uint32_t waiters(Engine engine) const;

  // 15.3 step 12 / "Disable": DE bit 25 (the PCU event) unmasked in DEIMR while DRPS runs. DEIER has the bit on mobile parts from
  // enable() on (14.2); DEIMR keeps it masked until DRPS unmasks it, and enable() after a reset or resume keeps the choice. Unsupported
  // on anything but Ironlake mobile. Written at once when enabled, else applied by the next enable().
  [[nodiscard]] MemStatus set_pcu_event(bool unmasked);
  bool pcu_event_unmasked() const;

  // 15.1 error clearing: EIR bits that stay set after the clear are ORed into EMR and the master-error identity is acknowledged.
  void mask_stuck_errors(uint32_t stuck);

  // The values the enable step programs (for the tests and the log).
  uint32_t emr_value() const;          // 965/G4X EMR, also used on Ironlake for the 15.1 clearing
  uint32_t user_bit(Engine engine) const;
  uint32_t emr() const { return __atomic_load_n(&emr_, __ATOMIC_ACQUIRE); }
  bool enabled() const { return __atomic_load_n(&enabled_, __ATOMIC_ACQUIRE); }
  bool stale_identity() const { return stale_identity_; }   // IIR was not 0 at enable (14.1 step 2): cleared again

 private:
  bool handle_i9xx(InterruptEvents* events);
  bool handle_ironlake(InterruptEvents* events);
  void write_user_mask();               // under mutex_
  uint32_t de_unmasked() const;         // under mutex_: the DEIMR bits that are open
  uint32_t engine_user_bits() const;    // the user bits of the group's engines
  uint32_t page_table_bit() const { return is_gen4(group_) ? (1u << 4) : (1u << 5); }

  IntelGen4Mmio& mmio_;
  Group group_;
  bool mobile_;
  bool video_;
  IIntelGen4DisplayInterrupts* display_ = nullptr;   // set by enable(), read by the fast routine
  uint32_t display_bits_ = 0;
  uint32_t emr_ = kAllOnes;
  bool enabled_ = false;
  bool stale_identity_ = false;
  bool pcu_unmasked_ = false;          // under mutex_
  mutable kernel::Mutex mutex_;
  uint32_t waiters_[2] = {};
};

}  // namespace hardware::intel_gen4
