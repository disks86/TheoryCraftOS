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

// The kernel's calibrated timestamp-counter delay as the parallel port's handshake timing. It spins (never sleeps): the waits are a few
// microseconds, taken with the port's lock held, from the polling thread or a caller's.
#pragma once
#include "Hardware/ParallelPort/PcParallelPort.hpp"
#include "Kernel/Delay.hpp"

namespace hardware {

class KernelParallelPortTiming final : public IParallelPortTiming {
 public:
  void delay_us(uint32_t us) override { delay_spin_us(us); }
};

}  // namespace hardware
