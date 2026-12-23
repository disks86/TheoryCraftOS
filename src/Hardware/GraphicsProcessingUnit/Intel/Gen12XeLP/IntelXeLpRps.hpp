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

// GT frequency control of Xe-LP without SLPC (docs/Hardware/Intel/Gen12XeLP.md 15.3), with the hardware's autonomous up/down events:
//
//  - the limits: RP_STATE_CAP (0x145998), FREQ_INFO_REC (0x145ef0) and the efficient frequency from PCODE command 0x1a, read through the
//    wave 1 IntelMemRps (its gen 11/12 path is the document's), the software limits, boost and idle frequencies from them;
//  - the ring (LLC) frequency table on the integrated parts (wave 1 program_ring_frequencies: ring = g, ia = 0), none on DG1;
//  - the idle hysteresis, the up/down intervals and thresholds of the three power modes in units of 16 timestamp ticks, RP_CONTROL,
//    the power-mode transitions with their hysteresis, and after each change RP_INTERRUPT_LIMITS and PMINTRMSK;
//  - the interrupt handling: up-threshold doubles the step up, down-timeout goes to the efficient frequency (or the minimum), down-threshold
//    doubles the step down, clamped to the software limits; a boost jumps to the boost frequency.
//
// This replaces the wave 1 unit's gen 12 sampling timer (IntelMemRps::timer_sample), which the document does not describe for these parts
// (status file, integration request R7). With the GuC running SLPC none of this is used.
//
// Threading: every entry takes the object's mutex; on_events() runs from the GT interrupt's thread (it writes registers and may wait for a
// forcewake acknowledgement), never from the hard interrupt itself.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen12XeLP/IntelXeLpPlatform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemClock.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemRps.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Kernel/Sync.hpp"

namespace hardware::intel_mem {
class IntelMemUncore;
class IntelMemPcode;
class IntelMemInterrupts;
}

namespace hardware::intel_xelp {

enum class XeLpPowerMode : uint8_t { Low, Between, High };

// 15.3 registers.
namespace rps {
inline constexpr uint32_t kRpnSwReq = 0xa008, kRpInterruptLimits = 0xa014, kRpControl = 0xa024, kRpUpThreshold = 0xa02c;
inline constexpr uint32_t kRpDownThreshold = 0xa030, kRpUpEi = 0xa068, kRpDownEi = 0xa06c, kRpIdleHysteresis = 0xa070;
inline constexpr uint32_t kPmIntrMsk = 0xa168, kRpStat1 = 0x1381b4;
inline constexpr uint32_t kRpControlValue = (1u << 7) | (2u << 9) | (1u << 8) | (2u << 3) | 2u;
inline constexpr uint32_t kIdleHysteresis = 10;
// PMINTRMSK bits (1 = masked).
inline constexpr uint32_t kDownEiExpired = 1u << 1, kUpEiExpired = 1u << 2, kDownThreshold = 1u << 4, kUpThreshold = 1u << 5;
inline constexpr uint32_t kDownTimeout = 1u << 6, kAratExpired = 1u << 9, kRedirectToGuc = 1u << 31;
// The intervals of each power mode (microseconds) and the thresholds (percent).
inline constexpr uint32_t kUpEiUs[3] = {16000, 13000, 10000}, kDownEiUs = 32000;
inline constexpr uint32_t kUpPercent = 95, kDownPercent = 85;
}  // namespace rps

struct XeLpRpsThresholds {
  uint32_t up_ei = 0, up_threshold = 0, down_ei = 0, down_threshold = 0;
};
// The interval and threshold register values of a power mode: ceil(time_ns x timestamp_Hz / 10^9 / 16), the interval as microseconds
// and the threshold time interval x percentage x 10 ns. Zero values for an unknown clock.
XeLpRpsThresholds rps_thresholds(XeLpPowerMode mode, const intel_mem::GtClock& clock);
// PMINTRMSK after a change to ratio v (15.3 step 2): up-interval-expired and up-threshold unmasked only below the maximum, up-interval-
// expired, down-threshold and down-timeout only above the minimum, ARAT expired unmasked when the GuC submits; bit 31 (redirect to the
// GuC) kept 0 (the wave 1 document's must-be-zero bit); every other bit masked.
uint32_t pmintrmsk_value(uint32_t v, uint32_t soft_min, uint32_t soft_max, bool guc_submission);
// RP_INTERRUPT_LIMITS after a change to v: the maximum soft limit << 23, the minimum << 14 only when v is at or below it.
uint32_t interrupt_limits_value(uint32_t v, uint32_t soft_min, uint32_t soft_max);
// The power-mode transition for a new ratio (15.3): `from` the current mode, `current` the ratio before the change.
XeLpPowerMode next_power_mode(XeLpPowerMode from, uint32_t current, uint32_t v, const intel_mem::RpsLimits& limits, uint32_t soft_min,
                              uint32_t soft_max, bool interactive);

class IntelXeLpRps {
 public:
  IntelXeLpRps(intel_mem::IntelMemUncore& uncore, intel_mem::IntelMemPcode* pcode, intel_mem::IntelMemInterrupts* interrupts,
               const XeLpIdentity& identity, const intel_mem::GtClock& clock, bool guc_submission);
  IntelXeLpRps(const IntelXeLpRps&) = delete;
  IntelXeLpRps& operator=(const IntelXeLpRps&) = delete;

