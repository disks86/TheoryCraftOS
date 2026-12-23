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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerTimer.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerRegisters.hpp"

namespace hardware::nv_kepler {

Optional<NvKeplerTimerSetup> nvk_timer_setup(uint32_t crystal_khz) {
  if (crystal_khz == 0) [[unlikely]] return {};
  uint64_t d = 31250;
  uint64_t n = crystal_khz;
  uint64_t m = 1;
  while (n < d * 2) {
    n += n / m;
    ++m;
  }
  while (n % 5 == 0 && d % 5 == 0) {
    n /= 5;
    d /= 5;
  }
  while (n % 2 == 0 && d % 2 == 0) {
    n /= 2;
    d /= 2;
  }
  while (n > 0xffff || d > 0xffff) {
    n >>= 1;
    d >>= 1;
  }
  if (m - 1 > 0xff || n == 0 || d == 0 || d > n) [[unlikely]] return {};
  NvKeplerTimerSetup s;
  s.multiplier = static_cast<uint32_t>(m);
  s.numerator = static_cast<uint32_t>(n);
  s.denominator = static_cast<uint32_t>(d);
  return s;
}

uint64_t nvk_timer_tick_hz(uint32_t crystal_khz, const NvKeplerTimerSetup& setup) {
  if (setup.numerator == 0) [[unlikely]] return 0;
  return uint64_t{crystal_khz} * 1000 * setup.multiplier * setup.denominator / setup.numerator;
}

NvKeplerStatus nvk_timer_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint64_t now_ns) {
  const Optional<NvKeplerTimerSetup> setup = nvk_timer_setup(crystal_khz);
  if (!setup.has_value()) [[unlikely]] return NvKeplerStatus::BadArgument;
  bar0.write32(reg::kPtimerClockSource, setup.value().multiplier - 1);   // INTERNAL_DIV 0, SELECT internal
  bar0.write32(reg::kPtimerNumerator, setup.value().numerator);
  bar0.write32(reg::kPtimerDenominator, setup.value().denominator);
  bar0.write32(reg::kPtimerTime1, static_cast<uint32_t>(now_ns >> 32));
  bar0.write32(reg::kPtimerTime0, static_cast<uint32_t>(now_ns));
  return NvKeplerStatus::Ok;
}

Optional<uint64_t> nvk_timer_read(driver::IRegisterSpace& bar0) {
  for (uint32_t attempt = 0; attempt < 8; ++attempt) {
    const uint32_t high = bar0.read32(reg::kPtimerTime1);
    const uint32_t low = bar0.read32(reg::kPtimerTime0);
    const uint32_t again = bar0.read32(reg::kPtimerTime1);
    if (high == 0xffffffffu && low == 0xffffffffu) [[unlikely]] return {};
    if (high == again) return (uint64_t{high & 0x1fffffffu} << 32) | (low & ~0x1fu);
  }
  return {};
}

void nvk_timer_alarm_arm(driver::IRegisterSpace& bar0, uint64_t deadline_ns) {
  bar0.write32(reg::kPtimerAlarm0, static_cast<uint32_t>(deadline_ns));
  bar0.write32(reg::kPtimerIntrEn0, 1);
}

void nvk_timer_alarm_disarm(driver::IRegisterSpace& bar0) { bar0.write32(reg::kPtimerIntrEn0, 0); }

bool nvk_timer_intr(driver::IRegisterSpace& bar0) {
  const uint32_t pending = bar0.read32(reg::kPtimerIntr0) & bar0.read32(reg::kPtimerIntrEn0);
  if (pending == 0xffffffffu || (pending & 1u) == 0) return false;
  bar0.write32(reg::kPtimerIntrEn0, 0);
  bar0.write32(reg::kPtimerIntr0, 1);
  return true;
}

}  // namespace hardware::nv_kepler
