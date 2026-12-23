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

// RC6 of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 15.2, residency counter 5.2):
//
//   enable()     the eleven steps of 15.2 in their order, with every forcewake well held: on LP parts the firmware check first (RC6 is
//                left off, NotReady, when it fails), the wake-rate limit (108 << 16 on Skylake, 54 << 16 otherwise), the evaluation
//                interval, the idle hysteresis, PWRCTX_MAXCNT = 10 of every engine of the GT, the GuC max-idle count, RC_SLEEP, the two
//                power-gating hystereses, the RC6 threshold, RC_CONTROL, and PG_ENABLE (render and media; 0 on Skylake GT3 and GT4,
//                whose power gating hangs). A write that fails leaves RC_CONTROL 0 (RC6 off) where the GT still answers.
//   park()       all engines idle, forcewake about to be dropped for long: RC_CONTROL = RC6 enable only, RC_STATE = RC6 requested.
//   unpark()     RC_CONTROL back to the value of step 10.
//   disable()    PG_ENABLE, RC_CONTROL and RC_STATE to 0, in that order.
//   residency    the counter at 0x138108: 1.28 us units on big core, 833.33 ns (count x 10000 / 12) on LP, its 32-bit wrap handled in
//                software (sample at least every 91 minutes on big core, 59 minutes on LP).
//
// The memory-and-submission unit's IntelMemRc6 programs a Gen9 column of its own document; this class follows Gen9Skylake.md where the
// two differ (the GuC max-idle write, PG_ENABLE on Skylake GT3/GT4, the LP firmware check's engines and bounds: see the status file).
//
// Threading: every call takes the object's mutex (the counter accumulator and the state); the registers are reached through
// IntelMemUncore, which serialises its own accesses.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}

namespace hardware::intel_skl {

namespace rc6 {
inline constexpr uint32_t kGucMaxIdleCount = 0xC3E4;                 // 15.2 step 6
inline constexpr uint32_t kPwrctxMaxcnt = 0x54;                      // per engine (5.1), bits 19:0
inline constexpr uint32_t kPwrctxMaxcntMask = 0xFFFFFu;
inline constexpr uint32_t kResidency = 0x138108;                     // 5.2
inline constexpr uint32_t kSkylakeWakeRateLimit = 108u << 16;        // step 2
inline constexpr uint32_t kWakeRateLimit = 54u << 16;
inline constexpr uint32_t kEvaluationInterval = 125000;              // step 3, 1.28 us units
inline constexpr uint32_t kIdleHysteresis = 25;                      // step 4
inline constexpr uint32_t kMaxIdle = 10;                             // step 5
inline constexpr uint32_t kGucMaxIdle = 0xA;                         // step 6
inline constexpr uint32_t kPgHysteresis = 250;                       // step 8
inline constexpr uint32_t kThreshold = 37500;                        // step 9 (48 ms)
inline constexpr uint32_t kControl = (1u << 31) | (1u << 27) | (1u << 18);   // step 10: hardware control, EI mode, RC6 enable
inline constexpr uint32_t kParkControl = 1u << 18;                   // parking: software forces RC6
inline constexpr uint32_t kParkState = 4u << 16;                     // RC_STATE: RC6 requested
inline constexpr uint32_t kPgRenderMedia = (1u << 0) | (1u << 1);    // step 11
inline constexpr uint32_t kCtxBaseMask = 0xFFFFFFF0u;
inline constexpr uint64_t kContextBytes = 4096;
}  // namespace rc6

struct IntelSklRc6Config {
  EngineMask engines = 0;        // the GT's engines (IntelSklTopology): PWRCTX_MAXCNT of each (step 5)
  // LP: the reserved part of stolen memory, in the address space of RC6_CTX_BASE (IntelSklMemory's stolen layout).
  uint64_t reserved_base = 0;
  uint64_t reserved_size = 0;
};

// Which condition of the LP firmware check failed (15.2), for the log and the tests.
enum class Rc6FirmwareCheck : uint8_t {
  Passed,
  Unread,             // a register could not be read (forcewake) or read all-ones
  NotInDram,          // RC6_LOCATION bit 0 clear
  OutsideReserved,    // the context page is not inside the reserved part of stolen memory
  EngineIdleWait,     // PWRCTX_MAXCNT of the render, VCS0, blitter or VECS engine is 1 or less
  Pushbus,            // PUSHBUS_CONTROL, PUSHBUS_ENABLE or PUSHBUS_SHIFT is 0
  GfxPause,           // GFXPAUSE is 0
  MiscCtrl0,          // MISC_CTRL0 is 0
};
const char* rc6_firmware_check_name(Rc6FirmwareCheck check);

enum class Rc6State : uint8_t { Off, Enabled, Parked };

class IntelSklRc6 {
 public:
  IntelSklRc6(intel_mem::IntelMemUncore& uncore, const IntelSklIdentity& identity, const IntelSklRc6Config& config);
  IntelSklRc6(const IntelSklRc6&) = delete;
  IntelSklRc6& operator=(const IntelSklRc6&) = delete;

  // 15.2 steps 1 to 11. NotReady on LP when the firmware check fails (nothing written; firmware_check() says why). Busy when already
  // enabled or parked. NoWake / Dead when the GT does not answer (RC6 is then left off).
  [[nodiscard]] intel_mem::MemStatus enable();
  // Parking and unparking. NotReady unless enabled (park) or parked (unpark).
  [[nodiscard]] intel_mem::MemStatus park();
  [[nodiscard]] intel_mem::MemStatus unpark();
  // PG_ENABLE = 0, RC_CONTROL = 0, RC_STATE = 0. Allowed in every state (also to turn off what the firmware left on).
  [[nodiscard]] intel_mem::MemStatus disable();

  // The LP firmware check alone (big core: Passed without a register access).
  [[nodiscard]] Rc6FirmwareCheck check_firmware();
  Rc6FirmwareCheck firmware_check() const { return firmware_check_; }

  // The PG_ENABLE value of step 11 for this part.
  uint32_t pg_enable_value() const;
  // The wake-rate limit of step 2 for this part.
  uint32_t wake_rate_limit() const;

  // Residency in nanoseconds since the first sample (the first call returns 0 and starts the count). NoWake / Dead on a read failure.
  [[nodiscard]] intel_mem::MemStatus residency_ns(uint64_t* ns);
  // The counter's units: nanoseconds for `count` ticks.
  uint64_t counter_ns(uint64_t count) const;

  Rc6State state() const;

 private:
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus program();
  [[nodiscard]] Rc6FirmwareCheck check_firmware_locked();
  [[nodiscard]] bool read(uint32_t offset, uint32_t* value);

  intel_mem::IntelMemUncore& uncore_;
  IntelSklIdentity identity_;
  IntelSklRc6Config config_;
  mutable kernel::Mutex mutex_;
  Rc6State state_ = Rc6State::Off;
  Rc6FirmwareCheck firmware_check_ = Rc6FirmwareCheck::Passed;
  bool counter_started_ = false;
  uint32_t counter_last_ = 0;
  uint64_t counter_ticks_ = 0;
};

}  // namespace hardware::intel_skl
