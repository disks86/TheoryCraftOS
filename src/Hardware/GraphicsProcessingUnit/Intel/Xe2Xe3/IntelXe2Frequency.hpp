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

// GT frequency (docs/Hardware/Intel/Xe2Xe3.md 15.1), the parts that are this device's rather than the GuC's:
//   - the capabilities of each GT (RP0, RPn, RPe, RPa) and the actual frequency, in units of 50/3 MHz, converted with
//     MHz = round(ratio x 50 / 3);
//   - the ring-frequency table sent to pcode at start-up (6.5 command 0x08), one entry per 50 MHz step from RPn/50 to RP0/50;
//   - the platform rules as values: the 1200 MHz floor (Battlemage and Crescent Island primary GT, every GT under device workaround
//     14022085890), the clamp of the limits to RP0, the caps of workaround 22019338487 during the restore of GGTT contents.
// SLPC itself (starting it, setting the limits, the caps around the L2 flush) is IntelUc's UcSlpc, which the GuC owner (D6) runs
// with the capabilities read here.
//
// The capability registers are not per GT (each GT has its own register); the actual frequency is the GT's copy of
// MTL_MIRROR_TARGET_WP1 (media 0x380C60). No forcewake is needed for these (6.2: the 0x138000 block is outside the GT wells), except
// for the mirror register, which the caller reads with the GT domain held.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Mmio.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Pcode.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Xe2Xe3/IntelXe2Platform.hpp"

namespace hardware::intel_xe2 {

// round(ratio x 50 / 3): ratio x 50 is never halfway between two multiples of 3, so adding 1 before the division rounds to the nearest.
constexpr uint32_t frequency_ratio_to_mhz(uint32_t ratio) { return (ratio * 50 + 1) / 3; }

inline constexpr uint32_t kRingTableStepMhz = 50;
inline constexpr uint32_t kRingRatioShift = 16;                  // PCODE_FREQ_RING_RATIO_SHIFT
inline constexpr uint32_t kMinimumFloorMhz = 1200;               // 15.1, 14022085890
inline constexpr uint32_t kGgttRestoreCapPrimaryMhz = 2133;      // 22019338487
inline constexpr uint32_t kGgttRestoreCapMediaMhz = 800;

struct Xe2FrequencyCaps {
  uint32_t rp0_mhz = 0;   // maximum
  uint32_t rpn_mhz = 0;   // minimum
  uint32_t rpe_mhz = 0;   // efficient
  uint32_t rpa_mhz = 0;   // achievable
  bool dead = false;      // the capability register read all-ones
};
Xe2FrequencyCaps read_frequency_caps(IntelXe2Mmio& mmio, Gt gt);
uint32_t read_actual_frequency_mhz(IntelXe2Mmio& mmio, Gt gt);

struct RingTableResult {
  PcodeStatus status = PcodeStatus::Ok;
  uint32_t entries = 0;   // entries pcode accepted
  bool skipped = false;   // RP0/50 is not above RPn/50: there is no range to describe, nothing was sent
};
// One command 0x08 per step f from round(RPn/50) to round(RP0/50), data word f << 16 | f (ring ratio = GT ratio), stopping at the
// first error.
[[nodiscard]] RingTableResult send_ring_frequency_table(IntelXe2Pcode& pcode, const Xe2FrequencyCaps& caps);

// The floor of the minimum frequency on this GT (0: none).
uint32_t minimum_frequency_floor_mhz(const Xe2Identity& identity, Gt gt);

struct Xe2FrequencyLimits {
  uint32_t min_mhz = 0, max_mhz = 0;
};
// The start-up limits: maximum <= RP0, minimum <= RP0, and the floor of this GT (never above RP0). `requested` 0 fields mean "the
// capability" (RPn for the minimum, RP0 for the maximum).
Xe2FrequencyLimits start_limits(const Xe2FrequencyCaps& caps, Xe2FrequencyLimits requested, uint32_t floor_mhz);
// Workaround 22019338487 during the restore of GGTT contents: minimum = min(RPe, cap), maximum = min(RP0, cap); `applies` false
// returns `current` unchanged (the limits to put back afterwards are the caller's `current`).
Xe2FrequencyLimits ggtt_restore_limits(const Xe2FrequencyCaps& caps, Gt gt, bool applies, Xe2FrequencyLimits current);

}  // namespace hardware::intel_xe2
