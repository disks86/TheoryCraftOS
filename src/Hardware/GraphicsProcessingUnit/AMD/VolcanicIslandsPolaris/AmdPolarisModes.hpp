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

// The video modes of a sink, as the display engine lights them (DisplayOutputMode: a CRTC timing and its pixel clock), from the sink's
// EDID (VolcanicIslandsPolaris.md 12, DisplayCore.md 12.15 "the EDID on connect"; the layouts are VESA E-EDID 1.4 and CTA-861):
//
// - the detailed timing descriptors (18 bytes each) of the base block (the four slots at byte 54) and of every CTA-861 extension block
//   (tag 0x02, from the offset in its byte 2 up to the checksum), in that order; the first one is the sink's preferred mode;
// - the established timings of bytes 35 and 36 that have a VESA DMT timing here (640x480, 800x600, 1024x768 at 60 Hz).
//
// Only progressive, non-stereo timings with digital separate sync are taken: the scan-out is progressive and every GFX8 output this unit
// lights is digital. Borders of a descriptor are not added to the timing (the blank is taken as given), as the display engine refuses
// unequal borders. Every byte is read through bounds-checked views: a truncated EDID gives the modes of the whole descriptors it holds.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/VolcanicIslandsPolaris/AmdPolarisDisplayEngine.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_polaris {

inline constexpr uint32_t kEdidBlockBytes = 128;
inline constexpr uint32_t kEdidDescriptorBytes = 18;

// One detailed timing descriptor (18 bytes). False for a display descriptor (pixel clock 0), a stereo, interlaced or analog-sync timing,
// an empty size, a zero sync width, or porch + sync wider than the blank.
[[nodiscard]] bool edid_descriptor_mode(ConstByteView descriptor, DisplayOutputMode* out);

// The refresh rate of a mode in thousandths of a hertz (0 for an empty total).
uint32_t mode_refresh_millihz(const DisplayOutputMode& mode);

// The VESA DMT timings this unit knows (the established timings it takes from an EDID, and the modes of a sink without one).
enum class DmtMode : uint8_t { Vga640x480At60, Svga800x600At60, Xga1024x768At60 };
inline constexpr uint32_t kDmtModeCount = 3;
DisplayOutputMode dmt_mode(DmtMode mode);

// Every mode of the EDID (descriptors first, then the established timings), at most out.size(). A mode of a size already listed is not
// listed again (the first one of a size is kept: the preferred mode, then the descriptors in the sink's order). Returns the count.
// `preferred` (may be null) is set when the base block's first descriptor gave out[0].
uint32_t edid_modes(ConstByteView edid, ArrayView<DisplayOutputMode> out, bool* preferred);

}  // namespace hardware::amd_polaris
