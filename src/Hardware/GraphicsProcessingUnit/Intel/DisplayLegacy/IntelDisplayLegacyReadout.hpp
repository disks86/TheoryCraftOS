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

// Reading the firmware's configuration ("fastboot", docs/Hardware/Intel/DisplayLegacy.md section 7.8): for one pipe, what TRANSCONF,
// the timing registers, PIPESRC, the panel fitter, the PLL feeding it, the M/N registers, the ports driven by it and its primary plane
// hold, decoded into a PipeReadout. compare_readout() then says which parts of it the driver's own computation for the same mode (a
// PipeReadout the mode set fills from its values) does not explain; any mismatch means the pipe is disabled and the mode set again.
//
// The PLL is read per platform: DPLL/FP0 and the formulas of section 12.5 (Gen2 to Gen4); the PCH PLL the transcoder selects in
// PCH_DPLL_SEL (Ironlake to Ivy Bridge; Ibex Peak's fixed mapping) or the CPU eDP PLL of DP_A; the DPIO dividers (Valleyview,
// Cherryview, over the IOSF sideband); PORT_CLK_SEL and the LCPLL tap, SPLL or WRPLL of the port (Haswell, Broadwell). The pixel clock
// of a DisplayPort output comes from the link M/N and the link clock, of every other output from the PLL's dot clock divided by the
// pixel multiplier.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyIo.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyPll.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/DisplayLegacy/IntelDisplayLegacyTiming.hpp"

namespace hardware::intel_display_legacy {

// The reference clocks the PLL inputs carry (kHz): DREF (96000 GMCH, 120000 PCH, 100000 VLV/CHV), the LVDS SSC input (the VBT value),
// the SDVO TV clock input (from the SDVO TV encoder, 0 if unknown).
struct ReadoutClocks {
  uint32_t dref_khz = 0;
  uint32_t ssc_khz = 0;
  uint32_t tvclk_khz = 0;
};

enum class ClockSource : uint8_t {
  None,        // no PLL found running for the pipe
  GmchDpll,    // DPLL/FP0 of the pipe
  PchDpll,     // PCH PLL A or B (`pll`)
  CpuEdpPll,   // the DP_A PLL (162000 or 270000)
  VlvDpio,     // the pipe's DPIO PLL
  ChvDpio,
  Lcpll,       // a PORT_CLK_SEL LCPLL tap
  Spll,
  Wrpll,       // WRPLL 1 or 2 (`pll`)
};

struct ClockReadout {
  ClockSource source = ClockSource::None;
  uint8_t pll = 0;
  bool has_dividers = false;
  PllDividers dividers;          // GMCH, PCH and DPIO PLLs (with m, p, vco and dot computed)
  WrpllDividers wrpll;           // ClockSource::Wrpll
  uint32_t port_clock_khz = 0;   // the PLL output (the DP link clock for DP, the dot clock otherwise)
  uint32_t pixel_multiplier = 1;
};

struct PanelFitterReadout {
  bool enabled = false;
  uint8_t instance = 0;          // PCH platforms: which PF_CTL
  uint32_t control = 0;          // PFIT_CONTROL / PF_CTL
  uint32_t ratios = 0;           // GMCH: PFIT_PGM_RATIOS; PCH: PF_WIN_POS
  uint32_t size = 0;             // PCH: PF_WIN_SZ
};

struct PlaneReadout {
  bool enabled = false;
  uint8_t plane = 0;             // the plane scanning out to this pipe (Gen2/Gen3 may swap)
  uint32_t control = 0, surface = 0, stride = 0, offset = 0;
};

struct PipeReadout {
  uint8_t pipe = 0;
  uint8_t transcoder = 0;        // Haswell/Broadwell: 3 for the eDP transcoder
  uint32_t transconf = 0;
  bool active = false;           // TRANSCONF_ENABLE
  bool interlace = false;
  bool double_wide = false;      // Gen2/Gen3
  uint8_t bpc = 0;               // 6, 8, 10, 12 (8 where the platform has no field)
  TimingRegisters timings;
  DisplayMode mode;              // decoded timings; clock_khz the pixel clock when it could be derived
  uint16_t source_width = 0, source_height = 0;
  PanelFitterReadout fitter;
  ClockReadout clock;
  bool has_mn = false;           // the pipe drives DisplayPort or FDI: data/link M/N read
  bool dp = false;               // a DisplayPort output (its pixel clock comes from the link M/N)
  LinkMN mn;
  uint32_t outputs = 0;          // Output bits of the ports enabled on this pipe
  PlaneReadout plane;
};

// Reads pipe `pipe` (section 7.8). InvalidArgument for a pipe the chip does not have; SidebandFailed/NoSideband when the
// Valleyview/Cherryview DPIO cannot be read (the rest of the readout is still filled). An inactive pipe reads with active = false and
// whatever its registers hold.
[[nodiscard]] DisplayStatus read_pipe(const DisplayIo& io, uint8_t pipe, const ReadoutClocks& clocks, PipeReadout* out);

// The parts of a readout the driver's computation does not explain.
enum ReadoutMismatch : uint32_t {
  kMismatchActive = 1u << 0,
  kMismatchTransconf = 1u << 1,    // the bits the mode set programs (enable, bpc, dither, interlace, gamma, colour range, double wide)
  kMismatchTimings = 1u << 2,      // any timing register
  kMismatchSource = 1u << 3,       // PIPESRC
  kMismatchFitter = 1u << 4,
  kMismatchClock = 1u << 5,        // source or port clock outside the fuzzy clock check
  kMismatchLinkMN = 1u << 6,       // TU or the data/link ratios
  kMismatchOutputs = 1u << 7,
  kMismatchPlane = 1u << 8,        // enable, format and tiling, stride
};

// Two clocks within the tolerance the reference driver allows when it keeps the firmware's mode: (diff + a + b) * 100 / (a + b) < 105
// (about 5% of the mean); two zero clocks match.
[[nodiscard]] bool fuzzy_clock_match(uint32_t a_khz, uint32_t b_khz);

// The mismatch bits of `firmware` against `computed` (0: keep the firmware's mode). Both must be readouts of the same pipe; the plane
// surface address is not compared (the driver adopts the firmware's framebuffer or replaces it).
[[nodiscard]] uint32_t compare_readout(Platform platform, const PipeReadout& firmware, const PipeReadout& computed);

}  // namespace hardware::intel_display_legacy
