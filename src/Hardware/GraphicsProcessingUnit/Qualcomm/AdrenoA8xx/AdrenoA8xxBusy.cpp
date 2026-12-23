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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxBusy.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxPower.hpp"

namespace hardware::adreno_a8xx {

void AdrenoA8xxBusyTracker::reset() {
  busy_ = read_busy_cycles(gmu_);
  always_on_ = read_always_on(gmu_);
  have_baseline_ = true;
}

BusySample AdrenoA8xxBusyTracker::sample() {
  BusySample out;
  const uint64_t busy = read_busy_cycles(gmu_);
  const uint64_t always_on = read_always_on(gmu_);
  const bool backwards = busy < busy_ || always_on < always_on_;
  const uint64_t busy_ticks = busy - busy_, total_ticks = always_on - always_on_;   // only used when not backwards
  if (!have_baseline_ || backwards || busy_ticks > total_ticks) {
    out.rebased = true;
  } else {
    out.busy_us = ticks_to_us(busy_ticks);
    out.total_us = ticks_to_us(total_ticks);
  }
  busy_ = busy;
  always_on_ = always_on;
  have_baseline_ = true;
  return out;
}

uint64_t gpu_timestamp_ns(adreno_gmu::AdrenoGmuRegisterMap& gmu) { return ticks_to_ns(read_always_on(gmu)); }

namespace {

// The lowest entry at or above `hz` (the highest entry when none is).
uint64_t at_least(const adreno_gmu::FrequencyTable& table, uint64_t hz) {
  for (uint32_t i = 1; i < table.count; ++i)
    if (table.entry[i].hz >= hz) return table.entry[i].hz;
  return table.max_hz();
}

}  // namespace

uint64_t choose_frequency(const adreno_gmu::FrequencyTable& table, uint64_t current_hz, const BusySample& sample, GovernorConfig config) {
  if (table.count < 2 || table.count > adreno_gmu::FrequencyTable::kMaxEntries) [[unlikely]] return 0;
  if (config.up_threshold_percent > 100 || config.down_differential_percent >= config.up_threshold_percent) config = GovernorConfig{};
  const uint64_t highest = table.max_hz();
  const uint64_t current = current_hz == 0 ? highest : current_hz;
  if (sample.total_us == 0) return at_least(table, current);
  const uint64_t busy = sample.busy_us < sample.total_us ? sample.busy_us : sample.total_us;
  if (busy * 100 > sample.total_us * config.up_threshold_percent) return highest;
  if (busy * 100 > sample.total_us * (config.up_threshold_percent - config.down_differential_percent)) return at_least(table, current);
  const uint64_t permille = busy * 1000 / sample.total_us;
  const uint64_t target = (current / 1000) * permille * 100 / (config.up_threshold_percent - config.down_differential_percent / 2);
  return at_least(table, target);
}

}  // namespace hardware::adreno_a8xx
