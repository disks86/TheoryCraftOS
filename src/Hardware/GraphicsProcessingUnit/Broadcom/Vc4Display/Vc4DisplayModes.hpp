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

// Where the display device's modes come from: the detailed timing descriptors of a monitor's EDID (base block and CTA-861 extension blocks, in the
// order the monitor lists them, the first one being its preferred mode), and, for a connector whose monitor gave no EDID, fixed tables: the CTA-861
// formats every HDMI sink must or usually accepts (VIC 1, 2, 4, 16) and the two composite TV systems of section 12.13 (525 and 625 lines).
//
// The EDID is untrusted input: every read is bounds-checked, a block whose checksum is wrong is skipped, and a descriptor whose values are out of order
// is left out.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayPixelValve.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::vc4_display {

inline constexpr uint32_t kEdidBlock = 128;
inline constexpr uint32_t kDetailedTimingBytes = 18;

// One 18-byte detailed timing descriptor (EDID 1.3/1.4 section 3.10.2). False for a display descriptor (pixel clock 0), a descriptor shorter than 18
// bytes, or values that do not make an ordered mode. Interlaced descriptors give one field; the mode is the frame (lines doubled, the odd total of DRM).
[[nodiscard]] bool decode_detailed_timing(ConstByteView descriptor, DisplayMode* out);

// The detailed timings of a whole EDID, preferred first, duplicates left out; returns how many were stored (at most out.size()).
uint32_t edid_detailed_modes(ConstByteView edid, ArrayView<DisplayMode> out);

// The CTA-861 formats offered on an HDMI connector without an EDID: 640x480p60 (VIC 1, the one every sink must take), 720x480p60 (VIC 2),
// 1280x720p60 (VIC 4), 1920x1080p60 (VIC 16).
ArrayView<const DisplayMode> hdmi_fallback_modes();
// The composite modes of 12.13: 720x480i (525 lines, NTSC family) and 720x576i (625 lines, PAL family).
const DisplayMode& tv_mode_525();
const DisplayMode& tv_mode_625();

// Refresh rate in thousandths of a hertz, as DRM counts it: frames per second, fields per second for an interlaced mode. 0 for a mode without totals.
uint32_t mode_refresh_millihz(const DisplayMode& mode);
bool same_timing(const DisplayMode& a, const DisplayMode& b);

}  // namespace hardware::vc4_display
