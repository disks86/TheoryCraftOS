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

#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiBandwidthClocks.hpp"

namespace hardware::amd_si {

const char* bandwidth_clock_status_name(BandwidthClockStatus status) {
  switch (status) {
    case BandwidthClockStatus::Ok: return "ok";
    case BandwidthClockStatus::NoLevels: return "no DPM levels";
    case BandwidthClockStatus::ZeroClock: return "a DPM clock of 0";
    case BandwidthClockStatus::TooLarge: return "a DPM clock too large";
  }
  return "unknown";
}

bool dpm_clock_to_khz(uint32_t clock_10khz, uint32_t* khz) {
  uint32_t value = 0;
  if (__builtin_mul_overflow(clock_10khz, 10u, &value)) [[unlikely]] {
    return false;
  }
  *khz = value;
  return true;
}

namespace {

// The four chosen clocks (10 kHz) into `out`, after the zero and range checks.
BandwidthClockStatus finish(uint32_t high_sclk, uint32_t high_mclk, uint32_t low_sclk, uint32_t low_mclk, WatermarkClocks* out) {
  if ((high_sclk == 0) | (high_mclk == 0) | (low_sclk == 0) | (low_mclk == 0)) [[unlikely]] {
    return BandwidthClockStatus::ZeroClock;
  }
  WatermarkClocks clocks;
  if (!dpm_clock_to_khz(high_sclk, &clocks.high.sclk_khz) || !dpm_clock_to_khz(high_mclk, &clocks.high.mclk_khz) ||
      !dpm_clock_to_khz(low_sclk, &clocks.low.sclk_khz) || !dpm_clock_to_khz(low_mclk, &clocks.low.mclk_khz)) [[unlikely]] {
    return BandwidthClockStatus::TooLarge;
  }
  *out = clocks;
  return BandwidthClockStatus::Ok;
}

// The first and the last enabled level of a CI DPM table (count bounded by the array); false when none is enabled.
bool enabled_range(const CiDpmLevels& table, uint32_t* lowest, uint32_t* highest) {
  const uint32_t count = table.count < kCiGraphicsLevels ? table.count : kCiGraphicsLevels;
  bool found = false;
  for (uint32_t i = 0; i < count; ++i) {
    const CiDpmLevel& level = table.levels[i];
    if (!level.enabled) continue;
    if (!found) *lowest = level.value;
    *highest = level.value;
    found = true;
  }
  return found;
}

}  // namespace

BandwidthClockStatus watermark_clocks_from_levels(ArrayView<const DpmLevelClocks> levels, WatermarkClocks* out) {
  if (levels.size() == 0) [[unlikely]] {
    return BandwidthClockStatus::NoLevels;
  }
  const DpmLevelClocks& low = levels[0];
  const DpmLevelClocks& high = levels[levels.size() - 1];
  return finish(high.sclk_10khz, high.mclk_10khz, low.sclk_10khz, low.mclk_10khz, out);
}

BandwidthClockStatus watermark_clocks_current(uint32_t sclk_10khz, uint32_t mclk_10khz, WatermarkClocks* out) {
  return finish(sclk_10khz, mclk_10khz, sclk_10khz, mclk_10khz, out);
}

BandwidthClockStatus watermark_clocks_kv(const KvAdjustedState& state, const KvPlatform& platform, WatermarkClocks* out) {
  if ((state.level_count == 0) | (state.level_count > kKvMaxStateLevels)) [[unlikely]] {
    return BandwidthClockStatus::NoLevels;
  }
  const uint32_t uma = platform.boot_uma_clock_10khz;
  return finish(state.levels[state.level_count - 1].sclk_10khz, uma, state.levels[0].sclk_10khz, uma, out);
}

BandwidthClockStatus watermark_clocks_ci(const CiTables& tables, WatermarkClocks* out) {
  uint32_t sclk_low = 0, sclk_high = 0, mclk_low = 0, mclk_high = 0;
  if (!enabled_range(tables.sclk, &sclk_low, &sclk_high) || !enabled_range(tables.mclk, &mclk_low, &mclk_high)) [[unlikely]] {
    return BandwidthClockStatus::NoLevels;
  }
  return finish(sclk_high, mclk_high, sclk_low, mclk_low, out);
}

}  // namespace hardware::amd_si
