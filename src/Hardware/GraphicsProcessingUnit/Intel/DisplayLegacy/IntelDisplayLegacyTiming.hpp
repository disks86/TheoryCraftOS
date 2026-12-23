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

// Pipe and transcoder timings (docs/Hardware/Intel/DisplayLegacy.md section 5.1), the DisplayPort/FDI M/N values (12.7) and the FDI
// lane rules (12.10). Pure functions: the mode-set code writes the values they return.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPlatform.hpp"
#include "Utility/Optional.hpp"

namespace hardware::intel_display_legacy {

// A mode in frame timings (as in an EDID detailed timing or a CEA mode line: an interlaced mode gives the whole frame's lines).
// The blank interval defaults to the whole non-active part (blank start = display, blank end = total); a border would move it.
struct DisplayMode {
  uint32_t clock_khz = 0;
  uint16_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint16_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  uint16_t hblank_start = 0, hblank_end = 0, vblank_start = 0, vblank_end = 0;   // 0: display and total
  bool interlace = false;
  bool hsync_positive = false;
  bool vsync_positive = false;
};

enum class ModeStatus : uint8_t {
  Ok,
  Malformed,          // zero sizes or values out of order (display <= sync start < sync end <= total, blank inside total)
  ClockZero,
  HorizontalTooBig,   // hdisplay, hsync or htotal above the platform limit
  VerticalTooBig,
  LineTimeTooLong,    // htotal / clock above 64 microseconds
  HBlankTooSmall,     // htotal - hdisplay below 32
  VBlankTooSmall,     // vtotal - vdisplay below 5 (Ironlake and later) or 3
  HDisplayTooSmall,   // below 64 (Ironlake and later)
  NoFrontPorch,       // hsync_start == hdisplay (G4x, Ironlake and later)
  ClockTooHigh,
};

struct ModeLimits {
  uint32_t hdisplay, vdisplay, htotal, vtotal;
};
// Section 5.1: the mode limits of a platform's CPU transcoder (Haswell/Broadwell: 4096 wide when the output goes over FDI).
[[nodiscard]] ModeLimits mode_limits(Platform platform, bool over_fdi);
// Section 5.1: every check of intel_mode_valid and intel_cpu_transcoder_mode_valid the document lists.
[[nodiscard]] ModeStatus validate_mode(Platform platform, const DisplayMode& mode, bool over_fdi);

// Section 5.1 and 7.5: the highest dot clock one pipe can run at this CDCLK, and whether it needs the double-wide mode for `clock`.
// Gen2/Gen3: 90% of CDCLK, or twice that double-wide (pipe A only, both pipes on i915G). Every other platform: CDCLK times the
// guardband of section 7.5.
struct PipeClock {
  uint32_t max_khz = 0;
  bool double_wide = false;
};
[[nodiscard]] PipeClock pipe_clock_limit(Platform platform, uint8_t pipe, uint32_t cdclk_khz, uint32_t clock_khz);

struct TimingRegisters {
  uint32_t htotal = 0, hblank = 0, hsync = 0, vtotal = 0, vblank = 0, vsync = 0;
  uint32_t vsyncshift = 0;
  bool has_vsyncshift = false;   // Gen4 and later
  uint32_t pipesrc = 0;
};
// Section 5.1: the register values for a mode. `sdvo` selects the SDVO rule for TRANS_VSYNCSHIFT; `source_width`/`source_height` are
// the plane composition size written to PIPESRC (0: the mode's active size).
[[nodiscard]] TimingRegisters encode_timings(Platform platform, const DisplayMode& mode, bool sdvo, uint16_t source_width = 0, uint16_t source_height = 0);
// Section 7.8: the mode a set of timing registers holds (`interlace` from TRANSCONF; the clock is not in these registers).
[[nodiscard]] DisplayMode decode_timings(const TimingRegisters& registers, bool interlace);

// --- M/N (section 12.7)

struct LinkMN {
  uint32_t tu = 64;
  uint32_t data_m = 0, data_n = 0, link_m = 0, link_n = 0;
};
// `bits_per_pixel` of the stream, `lanes`, the pixel clock and the link symbol clock (DP port clock or FDI link frequency), in kHz.
[[nodiscard]] Optional<LinkMN> compute_link_mn(uint32_t bits_per_pixel, uint32_t lanes, uint32_t pixel_clock_khz, uint32_t link_clock_khz);
// The DATA_M register value: TU size - 1 in bits 30:25 and M in 23:0.
[[nodiscard]] uint32_t data_m_register(const LinkMN& mn);

// --- FDI (section 12.10)

// Ironlake FDI link frequency from FDI_PLL_BIOS_0; Sandy/Ivy Bridge and Haswell/Broadwell 270000.
[[nodiscard]] uint32_t fdi_link_khz(Platform platform, uint32_t fdi_pll_bios_0);
// The lanes FDI needs (5% spread-spectrum margin); empty above 4.
[[nodiscard]] Optional<uint32_t> fdi_lanes(uint32_t pixel_clock_khz, uint32_t bits_per_pixel, uint32_t link_khz);
// Whether `lanes` on `pipe` fits beside the other pipes' FDI use (`lanes_b`, `lanes_c`: 0 when that pipe does not use FDI):
// Ivy Bridge shares eight lanes between pipes B and C; Lynx Point takes at most 2 lanes at 8 bpc; at most 4 everywhere.
[[nodiscard]] bool fdi_lanes_fit(Platform platform, uint8_t pipe, uint32_t lanes, uint32_t bits_per_pixel, uint32_t lanes_b, uint32_t lanes_c);
// Ivy Bridge FDI_BC_BIFURCATION_SELECT: needed whenever pipe C uses FDI or pipe B uses 2 lanes or fewer.
[[nodiscard]] bool ivb_fdi_bifurcation(uint32_t lanes_b, uint32_t lanes_c);

}  // namespace hardware::intel_display_legacy
