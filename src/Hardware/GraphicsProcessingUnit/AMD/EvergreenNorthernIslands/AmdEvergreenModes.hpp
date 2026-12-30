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

// The display timings a CRTC of docs/Hardware/AMD/EvergreenNorthernIslands.md section 12 is given (H5): one progressive mode with its
// totals and sync positions, and where they come from:
//
// - the detailed timing descriptors of a monitor's EDID: the four 18-byte slots of the base block (VESA E-EDID 1.4 section 3.10.2) and
//   those of every CTA-861 extension (tag 0x02; byte 2 gives where its descriptors start, CTA-861 7.5), each block's checksum checked;
// - the established timings of the base block (bytes 35 and 36, E-EDID 3.8) for the progressive VESA DMT modes they name;
// - for a monitor without an EDID, the DMT modes 640x480, 800x600 and 1024x768 at 60 Hz;
// - a panel's native mode from the BIOS (AtomBios's LCD_Info).
//
// Interlaced, stereo and analog-composite descriptors are not offered: the desktop drives progressive modes. Standard timings (bytes
// 38-53) need the GTF/CVT formulas, which the monitors that list them also describe with DTDs; they are not read (status file).
//
// The EDID bytes are untrusted: every block is length- and checksum-checked and every value bounded before it becomes a timing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomPanel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/RadeonKmsCore/AmdRadeonAtomCrtc.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

namespace edid {
inline constexpr uint32_t kBlockBytes = 128;
inline constexpr uint32_t kDtdBytes = 18;
inline constexpr uint32_t kBaseDtdOffset = 54, kBaseDtdCount = 4;
inline constexpr uint32_t kExtensionCountOffset = 126;
inline constexpr uint8_t kCtaTag = 0x02;
inline constexpr uint32_t kEstablishedOffset = 35;
inline constexpr uint32_t kMaxBlocks = 4;   // the base block and three extensions (the 512 bytes the display layer keeps)
}  // namespace edid

// One progressive mode: the pixel clock in kHz, the active size, sync start and end and the total of each direction (pixels, lines).
struct DisplayTiming {
  uint32_t clock_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool nhsync = false, nvsync = false;
  bool preferred = false;   // the monitor's (or the panel's) native mode

  // The refresh rate in mHz (0 for an empty timing).
  uint32_t refresh_millihz() const;
  // A clock, and display < sync start < sync end <= total in both directions: what the CRTC tables can take.
  bool sane() const;
  // The timing the ATOM CRTC tables take (blanking ends at the total: no borders).
  amd_radeon::AtomCrtcTiming crtc_timing() const;
  // The same timing (the preferred mark is not compared).
  bool same(const DisplayTiming& other) const;
};

// The base block's header and checksum, or an extension's checksum.
bool edid_block_valid(ConstByteView block, bool base);
// One detailed timing descriptor. False for a display descriptor (clock 0), an interlaced, stereo or analog-composite timing, or one
// whose values are not sane.
[[nodiscard]] bool edid_dtd_timing(ConstByteView dtd, DisplayTiming* out);
// Every timing of an EDID in this order, duplicates left out: the base block's DTDs (the first marked preferred), the DTDs of the CTA
// extensions with a correct checksum, then the established DMT modes. Returns how many were stored (at most out.size()); none for a
// base block that is not an EDID.
uint32_t edid_timings(ConstByteView edid, ArrayView<DisplayTiming> out);
// What the display code needs to know of a sink (E-EDID 1.4 3.6.1 byte 20; CTA-861 7.5: the extension's byte 3 and its data blocks, the
// HDMI vendor-specific block with IEEE OUI 00-0C-03, its byte 6 DC_30bit and byte 7 Max_TMDS_Clock in 5 MHz units).
struct EdidSinkFacts {
  bool digital = false;
  uint32_t bpc = 0;            // EDID 1.4 digital inputs: 6 .. 16; 0 not said
  bool hdmi = false;
  bool audio = false;          // CTA basic audio or an audio data block
  bool deep_colour_30 = false;
  uint32_t max_tmds_khz = 0;   // 0 not said
};
// False when the base block is not an EDID (header or checksum); extensions with a bad checksum are skipped.
[[nodiscard]] bool edid_sink_facts(ConstByteView edid, EdidSinkFacts* out);
// The DMT modes for a monitor that gives no EDID.
ArrayView<const DisplayTiming> fallback_timings();
// The DMT mode the established-timing bit names (byte 35 bits 7..0 are 0..7, byte 36 bits 7..0 are 8..15); false for a bit whose mode
// is interlaced or not a DMT mode (720x400, 640x480 at 67 Hz, 832x624, 1024x768 at 87 Hz interlaced).
[[nodiscard]] bool established_timing(uint32_t bit, DisplayTiming* out);
// A panel's mode from the BIOS (marked preferred). Not sane for an interlaced or double-scanned BIOS mode.
DisplayTiming timing_of(const amd_atom::AtomMode& mode);

}  // namespace hardware::amd_evergreen
