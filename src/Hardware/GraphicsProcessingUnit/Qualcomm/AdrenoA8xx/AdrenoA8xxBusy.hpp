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

// Busy time, timestamps and the frequency choice of the A8xx (docs/Hardware/Qualcomm/AdrenoA8xx.md section 15, "Frequency scaling and busy time"):
//
// - AdrenoA8xxBusyTracker: the busy share of the GPU between two samples, from GMU_CX_GMU_POWER_COUNTER_XOCLK_0 (busy cycles of the 19.2 MHz
//   clock, selected in hw_init step 17) against GMU_ALWAYS_ON_COUNTER (the same clock), both 64-bit and read high-low-high. Both counters live
//   in the GMU's CX domain; the busy counter starts again from 0 when the GMU restarts (hw_init reprograms it), so a sample whose busy count went
//   backwards, or exceeds the elapsed time, starts a new baseline instead of reporting nonsense.
// - gpu_timestamp_ns(): MSM_PARAM_TIMESTAMP, the always-on counter in nanoseconds.
// - choose_frequency(): the operating point for the next interval. The document leaves the governor to the OS (the GMU only receives the level
//   through AdrenoGmuDcvs, HFI GX_BW_PERF_VOTE); this unit uses the ondemand rule of Linux's devfreq simple_ondemand governor with its defaults
//   (up threshold 90 %, down differential 5 %): above the threshold the highest point, inside the band the current one, below it the lowest
//   point at or above busy / (threshold - differential / 2) of the current frequency (status file, decision). Integer arithmetic only.
//
// Locking: the tracker is touched only by the device's power thread; choose_frequency() is pure.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuRegisterMap.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoGmu/AdrenoGmuVotes.hpp"

namespace hardware::adreno_a8xx {

inline constexpr uint64_t kXoclkHz = 19'200'000;
// 19.2 MHz ticks to microseconds and nanoseconds without overflow for any tick count the 64-bit counters reach in practice (below 2^64 / 625).
constexpr uint64_t ticks_to_us(uint64_t ticks) { return (ticks / 96) * 5 + (ticks % 96) * 5 / 96; }
constexpr uint64_t ticks_to_ns(uint64_t ticks) { return (ticks / 192) * 10000 + (ticks % 192) * 10000 / 192; }

struct BusySample {
  uint64_t busy_us = 0;
  uint64_t total_us = 0;
  bool rebased = false;   // the counters went backwards or disagreed: this interval was discarded and a new baseline taken
  // Busy share in per mille (0..1000); 0 with no elapsed time.
  uint32_t busy_permille() const { return total_us == 0 ? 0u : static_cast<uint32_t>(busy_us * 1000 / total_us); }
};

class AdrenoA8xxBusyTracker {
 public:
  explicit AdrenoA8xxBusyTracker(adreno_gmu::AdrenoGmuRegisterMap& gmu) : gmu_(gmu) {}
  // Takes the baseline (after every GMU start: the busy counter was reset).
  void reset();
  // The busy and total time since the last sample or reset. The first call after construction only takes the baseline (rebased).
  BusySample sample();
  // Raw values, for tests and the snapshot.
  uint64_t last_busy_ticks() const { return busy_; }
  uint64_t last_always_on_ticks() const { return always_on_; }

 private:
  adreno_gmu::AdrenoGmuRegisterMap& gmu_;
  uint64_t busy_ = 0, always_on_ = 0;
  bool have_baseline_ = false;
};

// MSM_PARAM_TIMESTAMP: GMU_ALWAYS_ON_COUNTER in nanoseconds.
uint64_t gpu_timestamp_ns(adreno_gmu::AdrenoGmuRegisterMap& gmu);

struct GovernorConfig {
  uint32_t up_threshold_percent = 90;     // devfreq simple_ondemand DFSO_UPTHRESHOLD
  uint32_t down_differential_percent = 5; // DFSO_DOWNDIFFERENCTIAL
};
// The frequency (one of `table`'s entries above 0 Hz) for the next interval, given the current one and the last sample. With no table entry
// above 0 Hz the answer is 0; with no elapsed time the current frequency is kept (or the highest point when the current one is 0). A config whose
// differential is not below its threshold, or a threshold above 100, is taken as the defaults.
uint64_t choose_frequency(const adreno_gmu::FrequencyTable& table, uint64_t current_hz, const BusySample& sample, GovernorConfig config = {});

}  // namespace hardware::adreno_a8xx
