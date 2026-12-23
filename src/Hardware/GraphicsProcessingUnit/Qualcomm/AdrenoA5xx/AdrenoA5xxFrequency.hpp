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

// Frequency scaling of an A5xx (docs/Hardware/Qualcomm/AdrenoA5xx.md 15 "Frequency scaling"): the core clock follows the OPP table; busy time is
// RBBM_PERFCTR_RBBM_0 (countable 6, GPU busy cycles, selected by static init step 7) against the 19.2 MHz always-on counter. The GPMU is told only
// the fastest level at init; a change does not update it.
//
//   read_busy_sample()   both counters, each 64-bit value read high-low-high
//   choose_level()       the governor: from the busy share of a period and the current rate to the next enabled operating point
//   AdrenoA5xxFrequency  the sampler the device runs from poll(): a sample every kFrequencyPeriodUs while powered, restarted at every power-up
//                        (the counters start again from zero with the GPU's power)
//
// The governor is not in the document (it names only the inputs). The unit uses Linux devfreq's "simple on-demand" rule, as the msm driver does:
// above 90 % busy go to the fastest point; between 85 % and 90 % stay; below, aim at rate x busy / 88 % and take the slowest enabled point at or
// above that. The 50 ms period is devfreq's default polling interval for the msm GPU. Both are recorded in the status file as decisions.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxChip.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kBusyCountable = 6;             // RBBM_PERFCTR_RBBM_SEL_0: GPU busy cycles
inline constexpr uint64_t kFrequencyPeriodUs = 50'000;
inline constexpr uint32_t kUpThresholdPercent = 90;
inline constexpr uint32_t kDownDifferentialPercent = 5;

struct BusySample {
  uint64_t busy_cycles = 0;   // RBBM_PERFCTR_RBBM_0 (core clock cycles)
  uint64_t always_on = 0;     // RBBM_ALWAYSON_COUNTER (19.2 MHz ticks)
};
// The GPU must be powered.
BusySample read_busy_sample(driver::IRegisterSpace& gpu);

// Busy and total time of the period between two samples, in microseconds, at core rate `hz`. Counters are free-running 64-bit values: the
// difference is taken modulo 2^64. Busy is capped at the total (a rate change inside the period can make the cycle count overshoot).
struct BusyPeriod {
  uint64_t busy_us = 0, total_us = 0;
};
BusyPeriod busy_period(const BusySample& from, const BusySample& to, uint64_t hz);

// The operating point for the next period. Empty when no point is enabled. A zero total keeps the current rate's point (or the fastest one if
// the current rate is not in the table).
[[nodiscard]] Optional<OperatingPoint> choose_level(ArrayView<const OperatingPoint> opps, uint32_t bin_mask, uint64_t current_hz, const BusyPeriod& period);

class AdrenoA5xxFrequency {
 public:
  AdrenoA5xxFrequency(ArrayView<const OperatingPoint> opps, uint32_t bin_mask) : opps_(opps), bin_mask_(bin_mask) {}

  // Whether there is a choice at all (two or more enabled points).
  bool scales() const;
  // The GPU was powered up at `hz` (the fast rate): the next sample is the baseline.
  void powered_up(uint64_t hz) {
    current_hz_ = hz;
    have_sample_ = false;
  }
  // From poll() while powered: takes a sample once a period has passed and returns the point to move to, empty when nothing changes.
  [[nodiscard]] Optional<OperatingPoint> sample(driver::IRegisterSpace& gpu, uint64_t now_us);
  // The change was made (or failed: then the rate stays).
  void changed(uint64_t hz) {
    current_hz_ = hz;
    ++changes_;
  }
  uint64_t current_hz() const { return current_hz_; }
  uint32_t changes() const { return changes_; }
  const BusyPeriod& last_period() const { return last_; }

 private:
  ArrayView<const OperatingPoint> opps_;
  uint32_t bin_mask_;
  uint64_t current_hz_ = 0;
  uint64_t last_us_ = 0;
  BusySample last_sample_;
  BusyPeriod last_;
  bool have_sample_ = false;
  uint32_t changes_ = 0;
};

}  // namespace hardware::adreno_a5xx
