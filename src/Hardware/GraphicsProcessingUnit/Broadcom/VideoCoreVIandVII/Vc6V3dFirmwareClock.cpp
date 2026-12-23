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

#include "Hardware/GraphicsProcessingUnit/Broadcom/VideoCoreVIandVII/Vc6V3dFirmwareClock.hpp"

namespace hardware::vc6_v3d {

driver::ResourceStatus Vc6V3dFirmwareClock::set_enabled(bool on) {
  kernel::ScopedMutex guard(mutex_);
  if (!firmware_.set_clock_enabled(clock_id_, on)) [[unlikely]] {
    __atomic_fetch_add(&failures_, 1u, __ATOMIC_RELAXED);
    return driver::ResourceStatus::Failed;
  }
  return driver::ResourceStatus::Ok;
}

driver::ResourceStatus Vc6V3dFirmwareClock::set_rate(uint64_t hertz) {
  if (hertz == 0 || hertz > 0xFFFFFFFFull) [[unlikely]] return driver::ResourceStatus::Unsupported;
  kernel::ScopedMutex guard(mutex_);
  uint32_t actual = 0;
  if (!firmware_.set_clock_rate(clock_id_, static_cast<uint32_t>(hertz), &actual) || actual == 0) [[unlikely]] {
    __atomic_fetch_add(&failures_, 1u, __ATOMIC_RELAXED);
    return driver::ResourceStatus::Failed;
  }
  return driver::ResourceStatus::Ok;
}

uint64_t Vc6V3dFirmwareClock::rate() {
  kernel::ScopedMutex guard(mutex_);
  uint32_t hz = 0;
  if (!firmware_.clock_rate(clock_id_, &hz)) [[unlikely]] {
    __atomic_fetch_add(&failures_, 1u, __ATOMIC_RELAXED);
    return 0;
  }
  return hz;
}

}  // namespace hardware::vc6_v3d
