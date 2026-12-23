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

// PTIMER, the nv41 timer of every Kepler chip (docs/Hardware/Nvidia/NVE0Kepler.md 5.2, table 5.2a, 7.4 step 1, 14.2): the clock
// coefficients for a 31.25 MHz tick (so the counter counts nanoseconds), loading and reading the 64-bit time, and the alarm.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_kepler {

// The three values of 7.4 step 1: the source multiplier m (INTERNAL_MUL = m - 1, DIV = 0, SELECT internal), NUMERATOR n, DENOMINATOR d.
struct NvKeplerTimerSetup {
  uint32_t multiplier = 0;   // m; 0x009220 is written m - 1
  uint32_t numerator = 0;    // n, at most 0xffff
  uint32_t denominator = 0;  // d, at most 0xffff and not above n
};

// The computation of 7.4 step 1 from the crystal in kHz: d = 31250, n = f, m = 1; while n < 2d: n += n / m, m += 1; common factors 5
// then 2 removed; both halved until each fits 16 bits. Empty for a crystal of 0 or one whose multiplier would not fit INTERNAL_MUL
// (8 bits).
[[nodiscard]] Optional<NvKeplerTimerSetup> nvk_timer_setup(uint32_t crystal_khz);

// The tick rate the setup gives, in Hz (crystal * m * d / n): 31.25 MHz for every crystal of 1.2 (checked by the host test).
uint64_t nvk_timer_tick_hz(uint32_t crystal_khz, const NvKeplerTimerSetup& setup);

// Programs the source, numerator and denominator (0x009220, 0x009200, 0x009210 in that order), then loads `now_ns` (0x009410 high
// word first, then 0x009400). BadArgument for a crystal nvk_timer_setup refuses.
[[nodiscard]] NvKeplerStatus nvk_timer_init(driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint64_t now_ns);

// The 64-bit time in nanoseconds: high, low, high again, retried while the high words differ (at most 8 tries). TIME_1 holds bits 60:32
// (28:0) and TIME_0 bits 31:5 (bits 4:0 read 0). Empty when the high word never settles or BAR0 reads all-ones (device lost).
[[nodiscard]] Optional<uint64_t> nvk_timer_read(driver::IRegisterSpace& bar0);

// The alarm (14.2): 0x009420 = the low 32 bits of `deadline_ns`, then 0x009140 = 1. Disarm: 0x009140 = 0.
void nvk_timer_alarm_arm(driver::IRegisterSpace& bar0, uint64_t deadline_ns);
void nvk_timer_alarm_disarm(driver::IRegisterSpace& bar0);
// The interrupt: true when the alarm bit was pending and enabled; it is acknowledged (0x009100 = 1) and the alarm disarmed, since one
// alarm fires once. False (nothing written) when it was not this source.
bool nvk_timer_intr(driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_kepler
