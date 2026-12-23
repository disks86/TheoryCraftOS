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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliUtgard/MaliUtgardFrequency.hpp"
#include "Utility/ByteStream.hpp"

namespace hardware::mali_utgard {

namespace {
constexpr StringView kClock = "core";
constexpr StringView kSupply = "mali";
}  // namespace

const char* opp_parse_name(OppParse result) {
  switch (result) {
    case OppParse::Ok: return "ok";
    case OppParse::Empty: return "no operating points";
    case OppParse::BadLength: return "operating-points is not a list of (kHz, microvolts) pairs";
    case OppParse::ZeroFrequency: return "an operating point of 0 kHz";
    case OppParse::Duplicate: return "two operating points with one frequency";
    case OppParse::TooMany: return "more than 16 operating points";
  }
  return "?";
}

uint32_t OppTable::ceiling(uint64_t hertz) const {
  if (count == 0) return 0;
  for (uint32_t i = 0; i < count; ++i)
    if (points[i].hertz >= hertz) return i;
  return count - 1;
}

uint32_t OppTable::find(uint64_t hertz) const {
  for (uint32_t i = 0; i < count; ++i)
    if (points[i].hertz == hertz) return i;
  return count;
}

OppParse parse_operating_points(ConstByteView property, OppTable* out) {
  *out = OppTable{};
  if (property.empty()) [[unlikely]] return OppParse::Empty;
  if (property.size() % 8 != 0) [[unlikely]] return OppParse::BadLength;
  if (property.size() / 8 > kMaxOperatingPoints) [[unlikely]] return OppParse::TooMany;
  OppTable table;
  ByteReader in(property);
  while (!in.at_end()) {
    const uint32_t khz = in.be32();
    const uint32_t microvolts = in.be32();
    if (!in.ok()) [[unlikely]] return OppParse::BadLength;
    if (khz == 0) [[unlikely]] return OppParse::ZeroFrequency;
    const OperatingPoint point{uint64_t{khz} * 1000, microvolts};
    // Insertion into the sorted part (at most 16 points).
    uint32_t at = table.count;
    while (at > 0 && table.points[at - 1].hertz > point.hertz) {
      table.points[at] = table.points[at - 1];
      --at;
    }
    if (at > 0 && table.points[at - 1].hertz == point.hertz) [[unlikely]] return OppParse::Duplicate;
    table.points[at] = point;
    ++table.count;
  }
  *out = table;
  return OppParse::Ok;
}

uint32_t ondemand_target(const OppTable& table, uint32_t current, uint32_t cap, uint64_t busy_us, uint64_t elapsed_us) {
  if (table.count == 0) return 0;
  const uint32_t highest = cap < table.count - 1 ? cap : table.count - 1;
  current = current < highest ? current : highest;
  if (elapsed_us == 0) return current;
  // Both scaled down until busy * 1000 cannot overflow (only for a sample longer than years).
  while (elapsed_us > (uint64_t{1} << 40)) {
    elapsed_us >>= 1;
    busy_us >>= 1;
  }
  if (elapsed_us == 0) return current;
  busy_us = busy_us < elapsed_us ? busy_us : elapsed_us;
  if (busy_us * 100 > elapsed_us * kUpThresholdPercent) return highest;
  if (busy_us * 100 > elapsed_us * (kUpThresholdPercent - kDownDifferentialPercent)) return current;
  // The frequency at which this work would load the GPU to threshold - differential / 2: f * load / (that), in permille.
  const uint64_t permille = busy_us * 1000 / elapsed_us;                                   // <= 1000
  constexpr uint64_t kBandMiddleX10 = 10 * kUpThresholdPercent - 5 * kDownDifferentialPercent;   // (up - down / 2) * 10: permille over percent
  const uint64_t target = table.points[current].hertz * permille / kBandMiddleX10;
  const uint32_t index = table.ceiling(target);
  return index < highest ? index : highest;
}

void MaliUtgardFrequency::configure(driver::IResourceControl* resources, const driver::PlatformDevice& device, const OppTable& table, uint64_t initial_hertz) {
  resources_ = resources;
  device_ = &device;
  table_ = table;
  initial_hertz_ = initial_hertz;
  current_ = 0;
  cap_ = table.count ? table.count - 1 : 0;
  enabled_ = false;
  configured_ = resources != nullptr && table.count != 0;
  platform_points_ = true;
  has_supply_ = device.reference(driver::PlatformReferenceKind::Supply, kSupply) != nullptr;
  statistics_ = Statistics{};
  last_status_ = configured_ ? driver::ResourceStatus::Ok : driver::ResourceStatus::NotFound;
  last_step_ = configured_ ? "" : "no operating points";
}

bool MaliUtgardFrequency::start() {
  enabled_ = false;
  if (!configured_) return false;
  const uint32_t exact = initial_hertz_ ? table_.find(initial_hertz_) : table_.count;
  if (exact < table_.count) {
    // The firmware left the clock at a point of the table (and its voltage with it).
    current_ = exact;
    enabled_ = true;
    return true;
  }
  // Unknown, or between points: up to the next point (the highest when unknown). The target is at least the present frequency, so setting the
  // voltage first is safe whatever the clock is now.
  const uint32_t target = initial_hertz_ ? table_.ceiling(initial_hertz_) : table_.count - 1;
  if (platform_points_) {
    const driver::ResourceStatus status = resources_->set_operating_point(*device_, table_.points[target].hertz, table_.points[target].microvolts);
    if (status == driver::ResourceStatus::Ok) {
      current_ = target;
      enabled_ = true;
      return true;
    }
    if (status != driver::ResourceStatus::Unsupported) [[unlikely]] {
      last_status_ = status;
      last_step_ = "operating point";
      return false;
    }
    platform_points_ = false;
  }
  if (!move_ourselves(target, true)) [[unlikely]] return false;
  enabled_ = true;
  return true;
}

bool MaliUtgardFrequency::move_ourselves(uint32_t index, bool starting) {
  const OperatingPoint& to = table_.points[index];
  const OperatingPoint& from = table_.points[current_];
  const bool up = starting || index > current_;   // (at the start the step counts as going up: the voltage first)
  if (up) {
    if (has_supply_ && to.microvolts != 0) {
      const driver::ResourceStatus status = resources_->supply_set_voltage(*device_, kSupply, to.microvolts, to.microvolts);
      if (status == driver::ResourceStatus::NotFound) {
        has_supply_ = false;   // the platform knows no `mali` regulator: the clock alone
      } else if (status != driver::ResourceStatus::Ok) [[unlikely]] {
        // The voltage cannot follow: never go faster than now.
        if (!starting) cap_ = current_;
        last_status_ = status;
        last_step_ = "mali supply voltage";
        return false;
      }
    }
    const driver::ResourceStatus clock = resources_->clock_set_rate(*device_, kClock, to.hertz);
    if (clock != driver::ResourceStatus::Ok) [[unlikely]] {
      if (!starting && has_supply_ && from.microvolts != 0) (void)resources_->supply_set_voltage(*device_, kSupply, from.microvolts, from.microvolts);
      last_status_ = clock;
      last_step_ = "core clock rate";
      return false;
    }
    current_ = index;
    return true;
  }
  const driver::ResourceStatus clock = resources_->clock_set_rate(*device_, kClock, to.hertz);
  if (clock != driver::ResourceStatus::Ok) [[unlikely]] {
    last_status_ = clock;
    last_step_ = "core clock rate";
    return false;
  }
  current_ = index;
  if (has_supply_ && to.microvolts != 0) {
    const driver::ResourceStatus status = resources_->supply_set_voltage(*device_, kSupply, to.microvolts, to.microvolts);
    if (status == driver::ResourceStatus::NotFound) {
      has_supply_ = false;
    } else if (status != driver::ResourceStatus::Ok) [[unlikely]] {
      // (a higher voltage than the clock needs is safe; the step is made, the voltage stays where it was)
      last_status_ = status;
      last_step_ = "mali supply voltage";
    }
  }
  return true;
}

bool MaliUtgardFrequency::move_to(uint32_t index) {
  if (platform_points_) {
    const driver::ResourceStatus status = resources_->set_operating_point(*device_, table_.points[index].hertz, table_.points[index].microvolts);
    if (status == driver::ResourceStatus::Ok) {
      current_ = index;
      return true;
    }
    if (status != driver::ResourceStatus::Unsupported) [[unlikely]] {
      last_status_ = status;
      last_step_ = "operating point";
      return false;
    }
    platform_points_ = false;   // the platform leaves clock and voltage to the unit
  }
  return move_ourselves(index, false);
}

bool MaliUtgardFrequency::sample(uint64_t busy_us, uint64_t elapsed_us) {
  if (!enabled_) return false;
  ++statistics_.samples;
  const uint32_t target = ondemand_target(table_, current_, cap_, busy_us, elapsed_us);
  if (target == current_) return false;
  if (!move_to(target)) [[unlikely]] {
    ++statistics_.failures;
    return false;
  }
  ++statistics_.changes;
  return true;
}

void MaliUtgardFrequency::set_cap(uint32_t highest) {
  if (table_.count == 0) return;
  cap_ = highest < table_.count - 1 ? highest : table_.count - 1;
  if (!enabled_ || current_ <= cap_) return;
  if (move_to(cap_)) {
    ++statistics_.changes;
  } else {
    ++statistics_.failures;
  }
}

}  // namespace hardware::mali_utgard
