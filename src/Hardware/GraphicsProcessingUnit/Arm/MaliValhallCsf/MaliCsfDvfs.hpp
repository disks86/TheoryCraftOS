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

// DVFS of a Mali CSF GPU (docs/Hardware/Arm/MaliValhallCsf.md 15.1): the simple on-demand rule with an up threshold of 45 % and a down
// differential of 5 %, sampled every 50 ms; busy time is the time with any group resident and busy (the scheduler's report_idle(), 10.6 step 7);
// the operating point changes through IResourceControl::set_operating_point (the `core` clock rate and the regulator voltages of the OPP table).
//
// The rule, per 50 ms window with load = busy / total:
//   - load above 45 %: the highest operating point;
//   - load above 40 % (45 - 5): keep the current one;
//   - otherwise the frequency that would put the load at 42.5 % (45 - 5 / 2): current * busy / total * 100 / 42.5, rounded up to the next operating
//     point of the table.
//   A window with no time, or an unknown current frequency, goes to the highest point.
//
// Unit decisions:
//   - The OPP table comes from the caller (set_table): the shared layer has no way to read the devicetree's `operating-points-v2` table (its
//     nodes are not devices; integration request R2 of the status file). Without a table poll() answers Unsupported and the clock stays as the
//     firmware set it.
//   - A failed set_operating_point keeps the old point (and its voltage) and is reported; the next window tries again.
//   - While suspended the window is restarted at resume, so the time off does not count as idle.
//
// Locking: one kernel::Mutex; set_busy() may come from the scheduler (under its lock), poll() from the device's timer.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Kernel/Sync.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kDvfsUpThreshold = 45, kDvfsDownDifferential = 5;
inline constexpr uint64_t kDvfsPeriodUs = 50'000;
inline constexpr uint32_t kMaxOperatingPoints = 32;

struct OperatingPoint {
  uint64_t hertz = 0;
  uint32_t microvolts = 0;
};

// The on-demand rule above: the wanted frequency (before rounding to the table), `max_hz` for "the highest point".
constexpr uint64_t ondemand_target(uint64_t busy_us, uint64_t total_us, uint64_t current_hz, uint64_t max_hz) {
  if (total_us == 0 || current_hz == 0) return max_hz;
  // (large windows are scaled down together so that the products below stay in 64 bits)
  while (busy_us >= (uint64_t{1} << 24) || total_us >= (uint64_t{1} << 24)) {
    busy_us >>= 7;
    total_us >>= 7;
  }
  if (total_us == 0) return max_hz;
  if (busy_us * 100 > total_us * kDvfsUpThreshold) return max_hz;
  if (busy_us * 100 > total_us * (kDvfsUpThreshold - kDvfsDownDifferential)) return current_hz;
  // current * busy / total * 100 / 42.5 = current * busy * 200 / (total * 85)
  const uint64_t scaled = busy_us * (current_hz >> 10) / total_us;   // (in units of 1024 Hz: GPU clocks stay below 2^40 Hz)
  return (scaled * 200 / ((kDvfsUpThreshold * 2) - kDvfsDownDifferential)) << 10;
}
static_assert(ondemand_target(50, 100, 400'000'000, 800'000'000) == 800'000'000);   // 50 %: the top
static_assert(ondemand_target(42, 100, 400'000'000, 800'000'000) == 400'000'000);   // 42 %: kept
static_assert(ondemand_target(0, 100, 400'000'000, 800'000'000) == 0);
static_assert(ondemand_target(1, 0, 400'000'000, 800'000'000) == 800'000'000);

class MaliCsfDvfs {
 public:
  // `control` may be null (no resource service: poll() answers Unsupported).
  MaliCsfDvfs(driver::IResourceControl* control, const driver::PlatformDevice& device, driver::ITimeSource& time)
      : control_(control), device_(device), time_(time) {}
  MaliCsfDvfs(const MaliCsfDvfs&) = delete;
  MaliCsfDvfs& operator=(const MaliCsfDvfs&) = delete;

  // The OPP table, ascending by frequency, and the frequency the clock runs at now (0: unknown). InvalidArgument: empty, more than
  // kMaxOperatingPoints, a zero frequency, or not strictly ascending.
  [[nodiscard]] Status set_table(ArrayView<const OperatingPoint> table, uint64_t current_hz);
  // The scheduler's report (10.6 step 7): some group busy, or every picked group idle.
  void set_busy(bool busy);
  // Runs the rule when a 50 ms window has passed: Ok (also when nothing was due or nothing changed), Unsupported (no table or no resource
  // service), NoPower (set_operating_point failed: the old point is kept).
  [[nodiscard]] Status poll();
  uint64_t next_poll_us();
  // 15.2: the window stops while the GPU is off and starts again at resume.
  void suspend();
  void resume();

  uint64_t current_hz();
  uint32_t last_load_percent();
  uint32_t changes();

 private:
  void restart_window(uint64_t now);

  driver::IResourceControl* control_;
  const driver::PlatformDevice& device_;
  driver::ITimeSource& time_;
  kernel::Mutex mutex_;
  OperatingPoint table_[kMaxOperatingPoints];
  uint32_t points_ = 0;
  uint64_t current_hz_ = 0;
  bool busy_ = false, suspended_ = false;
  uint64_t window_start_ = 0, busy_since_ = 0, busy_accumulated_ = 0;
  uint32_t last_load_ = 0, changes_ = 0;
};

}  // namespace hardware::mali_csf
