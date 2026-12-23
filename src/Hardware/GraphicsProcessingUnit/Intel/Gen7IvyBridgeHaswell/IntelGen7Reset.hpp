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

// Stopping a ring (docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 10 "Stopping a ring") and resetting the GT through GEN6_GDRST
// (section 15 "Reset"): the whole GT (bit 0) or single engines (render 1, video 2, blitter 3, Haswell's video enhancement 4), each
// reset written twice (the second, no-op reset serializes with the first, whose register clearing can lag its acknowledge), then the
// 50 us settle; and the order in which the state a reset loses is put back (section 15 steps 4 and 5).
//
// The wave 1 IntelMemReset does a Gen7 full reset without stopping the rings first and refuses engine resets before gen 8 (status file,
// integration request R7), so this unit has its own. All calls are made with forcewake held (section 15 step 1); GDRST itself is
// outside the forcewake range. One reset at a time (a mutex).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_gen7 {

// RING_MI_MODE bits (section 5).
inline constexpr uint32_t kMiModeStopRing = 1u << 8, kMiModeIdle = 1u << 9;
inline constexpr uint32_t kRingHeadOffsetMask = 0x001ffffc;   // RING_HEAD bits 20:2
// GEN6_GDRST bits (section 15).
inline constexpr uint32_t kGdrstFull = 1u << 0, kGdrstRender = 1u << 1, kGdrstMedia = 1u << 2, kGdrstBlitter = 1u << 3,
                          kGdrstVideoEnhance = 1u << 4;

// Engines as a bit set: bit n = Engine n.
inline constexpr uint32_t engine_bit(Engine engine) { return 1u << static_cast<uint32_t>(engine); }
inline constexpr uint32_t kAllEngineBits = 0xf;

struct StopOutcome {
  bool idle = false;       // MODE_IDLE was seen within the wait
  bool stopped = false;    // RING_HEAD read back with offset 0 after the ring was emptied
  uint32_t head = 0;       // that last RING_HEAD value
};

struct Gen7ResetReport {
  uint32_t gdrst = 0;            // the bits written
  uint32_t rounds = 0;           // GDRST writes made (2 on success)
  uint32_t not_idle = 0;         // engines (engine_bit) that did not report MODE_IDLE even after the retry (the reset went on)
  uint32_t not_stopped = 0;      // engines whose HEAD offset was not 0 after the retry (the reset went on)
  uint32_t retried = 0;          // engines stopped a second time with the longer wait
};

// What a reset made the GT lose, put back by the driver's parts in the order of section 15 (steps 4 and 5).
class IIntelGen7ResetHooks {
 public:
  // Full reset: section 7 steps 6 to 8 (clock gating and chicken bits, GT setup and workarounds, PPGTT enable).
  [[nodiscard]] virtual intel_mem::MemStatus reinit_gt() = 0;
  // Section 7 step 9 for one engine: the ring bring-up of section 10 resuming at `head` (the offset after the guilty request, or where
  // the ring stopped), then the engine's workarounds.
  [[nodiscard]] virtual intel_mem::MemStatus bring_up_engine(Engine engine, uint32_t head) = 0;
  // Full reset: the fence registers (section 9) and the L3 remap tables (section 14: "again after each reset").
  [[nodiscard]] virtual intel_mem::MemStatus restore_fences() = 0;
  [[nodiscard]] virtual intel_mem::MemStatus restore_l3_remap() = 0;
  // RING_IMR is an engine register: the interrupt masks of the reset engines are written again (IntelGen7Interrupts::enable()).
  [[nodiscard]] virtual intel_mem::MemStatus restore_interrupts() = 0;
  // Full reset: section 7 step 12 (RC6, RPS, the ring/IA table).
  [[nodiscard]] virtual intel_mem::MemStatus power_up() = 0;
  // The render engine's next MI_SET_CONTEXT forces a reload (section 15 step 4: the hardware's context state was lost).
  virtual void force_context_reload() = 0;

 protected:
  ~IIntelGen7ResetHooks() = default;
};

class IntelGen7Reset {
 public:
  static constexpr uint64_t kIdleBusyPollUs = 1'000;      // section 10 step 2: busy-poll 1 ms
  static constexpr uint64_t kStopRetryUs = 20'000;        // section 15 step 1: the retry's wait
  static constexpr uint64_t kHangStopUs = 100'000;        // section 15 hang policy item 3: "stop timeout"
  static constexpr uint64_t kGdrstTimeoutUs = 2'000;      // section 15 step 3
  static constexpr uint64_t kGdrstSettleUs = 50;
  static constexpr uint64_t kPollIntervalUs = 10;

  IntelGen7Reset(IIntelGen7Mmio& mmio, driver::ITimeSource& time, const Gen7Variant& variant);
  IntelGen7Reset(const IntelGen7Reset&) = delete;
  IntelGen7Reset& operator=(const IntelGen7Reset&) = delete;

  // Section 10 "Stopping a ring": STOP_RING, MODE_IDLE (1 ms busy, then up to `timeout_us` more), HEAD = TAIL, CTL = 0, HEAD = 0,
  // TAIL = 0, HEAD read back. A ring that does not idle or stop is reported in `out`, not as an error (it is tolerable before a reset).
  // BadArgument for an engine the chip lacks; NoWake if the engine could not be reached; Dead if MI_MODE reads all-ones.
  [[nodiscard]] intel_mem::MemStatus stop_ring(Engine engine, uint64_t timeout_us, StopOutcome* out);

  // The whole GT: every engine stopped (a ring that does not stop at once is stopped again with `stop_retry_us` of waiting), then
  // GDRST bit 0. Timeout if GDRST did not clear within 2 ms; Dead if it reads all-ones; NoWake if a register could not be reached.
  [[nodiscard]] intel_mem::MemStatus reset_full(uint64_t stop_retry_us = kStopRetryUs);
  // The engines of `engines` (engine_bit set) alone, through their GDRST bits. BadArgument for an empty set or an engine the chip lacks.
  [[nodiscard]] intel_mem::MemStatus reset_engines(uint32_t engines, uint64_t stop_retry_us = kStopRetryUs);

  // After reset_full(): reinit_gt, every engine's bring-up (heads[engine]), fences, L3 remap, interrupts, power-up, context reload.
  // After reset_engines(): the bring-up of each reset engine, interrupts, and the context reload if the render engine was reset. Stops
  // at the first failing step and returns its status.
  [[nodiscard]] intel_mem::MemStatus recover_full(IIntelGen7ResetHooks& hooks, const uint32_t (&heads)[kEngineCount]);
  [[nodiscard]] intel_mem::MemStatus recover_engines(IIntelGen7ResetHooks& hooks, uint32_t engines, const uint32_t (&heads)[kEngineCount]);

  static uint32_t gdrst_bit(Engine engine);
  // The engines of the chip (engine_bit set).
  uint32_t engines() const { return engines_; }
  Gen7ResetReport report() const;

 private:
  [[nodiscard]] intel_mem::MemStatus stop_for_reset(uint32_t engines, uint64_t stop_retry_us);
  [[nodiscard]] intel_mem::MemStatus gdrst(uint32_t bits);
  [[nodiscard]] bool wait_idle(uint32_t mi_mode, uint64_t timeout_us, intel_mem::MemStatus* status);

  IIntelGen7Mmio& mmio_;
  driver::ITimeSource& time_;
  Gen7Variant variant_;
  uint32_t engines_ = 0;
  mutable kernel::Mutex mutex_;
  Gen7ResetReport report_;
};

}  // namespace hardware::intel_gen7
