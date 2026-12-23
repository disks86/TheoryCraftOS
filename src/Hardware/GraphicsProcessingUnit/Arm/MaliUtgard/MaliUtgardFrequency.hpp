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

// Frequency scaling of a Mali Utgard GPU (docs/Hardware/Arm/MaliUtgard.md 15.2 and 15.4): the `core` clock follows an OPP table, with the voltage of
// regulator `mali`, chosen by an on-demand governor (up threshold 30 %, down differential 5 %, sampled every 50 ms) from the busy time, counted from
// job start to job end on either pipe.
//
//   OppTable table;
//   if (parse_operating_points(property_bytes, &table) == OppParse::Ok) ...       // the node's `operating-points` (pairs of kHz, microvolts)
//   MaliUtgardFrequency frequency;
//   frequency.configure(resources, device, table, resources->clock_rate(device, "core"));
//   ... every 50 ms: (void)frequency.sample(busy_us, elapsed_us);
//
// How a step is made: IResourceControl::set_operating_point() (the platform sets clock and voltage in its own order); where the platform answers
// Unsupported, the unit does it itself through the `mali` supply and the `core` clock: voltage first when the frequency goes up, clock first when it
// goes down, and a failed clock change puts the voltage back. A node without a `mali` supply (NotFound) scales the clock alone. A supply that refuses a
// voltage keeps the GPU at or below the points it has reached (the cap drops to the current point): running faster than the voltage allows is never
// risked.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/Driver/ResourceControl.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_utgard {

inline constexpr uint32_t kMaxOperatingPoints = 16;
inline constexpr uint64_t kFrequencySampleUs = 50'000;   // 15.2: the governor's polling interval
inline constexpr uint32_t kUpThresholdPercent = 30;      // 15.2
inline constexpr uint32_t kDownDifferentialPercent = 5;  // 15.2

struct OperatingPoint {
  uint64_t hertz = 0;
  uint32_t microvolts = 0;   // 0: the point names no voltage (the supply is left as it is)
};

// Ascending by frequency, no two with the same frequency.
struct OppTable {
  OperatingPoint points[kMaxOperatingPoints];
  uint32_t count = 0;
  // The lowest point whose frequency is at least `hertz` (the highest if none is); 0 for an empty table.
  uint32_t ceiling(uint64_t hertz) const;
  // The point whose frequency is `hertz`, or count when there is none.
  uint32_t find(uint64_t hertz) const;
};

enum class OppParse : uint8_t {
  Ok,
  Empty,         // no pairs
  BadLength,     // not a whole number of (kHz, microvolts) pairs
  ZeroFrequency, // a point of 0 kHz
  Duplicate,     // two points with one frequency
  TooMany,       // more than kMaxOperatingPoints points
};
const char* opp_parse_name(OppParse result);

// The devicetree's `operating-points` property: pairs of big-endian 32-bit cells, frequency in kHz and voltage in microvolts. The points are sorted
// ascending. `out` is left empty on any error.
[[nodiscard]] OppParse parse_operating_points(ConstByteView property, OppTable* out);

// The on-demand rule (15.2), on `busy_us` of `elapsed_us`: above the up threshold the highest point; between the threshold less the differential and the
// threshold, the current point; below, the lowest point whose frequency is at least the current one scaled so that the load would come to the middle of
// that band (threshold - differential / 2). Never above `cap`. The index of the point to run at.
uint32_t ondemand_target(const OppTable& table, uint32_t current, uint32_t cap, uint64_t busy_us, uint64_t elapsed_us);

class MaliUtgardFrequency {
 public:
  struct Statistics {
    uint64_t changes = 0, failures = 0, samples = 0;
  };

  // `resources` may be null (no scaling). `initial_hertz`: the core clock as found (0: unknown). Without a table or resources, enabled() is false. The
  // first step is taken by start().
  void configure(driver::IResourceControl* resources, const driver::PlatformDevice& device, const OppTable& table, uint64_t initial_hertz);
  // Moves to the point the clock was found at (rounded up), or to the highest point when the rate is unknown. False (scaling disabled, the clock left as
  // it was) when the platform refuses.
  [[nodiscard]] bool start();
  bool enabled() const { return enabled_; }
  // One governor step; true when the point changed.
  bool sample(uint64_t busy_us, uint64_t elapsed_us);
  // 15.4: the highest point allowed (a cooling device's limit); lowers the frequency at once when it runs above. Clamped to the table.
  void set_cap(uint32_t highest);
  uint32_t cap() const { return cap_; }
  uint32_t current() const { return current_; }
  uint64_t current_hertz() const { return enabled_ ? table_.points[current_].hertz : 0; }
  const OppTable& table() const { return table_; }
  Statistics statistics() const { return statistics_; }
  // Why scaling is off, or the last refused step: the resource status and which call it was.
  driver::ResourceStatus last_status() const { return last_status_; }
  const char* last_step() const { return last_step_; }

 private:
  [[nodiscard]] bool move_to(uint32_t index);
  [[nodiscard]] bool move_ourselves(uint32_t index, bool starting);
  driver::IResourceControl* resources_ = nullptr;
  const driver::PlatformDevice* device_ = nullptr;
  OppTable table_;
  uint64_t initial_hertz_ = 0;
  uint32_t current_ = 0, cap_ = 0;
  bool enabled_ = false, configured_ = false;
  bool platform_points_ = true;   // set_operating_point() works (false after it answered Unsupported once)
  bool has_supply_ = true;        // the node has a `mali` supply (false after NotFound)
  Statistics statistics_;
  driver::ResourceStatus last_status_ = driver::ResourceStatus::Ok;
  const char* last_step_ = "";
};

}  // namespace hardware::mali_utgard
