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

// The interrupt path of the driver instance (docs/Hardware/Nvidia/TuringAndLater.md section 14.1, DriverArchitecture.md 3.11): the fast
// routine on the function's message line, the deferred work that runs the thread half, and the polling fallback where no line can be
// attached (RISC-V, LoongArch, no message line left, MSI refused) or no thread can be started (before the scheduler, KernelStubs tests).
//
// Parts of the driver register the vectors they own (a fault buffer, a runlist, a fence's non-stall vector) with two routines: `fast`
// runs in interrupt context from the vector tree walk of 14.1 (NvTuringInterrupt's nv_turing_service_vectors), clears the unit's own
// status and answers whether it knew the vector; `work` (optional) runs afterwards in the deferred thread, once per batch of interrupts
// of that vector. A vector nobody registered is disabled by the walk.
//
// Turing without GSP-RM has a second tree (14.1): the PMC stall tree (0x000100, enables 0x000160 / 0x000180), which reports unit-level
// sources by bit (the FIFO at bit 8, 5.1). use_pmc() switches its walk on; add_pmc() registers a routine for one bit, which then runs
// exactly like a vector's (the fast routine clears the unit's own status, the PMC bit reflects it; `vector` is the bit number). A
// pending PMC bit nobody registered is disabled in the PMC tree.
//
// Threading: add() and remove() come from threads (not from a routine) and are serialized by the caller. The fast routine takes no lock:
// the slots are published with atomics, and remove() waits until no fast routine and no work run is still inside, so the context may be
// destroyed after it returns. Two walks of the tree never run at once (a flag; the second one leaves the work to the first).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/InterruptLines.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/TuringAndLater/NvTuringInterrupt.hpp"
#include "Utility/CacheLine.hpp"

namespace hardware::nv_turing {

// Where the device's interrupt message goes, so the interrupt path can be tested without a PCI bus (NvTuringPciMsi is the real one).
class INvTuringMessageTarget {
 public:
  // Programs the message for `vector` and enables it. False: the message could not be switched on (the instance then polls).
  [[nodiscard]] virtual bool program_message(uint32_t vector) = 0;
  virtual void clear_message() = 0;

 protected:
  constexpr INvTuringMessageTarget() = default;
  ~INvTuringMessageTarget() = default;
};

using NvTuringVectorRoutine = bool (*)(void* context, uint32_t vector);   // interrupt context: registers and atomics only
using NvTuringVectorWork = void (*)(void* context, uint32_t vector);      // the deferred thread (or the poll loop)

enum class NvTuringDelivery : uint8_t { Stopped, Message, Polled };

class NvTuringIrq final : private INvTuringVectorHandler, private INvTuringPmcHandler {
 public:
  explicit NvTuringIrq(driver::IRegisterSpace& bar0) : bar0_(bar0) {}
  ~NvTuringIrq() { stop(); }
  NvTuringIrq(const NvTuringIrq&) = delete;
  NvTuringIrq& operator=(const NvTuringIrq&) = delete;

  // Starts the deferred work, attaches a message line when `lines` and `target` are given and both take it (the line is attached before
  // the message is programmed, so nothing the device sends is lost), and arms the tree (14.1: 0xf to 0xb81608). Message or Polled.
  // `kept`, when given, holds the message line across starts: IInterruptLines has no way to give a line back, so an owner that stops
  // and starts again (suspend and resume) passes the same `kept` and the line allocated the first time is reused, not a new one.
  NvTuringDelivery start(driver::IInterruptLines* lines, INvTuringMessageTarget* target, const char* name,
                         Optional<driver::IInterruptLines::MessageLine>* kept = nullptr);
  // Disables every registered vector, disarms the tree, clears the message, detaches the line and stops the deferred work.
  void stop();

  // Registers `vector` and enables it in its leaf. False for a vector above 255, one already registered, a missing `fast` or a stopped
  // path.
  [[nodiscard]] bool add(uint32_t vector, NvTuringVectorRoutine fast, NvTuringVectorWork work, void* context);
  // Disables the vector and returns once no routine of it is running. Must not be called from a routine.
  void remove(uint32_t vector);