  // The limits (wave 1). Software limits, boost (maximum) and idle (minimum) start from them.
  [[nodiscard]] intel_mem::MemStatus read_limits();
  const intel_mem::RpsLimits& limits() const { return limits_; }
  // The ring frequency table: Unsupported on DG1 (no shared LLC); NotReady before read_limits().
  [[nodiscard]] intel_mem::MemStatus program_ring_table();

  // Idle hysteresis = 10, then the minimum frequency requested (which programs the low power mode, the interrupt limits and PMINTRMSK),
  // then the PM events unmasked in the GT interrupt (when `interrupts` was given). NotReady before read_limits(); BadArgument without a
  // timestamp clock.
  [[nodiscard]] intel_mem::MemStatus enable();
  // RP_CONTROL = 0, PMINTRMSK masked (bit 31 and, with GuC submission, bit 9 left 0), the PM events off.
  [[nodiscard]] intel_mem::MemStatus disable();

  // Requests a ratio, clamped to the software limits: the power mode updated (its registers written when it changes), RPNSWREQ = ratio
  // << 23, then RP_INTERRUPT_LIMITS and PMINTRMSK.
  [[nodiscard]] intel_mem::MemStatus request(uint32_t ratio);
  // The interrupt events (intel_mem::kPm* bits): the step algorithm of 15.3. Events other than the three it uses change nothing.
  [[nodiscard]] intel_mem::MemStatus on_events(uint16_t events);
  [[nodiscard]] intel_mem::MemStatus boost();
  [[nodiscard]] intel_mem::MemStatus idle();
  // BadArgument outside [RPn, RP0] or min > max; the current ratio is clamped into the new limits.
  [[nodiscard]] intel_mem::MemStatus set_soft_limits(uint32_t min, uint32_t max);
  // An interactive client forces the high power mode (applied at the next change).
  void set_interactive(bool interactive);

  // RPSTAT1 bits 19:11.
  [[nodiscard]] intel_mem::MemStatus actual(uint32_t* ratio);
  static constexpr uint32_t to_mhz(uint32_t ratio) { return ratio * 50 / 3; }

  uint32_t current() const { return current_; }
  int32_t last_step() const { return last_step_; }
  XeLpPowerMode power_mode() const { return mode_; }
  uint32_t soft_min() const { return soft_min_; }
  uint32_t soft_max() const { return soft_max_; }

 private:
  [[nodiscard]] intel_mem::MemStatus request_locked(uint32_t ratio, bool force_mode);
  [[nodiscard]] intel_mem::MemStatus write_mode(XeLpPowerMode mode);
  [[nodiscard]] intel_mem::MemStatus write(uint32_t offset, uint32_t value);
  uint32_t clamp(int64_t ratio) const;

  intel_mem::IntelMemUncore& uncore_;
  intel_mem::IntelMemInterrupts* interrupts_;
  intel_mem::GtClock clock_;
  bool guc_submission_;
  bool local_memory_;
  intel_mem::IntelMemRps wave1_;   // limits and the ring table only (its gen 12 enable is not used)
  intel_mem::RpsLimits limits_;
  bool have_limits_ = false;
  bool enabled_ = false;
  bool mode_written_ = false;
  bool interactive_ = false;
  XeLpPowerMode mode_ = XeLpPowerMode::Low;
  uint32_t soft_min_ = 0, soft_max_ = 0, current_ = 0;
  int32_t last_step_ = 0;
  kernel::Mutex mutex_;
};

}  // namespace hardware::intel_xelp
