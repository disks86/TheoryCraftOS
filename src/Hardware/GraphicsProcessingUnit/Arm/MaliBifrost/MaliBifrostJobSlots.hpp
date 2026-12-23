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

// The job slots of a Bifrost GPU (docs/Hardware/Arm/MaliBifrost.md sections 10 "Slot programming", "Completion and errors", "Stopping chains", 14 "Job"
// and 15 "Reset and recovery"): starting a chain through the _NEXT registers, the completion loop that copes with two chains finishing before the
// interrupt is serviced, the classification of a failed chain, soft, hard and conditional stops, and the quiet-down before a reset.
//
//   slots.configure(3, disambiguation, flush_reduction, shader_present, issues);
//   slots.enable_interrupts();
//   if (slots.has_room(1)) (void)slots.start(1, chain);
//   ... "job" interrupt: handle_interrupt() masks the line; the device's deferred work calls ...
//   slots.service(sink, false);  slots.enable_interrupts();     // sink.chain_ended() for every chain that finished
//
// Who serializes what: everything except handle_interrupt() runs under the device's lock (the per-slot bookkeeping lock of section 6). handle_interrupt()
// is the fast routine of the "job" line: registers and atomics only.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostRegisters.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kMaxSlots = 3;               // JS0 fragment, JS1 everything else, JS2 compute-only (unused, section 3)
inline constexpr uint32_t kJobIrqAll = 0x00070007;     // done and failed bits of slots 0 to 2
inline constexpr uint32_t kMaxChainsPerSlot = 2;       // one running, one queued in _NEXT (JOBCHAIN_DISAMBIGUATION)
inline constexpr uint32_t kThreadPriority = 8;         // JS_CONFIG THREAD_PRI: always 8 (section 10)

namespace job_timing {
inline constexpr uint64_t kStopIntervalUs = 10, kStopTimeoutUs = 10'000;   // soft-stop of all slots during a reset (section 6)
}

// One chain on the hardware or waiting for it.
struct Chain {
  uint64_t head = 0;            // the GPU address it starts (or restarts) at
  uint64_t fence = 0;           // on the slot's timeline
  uint64_t started_us = 0;      // when it was written into _NEXT
  void* owner = nullptr;        // the device's context
  uint32_t as = 0;              // the address space it runs in (JS_CONFIG[3:0])
  uint32_t flush_id = 0;        // LATEST_FLUSH_ID sampled when the job was created (flush reduction)
  bool cycle_counter = false;   // the job keeps the cycle counter running
  bool chain_flag = false;      // JOB_CHAIN_FLAG it was started with
  bool soft_stopped = false, hard_stopped = false;   // a stop was issued while it ran
};

enum class ChainEnd : uint8_t {
  Done,         // the done bit
  Failed,       // a fault code (above 0x3F), or another code with the error bit
  Stopped,      // soft-stopped: resumable from `tail`
  Terminated,   // hard-stopped, NOT_STARTED with the error bit, or STOPPED after a hard stop on parts with TMIX_8438
  Abandoned,    // still on the hardware when the slots were quieted for a reset: run it again from its head
};
const char* chain_end_name(ChainEnd end);

struct ChainResult {
  ChainEnd end = ChainEnd::Done;
  uint32_t status = 0;     // JS_STATUS (the exception code in [7:0]); DONE for a chain that finished
  uint64_t head = 0;       // JS_HEAD and JS_TAIL as read for a failed chain (logs; TAIL is the restart address of a stopped one)
  uint64_t tail = 0;
};

// Where finished chains go (the device). Called under the device's lock, in completion order per slot.
class IChainSink {
 public:
  virtual void chain_ended(uint32_t slot, const Chain& chain, const ChainResult& result) = 0;

 protected:
  IChainSink() = default;
  ~IChainSink() = default;
};

class MaliBifrostJobSlots {
 public:
  MaliBifrostJobSlots(driver::IRegisterSpace& registers, driver::ITimeSource& time) : registers_(registers), time_(time) {}
  MaliBifrostJobSlots(const MaliBifrostJobSlots&) = delete;
  MaliBifrostJobSlots& operator=(const MaliBifrostJobSlots&) = delete;

