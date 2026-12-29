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

// The GT interrupts of docs/Hardware/Intel/Gen8Broadwell.md section 14 for Broadwell and Cherryview.
//
//  - 14.3 setup: the master off and read back, GT banks 0 to 3 and the PCU bank reset (IMR all-ones, IER 0, IIR all-ones twice with a
//    posting read after each), banks 0, 1 and 3 enabled with 0x0909 per engine field (bank 1 with both halves whether or not VCS1
//    exists), bank 2 left masked until frequency scaling enables its events, the per-engine IMR (base + 0xa8) with the waiter policy
//    (context switch, error and semaphore wait always unmasked, the user interrupt only while someone waits), the master enable last.
//  - 14.4 handling: the GT part (each bank whose master bit is set: IIR read, written back, dispatched; the PCU bank) as the
//    IGtInterrupts the DisplayLegacy unit's display handler calls at its place in the order, and the whole order of 14.4 for Broadwell
//    and for Cherryview (VLV_IER saved and zeroed, VLV_IIR written back, VLV_IER restored) when no display object owns the master
//    register ("standalone": the display failed to start or is not used). In standalone mode setup() also resets the display banks this
//    document names (Broadwell DE pipe A to C, port, misc; Cherryview VLV_IER and VLV_IIR) and leaves them disabled.
//
// Fast routine and deferred half. gt_interrupt() and handle() are the interrupt routine (DriverArchitecture.md 3.11): raw register
// accesses of the interrupt registers (which need no forcewake on either platform: 5.3, 6.2) and atomics, no lock, no wait. What 14.4
// asks for an engine's own registers (the EIR read, EMR = all-ones and the EIR write-back of a command streamer error; EXECLIST_STATUS_HI
// on a semaphore wait) needs forcewake, so the fast routine only masks the event's bit in its bank (the error) or bank 2 (PM events)
// and leaves the rest to take_work(), which runs in a thread. A bank IMR is written by both sides from an atomic shadow: a writer changes
// the shadow, writes the register from it and writes again while the shadow changed meanwhile, so whoever writes last writes the newest
// value.
//
// Threading: setup, teardown, take_work, set_pm_events, pm_events_done and the waiter calls take the object's mutex (one thread side);
// gt_interrupt / handle may run at any time on any CPU.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyInterrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

// What the deferred half found since the last take_work().
struct Gen8InterruptWork {
  uint16_t events[kGen8EngineCount] = {};           // hw::kEngine* bits per engine (user, error, context switch, semaphore wait)
  uint32_t eir[kGen8EngineCount] = {};              // EIR bits 15:0 of an engine that reported a command streamer error
  Gen8EngineMask reset = 0;                         // engines whose EIR held an error: EMR all-ones now, reset them (15.4)
  uint32_t stalled_context[kGen8EngineCount] = {};  // EXECLIST_STATUS_HI of an engine that reported a semaphore wait (a hint)
  Gen8EngineMask stalled = 0;
  uint16_t pm_events = 0;                           // bank 2 events: masked in bank 2 until pm_events_done()
  uint32_t pcu = 0;                                 // PCU IIR bits acknowledged (no PCU event is enabled: counted only)
  [[nodiscard]] bool any() const;
};

class IntelGen8Interrupts final : public intel_display_legacy::IGtInterrupts {
 public:
  IntelGen8Interrupts(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device);
  IntelGen8Interrupts(const IntelGen8Interrupts&) = delete;
  IntelGen8Interrupts& operator=(const IntelGen8Interrupts&) = delete;
  ~IntelGen8Interrupts() = default;

  // 14.3 steps 1 to 6 (step 2's display banks and step 6's master enable only when `standalone`; otherwise the display object's
  // install() resets its banks and sets the master enable). Dead if the master register reads all-ones (nothing else is written then);
  // NoWake / Dead if an engine IMR could not be written (everything is reset again, the master left 0).
  [[nodiscard]] MemStatus setup(bool standalone);
  // Everything off: the master 0 (standalone), every bank reset, every engine IMR all-ones. The waiter counts are kept.
  [[nodiscard]] MemStatus teardown(bool standalone);

