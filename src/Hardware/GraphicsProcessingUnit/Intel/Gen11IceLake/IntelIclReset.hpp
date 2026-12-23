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

// Engine and GT reset of Gen11 (docs/Hardware/Intel/Gen11IceLake.md 15.5), in the document's order, with forcewake held throughout:
//
//  engine reset   1. MI_MODE masked set of STOP_RING (0x01000100), wait up to 1 ms for MODE_IDLE (bit 9), go on if it does not idle;
//                 2. RESET_CTL: a catastrophic error (bit 2) is cleared (0x00040004, wait for bit 2 to clear) without the handshake;
//                    otherwise, unless "ready" (bit 1) is already set, request (0x00010001) and wait for it; each wait 700 us, and the
//                    reset goes on after a timeout (as the reference does);
//                 3. the SFC interlock for a VDBOX with SFC access (SFC_LOCK_STATUS / SFC_FORCED_LOCK) and for the VEBOX (SFC_USAGE /
//                    SFC_FORCED_LOCK / SFC_LOCK_ACK): forced lock, 1 ms for the acknowledge, the SFC's reset bit added while it is still
//                    in use; still in use without an acknowledge fails the engine reset (the caller falls back to a full GT reset);
//                 4. GDRST written with the engine's domain (and SFC) bits, polled 2 ms until those bits read 0, the whole write-and-wait
//                    done twice (Jasper Lake changes the engine state late), then 50 us;
//                 5. the forced-lock bits cleared and the request withdrawn (RESET_CTL 0x00010000) - also when a step failed.
//  full GT reset  steps 1 and 2 for every engine, GDRST = 1 polled until bit 0 clears; a loaded GuC is lost and the caller
//                 reloads it. When the reset fails the requests are withdrawn and STOP_RING cleared again, so the engines continue.
//
// What the engine loses is put back by the caller (15.5 step 6: IntelIclEngine::start(true), the guilty context's repair; after a full
// reset the GT workarounds, MOCS, PAT and every engine).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_icl {

inline constexpr uint32_t kGdrst = 0x941C;
inline constexpr uint32_t kGdrstFull = 1u << 0, kGdrstRender = 1u << 1, kGdrstBlitter = 1u << 2, kGdrstGuc = 1u << 3;
constexpr uint32_t gdrst_vdbox(uint32_t n) { return 1u << (5 + n); }
constexpr uint32_t gdrst_vebox(uint32_t n) { return 1u << (13 + n); }
constexpr uint32_t gdrst_sfc(uint32_t n) { return 1u << (17 + n); }
inline constexpr uint32_t kMiModeStopRing = 0x01000100, kMiModeRestart = 0x01000000;
inline constexpr uint32_t kMiModeIdle = 1u << 9;
inline constexpr uint32_t kResetCtlRequest = 0x00010001, kResetCtlCatClear = 0x00040004, kResetCtlRelease = 0x00010000;
inline constexpr uint32_t kResetCtlReady = 1u << 1, kResetCtlCatastrophic = 1u << 2;

struct IclResetReport {
  uint32_t gdrst_value = 0;      // the last value written to GDRST
  uint32_t gdrst_writes = 0;
  uint32_t stop_timeouts = 0;    // engines that did not idle after STOP_RING (the reset went on)
  uint32_t not_ready = 0;        // GDRST domain bits of engines whose RESET_CTL wait ran out (the reset went on)
  uint32_t catastrophic = 0;     // domain bits of engines that reported a catastrophic error
  uint32_t sfc_bits = 0;         // SFC reset bits added
  bool sfc_released = false;     // the SFC was released while being locked: the engine was reset alone
};

class IntelIclReset {
 public:
  static constexpr uint64_t kStopTimeoutUs = 1'000, kReadyTimeoutUs = 700, kSfcAckTimeoutUs = 1'000, kGdrstTimeoutUs = 2'000;
  static constexpr uint64_t kSettleUs = 50, kBusyPollUs = 2;

  IntelIclReset(intel_mem::IntelMemUncore& uncore, const IclTopology& topology) : uncore_(uncore), topology_(topology) {}
  IntelIclReset(const IntelIclReset&) = delete;
  IntelIclReset& operator=(const IntelIclReset&) = delete;

  // Steps 1 to 5 for one engine. Unsupported for an engine the topology lacks; Timeout when the SFC stayed in use without an acknowledge
  // or GDRST did not clear (fall back to reset_full()); NoWake / Dead when the GT does not answer.
  [[nodiscard]] intel_mem::MemStatus reset_engine(IclEngine engine);
  // The whole GT. Timeout when GDRST bit 0 does not clear in 2 ms.
  [[nodiscard]] intel_mem::MemStatus reset_full();

  // The GDRST domain bit of an engine (15.5 table).
  static uint32_t domain_bit(IclEngine engine);
  // Whether an engine takes part in the SFC interlock, and the SFC's reset bit.
  [[nodiscard]] bool sfc_bit(IclEngine engine, uint32_t* bit) const;
  const IclResetReport& report() const { return report_; }

 private:
  [[nodiscard]] intel_mem::MemStatus stop(IclEngine engine);
  [[nodiscard]] intel_mem::MemStatus ready(IclEngine engine);
  // Step 3: `*locked` gets the forced-lock register written (0: none), `*bits` the SFC reset bit to add.
  [[nodiscard]] intel_mem::MemStatus lock_sfc(IclEngine engine, uint32_t* locked, uint32_t* bits);
  void release(IclEngine engine, uint32_t locked);
  [[nodiscard]] intel_mem::MemStatus gdrst(uint32_t bits, uint32_t rounds);
  [[nodiscard]] bool wait(uint32_t offset, uint32_t mask, uint32_t expected, uint64_t timeout_us, uint32_t* last);

  intel_mem::IntelMemUncore& uncore_;
  IclTopology topology_;
  IclResetReport report_;
  kernel::Mutex mutex_;   // one reset at a time
};

}  // namespace hardware::intel_icl
