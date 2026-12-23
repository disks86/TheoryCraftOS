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

// Hang detection and reset with recovery, docs/Hardware/Intel/Gen8Broadwell.md 15.4:
//
//  Detection: per engine, a request on the hardware that has not completed within kHangTimeoutUs of the last completion (or of the engine
//  becoming busy) while ACTHD and INSTDONE stopped moving between two checks (IntelMemHangCheck of the memory-and-submission unit), or
//  a command streamer error (IntelGen8Interrupts' take_work names the engines in `reset`).
//
//  Reset (reset()):
//   0  the running context of each engine is found (EXECLIST_STATUS_HI, else the scheduler's record); on a hung engine it is guilty;
//   1  every engine to reset is stopped here as the document gives it (MI_MODE = 0x01000100, MODE_IDLE polled 1 ms busy and then up to
//      100 ms, a posting read; a timeout with RING_HEAD == RING_TAIL counts as stopped);
//   2-5 the handshake, GDRST (twice, 2 ms each), the 50 us wait and the release are IntelMemReset's (reset_engines(), or reset_full():
//      three attempts, the later ones going on without readiness). An engine reset whose engines do not get ready becomes a full reset;
//   6  RING_FAULT is decoded and re-armed (bit 0 written 0, posting read), each engine's EIR written back;
//   8  after a full reset: the GT setup of section 7 step 7 again (L3 LRA, GTT cache, PAT, workarounds, clock gating) and, when the GGTT
//      is given, every GGTT entry written again from its shadow (the unit does not rely on the entries surviving: section 19 item 3);
//      for each reset engine execlists enabled again (10.2, which resets the CSB pointers of step 7) and the engine IMR with its waiters;
//   7  each engine's scheduler recovers (IntelGen8Scheduler::recover): the guilty context's requests cancelled, its image rebuilt from
//      the default image, the others replayed, everything with force restore, and the next pair sent.
//  Step 7 runs after step 8 because sending the replayed requests needs the engine running again.
//
// Threading: reset() and check() take the object's mutex; the parts lock themselves.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Identity.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Interrupts.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Scheduler.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemGgtt.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen8 {

using intel_mem::MemStatus;

// RING_FAULT with FAULT_TLB_DATA0/1 (15.4 "Fault reporting").
struct Gen8Fault {
  bool valid = false;        // RING_FAULT bit 0
  uint64_t address = 0;      // (DATA1 & 0xf) << 44 | DATA0 << 12
  bool ggtt = false;         // DATA1 bit 4
  uint32_t engine_id = 0;    // RING_FAULT bits 16:12
  uint32_t source = 0;       // bits 10:3
  uint32_t type = 0;         // bits 2:1
};
Gen8Fault gen8_decode_fault(uint32_t ring_fault, uint32_t tlb_data0, uint32_t tlb_data1);

struct Gen8EngineSlot {
  intel_mem::IntelMemExeclistEngine* execlists = nullptr;   // null: the engine is not run (nothing to reset or recover)
  IntelGen8Scheduler* scheduler = nullptr;
};

struct Gen8RecoveryParts {
  intel_mem::IntelMemReset* reset = nullptr;       // required: steps 2 to 5
  intel_mem::IntelMemGgtt* ggtt = nullptr;         // full reset: the entries rewritten (null: left as they are)
  IntelGen8Interrupts* interrupts = nullptr;       // the engine IMR with its waiters (null: gen8_enable_execlists' value stays)
  IGen8ContextRebuild* rebuild = nullptr;          // required when a guilty context is found
  Gen8EngineSlot engines[kGen8EngineCount];
  bool edram = false;                              // the topology's eDRAM capability (7 step 7.1)
};

enum class Gen8ResetScope : uint8_t { Engines, Full };

struct Gen8ResetReport {
  Gen8ResetScope scope = Gen8ResetScope::Engines;
  bool escalated = false;                  // an engine reset whose engines did not get ready became a full reset
  Gen8EngineMask engines = 0;              // the engines reset and recovered
  Gen8EngineMask stop_timeouts = 0;        // MODE_IDLE never came and HEAD != TAIL (the reset went on: it is what stops them)
  Gen8EngineMask stopped_by_head = 0;      // MODE_IDLE never came but HEAD == TAIL (treated as stopped)
  Gen8EngineMask needs_reset = 0;          // RING_ESR still not 0 after the enable (10.2 step 6)
  Gen8Fault fault;                         // RING_FAULT as found before it was re-armed
  uint32_t eir[kGen8EngineCount] = {};     // EIR as found (and written back)
  Gen8SchedContext* guilty[kGen8EngineCount] = {};
  uint32_t cancelled = 0;                  // requests of guilty contexts dropped
  uint32_t replayed_contexts = 0;
  intel_mem::ResetReport mem;              // IntelMemReset's report of the GDRST part
};

