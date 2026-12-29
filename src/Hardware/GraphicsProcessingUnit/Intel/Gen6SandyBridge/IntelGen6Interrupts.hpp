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

// The Sandy Bridge interrupt banks (docs/Hardware/Intel/Gen6SandyBridge.md section 14):
//
//  - reset (14.3): for the display, GT and PM banks IMR = all-ones (read back), IER = 0, IIR = all-ones twice (each read back: a second
//    event can be queued behind the first), and RING_IMR = all-ones but the always-unmasked bits on every engine;
//  - enable (14.3 steps 1 to 4 and the master bit of step 5): GTIIR and PMIIR must read 0 (cleared again if not), GTIMR = all-ones,
//    GTIER = the user interrupts of the engines present (bits 0, 12, 22), PMIMR = all-ones, PMIER = 0, then DEIER bit 31;
//  - the two-level masking of 14.2: while someone waits on an engine, RING_IMR unmasks its user interrupt (read back) and then GTIMR does
//    (a cached copy written and read back); the last waiter masks GTIMR first, then RING_IMR;
//  - the handler of 14.4 as a fast routine with no lock and no wait: DEIER master off, GTIIR acknowledged, the display bank (the display
//    unit's handler when one is attached, otherwise DEIIR acknowledged and reported), PMIIR acknowledged with the frequency events masked
//    in PMIMR until the RPS thread has run (15.2), DEIER restored; split_gt_events() dispatches the GT bits to the three engines;
//  - the PM event enables of 15.2 (enable step 4, disable) for the RPS code.
//
// Optional (14.4, last paragraph): `error_interrupts` also enables the command-streamer error bits (3, 15, 25) and keeps them unmasked in
// GTIMR and RING_IMR, so that the error capture runs when the error is latched instead of at hang time. Linux leaves them off; so does the
// default.
//
// Threading: the waiter counts, GTIMR's copy and the PM enables take the mutex; the fast routine touches only PMIMR's copy, with atomics.
// A thread that unmasks PM events while the fast routine masks them may write PMIMR with the events open again: that costs at most one
// more interrupt, which masks them again (the fast routine runs with DEIER's master bit off, so it is never re-entered).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen6 {

// Bits of the GT bank (14.1); also the bit numbers of each engine's RING_IMR.
namespace gt_irq {
inline constexpr uint32_t kRenderUser = 1u << 0, kRenderDebug = 1u << 1, kRenderSync = 1u << 2, kRenderError = 1u << 3;
inline constexpr uint32_t kRenderPipeControlNotify = 1u << 4, kRenderContextSwitch = 1u << 8;
inline constexpr uint32_t kVideoUser = 1u << 12, kVideoError = 1u << 15;
inline constexpr uint32_t kBlitterUser = 1u << 22, kBlitterError = 1u << 25, kBlitterFlushNotify = 1u << 26;
}  // namespace gt_irq

// An engine's events after split_gt_events() (shifted down to the engine's own field, 14.4 step 2).
namespace engine_irq {
inline constexpr uint16_t kUser = 1u << 0, kDebug = 1u << 1, kSync = 1u << 2, kError = 1u << 3, kNotify = 1u << 4;
inline constexpr uint16_t kContextSwitch = 1u << 8;
}  // namespace engine_irq

// Bits of the PM bank and GEN6_PMINTRMSK (14.1).
namespace pm_irq {
inline constexpr uint32_t kDownEiExpired = 1u << 1, kUpEiExpired = 1u << 2, kDownThreshold = 1u << 4, kUpThreshold = 1u << 5;
inline constexpr uint32_t kDownTimeout = 1u << 6, kThermal = 1u << 24, kMailbox = 1u << 25;
inline constexpr uint32_t kFrequencyEvents = kDownEiExpired | kUpEiExpired | kDownThreshold | kUpThreshold | kDownTimeout;
}  // namespace pm_irq

inline constexpr uint32_t kDeMasterEnable = 1u << 31;   // DEIER bit 31: all three banks

// The display side's part of the handler (14.4 step 3): reads, acknowledges and handles DEIIR (and the PCH behind it) itself. Called
// from the fast routine: no lock, no wait. Returns whether the display bank had an event (the interrupt was the display's).
class IIntelGen6DisplayInterrupt {
 public:
  virtual bool display_interrupt() = 0;

 protected:
  ~IIntelGen6DisplayInterrupt() = default;
};

struct InterruptOptions {
  bool render = true, video = true, blitter = true;   // the engines in use (the blitter is off on revisions below 8, section 16)
  bool error_interrupts = false;                      // see the header comment
};

