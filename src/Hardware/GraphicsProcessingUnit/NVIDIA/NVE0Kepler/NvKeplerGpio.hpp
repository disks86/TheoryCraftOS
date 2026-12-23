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

// The GPIO and AUX interrupt of docs/Hardware/Nvidia/NVE0Kepler.md 14.5 (PMC bit 0x00200000) with the register layout of 5.8: two
// status/enable pairs for the 32 GPIO lines (0x00dc00/0x00dc08 lines 0-15, 0x00dc80/0x00dc88 lines 16-31; in each status word bits 15:0
// are "went high" and bits 31:16 "went low"), and the AUX channel pair 0x00dc60/0x00dc68 (4 bits per port). The handled bits (status &
// enable) are written back to their status registers; the edges are reported per line for the display side (hot-plug, J1).
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKeplerGpioIntr0 = 0x00dc00, kNvKeplerGpioIntrEn0 = 0x00dc08;
inline constexpr uint32_t kNvKeplerGpioIntr1 = 0x00dc80, kNvKeplerGpioIntrEn1 = 0x00dc88;
inline constexpr uint32_t kNvKeplerAuxIntr = 0x00dc60, kNvKeplerAuxIntrEn = 0x00dc68;

struct NvKeplerGpioIntr {
  uint32_t rising = 0;    // bit n: GPIO line n went high
  uint32_t falling = 0;   // bit n: GPIO line n went low
  uint32_t aux = 0;       // 0x00dc60 & 0x00dc68 as handled (4 bits per AUX port)
  bool any() const { return (rising | falling | aux) != 0; }
};

// One pass: each pair read, status & enable written back, the edges sorted by line. DeviceLost (nothing written) when a status word
// reads all ones.
[[nodiscard]] NvKeplerStatus nvk_gpio_intr(driver::IRegisterSpace& bar0, NvKeplerGpioIntr* out);
// The edge interrupts of `lines` (bit n = line n) on or off, for rising and falling edges separately; other lines keep their enables.
void nvk_gpio_intr_enable(driver::IRegisterSpace& bar0, uint32_t lines, bool rising, bool falling, bool enable);

}  // namespace hardware::nv_kepler
