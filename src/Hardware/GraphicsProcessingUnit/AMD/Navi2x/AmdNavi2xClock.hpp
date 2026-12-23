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

// The free-running 100 MHz GPU clock counter of GC 10.3 (docs/Hardware/AMD/Navi2x.md 15.2): upper, lower, upper again, and the lower
// half read again with the second upper value when the upper half carried over in between. The words are those identification chose
// for the chip (the SMUIO segment-1 offsets of 15.2 over the discovered base). The read takes no lock: every step is a plain register
// read and the retry rule makes the result consistent.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCoreRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xIdentify.hpp"

namespace hardware::amd_navi2x {

inline constexpr uint64_t kGpuClockHz = 100000000;   // 15.2

// False when identification gave no counter words or the device answers all-ones in both halves (gone).
[[nodiscard]] bool read_gpu_clock(amd_core::AmdCoreMmio& mmio, const Navi2xIdentity& id, uint64_t* ticks);
// Ticks of the 100 MHz counter in nanoseconds (10 ns each), saturating.
constexpr uint64_t gpu_clock_ns(uint64_t ticks) { return ticks > ~uint64_t{0} / 10 ? ~uint64_t{0} : ticks * 10; }

}  // namespace hardware::amd_navi2x
