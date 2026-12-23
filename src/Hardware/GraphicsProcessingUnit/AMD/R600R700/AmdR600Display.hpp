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

// What the R6xx/R7xx display sources add to the AVIVO display code of the RadeonKmsCore unit (docs/Hardware/AMD/R600R700.md
// section 12.2): the output bit-depth reduction of the DCE3 FMT block. The page flip of 12.2 (update lock, flip control, pitch, the
// R7xx high address registers first, the pending wait, unlock) is RadeonKmsCore's AmdRadeonScanout::flip, which follows the same
// steps for every AVIVO chip; AmdR600DisplayTest runs it against this unit's chips. The CRTC hung test of 12.2 is in AmdR600Reset.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Mmio.hpp"

namespace hardware::amd_r600 {

enum class AmdR600OutputKind : uint8_t {
  External,   // DVI, HDMI, DisplayPort, VGA
  Panel,      // LVDS or eDP: the ATOM tables set the panel's bit depth
};

enum class AmdR600DitherStatus : uint8_t {
  Ok,
  NoFmtBlock,   // DCE2 (R600 to RV670) has no FMT block
  LeftToAtom,   // an LVDS or eDP panel: nothing written (12.2)
  BadCrtc,      // not 0 or 1
  BadDepth,     // bits per colour other than 6, 8, 10, 12 or 16
};
const char* dither_status_name(AmdR600DitherStatus status);

// The FMT_BIT_DEPTH_CONTROL value of 12.2 for `bits_per_colour`: 6 -> spatial dither or truncate, 8 -> the same with the depth bit,
// 10 and above -> 0 (no reduction). False for any other depth.
[[nodiscard]] bool fmt_bit_depth_value(uint32_t bits_per_colour, bool dither, uint32_t* out);

// Writes FMT_BIT_DEPTH_CONTROL of `crtc` (DCE3 and DCE3.2).
[[nodiscard]] AmdR600DitherStatus program_output_depth(AmdR600Mmio& mmio, uint32_t crtc, uint32_t bits_per_colour, bool dither,
                                                       AmdR600OutputKind kind);

}  // namespace hardware::amd_r600
