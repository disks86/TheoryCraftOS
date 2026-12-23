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

// The full timings a display output can be driven with (docs/Hardware/Qualcomm/DisplayMdpDpu.md 12, 17: "DP and HDMI read EDID"): the
// 18-byte detailed timing descriptors of a monitor's EDID (VESA E-EDID 1.4 section 3.10.2: base block bytes 54..125, and the CTA-861
// extension blocks from their byte 2 offset), and the DisplayPort fail-safe mode (VESA DMT 640x480 at 60 Hz, which every DP sink must
// take). Hardware/Monitor/Edid.hpp parses the EDID for the monitor layer but keeps only sizes and rates; the INTF and the DP stream need
// the porches, sync widths and polarities, which only the descriptors hold.
//
// Pure functions over untrusted bytes: every read is bounds-checked (ByteReader-style accessors on ConstByteView).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/DisplayMdpDpu/QcomDisplayIntf.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::qcom_display {

// A mode with the pixel clock the INTF formulas leave out.
struct OutputMode {
  DisplayMode timing{};
  uint32_t pixel_khz = 0;
  bool preferred = false;   // the EDID's first detailed timing (its preferred timing mode)
};

inline constexpr uint32_t kEdidBlockBytes = 128;
inline constexpr uint32_t kDetailedTimingBytes = 18;

// One detailed timing descriptor. False for a display descriptor (pixel clock 0), an interlaced timing (the INTF drives progressive
// frames only), a descriptor shorter than 18 bytes, or a timing whose sync lies outside its blanking.
[[nodiscard]] bool decode_detailed_timing(ConstByteView descriptor, OutputMode* out);

// The detailed timings of a whole EDID (base block, then each CTA extension block in order), duplicates (same timing and clock) left
// out, the first marked preferred. Returns how many were stored (at most out.size()). Blocks past the data's end are not read.
uint32_t edid_detailed_modes(ConstByteView edid, ArrayView<OutputMode> out);

// VESA DMT 640x480 at 59.94 Hz: 25.175 MHz, 640/656/752/800, 480/490/492/525, both syncs negative.
OutputMode dp_failsafe_mode();

// The refresh rate of a timing in whole hertz (rounded); 0 for an empty frame.
uint32_t mode_refresh_hz(uint32_t pixel_khz, uint32_t htotal, uint32_t vtotal);

}  // namespace hardware::qcom_display
