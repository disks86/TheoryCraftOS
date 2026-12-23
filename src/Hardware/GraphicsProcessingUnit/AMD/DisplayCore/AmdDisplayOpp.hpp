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

// The DCN output pixel processor (OPP, docs/Hardware/AMD/DisplayCore.md sections 5.2, 7.3, 11.5 and 12.5): the display pattern
// generator (test patterns, the solid colour used to blank a stream, back to video), the FMT stage (truncation and dithering to the
// link depth, pixel encoding and subsampling, clamping, dynamic expansion), the OPP pipe clock and the 4:2:x left-edge pixel of ODM
// slices. No per-OPP state is kept; each OPP must have one caller at a time.
#pragma once
#include <stdint.h>
#include "Hardware/Driver/RegisterSpace.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayCommon.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"

namespace hardware::amd_display {

// DPG_MODE (12.5).
enum class AmdDisplayDpgMode : uint8_t {
  ColourSquaresRgb = 0, ColourSquaresYCbCr601 = 1, ColourSquaresYCbCr709 = 2, VerticalBars = 3, HorizontalBars = 4, SingleRamp = 5,
  DualRamp = 6, XrBias = 7,
};
// The colour space whose black blanks a stream (12.5): RGB full range, RGB limited range, any YCbCr.
enum class AmdDisplayBlackSpace : uint8_t { RgbFull, RgbLimited, YCbCr };

// One OPP's slice of the stream: its size and horizontal offset (the whole stream without ODM).
struct AmdDisplayDpgSlice {
  uint32_t width = 0, height = 0, x_offset = 0;
};

// The DPG register values of a pattern (a pure function, written by AmdDisplayOpp::set_pattern).
struct AmdDisplayDpgValues {
  uint32_t mode, dynamic_range, bit_depth, vres, hres;
  uint32_t inc0, inc1, ramp0_offset;
  uint16_t colour0[3], colour1[3];   // R/Cr, G/Y, B/Cb, 16-bit MSB-aligned
};
// `bpc` is 6, 8, 10 or 12; `cea_range` picks DPG_DYNAMIC_RANGE 1. BadArgument for another depth.
[[nodiscard]] AmdDisplayStatus amd_display_dpg_values(AmdDisplayDpgMode mode, uint32_t bpc, bool cea_range, AmdDisplayDpgValues* out);
// The solid colour of 12.5: COLOUR0 = COLOUR1 = the 10-bit component << 6, mode 4.
[[nodiscard]] AmdDisplayDpgValues amd_display_dpg_solid(uint16_t r_cr, uint16_t g_y, uint16_t b_cb);
// Black of a colour space, as 10-bit R/Cr, G/Y, B/Cb.
void amd_display_black(AmdDisplayBlackSpace space, uint16_t* r_cr, uint16_t* g_y, uint16_t* b_cb);

// FMT programming of 11.5 (values; write with AmdDisplayOpp::set_format).
struct AmdDisplayFmtFormat {
  uint32_t bpc = 8;                                        // link depth: 6, 8, 10, 12 or 16
  AmdDisplayPixelEncoding encoding = AmdDisplayPixelEncoding::Rgb;
  bool dither = true;                                      // false: plain truncation where the depth needs a reduction
  bool dce6 = false;                                       // DCE 6: no dithering at 10 bpc or more
  bool three_tap_subsampling = true;                       // FMT_SUBSAMPLING_MODE 2 (3-tap) or 0 (1-tap) for 4:2:x
  uint32_t clamp = 0;                                      // FMT_CLAMP_COLOR_FORMAT: 0 none/full, 1 limited 8, 2 limited 10, 3 limited 12, 7 programmable
  uint16_t clamp_lower[3] = {};                            // R, G, B limits for clamp 7 (FMT_CLAMP_COMPONENT_R/G/B LOWER and UPPER)
  uint16_t clamp_upper[3] = {};
  uint32_t dynamic_expansion = 0;                          // 0 off, 1 10 to 12 bit, 2 8 to 12 bit
};

class AmdDisplayOpp {
 public:
  AmdDisplayOpp(AmdDisplayRegisterMap& registers, driver::ITimeSource& time, AmdDisplayVersion version)
      : registers_(registers), time_(time), group_(amd_dcn_group(version)) {}

  // 12.5 (DCN 2.0+): a test pattern on one OPP's slice. At 12 bpc `disable_dynamic_expansion` turns FMT_DYNAMIC_EXP_EN off.
  [[nodiscard]] AmdDisplayStatus set_pattern(uint32_t opp, const AmdDisplayDpgSlice& slice, AmdDisplayDpgMode mode, uint32_t bpc, bool cea_range,
                                             bool disable_dynamic_expansion = false);
  // 12.5: blank the slice with a solid colour (the black of `space` for blank_with_black).
  [[nodiscard]] AmdDisplayStatus set_solid(uint32_t opp, const AmdDisplayDpgSlice& slice, uint16_t r_cr, uint16_t g_y, uint16_t b_cb);
  [[nodiscard]] AmdDisplayStatus blank_with_black(uint32_t opp, const AmdDisplayDpgSlice& slice, AmdDisplayBlackSpace space);
  // 12.5: back to video (every DPG register 0).
  [[nodiscard]] AmdDisplayStatus set_video(uint32_t opp);
  // 12.5: while DPG_EN = 1, wait for DPG_DOUBLE_BUFFER_PENDING = 0 (every 100 us, up to 1000 times).
  [[nodiscard]] AmdDisplayStatus wait_pattern_update(uint32_t opp);
  // DPG_EN = 1 and no update pending.
  [[nodiscard]] AmdDisplayStatus blanked(uint32_t opp, bool* is_blanked);

  // 11.5: the FMT stage for the output depth and encoding.
  [[nodiscard]] AmdDisplayStatus set_format(uint32_t opp, const AmdDisplayFmtFormat& format);
  // 7.3 step 8: OPP_PIPE_CONTROL.OPP_PIPE_CLOCK_EN, and FMT_LEFT_EDGE_EXTRA_PIXEL_COUNT (1 for 4:2:x on an OPP that is not the first of
  // its ODM group).
  [[nodiscard]] AmdDisplayStatus set_pipe_clock(uint32_t opp, bool on);
  [[nodiscard]] AmdDisplayStatus set_left_edge_extra_pixel(uint32_t opp, bool extra);

 private:
  [[nodiscard]] AmdDisplayStatus write_dpg(uint32_t opp, const AmdDisplayDpgSlice& slice, const AmdDisplayDpgValues& values);

  AmdDisplayRegisterMap& registers_;
  driver::ITimeSource& time_;
  AmdDcnGroup group_;
};

}  // namespace hardware::amd_display