  // Who owns GEN8_MASTER_IRQ from now on, while the GT banks stay as setup() left them (14.4). `standalone`: the display object gave
  // the register up (its uninstall wrote 0): the display banks of step 2 are reset and left disabled and the master enable is set, so
  // handle() is the whole handler again. Not standalone: the master is written 0 until the display object's install() sets it.
  // Dead if the master register reads all-ones (nothing written then).
  [[nodiscard]] MemStatus hand_over_master(bool standalone);
  // The GT part of 14.4 step 3 and 4 (the PCU bank), called by the display handler with GEN8_MASTER_IRQ (bit 31 ignored) after it
  // cleared the master enable. True if a GT or PCU source had something.
  bool gt_interrupt(uint32_t master) override;
  // The whole of 14.4 for this platform without a display object (standalone mode). True if the interrupt was this device's.
  bool handle();

  // The deferred half (thread): collects what the fast routine saw and does the register work of 14.4 step 3 that needs forcewake. The
  // error bit of every engine is unmasked in its bank again afterwards. NoWake / Dead if the engine registers could not be reached
  // (the events are still returned; the engines named in `reset` are those whose EIR was read).
  [[nodiscard]] MemStatus take_work(Gen8InterruptWork* work);
  // Polling without an interrupt line: handle() (standalone) or gt_interrupt() with the master value read here, then take_work().
  [[nodiscard]] MemStatus poll(bool standalone, Gen8InterruptWork* work);

  // 14.3 step 4: the PM events (hw::kPm* bits) frequency scaling wants delivered: bank 2 IER = events, IMR = their complement.
  [[nodiscard]] MemStatus set_pm_events(uint16_t events);
  uint16_t pm_events() const { return __atomic_load_n(&pm_enabled_, __ATOMIC_ACQUIRE); }
  // The frequency-scaling worker is done with the events of a take_work(): unmasks them in bank 2 again (14.4 step 3).
  void pm_events_done();

  // 14.3 step 5: a request is waited for on `engine` (the user interrupt is unmasked on the first waiter, masked when none remain).
  // BadArgument for an engine the device lacks; NoWake / Dead if the IMR write failed (the count is not changed then).
  [[nodiscard]] MemStatus add_waiter(Gen8Engine engine);
  [[nodiscard]] MemStatus remove_waiter(Gen8Engine engine);
  uint32_t waiters(Gen8Engine engine) const;
  // After an engine was reset and its execlists enabled again (15.4 step 8, which writes the IMR without the waiter): the engine IMR
  // written again from the waiter count. BadArgument for an engine the device lacks; NoWake / Dead if the write failed.
  [[nodiscard]] MemStatus restore_engine_imr(Gen8Engine engine);

  // The engine IMR value of 14.3 step 5 (RCS waiting 0xfffff6f6, idle 0xfffff6f7; BCS waiting 0xf6f6ffff).
  static uint32_t ring_imr_value(Gen8Engine engine, bool waiting);
  // The IER of GT bank `bank` after setup (14.3 step 3): 0x09090909, 0x09090909, 0 (bank 2), 0x00000909.
  static uint32_t bank_enable(uint32_t bank);
  // Interrupts seen with all-ones (a device that stopped answering) and PCU events acknowledged, for the log.
  uint32_t dead_reads() const { return __atomic_load_n(&dead_reads_, __ATOMIC_RELAXED); }

  Gen8EngineMask engines() const { return engines_; }

 private:
  static constexpr uint32_t kBanks = 4;
  static uint32_t bank_base(uint32_t bank) { return 0x44300 + 0x10 * bank; }

  void reset_bank(uint32_t isr);
  void reset_display_banks();
  void publish_imr(uint32_t bank);
  void mask_bits(uint32_t bank, uint32_t bits);
  void unmask_bits(uint32_t bank, uint32_t bits);
  bool service_banks(uint32_t master);
  [[nodiscard]] MemStatus write_ring_imr(Gen8Engine engine, bool waiting);
  [[nodiscard]] MemStatus change_waiter(Gen8Engine engine, bool add);

  intel_mem::IntelMemUncore& uncore_;
  bool cherryview_;
  Gen8EngineMask engines_;
  // Written by the fast routine (atomics only).
  uint32_t pending_events_[kGen8EngineCount] = {};
  uint32_t pending_pm_ = 0;
  uint32_t pending_pcu_ = 0;
  uint32_t dead_reads_ = 0;
  uint32_t imr_[kBanks] = {0xffffffffu, 0xffffffffu, 0xffffffffu, 0xffffffffu};   // bank IMR shadows
  uint16_t pm_enabled_ = 0;
  // Thread side.
  mutable kernel::Mutex mutex_;
  uint32_t waiters_[kGen8EngineCount] = {};
};

}  // namespace hardware::intel_gen8
