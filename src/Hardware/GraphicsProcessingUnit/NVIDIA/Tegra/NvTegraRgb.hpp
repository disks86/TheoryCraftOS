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

// The RGB (parallel) output on a legacy DC's own pins (docs/Hardware/Nvidia/Tegra.md 12.6, 12.7): the DC clock it asks for and the pin tables of its
// enable and disable.
//
//   const Optional<NvTegraDcClock> clock = rgb_clock(pixel_hz, parent_is_pll_d, current_dc_hz);
//   dc.enable(mode, clock.value(), NvTegraDcOutput::Rgb);
//   rgb_enable(dc, mode);           // 12.7 steps 1-5
//   ...
//   rgb_disable(dc);                // before dc.disable()
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraDc.hpp"

namespace hardware::nv_tegra {

// 12.6: with PLL_D (pll_d_out0, or pll_d2_out0 where the chip has it) as the DC clock's parent the DC clock is set to twice the pixel clock and the shift
// divider is 2; with any other parent the DC clock is left at `current_dc_hz` and the divider is dc * 2 / pixel - 2. Empty when that divider does not
// exist (the DC clock is slower than the pixel clock, or the divider is above 255) or the pixel clock is 0.
[[nodiscard]] Optional<NvTegraDcClock> rgb_clock(uint64_t pixel_hz, bool parent_is_pll_d, uint64_t current_dc_hz);

// 12.7 enable on an enabled legacy head (-EINVAL on nvdisplay, which has no RGB output, or a head that is not enabled).
[[nodiscard]] int rgb_enable(NvTegraDc& dc, const NvTegraMode& mode);
// 12.7 disable, in its order.
[[nodiscard]] int rgb_disable(NvTegraDc& dc);

}  // namespace hardware::nv_tegra
