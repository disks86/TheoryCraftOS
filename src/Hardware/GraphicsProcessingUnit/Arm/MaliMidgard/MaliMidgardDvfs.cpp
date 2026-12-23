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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliMidgard/MaliMidgardDvfs.hpp"

namespace hardware::mali_midgard {

bool MaliMidgardDvfs::add(const OperatingPoint& point) {
  if (point.hertz == 0 || count_ >= kMaxPoints) [[unlikely]] return false;
  uint32_t at = 0;
  while (at < count_ && points_[at].hertz < point.hertz) ++at;
  if (at < count_ && points_[at].hertz == point.hertz) [[unlikely]] return false;
  for (uint32_t n = count_; n > at; --n) points_[n] = points_[n - 1];
  points_[at] = point;
  ++count_;
  return true;
}

bool MaliMidgardDvfs::load_legacy(ConstByteView cells) {
  clear();
  if (cells.empty() || (cells.size() % 8) != 0) [[unlikely]] return false;
  for (uint64_t offset = 0; offset < cells.size(); offset += 8) {
    const ConstByteView pair = cells.subview(offset, 8);
    const uint32_t khz = (uint32_t{pair[0]} << 24) | (uint32_t{pair[1]} << 16) | (uint32_t{pair[2]} << 8) | pair[3];
    const uint32_t microvolts = (uint32_t{pair[4]} << 24) | (uint32_t{pair[5]} << 16) | (uint32_t{pair[6]} << 8) | pair[7];
    if (!add(OperatingPoint{uint64_t{khz} * 1000, microvolts})) [[unlikely]] {
      clear();
      return false;
    }
  }
  return true;
}

uint32_t MaliMidgardDvfs::decide(uint64_t busy_us, uint64_t period_us) const {
  if (!enabled() || period_us == 0) return current_;
  const uint64_t busy = busy_us < period_us ? busy_us : period_us;
  const uint64_t load = busy * 1000 / period_us;   // permille; busy <= period, so no overflow below 1.8e16 us
  if (load > kUpPermille) return highest();
  if (load >= kDownPermille) return current_;
  // The lowest point that keeps the work at the middle of the two thresholds.
  const uint64_t target = points_[current_].hertz / kTargetPermille * load + (points_[current_].hertz % kTargetPermille) * load / kTargetPermille;
  uint32_t chosen = 0;
  while (chosen < current_ && points_[chosen].hertz < target) ++chosen;
  return chosen;
}

}  // namespace hardware::mali_midgard
