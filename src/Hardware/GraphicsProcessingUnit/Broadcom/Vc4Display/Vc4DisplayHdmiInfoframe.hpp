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

// The infoframes the HDMI encoder sends (docs/Hardware/Broadcom/Vc4Display.md section 12.7 "Post-enable" step 4 and "Infoframes (packet RAM)") and
// their packing into a 0x24-byte packet RAM slot. The frame layouts are CTA-861's: a three-byte header (type, version, length), a checksum that makes the
// bytes sum to 0, then the payload. The AVI frame starts from the shared helper (hardware::Hdmi::avi_infoframe: VIC, picture aspect, pixel repetition) and
// adds what that helper leaves at its defaults: the output format, colorimetry and quantization.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Broadcom/Vc4Display/Vc4DisplayHdmiMode.hpp"

namespace hardware::vc4_display {

inline constexpr uint32_t kInfoframeMaxBytes = 31;    // header 3, checksum 1, payload up to 27
inline constexpr uint32_t kPacketSlotBytes = 0x24;
inline constexpr uint32_t kPacketSlotWords = kPacketSlotBytes / 4;

inline constexpr uint8_t kInfoframeVendor = 0x81, kInfoframeAvi = 0x82, kInfoframeSpd = 0x83, kInfoframeAudio = 0x84, kInfoframeDrm = 0x87;

struct Infoframe {
  uint8_t bytes[kInfoframeMaxBytes] = {};
  uint8_t size = 0;
  uint8_t type() const { return bytes[0]; }
  // The packet RAM slot: type - 0x80.
  uint8_t slot() const { return static_cast<uint8_t>(bytes[0] - 0x80); }
};

// HDR static metadata (CTA-861.3 type 1), the values of the DRM HDR_OUTPUT_METADATA property.
struct HdrMetadata {
  uint8_t eotf = 0;                       // 0 SDR, 1 traditional HDR, 2 SMPTE ST 2084 (PQ), 3 HLG
  uint16_t primaries_x[3] = {}, primaries_y[3] = {};   // in units of 0.00002
  uint16_t white_x = 0, white_y = 0;
  uint16_t max_mastering_luminance = 0;   // cd/m2
  uint16_t min_mastering_luminance = 0;   // 0.0001 cd/m2
  uint16_t max_cll = 0, max_fall = 0;     // cd/m2
};

// Each builder fills `out` and returns false (out untouched) when there is nothing valid to send.
void avi_infoframe(const DisplayMode& mode, const HdmiOutput& output, Infoframe& out);
// The HDMI 1.4 vendor-specific frame with an HDMI VIC (1..4); false for any other VIC.
[[nodiscard]] bool hdmi_vendor_infoframe(uint8_t hdmi_vic, Infoframe& out);
// Source product description: vendor and product names (cut to 8 and 16 bytes), source "PC general".
void spd_infoframe(const char* vendor, const char* product, Infoframe& out);
// Audio: 1..8 channels and the CEA channel allocation; the coding type, rate and size are "refer to stream header".
[[nodiscard]] bool audio_infoframe(uint32_t channels, uint8_t channel_allocation, Infoframe& out);
// Dynamic range and mastering (HDR); false for an EOTF above 7.
[[nodiscard]] bool drm_infoframe(const HdrMetadata& metadata, Infoframe& out);

// Packs a frame into the words of its packet RAM slot (12.7): 7 bytes at a time into two words, bytes 0..2 in bits [23:0] of the first and bytes 3..6
// in the second, little endian; the rest of the slot is zero. Returns how many words carry data (the remaining ones are written as 0 as well).
uint32_t pack_infoframe(const Infoframe& frame, uint32_t (&words)[kPacketSlotWords]);
// Whether the bytes of a frame sum to 0 (the CTA-861 checksum rule).
bool infoframe_checksum_ok(const Infoframe& frame);

}  // namespace hardware::vc4_display