  // 14.1: walk the PMC stall tree of `chip` too (TU10x and TU11x without GSP-RM). False on another chip or a stopped path. Stays on
  // until stop().
  [[nodiscard]] bool use_pmc(const NvTuringChip& chip);
  bool pmc_used() const { return __atomic_load_n(&pmc_, __ATOMIC_ACQUIRE) != 0; }
  // Registers PMC stall bit `bit` (0 to 31) and enables it in the PMC tree (0x000160). False without use_pmc(), for a bit above 31, one
  // already registered or a missing `fast`.
  [[nodiscard]] bool add_pmc(uint32_t bit, NvTuringVectorRoutine fast, NvTuringVectorWork work, void* context);
  // Disables the bit (0x000180) and returns once no routine of it is running. Must not be called from a routine.
  void remove_pmc(uint32_t bit);
  bool pmc_registered(uint32_t bit) const;
  uint64_t unknown_pmc_bits() const { return __atomic_load_n(&unknown_pmc_, __ATOMIC_RELAXED); }   // PMC bits disabled for want of a handler

  // The fast routine of the line (IInterruptLines): one walk of the tree. False when nothing in the tree was pending.
  static bool interrupt_entry(void* self) { return static_cast<NvTuringIrq*>(self)->service(); }
  bool service();
  // For wait loops: walks the tree when no line is attached, then runs the deferred work if it is due (when no thread runs it).
  void poll();

  NvTuringDelivery delivery() const { return static_cast<NvTuringDelivery>(__atomic_load_n(&delivery_, __ATOMIC_ACQUIRE)); }
  bool registered(uint32_t vector) const;
  uint64_t interrupts() const { return __atomic_load_n(&interrupts_, __ATOMIC_RELAXED); }        // walks that found something
  uint64_t unknown_vectors() const { return __atomic_load_n(&unknown_, __ATOMIC_RELAXED); }      // vectors disabled for want of a handler
  bool device_gone() const { return __atomic_load_n(&device_gone_, __ATOMIC_RELAXED); }         // a walk read all-ones

 private:
  struct Slot {
    NvTuringVectorRoutine fast = nullptr;
    NvTuringVectorWork work = nullptr;
    void* context = nullptr;
  };
  bool handle(uint32_t vector) override;
  bool handle(NvTuringPmcTree tree, uint32_t bit) override;
  bool run_slot(Slot& slot, uint32_t* pending, uint32_t index);
  static void work_entry(void* self) { static_cast<NvTuringIrq*>(self)->run_work(); }
  void run_work();
  void wait_quiet() const;

  driver::IRegisterSpace& bar0_;
  driver::DeferredWork work_;
  driver::IInterruptLines* lines_ = nullptr;
  INvTuringMessageTarget* target_ = nullptr;
  uint32_t line_ = 0;
  uint8_t delivery_ = static_cast<uint8_t>(NvTuringDelivery::Stopped);   // an NvTuringDelivery, read by the fast routine
  // Written by the fast routine and the work on any core: kept apart from the slots, which only add/remove write.
  alignas(kCacheLineBytes) uint32_t pending_[kNvTuringIntrLeaves] = {};
  uint32_t walking_ = 0;        // a walk is in progress
  uint32_t fast_running_ = 0;   // fast routines inside handle()
  uint32_t work_running_ = 0;   // work runs inside run_work()
  uint32_t pmc_pending_ = 0;   // bit b: PMC bit b has work due
  uint64_t interrupts_ = 0, unknown_ = 0, unknown_pmc_ = 0;
  bool device_gone_ = false;
  alignas(kCacheLineBytes) Slot slots_[kNvTuringIntrVectors];
  Slot pmc_slots_[32];
  NvTuringChip pmc_chip_{};    // written by use_pmc() before pmc_ is published
  uint8_t pmc_ = 0;
};

}  // namespace hardware::nv_turing
