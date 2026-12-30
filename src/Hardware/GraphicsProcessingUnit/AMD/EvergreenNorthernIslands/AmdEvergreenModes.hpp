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
// - the standard timings (bytes 38-53 and the 0xFA display descriptors, E-EDID 3.9 and 3.10.3.6): the DMT mode of that size and rate
//   when there is one, else the CVT standard-blanking mode on EDID 1.4, else on an EDID 1.3 or earlier that sets "default GTF
//   supported" (byte 24 bit 0) the GTF mode, on the secondary curve of a range-limits descriptor (0xFD, byte 10 = 0x02) from its start
//   frequency; an earlier EDID without GTF gets DMT modes only;
// - the CVT 3-byte codes of the 0xF8 display descriptor (E-EDID 3.10.3.8, CVT 1.2 section 4): one mode per supported rate (50, 60, 75
//   and 85 Hz with standard blanking, 60 Hz with reduced blanking);
// - for a monitor without an EDID, the DMT modes 640x480, 800x600 and 1024x768 at 60 Hz;
// - a panel's native mode from the BIOS (AtomBios's LCD_Info).
//
// Interlaced, stereo and analog-composite descriptors are not offered: the desktop drives progressive modes.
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
inline constexpr uint32_t kFeatureOffset = 24;          // bit 0: default GTF supported (1.3), continuous frequency (1.4)
inline constexpr uint32_t kStandardOffset = 38, kStandardCount = 8;
inline constexpr uint8_t kTagStandardTimings = 0xFA, kTagCvtCodes = 0xF8, kTagRangeLimits = 0xFD;
inline constexpr uint32_t kDescriptorStandardCount = 6;   // bytes 5..16 of an 0xFA descriptor
inline constexpr uint32_t kDescriptorCvtCount = 4;        // bytes 6..17 of an 0xF8 descriptor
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
// extensions with a correct checksum, the established DMT modes, the standard timings of bytes 38-53, those of the 0xFA descriptors,
// then the modes of the CVT 3-byte codes. Returns how many were stored (at most out.size()); none for a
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
// The VESA DMT 1.0 (revision 13) progressive mode of this size and nominal rate: the explicit DMT timings, or for the DMT modes
// defined by CVT (1280x768, 1280x800, 1400x1050, 1440x900, 1680x1050, 1920x1200 and 2560x1600 at 60, 75 and 85 Hz) the CVT
// standard-blanking mode. False for a size and rate DMT does not list.
[[nodiscard]] bool dmt_timing(uint32_t width, uint32_t height, uint32_t refresh_hz, DisplayTiming* out);

// The GTF curve parameters as the EDID's range-limits descriptor stores them (E-EDID 1.4 table 3.27): C and J at twice their value,
// M and K as they are. The defaults are the GTF default curve (C 40 %, M 600 %/kHz, K 128, J 20 %).
struct GtfParameters {
  uint8_t c_x2 = 80;
  uint16_t m = 600;
  uint8_t k = 128;
  uint8_t j_x2 = 40;
};

// How a base block says its standard timings are to be made (see the list above).
struct EdidFormulaRules {
  uint8_t revision = 0;                 // byte 19 (version byte 18 must be 1)
  bool gtf = false;                     // before 1.4: byte 24 bit 0
  bool secondary_gtf = false;           // a range-limits descriptor with the secondary GTF curve
  uint32_t secondary_start_hz = 0;      // its start break frequency (byte 12 x 2 kHz)
  GtfParameters secondary;
};
// The rules of a base block whose header and checksum are good (only the base block's bytes are read; a short view gives the defaults).
EdidFormulaRules edid_formula_rules(ConstByteView base);
// One standard timing code (E-EDID 3.9: byte 0 = width / 8 - 31; byte 1 bits 7:6 the aspect ratio, 00 16:10 from EDID 1.3 on and
// 1:1 before, 01 4:3, 10 5:4, 11 16:9; bits 5:0 the rate - 60 Hz). False for an unused code (01 01, 00 00 or the space filler 20 20)
// and for a size and rate the rules give no mode for.
[[nodiscard]] bool edid_standard_timing(uint8_t byte0, uint8_t byte1, const EdidFormulaRules& rules, DisplayTiming* out);
// One CVT 3-byte code (CVT 1.2 4.2: byte 0 and byte 1 bits 7:4 the lines / 2 - 1; byte 1 bits 3:2 the aspect ratio, 00 4:3, 01 16:9,
// 10 16:10, 11 15:9, the width the lines times the ratio rounded down to 8; byte 2 bits 4:0 the supported rates, 50, 60, 75, 85 Hz
// standard and 60 Hz reduced blanking). Stores the modes in that order and returns how many (at most out.size()); 0 for an unused
// (all-zero) code or one with a reserved bit set.
uint32_t edid_cvt_code_timings(ConstByteView code, ArrayView<DisplayTiming> out);

// A panel's mode from the BIOS (marked preferred). Not sane for an interlaced or double-scanned BIOS mode.
DisplayTiming timing_of(const amd_atom::AtomMode& mode);

}  // namespace hardware::amd_evergreen