// What one run of the fast routine found and acknowledged.
struct InterruptSnapshot {
  uint32_t gt = 0;      // GTIIR as acknowledged
  uint32_t de = 0;      // DEIIR as acknowledged (0 when a display handler is attached: it handled the bank)
  uint32_t pm = 0;      // PMIIR as acknowledged
  bool display = false; // the attached display handler reported an event of its bank
  bool dead = false;    // DEIER read all-ones: the device is gone (nothing was written)
  bool pending() const { return ((gt | de | pm) != 0) | display; }
};

struct EngineInterrupts {
  uint16_t events[kEngineCount] = {};   // engine_irq bits, indexed by Engine
};

// 14.4 step 2: bits 0 to 11 to the render engine, 12 to 21 (shifted down by 12) to the video engine, 22 and up (by 22) to the blitter.
EngineInterrupts split_gt_events(uint32_t gt);
// The GT bank's user-interrupt and error bit of an engine.
uint32_t gt_user_bit(Engine engine);
uint32_t gt_error_bit(Engine engine);

class IntelGen6Interrupts {
 public:
  IntelGen6Interrupts(intel_mem::IntelMemUncore& uncore, const InterruptOptions& options);
  IntelGen6Interrupts(const IntelGen6Interrupts&) = delete;
  IntelGen6Interrupts& operator=(const IntelGen6Interrupts&) = delete;

  // 14.3 reset of the three banks and RING_IMR. Dead on all-ones (nothing else written), NoWake if RING_IMR could not be written. Waiter
  // counts are forgotten (the masks they opened are closed).
  [[nodiscard]] intel_mem::MemStatus reset();
  // 14.3 steps 1 to 4, then DEIER bit 31 (read-modify-write: the display's enables are kept). Invalid if GTIIR or PMIIR still holds bits
  // after being cleared again (stuck_bits() names them; nothing enabled then); Dead on all-ones.
  [[nodiscard]] intel_mem::MemStatus enable();
  // DEIER bit 31 alone (read-modify-write).
  [[nodiscard]] intel_mem::MemStatus set_master(bool on);
  uint32_t stuck_bits() const { return stuck_; }

  // 14.2. BadArgument for an engine not in use; the remove without an add as well.
  [[nodiscard]] intel_mem::MemStatus add_waiter(Engine engine);
  [[nodiscard]] intel_mem::MemStatus remove_waiter(Engine engine);
  uint32_t waiters(Engine engine) const;

  // 15.2 enable step 4: the events written to PMIIR twice, PMIMR &= ~events, PMIER |= events. Only pm_irq::kFrequencyEvents (BadArgument
  // otherwise).
  [[nodiscard]] intel_mem::MemStatus enable_pm_events(uint32_t events);
  // 15.2 disable: PMIMR |= events, PMIER &= ~events, the events written to PMIIR twice.
  [[nodiscard]] intel_mem::MemStatus disable_pm_events(uint32_t events);
  // After the RPS thread handled the events the fast routine masked: PMIMR back to the enabled set.
  void pm_events_done();
  uint32_t pm_enabled() const;

  // The interrupt routine (14.4): no lock, no wait, raw register accesses only. True if anything was pending.
  bool fast_routine(InterruptSnapshot* snapshot);
  // Attach the display side (null: the routine acknowledges DEIIR itself and reports it in the snapshot).
  void attach_display(IIntelGen6DisplayInterrupt* display) { __atomic_store_n(&display_, display, __ATOMIC_RELEASE); }

  const InterruptOptions& options() const { return options_; }
  bool in_use(Engine engine) const;
  // What GTIER gets (14.3 step 3, plus the error bits when they are wanted).
  uint32_t gt_enable_bits() const;
  // The bits RING_IMR keeps unmasked whatever the waiters (the error bit with error_interrupts, nothing otherwise).
  uint32_t ring_always_unmasked(Engine engine) const;

 private:
  [[nodiscard]] intel_mem::MemStatus reset_bank(uint32_t isr_offset);
  [[nodiscard]] intel_mem::MemStatus clear_iir(uint32_t iir, uint32_t* left);
  [[nodiscard]] intel_mem::MemStatus write_ring_imr(Engine engine, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus write_gtimr(uint32_t value);

  intel_mem::IntelMemUncore& uncore_;
  InterruptOptions options_;
  mutable kernel::Mutex mutex_;
  uint32_t waiters_[kEngineCount] = {};
  uint32_t gtimr_ = 0xFFFFFFFFu;    // what GTIMR holds (mutex)
  uint32_t pmier_ = 0;              // the frequency events enabled (mutex)
  uint32_t pmimr_ = 0xFFFFFFFFu;    // what PMIMR holds (atomics: also the fast routine's)
  uint32_t stuck_ = 0;
  IIntelGen6DisplayInterrupt* display_ = nullptr;
};

}  // namespace hardware::intel_gen6
