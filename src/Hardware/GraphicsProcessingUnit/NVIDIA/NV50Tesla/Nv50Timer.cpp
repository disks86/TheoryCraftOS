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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Timer.hpp"

namespace hardware::nv_nv50 {

Optional<Nv50TimerRatio> nv50_timer_ratio(uint32_t crystal_khz) {
  if (crystal_khz == 0) [[unlikely]] return {};
  // Step 1: d is the counter rate (31.25 MHz in kHz) with the fixed internal step of 32.
  uint64_t d = 1000000 / 32, n = crystal_khz, m = 1;
  // Step 2: raise the input multiplier until the input is at least twice the counter rate.
  while (n < 2 * d) {
    n += n / m;
    m += 1;
  }
  // Step 3: reduce by 5, then by 2, then shift until both fit 16 bits.
  while (n % 5 == 0 && d % 5 == 0) n /= 5, d /= 5;
  while (n % 2 == 0 && d % 2 == 0) n /= 2, d /= 2;
  while (n > 0xffff || d > 0xffff) n >>= 1, d >>= 1;
  if (n == 0 || d == 0) [[unlikely]] return {};
  Nv50TimerRatio r;
  r.numerator = static_cast<uint32_t>(n);
  r.denominator = static_cast<uint32_t>(d);
  r.input_mult = static_cast<uint32_t>(m - 1);
  return r;
}

bool nv50_timer_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz) {
  const Optional<Nv50TimerRatio> ratio = nv50_timer_ratio(crystal_khz);
  if (!ratio.has_value()) [[unlikely]] return false;
  bar0.write32(kTimerInputMult, ratio.value().input_mult);
  bar0.write32(kTimerNumerator, ratio.value().numerator);
  bar0.write32(kTimerDenominator, ratio.value().denominator);
  bar0.write32(kTimerIntrEn, 0);
  bar0.write32(kTimerIntr, kTimerAlarmBit);
  return true;
}

Optional<uint64_t> nv50_timer_read(driver::IRegisterSpace& bar0) {
  for (uint32_t attempt = 0; attempt < 8; ++attempt) {
    const uint32_t high = bar0.read32(kTimerTime1);
    const uint32_t low = bar0.read32(kTimerTime0);
    const uint32_t again = bar0.read32(kTimerTime1);
    if (high == 0xffffffff && low == 0xffffffff) [[unlikely]] return {};
    if (high == again) return (uint64_t{high} << 32) | low;
  }
  return {};
}

void nv50_timer_load(driver::IRegisterSpace& bar0, uint64_t ns) {
  bar0.write32(kTimerTime1, static_cast<uint32_t>(ns >> 32));
  bar0.write32(kTimerTime0, static_cast<uint32_t>(ns));
}

void nv50_timer_alarm(driver::IRegisterSpace& bar0, uint32_t low_ns) {
  bar0.write32(kTimerAlarm0, low_ns);
  bar0.write32(kTimerIntrEn, kTimerAlarmBit);
}

bool nv50_timer_intr(driver::IRegisterSpace& bar0) {
  const uint32_t status = bar0.read32(kTimerIntr) & bar0.read32(kTimerIntrEn);
  if ((status & kTimerAlarmBit) == 0) return false;
  bar0.write32(kTimerIntr, kTimerAlarmBit);
  return true;
}

}  // namespace hardware::nv_nv50
