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

// The Gen11 interrupt tree (docs/Hardware/Intel/Gen11IceLake.md section 14) around intel_mem's GT part (IntelMemInterrupts: the class
// enables, the instance masks, the DW / selector / identity handshake):
//
//  - reset (14.2): the GT tree through intel_mem (master 0, enables 0, masks all-ones, stale identities drained), then PMINTRMSK all-ones,
//    the GU_MISC and PCU quadruples (IMR all-ones, IER 0, IIR all-ones twice) and the display interrupt control off;
//  - enable (14.2): GU_MISC bit 27 when the ACPI OpRegion is used, then the engine enables and masks of execlist submission through
//    intel_mem with the master enable last, and every present engine's user interrupt kept unmasked for good (14.2 step 3);
//  - the handler (14.3), split as the contract asks: on_interrupt() is the fast routine (master written 0 and read; "not ours" restores it),
//    service() the thread half (GT banks through intel_mem, GU_MISC and PCU IIRs written back, the display bit handed on), finish() sets the
//    master again once the display unit has run;
//  - dispatch (14.3 step 6): class 0-3 events to the unit's engine, class 4 instance 0 to the GuC, instance 1 to the frequency logic;
//  - with the display unit attached (set_display_owned(true), checklist M): DISPLAY_INT_CTL and the GU_MISC quadruple are the display
//    unit's (its interrupt reset and postinstall, 12.8): reset() and enable() leave them alone, service() leaves GU_MISC's IIR to the
//    display's routine and reports its master bit as a display event, and defer() takes back the GT bits that routine finds.
//
// Threading: on_interrupt() touches registers and one atomic only. service() and finish() run in one thread (the deferred work or a
// polling loop), never at the same time as reset() or enable().
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemInterrupts.hpp"

namespace hardware::intel_icl {

inline constexpr uint32_t kMasterIrq = 0x190010;
inline constexpr uint32_t kMasterEnable = 1u << 31, kMasterPcu = 1u << 30, kMasterGuMisc = 1u << 29, kMasterDisplay = 1u << 16;
inline constexpr uint32_t kMasterDw0 = 1u << 0, kMasterDw1 = 1u << 1;
inline constexpr uint32_t kMasterSources = kMasterPcu | kMasterGuMisc | kMasterDisplay | kMasterDw0 | kMasterDw1;
inline constexpr uint32_t kPmIntrMsk = 0xA168;
inline constexpr uint32_t kGuMiscIsr = 0x444F0, kGuMiscImr = 0x444F4, kGuMiscIir = 0x444F8, kGuMiscIer = 0x444FC;
inline constexpr uint32_t kGuMiscGse = 1u << 27;   // ACPI OpRegion event
inline constexpr uint32_t kPcuIsr = 0x444E0, kPcuImr = 0x444E4, kPcuIir = 0x444E8, kPcuIer = 0x444EC;
inline constexpr uint32_t kDisplayIntCtl = 0x44200;
// 14.2 step 1: the engine events of execlist submission.
inline constexpr uint16_t kEngineIrqs = intel_mem::kEventUser | intel_mem::kEventError | intel_mem::kEventContextSwitch |
                                        intel_mem::kEventSemaphoreWait;
static_assert(kEngineIrqs == 0x0909, "14.2 enable step 1");

// What one service() found.
struct IclInterruptEvents {
  uint16_t engine[kIclEngineCount] = {};   // kEvent* bits per IclEngine
  uint16_t guc = 0;                        // class 4 instance 0 (GuC-to-host: bit 15)
  uint16_t pm = 0;                         // class 4 instance 1 (kPm* frequency events)
  uint32_t gu_misc = 0;                    // GU_MISC IIR as read (bit 27: OpRegion)
  uint32_t pcu = 0;                        // PCU IIR as read
  bool display = false;                    // master bit 16 (and bit 29 when the display owns GU_MISC): the display unit's handler must
                                           // run before finish()
  uint32_t lost = 0;                       // identities that never became valid, events of unknown engines
  bool any() const;
};

// The unit's engine for an identity's class and instance (Ice Lake VCS2 is video instance 2). False for one the family does not have.
[[nodiscard]] bool engine_of(intel_mem::EngineClass engine_class, uint32_t instance, IclEngine* out);
// The intel_mem engine set of a topology.
intel_mem::EngineSet engine_set(const IclTopology& topology);

class IntelIclInterrupts {
 public:
  IntelIclInterrupts(intel_mem::IntelMemUncore& uncore, const IclTopology& topology);
  IntelIclInterrupts(const IntelIclInterrupts&) = delete;
  IntelIclInterrupts& operator=(const IntelIclInterrupts&) = delete;

  // 14.2 reset. Dead if the device does not answer; NoWake if PMINTRMSK's well cannot be woken.
  [[nodiscard]] intel_mem::MemStatus reset();
  // 14.2 enable. `opregion`: GU_MISC bit 27 is enabled and unmasked.
  [[nodiscard]] intel_mem::MemStatus enable(bool opregion);

  // 14.3 steps 1 (fast routine): true when something of this device is pending (the master is left disabled and the value kept for
  // service()); false when not ours (the master enabled again) or the device reads all-ones (left as it is).
  [[nodiscard]] bool on_interrupt();
  // 14.3 steps 2, 4 and 6 for what on_interrupt() kept. Dead if the device stopped answering.
  [[nodiscard]] intel_mem::MemStatus service(IclInterruptEvents* out);
  // 14.3 step 5: the master enabled again.
  void finish();
  // Polling (no interrupt line): the fast routine, the service and finish() in one call; `*events` empty when nothing was pending (a
  // display event is reported for the caller to hand to the display unit afterwards). Dead when the master reads all-ones.
  [[nodiscard]] intel_mem::MemStatus poll(IclInterruptEvents* events);

  // The display unit owns DISPLAY_INT_CTL and GU_MISC from now on (true) or no longer (false). Set from the thread side only, never while
  // service() runs.
  void set_display_owned(bool owned) { __atomic_store_n(&display_owned_, owned, __ATOMIC_RELEASE); }
  bool display_owned() const { return __atomic_load_n(&display_owned_, __ATOMIC_ACQUIRE); }
  // The GT bits (DW0, DW1, PCU) of a master value somebody else read (the display's routine, which owns the master while it runs): kept
  // for the next service(). Registers untouched; safe from any context.
  void defer(uint32_t master);

  intel_mem::IntelMemInterrupts& gt() { return gt_; }

 private:
  intel_mem::IntelMemUncore& uncore_;
  IclTopology topology_;
  intel_mem::IntelMemInterrupts gt_;
  uint32_t pending_ = 0;     // master bits seen by on_interrupt(), taken by service() (atomic)
  bool dead_ = false;        // on_interrupt() read all-ones (atomic)
  bool waiters_added_ = false;
  bool display_owned_ = false;   // atomic
};

}  // namespace hardware::intel_icl