enum class Gen8HangVerdict : uint8_t { Idle, Progressing, Suspect, Hung };

class IntelGen8Recovery {
 public:
  static constexpr uint64_t kStopBusyUs = 1'000, kStopTimeoutUs = 100'000;
  static constexpr uint64_t kStopBusyPollUs = 1, kStopPollUs = 100;
  // How long a request may stay on the hardware without any request of its engine completing before ACTHD / INSTDONE are compared:
  // the 2.5 s heartbeat interval of Linux (the document: "every few seconds").
  static constexpr uint64_t kHangTimeoutUs = 2'500'000;

  IntelGen8Recovery(intel_mem::IntelMemUncore& uncore, const Gen8DeviceInfo& device, const Gen8RecoveryParts& parts);
  IntelGen8Recovery(const IntelGen8Recovery&) = delete;
  IntelGen8Recovery& operator=(const IntelGen8Recovery&) = delete;

  // Step 1 for one engine. `*timed_out`: MODE_IDLE never read 1; `*by_head`: then HEAD == TAIL (stopped all the same). NoWake / Dead.
  [[nodiscard]] MemStatus stop_engine(Gen8Engine engine, bool* timed_out, bool* by_head);
  // RING_FAULT and FAULT_TLB_DATA0/1 read and decoded. NoWake / Dead.
  [[nodiscard]] MemStatus read_fault(Gen8Fault* fault);
  // Step 6: RING_FAULT bit 0 cleared (read-modify-write, posting read) and the EIR of each engine in `engines` written back with what
  // it held (stored in `eir`, indexed by engine). NoWake / Dead.
  [[nodiscard]] MemStatus clear_errors(Gen8EngineMask engines, uint32_t* eir);

  // The whole of 15.4 for `hung` (engines whose running context is guilty; may be 0 with `full`) with an engine reset, or with `full`
  // a reset of the whole GT in which every running engine is recovered. BadArgument for no engine, an engine the device lacks or
  // that has no slot, or missing parts; NotReady if a guilty context is found and no rebuild was given (nothing is touched then);
  // the status of the GDRST part (Timeout, NoWake, Dead: the engines are left stopped, nothing resubmitted); NoWake / Dead / an
  // enable or recovery error after it.
  [[nodiscard]] MemStatus reset(Gen8EngineMask hung, bool full, Gen8ResetReport* report);

  // One periodic check of `engine` (15.4 detection). BadArgument for an engine without a slot; NoWake / Dead from the samples.
  [[nodiscard]] MemStatus check(Gen8Engine engine, Gen8HangVerdict* verdict);
  // check() on every engine with a slot; `*hung` gets the engines found hung. The first error is returned (the other engines are
  // still checked).
  [[nodiscard]] MemStatus check_all(Gen8EngineMask* hung);

  uint32_t resets() const { return __atomic_load_n(&resets_, __ATOMIC_RELAXED); }

 private:
  struct Watch {
    bool busy = false;
    uint32_t retired = 0;
    uint64_t deadline_us = 0;
  };
  [[nodiscard]] MemStatus reset_locked(Gen8EngineMask hung, bool full, Gen8ResetReport* report);
  [[nodiscard]] MemStatus check_locked(Gen8Engine engine, Gen8HangVerdict* verdict);
  Gen8SchedContext* running_context(Gen8Engine engine);
  [[nodiscard]] MemStatus gt_setup_again();
  intel_mem::EngineSet engine_set(Gen8EngineMask engines) const;

  intel_mem::IntelMemUncore& uncore_;
  const Gen8DeviceInfo& device_;
  Gen8RecoveryParts parts_;
  Gen8EngineMask present_ = 0;   // engines of the device with a slot
  intel_mem::IntelMemHangCheck hang_[kGen8EngineCount];
  Watch watch_[kGen8EngineCount];
  kernel::Mutex mutex_;
  uint32_t resets_ = 0;
};

}  // namespace hardware::intel_gen8
