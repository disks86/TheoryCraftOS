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

// The timing formulas the EDID's standard timings and CVT 3-byte codes name (H5; see AmdEvergreenModes.hpp): the VESA Coordinated
// Video Timings (CVT 1.2, standard and reduced blanking) and the Generalized Timing Formula (GTF 1.1, default and secondary curve),
// each for a progressive mode without margins.
//
// Both formulas are written with real numbers in the standards. Kernel code has no floating point, so every step is evaluated in exact
// rational integer arithmetic: the estimated line period is kept as the fraction N / D microseconds (CVT: N = 1e6 - 550 x rate,
// D = rate x (lines + 3)), and every ROUNDDOWN or ROUND of the standard is a floor or a round-half-up of an exact quotient. The results
// are the exact values of the formulas (the floating-point reference tools agree except where a quotient falls within rounding error
// of an integer).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenModes.hpp"

namespace hardware::amd_evergreen {

// The aspect ratio CVT takes its vertical sync width from (CVT 1.2 table 3-2): 4:3 4 lines, 16:9 5, 16:10 6, 5:4 and 15:9 7, any
// other 10.
enum class CvtAspect : uint8_t { R4x3, R16x9, R16x10, R5x4, R15x9, Other };
uint32_t cvt_vsync_lines(CvtAspect aspect);

enum class CvtBlanking : uint8_t { Standard, Reduced };

// CVT 1.2 section 3.4 (standard: 550 us minimum vertical sync and back porch, 3-line front porch, 8 % horizontal sync, C' 30, M' 300,
// the 20 % duty-cycle floor, a 250 kHz clock step; negative horizontal and positive vertical sync) or section 3.5 (reduced: 460 us
// minimum vertical blank, 160-pixel blank with a 32-pixel sync 48 pixels after the active area, the 6-line back-porch minimum; positive
// horizontal and negative vertical sync). `width` is rounded down to the 8-pixel cell. False for a size or rate the formula cannot take
// (zero, a rate above 240 Hz, a width below 8, a result that does not fit the 16-bit timing fields or is not sane).
[[nodiscard]] bool cvt_timing(uint32_t width, uint32_t height, uint32_t refresh_hz, CvtAspect aspect, CvtBlanking blanking,
                              DisplayTiming* out);

// The GTF curve parameters (`GtfParameters`) are declared with the EDID decode in AmdEvergreenModes.hpp.

// GTF 1.1, vertical-rate driven (1-line front porch, 3-line sync, 550 us minimum sync and back porch, 8 % horizontal sync, the
// horizontal sync ending at the blank's middle; negative horizontal and positive vertical sync). `width` is rounded to the nearest
// 8-pixel cell. False for a size or rate the formula cannot take, or for curve parameters whose duty cycle is not between 0 and 100 %.
[[nodiscard]] bool gtf_timing(uint32_t width, uint32_t height, uint32_t refresh_hz, const GtfParameters& curve, DisplayTiming* out);

// The horizontal frequency (Hz) GTF gives a mode before its curve is chosen: rate x total lines. The secondary curve of a range-limits
// descriptor applies at and above its start frequency. 0 when the formula cannot take the mode.
uint32_t gtf_line_rate_hz(uint32_t height, uint32_t refresh_hz);

}  // namespace hardware::amd_evergreen
