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

// The kernel's ITimeSource: the uptime clock, and a wait that sleeps the thread once the scheduler runs (before that, and for waits shorter than a
// scheduler tick would make sensible, it spins on the clock).
#pragma once
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Kernel/Delay.hpp"
#include "Kernel/Thread.hpp"

namespace hardware::driver {

class KernelTimeSource final : public ITimeSource {
 public:
  // Waits shorter than this are spun: putting the thread to sleep and waking it costs more.
  static constexpr uint64_t kSpinBelowUs = 50;
  uint64_t now_us() const override { return hardware::uptime_us(); }
  void delay_us(uint64_t us) override {
    if (us < kSpinBelowUs || !kernel::running()) hardware::delay_us(us);
    else kernel::sleep_us(us);
  }
};

}  // namespace hardware::driver
