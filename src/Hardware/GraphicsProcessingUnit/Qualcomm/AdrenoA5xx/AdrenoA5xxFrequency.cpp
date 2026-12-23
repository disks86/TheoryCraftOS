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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxFrequency.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRegisters.hpp"

namespace hardware::adreno_a5xx {

namespace {

// A 64-bit counter as two registers: the high half again after the low one; when it moved, the low half wrapped in between and is read again.
uint64_t read_counter(driver::IRegisterSpace& gpu, uint32_t lo, uint32_t hi) {
  const uint32_t high = gpu.read32(reg::byte(hi));
  uint32_t low = gpu.read32(reg::byte(lo));
  const uint32_t high_again = gpu.read32(reg::byte(hi));
  if (high_again != high) low = gpu.read32(reg::byte(lo));
  return uint64_t{high_again} << 32 | low;
}

// a * b / c with the product split by c (c > 0), saturated where even the parts overflow.
uint64_t mul_div(uint64_t a, uint64_t b, uint64_t c) {
  const uint64_t q = a / c, r = a % c;
  uint64_t high = 0;
  if (__builtin_mul_overflow(q, b, &high)) [[unlikely]] return ~uint64_t{0};
  uint64_t low = 0;
  if (__builtin_mul_overflow(r, b, &low)) [[unlikely]] return ~uint64_t{0};   // (r < c; not reached with this file's operands)
  const uint64_t sum = high + low / c;
  return sum < high ? ~uint64_t{0} : sum;
}

}  // namespace

BusySample read_busy_sample(driver::IRegisterSpace& gpu) {
  BusySample s;
  s.busy_cycles = read_counter(gpu, reg::kRbbmPerfctrRbbm0Lo, reg::kRbbmPerfctrRbbm0Hi);
  s.always_on = read_counter(gpu, reg::kRbbmAlwaysonCounterLo, reg::kRbbmAlwaysonCounterHi);
  return s;
}

BusyPeriod busy_period(const BusySample& from, const BusySample& to, uint64_t hz) {
  BusyPeriod p;
  // Ticks of 19.2 MHz to microseconds: ticks x 10 / 192.
  p.total_us = mul_div(to.always_on - from.always_on, 10, 192);
  const uint64_t cycles = to.busy_cycles - from.busy_cycles;
  p.busy_us = hz == 0 ? p.total_us : mul_div(cycles, 1'000'000, hz);
  p.busy_us = p.busy_us < p.total_us ? p.busy_us : p.total_us;
  return p;
}

Optional<OperatingPoint> choose_level(ArrayView<const OperatingPoint> opps, uint32_t bin_mask, uint64_t current_hz, const BusyPeriod& period) {
  const Optional<OperatingPoint> fastest = fast_rate(opps, bin_mask);
  if (!fastest) [[unlikely]] return fastest;
  // The current point (the fastest when the rate is not one of the table's).
  Optional<OperatingPoint> current;
  for (const OperatingPoint& opp : opps)
    if (opp_enabled(opp, bin_mask) && opp.hz == current_hz) current = Optional<OperatingPoint>(opp);
  if (!current) current = fastest;
  if (period.total_us == 0) return current;
  // busy x 100 > total x 90: as fast as it goes. (busy <= total, and both are below 2^64 / 100 for any period this sampler takes.)
  const uint64_t busy100 = period.busy_us * 100;
  if (busy100 > period.total_us * kUpThresholdPercent) return fastest;
  if (busy100 > period.total_us * (kUpThresholdPercent - kDownDifferentialPercent)) return current;
  // The target: share x rate / (up - down / 2) %, the share in whole percent as devfreq computes it.
  const uint64_t share = busy100 / period.total_us;
  const uint64_t target = mul_div(share, current->hz, kUpThresholdPercent - kDownDifferentialPercent / 2);
  Optional<OperatingPoint> pick;
  for (const OperatingPoint& opp : opps) {
    if (!opp_enabled(opp, bin_mask) || opp.hz < target) continue;
    if (!pick || opp.hz < pick->hz) pick = Optional<OperatingPoint>(opp);
  }
  return pick ? pick : fastest;
}

bool AdrenoA5xxFrequency::scales() const {
  uint32_t enabled = 0;
  for (const OperatingPoint& opp : opps_) enabled += opp_enabled(opp, bin_mask_);
  return enabled >= 2;
}

Optional<OperatingPoint> AdrenoA5xxFrequency::sample(driver::IRegisterSpace& gpu, uint64_t now_us) {
  if (have_sample_ && now_us - last_us_ < kFrequencyPeriodUs) return Optional<OperatingPoint>();
  const BusySample s = read_busy_sample(gpu);
  if (!have_sample_) {
    have_sample_ = true;
    last_sample_ = s;
    last_us_ = now_us;
    return Optional<OperatingPoint>();
  }
  last_ = busy_period(last_sample_, s, current_hz_);
  last_sample_ = s;
  last_us_ = now_us;
  const Optional<OperatingPoint> next = choose_level(opps_, bin_mask_, current_hz_, last_);
  if (!next || next->hz == current_hz_) return Optional<OperatingPoint>();
  return next;
}

}  // namespace hardware::adreno_a5xx