  // `slots`: how many of the three the device uses; `disambiguation`: JOBCHAIN_DISAMBIGUATION (two chains per slot and the chain flag);
  // `flush_reduction`: FLUSH_REDUCTION; `affinity`: the shader cores every chain runs on (SHADER_PRESENT); `tmix_8438`: the part has the erratum.
  void configure(uint32_t slots, bool disambiguation, bool flush_reduction, uint64_t affinity, bool tmix_8438);
  uint32_t depth() const { return disambiguation_ ? kMaxChainsPerSlot : 1; }
  uint32_t slot_count() const { return slot_count_; }

  // JOB_INT_CLEAR = JOB_INT_MASK = 0x00070007 (section 7 step 13, after every reset and after the deferred work).
  void enable_interrupts();
  void mask_interrupts() { registers_.write32(reg::kJobIntMask, 0); }

  uint32_t in_flight(uint32_t slot) const { return slot < kMaxSlots ? state_[slot].count : 0; }
  // The oldest chain of the slot, or nullptr.
  const Chain* oldest(uint32_t slot) const;
  Chain* chain(uint32_t slot, uint32_t nth);
  // Fewer chains than depth() and JS_COMMAND_NEXT reads 0 (the _NEXT registers are free).
  bool has_room(uint32_t slot);
  // Section 10 "Slot programming" steps 3 to 7 (the address space is bound by the caller): HEAD_NEXT, AFFINITY_NEXT, CONFIG_NEXT, FLUSH_ID_NEXT (with flush
  // reduction), COMMAND_NEXT = START. False if the slot has no room; nothing is written then.
  [[nodiscard]] bool start(uint32_t slot, const Chain& chain);
  // The JS_CONFIG value for a chain.
  uint32_t config_value(uint32_t as, bool chain_flag) const;

  // --- The "job" line. The fast part: true if JOB_INT_STAT had a cause (the line is then masked until service() has run).
  bool handle_interrupt();
  void set_quiet(bool quiet) { __atomic_store_n(&quiet_, quiet, __ATOMIC_RELEASE); }
  // The completion loop of section 10 "Completion and errors" until JOB_INT_RAWSTAT reads 0. `reset_pending`: a failed slot's queued chain is not restarted
  // (the reset will run it again).
  void service(IChainSink& sink, bool reset_pending);

  // --- Stops (section 10 "Stopping chains").
  void soft_stop(uint32_t slot);
  void hard_stop(uint32_t slot);
  // Hard-stops exactly the chain `nth` of the slot if it is the one running: HARD_STOP_0/1 by its chain flag with disambiguation, else HARD_STOP when
  // it is the oldest. A queued chain (nth 1) is taken out of _NEXT with a NOP instead and reported Terminated at once.
  void hard_stop_chain(uint32_t slot, uint32_t nth, IChainSink& sink);

  // Section 15 "Reset and recovery" steps 1 to 4: JOB_INT_MASK = 0, every slot's _NEXT dropped and its chain soft-stopped, JS_STATE polled (10 us, 10 ms)
  // until no slot without a pending interrupt is active, the completions collected, and every chain still recorded reported Abandoned. False if the
  // slots did not go idle in time (the reset goes ahead).
  [[nodiscard]] bool quiesce(IChainSink& sink);
  // Forgets every chain without telling anyone (the device has already accounted for them).
  void forget();

  uint64_t services() const { return services_; }

 private:
  struct SlotState {
    Chain chains[kMaxChainsPerSlot];
    uint32_t count = 0;
    uint32_t sequence = 0;   // the chain flag of the next chain is its low bit
  };
  void retire(uint32_t slot, IChainSink& sink, const ChainResult& result);
  ChainResult classify(uint32_t slot);

  driver::IRegisterSpace& registers_;
  driver::ITimeSource& time_;
  SlotState state_[kMaxSlots];
  uint32_t slot_count_ = 2;
  bool disambiguation_ = true, flush_reduction_ = true, tmix_8438_ = false;
  uint64_t affinity_ = 0;
  bool quiet_ = true;
  uint64_t services_ = 0;
};

}  // namespace hardware::mali_bifrost
