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

// Reset of an Xe-LP GT (docs/Hardware/Intel/Gen12XeLP.md 15.4):
//
//  - the engine reset, steps 1 to 4: RESET_CTL request and the 700 us ready wait (catastrophic error cleared instead), the GDRST mask
//    with the SFC forced locks of every decode box with SFC access (and Wa_14010733141's lock through the paired enhancement box when
//    only the HCP holds the SFC) and of the enhancement box, the GDRST write-and-poll done twice (IP below 12.70) and the 50 us settle,
//    then the locks and the request released. The engine is stopped first with stop_engine (the stop of 15.4 with Wa_22011802037).
//    Step 5 (the bring-up of 7.3 and the guilty context's image) is the caller's: start_engine and the default image.
//  - the full reset: every engine stopped, step 1 for every engine, GDRST bit 0 as in step 3; up to 3 attempts in all, and after a
//    hang up to 3 more full resets with 10, 20 and 30 ms sleeps before them;
//  - the escalation: an engine reset is attempted once, a failure escalates to the full reset;
//  - the fault registers: RING_FAULT_REG and FAULT_TLB_DATA0/1 decoded, re-armed, the engines' EIR cleared.
//
// This follows 15.4 where the wave 1 IntelMemReset differs (its stop waits 10 ms instead of 100 ms and polls the idle-message register
// instead of PWRGT_DOMAIN_STATUS, it locks the SFCs before RESET_CTL, and it fails an engine reset whose SFC lock is not acknowledged):
// see the status file's integration request R6.
//
// Threading: the functions take no lock; one thread resets a GT at a time (the GT's reset path, which also blocks submission).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_xelp {

// GDRST (0x941c) domain bits (15.4).
inline constexpr uint32_t kGdrstFull = 1u << 0;
inline constexpr uint32_t kGdrstSfc0 = 1u << 17;
// The GDRST bit of an engine's domain: 1 render, 2 blitter, 5 + n decode box n, 13 + n enhancement box n. 0 for anything else.
uint32_t reset_domain(const XeLpEngine& engine);

// 15.4 timing.
inline constexpr uint64_t kResetReadyUs = 700;          // RESET_CTL ready (and the catastrophic-error clear)
inline constexpr uint64_t kSfcLockAckUs = 1'000;        // forced-lock acknowledgement
inline constexpr uint64_t kGdrstPollUs = 2'000;         // each GDRST write-and-poll
inline constexpr uint64_t kGdrstSettleUs = 50;          // after the last poll
inline constexpr uint32_t kFullResetAttempts = 3;       // full reset: attempts in all
inline constexpr uint64_t kHangRetrySleepUs[3] = {10'000, 20'000, 30'000};   // after a hang: the sleeps before the extra full resets

struct XeLpResetReport {
  uint32_t gdrst_value = 0;      // the last mask written to GDRST
  uint32_t gdrst_writes = 0;     // GDRST writes made (2 per successful attempt)
  uint32_t attempts = 0;         // full-reset attempts (step 1 for every engine and GDRST bit 0)
  uint32_t full_resets = 0;      // full resets run (1, plus the retries after a hang)
  uint32_t sfc_bits = 0;         // SFC bits added to the mask
  uint32_t not_ready = 0;        // GDRST domain bits of engines that did not report ready in time
  uint32_t catastrophic = 0;     // GDRST domain bits of engines that reported a catastrophic error (cleared)
  uint32_t stop_timeouts = 0;    // GDRST domain bits of engines whose stop did not complete (the reset went on)
  bool escalated = false;        // recover_engine: the engine reset failed and a full reset was made
};

// 15.4 "Engine reset" steps 1 to 4 for one engine of the part (after stop_engine; `preempt_dword` as stop_engine takes it). Ok when the
// GDRST bits cleared both times; Timeout when the engine did not get ready or a GDRST poll ran out (the caller escalates); Dead for an
// all-ones read; NoWake when the wells could not be woken; BadArgument for an engine not present in `topology`. The forced locks and the
// reset request are released on every path.
[[nodiscard]] intel_mem::MemStatus reset_engine(intel_mem::IntelMemUncore& uncore, const XeLpTopology& topology, const XeLpEngine& engine,
                                                ArrayView<uint32_t> preempt_dword, XeLpResetReport* report = nullptr);

// 15.4 "Full reset" of the engines `engines` (all of the part's): stopped, step 1 for each (an engine not ready does not stop the full
// reset), GDRST bit 0 written and polled twice, then 50 us; up to 3 attempts; the reset requests released afterwards. `after_hang` adds the
// up to 3 further full resets with the 10, 20 and 30 ms sleeps. Timeout when every attempt failed. Section 7 from PAT onward is the
// caller's afterwards (E4).
[[nodiscard]] intel_mem::MemStatus reset_full(intel_mem::IntelMemUncore& uncore, ArrayView<const XeLpEngine> engines, bool after_hang,
                                              XeLpResetReport* report = nullptr);

// One engine hung: an engine reset, once; on failure (other than Dead) the full reset after a hang of all `engines`. `report->escalated`
// says which was made. Ok when either succeeded.
[[nodiscard]] intel_mem::MemStatus recover_engine(intel_mem::IntelMemUncore& uncore, const XeLpTopology& topology,
                                                  ArrayView<const XeLpEngine> engines, const XeLpEngine& hung, ArrayView<uint32_t> preempt_dword,
                                                  XeLpResetReport* report = nullptr);

// ---------------------------------------------------------------- faults (5.3, 15.4)

struct XeLpFault {
  bool valid = false;        // RING_FAULT_REG bit 0
  uint8_t type = 0;          // bits 2:1
  uint8_t source = 0;        // bits 10:3
  uint8_t engine_id = 0;     // bits 16:12
  bool ggtt = false;         // FAULT_TLB_DATA1 bit 4
  uint64_t address = 0;      // DATA0 = address bits 43:12, DATA1 bits 3:0 = bits 47:44
  uint32_t raw = 0;          // RING_FAULT_REG as read
};
// Pure decode of the three registers.
XeLpFault decode_fault(uint32_t ring_fault, uint32_t data0, uint32_t data1);
// Reads RING_FAULT_REG and, when bit 0 is set, the address registers. Dead for an all-ones read, NoWake when the GT well failed.
[[nodiscard]] intel_mem::MemStatus read_fault(intel_mem::IntelMemUncore& uncore, XeLpFault* out);
// Re-arms the fault register (written with bit 0 cleared) and clears the EIR of each of `engines` (the bits it reads, written back). The
// engine ID of RING_FAULT_REG is not mapped to an engine (the document gives no table), so every listed engine's EIR is cleared.
[[nodiscard]] intel_mem::MemStatus clear_fault(intel_mem::IntelMemUncore& uncore, const XeLpFault& fault, ArrayView<const XeLpEngine> engines);

}  // namespace hardware::intel_xelp
