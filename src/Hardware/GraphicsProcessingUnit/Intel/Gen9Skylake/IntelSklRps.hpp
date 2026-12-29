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

// GT frequency scaling of a Gen9 GT (docs/Hardware/Intel/Gen9Skylake.md 15.3; PMINTRMSK and the PM bank of 14):
//
//   read_limits()   RP0 / RP1 / RPn from RP_STATE_CAP (big core 0x145998, fields in 50 MHz units, times 3; LP 0x138170, as read), and on big
//                   core the efficient frequency from pcode command 0x1A (bits 15:8 times 3, clamped to [RPn, RP0]); without pcode, or when
//                   the command fails, RPe = RP1 (counted in pcode_failures()). Everything is in 16.667 MHz units.
//   enable()        steps 1 to 5: RC_VIDEO_FREQ = RP1 << 23, RP_IDLE_HYSTERSIS = 0xA, the low-power mode's intervals and thresholds,
//                   RP_CONTROL = 0xD92, the first request (RPn: the GT is idle at bring-up), then PMINTRMSK = ~events with bit 31 clear and
//                   the same events unmasked in the PM bank (IntelSklInterrupts::set_pm_events, which keeps the GuC half of the bank).
//   request(f)      RPNSWREQ = f << 23, the power mode of f if it changes, RP_INTERRUPT_LIMITS = max << 23 (| min << 14 at the floor).
//   on_events()     the governor of 15.3 (intel_mem::IntelMemRpsGovernor: the step that doubles in one direction and resets on a change,
//                   clamped to the soft limits; the down timeout to RPe or the minimum).
//   submitted_after_idle()  at least RPe; waitboost() the soft maximum; park() the idle (minimum) frequency.
//   disable()       RP_CONTROL = 0, PMINTRMSK = every event masked (bit 31 still 0), the PM bank's events off.
//   ring_frequencies()  the big core ring table of 15.3 (IntelSklFrequency), from RP0 down to RPn.
//
// Power-mode register values: microseconds x clock / 16 MHz (GtClock::us_to_rps_units) for the intervals, the percentage of the interval
// register value for the thresholds.
//
// Threading: every call takes the object's mutex; IntelSklInterrupts and IntelMemPcode keep their own locks (taken inside it, never the
// other way round).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen9Skylake/IntelSklPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemPcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
}  // namespace hardware::intel_mem

namespace hardware::intel_skl {

class IntelSklInterrupts;

namespace rps {
inline constexpr uint32_t kRpStateCap = 0x145998, kLpRpStateCap = 0x138170;
inline constexpr uint32_t kRpnSwReq = 0xA008, kRcVideoFreq = 0xA00C, kRpInterruptLimits = 0xA014, kRpStat1 = 0xA01C;
inline constexpr uint32_t kRpControl = 0xA024, kRpUpThreshold = 0xA02C, kRpDownThreshold = 0xA030;
inline constexpr uint32_t kRpUpEi = 0xA068, kRpDownEi = 0xA06C, kRpIdleHysteresis = 0xA070, kPmIntrMsk = 0xA168;
inline constexpr uint32_t kControlValue = 0x00000D92;   // media turbo, hardware normal mode, is graphics, enable, busy/idle averages
inline constexpr uint32_t kIdleHysteresis = 0xA;
inline constexpr uint32_t kFrequencyShift = 23;         // RPNSWREQ, RC_VIDEO_FREQ, RP_INTERRUPT_LIMITS max; RPSTAT1 bits 31:23
inline constexpr uint32_t kLimitsMinShift = 14;
inline constexpr uint32_t kPmIntrKeepClear = 1u << 31;  // "disable redirect to GuC": always written 0 on Gen9
inline constexpr uint16_t kEvents = (1u << 5) | (1u << 4);   // up threshold, down threshold (step 3)
inline constexpr uint32_t kUpPercent = 95, kDownPercent = 85;
inline constexpr uint32_t kLowUpEiUs = 16000, kMidUpEiUs = 13000, kHighUpEiUs = 10000, kDownEiUs = 32000;
}  // namespace rps

struct IntelSklRpsLimits {
  uint32_t rp0 = 0, rp1 = 0, rpn = 0, efficient = 0;   // 16.667 MHz units
};

class IntelSklRps {
 public:
  struct Thresholds {
    uint32_t up_ei, up_threshold, down_ei, down_threshold;
  };

