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

// Frequency scaling of a Mali Midgard GPU (docs/Hardware/Arm/MaliMidgard.md 15.4): the GPU has no DVFS registers; the platform's operating
// points (frequency and voltage of the core clock, from the devicetree) are switched by an on-demand policy over the busy time the job
// manager accounts, sampled every 50 ms: above 45 % load the clock goes up, below 40 % it goes down.
//
//   MaliMidgardDvfs dvfs;
//   if (!dvfs.load_legacy(property_bytes)) ...            // "operating-points": <kHz uV> pairs, big-endian cells
//   const uint32_t next = dvfs.decide(busy_us, period_us);
//   if (next != dvfs.current() && resources->set_operating_point(device, dvfs.point(next).hertz, dvfs.point(next).microvolts) == Ok)
//     dvfs.set_current(next);
//
// The document says only "raise above 45 %, lower below 40 %". How far: like Linux's simple_ondemand governor (the reference's), a load
// above the upper threshold takes the highest point, and a load below the lower one takes the lowest point whose frequency is at least
// current x load / 42.5 % (so the new load lands between the thresholds). That rule is recorded as an open gap. Not synchronized: the device
// calls it under its lock.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::mali_midgard {

struct OperatingPoint {
  uint64_t hertz = 0;
  uint32_t microvolts = 0;
};

class MaliMidgardDvfs {
 public:
  static constexpr uint32_t kMaxPoints = 32;
  static constexpr uint64_t kPeriodUs = 50'000;
  static constexpr uint32_t kUpPermille = 450, kDownPermille = 400;
  static constexpr uint32_t kTargetPermille = (kUpPermille + kDownPermille) / 2;   // 425

  // Adds a point, keeping the table sorted by frequency. False: 0 Hz, a frequency already in the table, or the table is full.
  [[nodiscard]] bool add(const OperatingPoint& point);
  // The legacy "operating-points" property: pairs of 32-bit big-endian cells, frequency in kHz then voltage in uV. False (and the table left
  // empty): an empty property, a length that is not a whole number of pairs, a 0 kHz entry, a repeated frequency, or more than kMaxPoints.
  [[nodiscard]] bool load_legacy(ConstByteView cells);
  void clear() { count_ = 0, current_ = 0; }

  uint32_t count() const { return count_; }
  bool enabled() const { return count_ >= 2; }
  const OperatingPoint& point(uint32_t index) const { return points_[index < count_ ? index : 0]; }
  uint32_t current() const { return current_; }
  void set_current(uint32_t index) { current_ = index < count_ ? index : current_; }
  uint32_t highest() const { return count_ ? count_ - 1 : 0; }

  // The point for the next period after `busy_us` of `period_us` were busy. current() when nothing changes (a period of 0, fewer than two
  // points, a load between the thresholds).
  uint32_t decide(uint64_t busy_us, uint64_t period_us) const;

 private:
  OperatingPoint points_[kMaxPoints];
  uint32_t count_ = 0;
  uint32_t current_ = 0;
};

}  // namespace hardware::mali_midgard
