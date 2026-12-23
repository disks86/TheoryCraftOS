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

// Error capture and the full GT reset of Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md sections 5.1 to 5.4, 10.3, 14.4, 15.5,
// 15.6):
//
//  - capture_errors(): the error record of 14.4 and 15.6, read with forcewake held: EIR/EMR/ESR, ERROR_GEN6, PGTBL_ER, INSTDONE_1, CCID,
//    and per engine IPEIR, IPEHR, INSTDONE, ACTHD, HEAD, TAIL, CTL, START, BBADDR, BBSTATE, RING_EIR/ESR and its fault register;
//    decode_fault() and the EIR meanings of 10.3 (bits 0 and 4 fatal, 2 and 3 not);
//  - clear_error_state(): 15.5 step 7 (PGTBL_ER, IPEIR, EIR cleared; bits still set masked in EMR with GEN2_IIR bit 15; each fault
//    register's valid bit cleared by read-modify-write and read back);
//  - IntelGen6Reset::reset(): 15.5 steps 2 to 7. The engines stopped as in 10.7 (with the 20 ms register retry), forcewake held across
//    GDRST = 1 written raw (no FIFO wait, 5.4), bit 0 polled 2 ms, written and polled a second time, 50 us of settling; the whole of
//    that tried up to three times, then the GT is declared wedged. Forcewake bookkeeping reset afterwards (step 6), then step 7.
//
// Step 1 (interrupts off, submission stopped), steps 8 and 9 (fences, GGTT, 7.3 again, RC6, RPS) and step 10 (the guilty request skipped,
// the others replayed, the hung context marked) are the GT's and the request tracker's: they call this in between.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Device.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Engine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemUncore.hpp"

namespace hardware::intel_gen6 {

// EIR (and RING_EIR) bits of 10.3.
namespace eir {
inline constexpr uint32_t kInstructionError = 1u << 0;            // fatal
inline constexpr uint32_t kCommandPrivilegeViolation = 1u << 2;   // a privileged command in a non-secure batch became MI_NOOP
inline constexpr uint32_t kMemoryPrivilegeViolation = 1u << 3;    // a GGTT selector in a non-secure batch was treated as PPGTT
inline constexpr uint32_t kPageTableError = 1u << 4;              // fatal (an access through an invalid entry, 9.1)
inline constexpr uint32_t kFatal = kInstructionError | kPageTableError;
}  // namespace eir
inline constexpr uint32_t kGen2IirMasterError = 1u << 15;

// The fault registers of 5.3 (RCS 0x4094, VCS 0x4194, BCS 0x4294).
enum class FaultType : uint8_t { Page = 0, InvalidDirectory = 1, UnloadedDirectory = 2, InvalidAndUnloaded = 3 };
struct FaultInfo {
  bool valid = false;
  FaultType type = FaultType::Page;
  uint8_t source_unit = 0;     // bits 10:3
  bool ggtt = false;           // bit 11: the fault was in the global GTT
  uint32_t page_address = 0;   // bits 31:12
};
constexpr FaultInfo decode_fault(uint32_t value) {
  FaultInfo f;
  f.valid = (value & 1u) != 0;
  f.type = static_cast<FaultType>((value >> 1) & 3u);
  f.source_unit = static_cast<uint8_t>((value >> 3) & 0xFFu);
  f.ggtt = (value & (1u << 11)) != 0;
  f.page_address = value & 0xFFFFF000u;
  return f;
}
uint32_t fault_register(Engine engine);

struct EngineErrorState {
  bool captured = false;
  uint32_t ipeir = 0, ipehr = 0, instdone = 0, acthd = 0;
  uint32_t head = 0, tail = 0, ctl = 0, start = 0;
  uint32_t bbaddr = 0, bbstate = 0, eir = 0, esr = 0;
  uint32_t fault = 0;
  bool semaphore_wait() const { return (ctl & IntelGen6Engines::kCtlSemaphoreWait) != 0; }   // 15.6
  bool event_wait() const { return (ctl & IntelGen6Engines::kCtlEventWait) != 0; }
  FaultInfo fault_info() const { return decode_fault(fault); }
};

struct ErrorRecord {
  uint64_t time_us = 0;
  uint32_t eir = 0, emr = 0, esr = 0;
  uint32_t error_gen6 = 0, pgtbl_er = 0;
  uint32_t instdone1 = 0;   // the render engine's second INSTDONE
  uint32_t ccid = 0;        // the render context current at the time
  EngineErrorState engines[kEngineCount];
  bool fatal() const { return (eir & eir::kFatal) != 0; }
};

// Reads the record for the engines in `engine_mask` (bit n = Engine n). NoWake without forcewake, Dead on all-ones EIR.
[[nodiscard]] intel_mem::MemStatus capture_errors(intel_mem::IntelMemUncore& uncore, uint8_t engine_mask, ErrorRecord* record);

struct ClearReport {
  uint32_t stuck_eir = 0;       // EIR bits that stayed set and were masked in EMR
  uint8_t stuck_faults = 0;     // engines whose fault valid bit stayed set
};
// 15.5 step 7 for the engines in `engine_mask`.
[[nodiscard]] intel_mem::MemStatus clear_error_state(intel_mem::IntelMemUncore& uncore, uint8_t engine_mask, ClearReport* report);

struct ResetReport {
  uint32_t attempts = 0;            // GDRST attempts (steps 3 to 5), at most kAttempts
  uint8_t stop_failed = 0;          // engines (bit n = Engine n) that did not stop cleanly (the reset went on, 10.7 step 3)
  bool wedged = false;              // every attempt timed out: the GPU is dead
  ClearReport cleared;
  EngineReport stops[kEngineCount];
};

class IntelGen6Reset {
 public:
  static constexpr uint32_t kGdrstFull = 1u << 0;
  static constexpr uint64_t kGdrstTimeoutUs = 2'000, kGdrstPollUs = 10, kSettleUs = 50;
  static constexpr uint32_t kAttempts = 3;

  IntelGen6Reset(intel_mem::IntelMemUncore& uncore, IntelGen6Engines& engines) : uncore_(uncore), engines_(engines) {}

  // 15.5 steps 2 to 7 for the engines in `engine_mask`. Ok after a successful attempt (stop failures are in the report: the reset is what
  // stops such an engine). Timeout with `wedged` when all three attempts timed out; Dead if GDRST reads all-ones; NoWake if forcewake
  // could not be taken. The caller must not hold forcewake references across the call: step 6 resets the bookkeeping.
  [[nodiscard]] intel_mem::MemStatus reset(uint8_t engine_mask, ResetReport* report);

 private:
  [[nodiscard]] intel_mem::MemStatus attempt();
  [[nodiscard]] intel_mem::MemStatus request_and_wait();

  intel_mem::IntelMemUncore& uncore_;
  IntelGen6Engines& engines_;
};

}  // namespace hardware::intel_gen6
