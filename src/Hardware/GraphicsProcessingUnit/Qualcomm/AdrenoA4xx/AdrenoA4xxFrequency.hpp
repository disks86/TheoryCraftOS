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

// Operating points and frequency scaling of the A4xx GPU (docs/Hardware/Qualcomm/AdrenoA4xx.md 4 and 15).
//
//   OppTable table;
//   build_opp_table(node, services.platform, chip, &table);       // the node's `operating-points`, else the SoC's points from section 4
//   ...
//   const uint32_t load = busy_permille(before, after);            // AdrenoA4xxGpu.hpp, from RBBM_PERFCTR_RBBM_1
//   const uint32_t level = choose_level(table, current, load, cooling_state);
//
// Levels count as KGSL counts its power levels: level 0 is the fastest point (the "fast rate" and the turbo level of peak-power detection), the last
// level the slowest. No GPU register sets the frequency (15): a level change sets the SoC core clock (or the operating point, when the table carries a
// voltage) and the bus bandwidth vote that goes with the rate (4).
//
// Where the points come from:
//   1. the GPU node's `operating-points` property (the version 1 binding: pairs of big-endian cells, kHz then uV);
//   2. otherwise the SoC's points of the table in section 4 (the same values the vendor and mainline device trees give). An `operating-points-v2`
//      table keeps its points in child nodes, which IPlatformBus does not describe (only nodes with a `compatible` are devices), so such a node also
//      takes the section 4 points; the source says so (status file, integration request 2).
//
// The governor (section 15 says only "the governor picks an OPP"): every 50 ms while the GPU is powered, the busy share of the interval decides.
// Above 90 % busy the fastest allowed point is taken; between 85 % and 90 % the level stays (hysteresis); below, the slowest point that is still at
// least rate x busy / 87.5 % is taken, so the next interval would be about 87.5 % busy. This is an on-demand policy with the default parameters of
// Linux's simple_ondemand devfreq governor (up threshold 90, down differential 5); the numbers are this unit's choice, not the document's. A thermal cooling state N (the node is a cooling device whose states are the OPPs) forbids the N
// fastest levels.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/PlatformDevice.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxChip.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a4xx {

inline constexpr uint32_t kMaxOperatingPoints = 16;
inline constexpr uint64_t kFrequencySampleUs = 50'000;
inline constexpr uint32_t kUpThresholdPermille = 900;
inline constexpr uint32_t kDownDifferentialPermille = 50;

inline constexpr StringView kOperatingPointsProperty = "operating-points";
inline constexpr StringView kOperatingPointsV2Property = "operating-points-v2";

struct OperatingPoint {
  uint64_t hz = 0;
  uint32_t microvolts = 0;   // 0: the table gives no voltage (the core clock's rate is set alone)
};

enum class OppSource : uint8_t {
  Catalog,            // the node names no table: the section 4 points of the part
  DeviceTree,         // the node's `operating-points`
  CatalogV2,          // the node names an `operating-points-v2` table, whose child nodes the bus does not describe
  CatalogMalformed,   // the node's `operating-points` is malformed (empty, not pairs, too many points, a zero rate): not used
};
const char* opp_source_name(OppSource source);

struct OppTable {
  OperatingPoint points[kMaxOperatingPoints];   // fastest first, no two with the same rate
  uint32_t count = 0;
  OppSource source = OppSource::Catalog;

  ArrayView<const OperatingPoint> view() const { return ArrayView<const OperatingPoint>(points, count); }
  uint32_t slowest_level() const { return count == 0 ? 0 : count - 1; }
};

// The section 4 points of the part, fastest first (A405 on MSM8939: 550, 465, 400, 220, 19.2 MHz; A420 on APQ8084: 600, 500, 389, 300, 240, 166,
// 27 MHz; A430 on MSM8994: 600, 400, 300, 150, 27 MHz; A418 on MSM8992: 600, 490, 450, 367, 300, 180, 27 MHz).
ArrayView<const uint64_t> catalog_operating_points(Part part);
void catalog_opp_table(const ChipInfo& chip, OppTable* out);

// A version 1 `operating-points` property: (kHz, uV) pairs of big-endian cells. Sorted fastest first, with repeated rates dropped (the first voltage
// listed for a rate is kept). False, with `out` untouched, for an empty property, one that is not whole pairs, more than kMaxOperatingPoints distinct
// rates or a zero rate.
[[nodiscard]] bool parse_operating_points(ConstByteView property, OppTable* out);

// The node's table (see the header comment). `bus` may be null (no device tree properties): the catalog points are taken. Always gives a table with at
// least one point.
void build_opp_table(const driver::PlatformDevice& device, const driver::IPlatformBus* bus, const ChipInfo& chip, OppTable* out);

// The governor's choice for a busy share of `busy_permille` (0..1000) at level `current`, never faster than level `ceiling` (the cooling state).
// Levels past the table are clamped to its slowest level.
uint32_t choose_level(const OppTable& table, uint32_t current, uint32_t busy_permille, uint32_t ceiling);

}  // namespace hardware::adreno_a4xx
