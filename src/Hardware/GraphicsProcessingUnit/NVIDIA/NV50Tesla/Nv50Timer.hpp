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

// PTIMER of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 5.6, 6 and 7.7): the ratio that makes the counter count nanoseconds from
// the crystal, the 64-bit time read with the high-low-high retry, loading the time, and the alarm interrupt.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv50 {

inline constexpr uint32_t kTimerIntr = 0x009100, kTimerIntrEn = 0x009140, kTimerNumerator = 0x009200, kTimerDenominator = 0x009210,
                          kTimerInputMult = 0x009220, kTimerTime0 = 0x009400, kTimerTime1 = 0x009410, kTimerAlarm0 = 0x009420;
inline constexpr uint32_t kTimerAlarmBit = 1u << 0;

struct Nv50TimerRatio {
  uint32_t numerator = 0;     // 0x9200
  uint32_t denominator = 0;   // 0x9210
  uint32_t input_mult = 0;    // 0x9220: m - 1
};

// 7.7 steps 1-3 for a crystal of `crystal_khz`; empty for 0 (no crystal) or a result that does not fit 16 bits.
[[nodiscard]] Optional<Nv50TimerRatio> nv50_timer_ratio(uint32_t crystal_khz);

// 7.7 steps 4 and 6: writes the ratio (0x9220, 0x9200, 0x9210), then disables and acknowledges the alarm (0x9140 = 0, 0x9100 = 1).
// False (nothing written) when the ratio cannot be computed.
[[nodiscard]] bool nv50_timer_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz);
// The nanosecond time (section 6): TIME_1, TIME_0, TIME_1 again, retried while the high word changes. Empty if it never settles
// (8 tries) or the device reads all-ones.
[[nodiscard]] Optional<uint64_t> nv50_timer_read(driver::IRegisterSpace& bar0);
// 7.7 step 5: high word first, then the low word.
void nv50_timer_load(driver::IRegisterSpace& bar0, uint64_t ns);
// Arms the alarm for the low time word `low_ns` (0x9420, then 0x9140 = 1).
void nv50_timer_alarm(driver::IRegisterSpace& bar0, uint32_t low_ns);
// The PTIMER interrupt (14.5): true if the alarm was pending (it is acknowledged); false if PTIMER raised nothing.
[[nodiscard]] bool nv50_timer_intr(driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_nv50
