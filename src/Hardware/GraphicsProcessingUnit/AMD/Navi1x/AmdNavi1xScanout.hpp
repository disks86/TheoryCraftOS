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

// The register values of one display lit with one linear ARGB8888 plane on DCN 2.0 (Navi1x.md 12, DisplayCore.md 7.3 and 11.6): the OTG
// timing from a mode, the global sync, and the per-pipe DLG/TTU and request-size values. DisplayCore.md 11.6 allows "conservative fixed
// values for one display (large DET, watermarks at their maximum, VSTARTUP near the vertical blank size)" in place of the bandwidth model,
// whose prefetch, swath and DLG formulas the document does not give; the register formats used here (fixed-point positions, the pipeline
// delay sum, the global-sync terms) come from the reference driver and are open gaps in the status file. No virtual memory, DCC, scaling,
// cursor or chroma plane: those fields are 0.
//
// Integer arithmetic only (no floating point in the kernel); clocks in kHz. Pure functions.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdModeSet.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayDlg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/DisplayCore/AmdDisplayOtg.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xDisplay.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kScanoutBytesPerPixel = 4;      // ARGB8888, memory order B, G, R, x
inline constexpr uint32_t kScanoutPitchAlignPixels = 64;  // one 256-byte request of 4-byte pixels (the HUBP's linear request width)
inline constexpr uint32_t kScanoutMaxWidth = 4096, kScanoutMaxHeight = 2160;
// The surface every mode fits in: 4096 x 2160 at 4 bytes per pixel.
inline constexpr uint64_t kScanoutSurfaceBytes = uint64_t{kScanoutMaxWidth} * kScanoutMaxHeight * kScanoutBytesPerPixel;
inline constexpr uint64_t kScanoutSurfaceAlignment = 64 * 1024;   // above the 256-byte alignment HUBP addresses need
inline constexpr uint32_t kScanoutDcfclkDeepSleepKhz = 8000;      // the smallest deep-sleep DCFCLK the bandwidth model uses
inline constexpr uint32_t kScanoutPrefetchLines = 2;              // the source lines a linear 1-line swath needs before the active area

// The pitch in pixels (width rounded up to kScanoutPitchAlignPixels); 0 for a width of 0 or above kScanoutMaxWidth.
[[nodiscard]] constexpr uint32_t scanout_pitch(uint32_t width) {
  return width == 0 || width > kScanoutMaxWidth ? 0 : (width + kScanoutPitchAlignPixels - 1) & ~(kScanoutPitchAlignPixels - 1);
}

// The clocks a plan is computed for.
struct ScanoutClocks {
  uint32_t pixel_khz = 0;
  uint32_t refclk_khz = 0;     // the DCHUB reference (AmdDisplayHubbub::reference_clock)
  uint32_t dispclk_khz = 0;
  uint32_t dppclk_khz = 0;
  uint32_t dcfclk_deep_sleep_khz = kScanoutDcfclkDeepSleepKhz;
};

enum class ScanoutStatus : uint8_t {
  kOk,
  kBadMode,         // syncs outside the totals, a zero size, interlaced, or larger than kScanoutMaxWidth x kScanoutMaxHeight
  kBadClocks,       // a zero clock, or DISPCLK/DPPCLK below the pixel clock (one pixel per clock, no ODM)
  kClockRatio,      // REF_FREQ_TO_PIX_FREQ would be 4.0 or more (a pixel clock at or below a quarter of the DCHUB reference)
  kTiming,          // amd_display_otg_timing_values refused the timing
  kNoPrefetchTime,  // the vertical blank leaves fewer than kScanoutPrefetchLines lines for the prefetch
  kSyncWindow,      // VUPDATE and VREADY do not fit in the lines before VSTARTUP
  kField,           // a value is wider than its DCN 2.0 field
};
const char* scanout_status_name(ScanoutStatus status);

struct ScanoutPlan {
  amd_display::AmdDisplayTiming timing;
  amd_display::AmdDisplayGlobalSync sync;
  amd_display::AmdDisplayDlgTtu dlg;
  uint32_t pitch = 0;                 // pixels
};

// The OTG timing of a mode (pixel and line counts; the signal is the caller's).
[[nodiscard]] bool scanout_timing(const CrtcMode& mode, amd_display::AmdDisplaySignal signal, amd_display::AmdDisplayTiming* out);

// The whole plan for `mode` on `signal` at `clocks`, with the pipeline delays of `box` (Navi1x.DisplayBoundingBox.md's IP parameters).
[[nodiscard]] ScanoutStatus scanout_plan(amd_display::AmdDisplayVersion version, const DisplayBoundingBox& box, const CrtcMode& mode,
                                         amd_display::AmdDisplaySignal signal, const ScanoutClocks& clocks, ScanoutPlan* out);

// The refresh rate of a mode in thousandths of a hertz (0 for a zero total).
[[nodiscard]] uint32_t scanout_refresh_millihz(const CrtcMode& mode);

}  // namespace hardware::amd_navi1x
