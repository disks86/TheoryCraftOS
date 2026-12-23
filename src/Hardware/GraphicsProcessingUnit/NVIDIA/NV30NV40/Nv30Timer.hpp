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

// PTIMER (docs/Hardware/Nvidia/NV30NV40.md sections 5, 6 "Reading PTIMER", 7 step 8, 14 and 15 "Reference clock and PTIMER"): the
// counter rate, the current time, the torn-read-safe read loop and the alarm interrupt.
//
// The rate: on NV41 and later the input is the crystal times an internal multiplier chosen so that the input is at least twice the
// 31.25 MHz target, and NUMERATOR / DENOMINATOR are that ratio reduced; on Rankine and NV40 (and NV45, see Nv30Chip.hpp) the input clock is
// unknown, so the values the VBIOS left are read back (1 and 1 when either is 0), reduced the same way and written back.
//
// Nothing here allocates or waits. The interrupt routine (nv30_timer_interrupt) only reads and writes PTIMER registers, so it may run in
// the fast interrupt routine.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV30NV40/Nv30Chip.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_nv30 {

struct Nv30TimerRate {
  uint32_t numerator = 1;
  uint32_t denominator = 1;
  bool has_clock_source = false;   // NV41 and later: CLOCK_SOURCE was written
  uint32_t clock_source = 0;       // the value written (bits 7:0 multiplier minus one)
};

// Step 2 of section 15: removes the common factors 5 and 2 (5 first, while both divide), then shifts both right until each fits 16 bits.
void nv30_timer_reduce(uint32_t* numerator, uint32_t* denominator);

// The rate for NV41 and later from the crystal (kHz): the multiplier loop of step 1, then the reduction.
Nv30TimerRate nv30_timer_rate_nv41(uint32_t crystal_khz);

// Programs the rate (CLOCK_SOURCE on NV41+, then NUMERATOR and DENOMINATOR) and sets the counter to `now_ns` (TIME_1 before TIME_0).
// The alarm enable is not touched (nv30_timer_disarm). Returns what it wrote.
Nv30TimerRate nv30_timer_init(const Nv30Chip& chip, driver::IRegisterSpace& bar0, uint32_t crystal_khz, uint64_t now_ns);

// The 64-bit nanosecond counter, read TIME_1, TIME_0, TIME_1 until both high reads match (section 6). Empty when they never match within
// kNv30TimerReadTries rounds (registers that return garbage; a chip that fell off the bus reads all-ones, which the caller checks).
inline constexpr uint32_t kNv30TimerReadTries = 16;
[[nodiscard]] Optional<uint64_t> nv30_timer_read(driver::IRegisterSpace& bar0);

// Arms the alarm: ALARM_0 = low 32 bits of `at_ns` (only bits 31:5 are compared), INTR_EN = 1.
void nv30_timer_arm(driver::IRegisterSpace& bar0, uint64_t at_ns);
// No alarm pending (and at shutdown): INTR_EN = 0.
void nv30_timer_disarm(driver::IRegisterSpace& bar0);

// The PTIMER half of the interrupt handler: true when the alarm fired (it is acknowledged by writing bit 0 of INTR); false when PTIMER
// has nothing pending.
[[nodiscard]] bool nv30_timer_interrupt(driver::IRegisterSpace& bar0);

}  // namespace hardware::nv_nv30
