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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Timer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Registers.hpp"

namespace hardware::nv_nv30 {
namespace {

constexpr uint32_t kTargetKhz = 31250;   // the 31.25 MHz equivalent rate of section 15

}  // namespace

void nv30_timer_reduce(uint32_t* numerator, uint32_t* denominator) {
  uint32_t n = *numerator;
  uint32_t d = *denominator;
  while (n != 0 && d != 0 && n % 5 == 0 && d % 5 == 0) {
    n /= 5;
    d /= 5;
  }
  while (n != 0 && d != 0 && n % 2 == 0 && d % 2 == 0) {
    n /= 2;
    d /= 2;
  }
  while (n > 0xffffu || d > 0xffffu) {
    n >>= 1;
    d >>= 1;
  }
  *numerator = n;
  *denominator = d;
}

Nv30TimerRate nv30_timer_rate_nv41(uint32_t crystal_khz) {
  Nv30TimerRate rate;
  uint32_t m = 1;
  uint32_t n = crystal_khz;
  // Each round makes n = crystal * m (n / m is the crystal while n stays a multiple of it), so for the crystals of section 1 the loop ends
  // after at most four rounds; the bound on m keeps it finite for a zero crystal.
  while (n < 2 * kTargetKhz && m < 0x100u) {
    n += n / m;
    m += 1;
  }
  uint32_t d = kTargetKhz;
  nv30_timer_reduce(&n, &d);
  rate.numerator = n;
  rate.denominator = d;
  rate.has_clock_source = true;
  rate.clock_source = m - 1;
  return rate;
}

Nv30TimerRate nv30_timer_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint64_t now_ns) {
  Nv30TimerRate rate;
  if (chip.nv41_plus) {
    rate = nv30_timer_rate_nv41(crystal_khz);
    bar0.write32(reg::kTimerClockSource, rate.clock_source);
  } else {
    uint32_t n = bar0.read32(reg::kTimerNumerator) & 0xffffu;
    uint32_t d = bar0.read32(reg::kTimerDenominator) & 0xffffu;
    if (n == 0 || d == 0) {
      n = 1;
      d = 1;
    }
    nv30_timer_reduce(&n, &d);
    rate.numerator = n;
    rate.denominator = d;
  }
  bar0.write32(reg::kTimerNumerator, rate.numerator);
  bar0.write32(reg::kTimerDenominator, rate.denominator);
  bar0.write32(reg::kTimerTime1, static_cast<uint32_t>(now_ns >> 32));
  bar0.write32(reg::kTimerTime0, static_cast<uint32_t>(now_ns));
  return rate;
}

Optional<uint64_t> nv30_timer_read(driver::IRegisterSpace& bar0) {
  for (uint32_t i = 0; i < kNv30TimerReadTries; ++i) {
    const uint32_t high = bar0.read32(reg::kTimerTime1);
    const uint32_t low = bar0.read32(reg::kTimerTime0);
    if (bar0.read32(reg::kTimerTime1) == high) return (uint64_t{high} << 32) | low;
  }
  return {};
}

void nv30_timer_arm(driver::IRegisterSpace& bar0, uint64_t at_ns) {
  bar0.write32(reg::kTimerAlarm0, static_cast<uint32_t>(at_ns));
  bar0.write32(reg::kTimerIntrEn, 1);
}

void nv30_timer_disarm(driver::IRegisterSpace& bar0) { bar0.write32(reg::kTimerIntrEn, 0); }

bool nv30_timer_interrupt(driver::IRegisterSpace& bar0) {
  const uint32_t status = bar0.read32(reg::kTimerIntr);
  if ((status & 1u) == 0 || status == 0xffffffffu) return false;
  bar0.write32(reg::kTimerIntr, 1);
  return true;
}

}  // namespace hardware::nv_nv30