  // `pcode`: big core's RPe and ring table (may be null: RPe = RP1, no ring table). `interrupts`: the PM bank (may be null: the events
  // are only unmasked in PMINTRMSK, and the device instance polls).
  IntelSklRps(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemPcode* pcode, IntelSklInterrupts* interrupts,
              const IntelSklIdentity& identity, const intel_mem::GtClock& clock);
  IntelSklRps(const IntelSklRps&) = delete;
  IntelSklRps& operator=(const IntelSklRps&) = delete;

  // Invalid when RP0 reads 0 or RPn above RP0; NoWake / Dead when the capability register cannot be read.
  [[nodiscard]] intel_mem::MemStatus read_limits();
  const IntelSklRpsLimits& limits() const { return limits_; }
  uint32_t pcode_failures() const { return pcode_failures_; }

  // NotReady before read_limits(); BadArgument without a valid clock; Busy when enabled. A failed write leaves RP_CONTROL 0.
  [[nodiscard]] intel_mem::MemStatus enable();
  [[nodiscard]] intel_mem::MemStatus disable();
  bool enabled() const;

  // NotReady before read_limits(). The frequency is clamped to the soft limits.
  [[nodiscard]] intel_mem::MemStatus request(uint32_t units);
  [[nodiscard]] intel_mem::MemStatus on_events(uint16_t events);
  [[nodiscard]] intel_mem::MemStatus submitted_after_idle();
  [[nodiscard]] intel_mem::MemStatus waitboost();
  [[nodiscard]] intel_mem::MemStatus park();
  // BadArgument outside [RPn, RP0] or min above max.
  [[nodiscard]] intel_mem::MemStatus set_soft_limits(uint32_t min_units, uint32_t max_units);
  // The granted frequency (RPSTAT1 bits 31:23).
  [[nodiscard]] intel_mem::MemStatus actual(uint32_t* units);

  // Big core only (Unsupported on LP or without pcode); NotReady before read_limits(). The pcode status of a failed command as Timeout /
  // Invalid; `*written` entries were sent.
  [[nodiscard]] intel_mem::MemStatus ring_frequencies(uint32_t* written = nullptr);

  Thresholds thresholds(intel_mem::RpsBand band) const;
  static uint32_t pmintrmsk_enabled() { return ~uint32_t{rps::kEvents} & ~rps::kPmIntrKeepClear; }
  static uint32_t pmintrmsk_disabled() { return ~rps::kPmIntrKeepClear; }
  uint32_t current() const;
  intel_mem::RpsBand band() const;

 private:
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  [[nodiscard]] intel_mem::MemStatus program_band(intel_mem::RpsBand band);
  [[nodiscard]] intel_mem::MemStatus apply_locked(uint32_t units);
  [[nodiscard]] intel_mem::MemStatus write_frequency_locked(uint32_t units);

  intel_mem::IntelMemUncore& uncore_;
  intel_mem::IntelMemPcode* pcode_;
  IntelSklInterrupts* interrupts_;
  IntelSklIdentity identity_;
  intel_mem::GtClock clock_;
  mutable kernel::Mutex mutex_;
  IntelSklRpsLimits limits_;
  intel_mem::IntelMemRpsGovernor governor_;
  intel_mem::RpsBand band_ = intel_mem::RpsBand::Low;
  bool have_limits_ = false;
  bool enabled_ = false;
  bool band_programmed_ = false;
  uint32_t pcode_failures_ = 0;
};

}  // namespace hardware::intel_skl
