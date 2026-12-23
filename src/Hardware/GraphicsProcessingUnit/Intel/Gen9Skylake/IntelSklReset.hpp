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

// Reset of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 15.6):
//
//   reset_engine()  engine reset, steps 1 to 4: STOP_RING (MI_MODE = 0x01000100) and MODE_IDLE awaited 1 ms busy, then up to the 100 ms
//                   stop timeout (a streamer that never idles is counted and the reset goes on); then the memory-and-submission unit's
//                   IntelMemReset::reset_engines (RESET_CTL: catastrophic error cleared, or the request and the ready handshake within
//                   700 us; GDRST = the engine's domain bit, written and awaited 2 ms twice, then 50 us; the request released). One attempt:
//                   an engine that does not get ready is Timeout and nothing was reset, so the caller goes on with a full GT reset.
//   restart_engine()  step 5: the engine's start sequence of 7.2 again (IntelSklEngine::start), with its workarounds and whitelist.
//   reset_gt()      full GT reset: steps 1 and 2 for every engine, GDRST = 1 (bit 0), awaited with the same timeouts, the requests
//                   released; three attempts, the first skipped when an engine is not ready (IntelMemReset::reset_full). The caller then
//                   brings the GT up again from 7.1 step 5 (IntelSklGt).
//   replay_context() / skip_guilty_context()  step 6 on the context that was running: RING_HEAD (and TAIL) to the first incomplete
//                   request, or for the guilty context past its request with the register state re-initialised from the golden image
//                   (keeping the ring pointers, the PDPs and the per-process status page); BBSTATE and the batch address slots cleared;
//                   the next submission forces a restore.
//
// The GuC's own reset bit (GDRST bit 5) is not used: this unit does not load the GuC for submission or power (section 8; I7).
//
// Threading: one reset at a time per GT (IntelMemReset's lock); the caller holds submission off the engines being reset.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklEngines.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemContext.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemReset.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

namespace reset {
inline constexpr uint32_t kMiModeStop = 0x01000100u;   // masked set of STOP_RING
inline constexpr uint32_t kModeIdle = 1u << 9;
inline constexpr uint64_t kStopBusyUs = 1'000, kStopTimeoutUs = 100'000, kStopPollUs = 100;
inline constexpr uint32_t kGdrstFull = 1u << 0;
// Context slots step 6 clears (engine-relative register offsets).
inline constexpr uint32_t kBbState = 0x110, kSbbAddr = 0x114, kSbbState = 0x118, kSbbAddrUdw = 0x11C, kBbAddr = 0x140, kBbAddrUdw = 0x168;
inline constexpr uint32_t kStatusPageDwords = 1024;
}  // namespace reset

struct IntelSklResetReport {
  uint32_t stopped = 0;          // engines (EngineMask) that reported MODE_IDLE after STOP_RING within the stop timeout
  uint32_t stop_timeouts = 0;    // engines (EngineMask) that did not: the reset went on
  intel_mem::ResetReport core;   // what IntelMemReset did (attempts, GDRST value, engines not ready)
};

class IntelSklReset {
 public:
  IntelSklReset(intel_mem::IntelMemUncore& uncore, EngineMask engines);
  IntelSklReset(const IntelSklReset&) = delete;
  IntelSklReset& operator=(const IntelSklReset&) = delete;

  // Steps 1 to 4 for one engine. BadArgument for an engine the GT does not have; Timeout when it did not get ready (nothing reset) or
  // GDRST did not clear; NoWake / Dead when the GT does not answer.
  [[nodiscard]] intel_mem::MemStatus reset_engine(Engine engine);
  // Step 5. BadArgument when the engine object is not one of this GT's engines.
  [[nodiscard]] intel_mem::MemStatus restart_engine(IntelSklEngine& engine);
  // The full GT reset.
  [[nodiscard]] intel_mem::MemStatus reset_gt();

  const IntelSklResetReport& report() const { return report_; }
  // The GDRST bit of an engine on Gen9 (section 3.1).
  uint32_t domain_bit(Engine engine) const;

 private:
  [[nodiscard]] intel_mem::MemStatus stop(EngineMask engines);

  intel_mem::IntelMemUncore& uncore_;
  EngineMask engines_;
  intel_mem::IntelMemReset core_;
  IntelSklResetReport report_;
};

// Step 6, the context to be replayed: HEAD = TAIL = `head` (the start of the first incomplete request), BBSTATE and the batch addresses
// cleared, a forced restore at the next submission. NotReady when the context was never created; BadArgument for a head outside the ring
// or not qword aligned.
[[nodiscard]] intel_mem::MemStatus replay_context(intel_mem::IntelMemLogicalContext& context, uint32_t head);
// Step 6, the guilty context: the register state from `golden` (IntelMemGoldenContext::bytes()) with this context's ring, page tables and
// batches from `setup`, the per-process status page (image page 0) kept through `scratch` (at least 1024 dwords), then as replay_context()
// with `head` past the guilty request. BadArgument for a short scratch or a golden image of the wrong size.
[[nodiscard]] intel_mem::MemStatus skip_guilty_context(intel_mem::IntelMemLogicalContext& context, const intel_mem::ContextSetup& setup,
                                                       ArrayView<uint32_t> image, ConstByteView golden, uint32_t head,
                                                       ArrayView<uint32_t> scratch);

}  // namespace hardware::intel_skl
