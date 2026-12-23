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

// The display watermarks of docs/Hardware/AMD/EvergreenNorthernIslands.md 12.5: the bandwidth and latency model of the display
// memory requests, the two latency watermarks (A for the high clocks, B for the low clocks), the priority marks and when high
// priority is forced, and their programming, for DCE4, DCE4.1, DCE5 and Aruba's DCE6.1. `bandwidth_update` runs the whole 12.5
// sequence over every CRTC (the line-buffer split and DMIF allocation of AmdEvergreenDisplay, then the watermarks of each CRTC).
//
// Integer arithmetic only (the AArch64 kernel has no floating point). Units: clocks in kHz, bandwidths in bytes per millisecond
// (MB/s x 1000, so three more digits than the driver's whole MB/s), times in ns, scale factors in 20.12 fixed point (4096 = 1.0).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenHardware.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_evergreen {

namespace wm {
inline constexpr uint32_t kScaleOne = 1u << 12;          // 20.12 fixed point 1.0
inline constexpr uint32_t kBytesPerPixel = 4;            // 12.5 assumptions
inline constexpr uint32_t kMaxValue = 65535;             // the cap of each latency and of the line time
inline constexpr uint32_t kMcLatencyNs = 2000;
inline constexpr uint32_t kDce6DmifBytes = 12288;
inline constexpr uint32_t kPipeStride = 0x20;            // PIPEn_ARBITRATION_CONTROL3 / PIPEn_LATENCY_CONTROL, as 12.5 gives it
inline constexpr uint32_t kWatermarkSelectShift = 16, kWatermarkSelectMask = 3u << 16;
inline constexpr uint32_t kSelectA = 1, kSelectB = 2;
}  // namespace wm

// One evaluation of the model (watermark A or B of one CRTC).
struct WatermarkInput {
  uint32_t yclk_khz = 0;          // memory clock
  uint32_t sclk_khz = 0;          // engine clock
  uint32_t disp_clk_khz = 0;      // the mode's pixel clock
  uint32_t src_width = 0;         // active width
  uint32_t active_time_ns = 0;
  uint32_t blank_time_ns = 0;
  bool interlaced = false;
  uint32_t vsc = wm::kScaleOne;   // vertical scale (source / destination lines)
  uint32_t vtaps = 1;             // 2 when the scaler is on
  uint32_t bytes_per_pixel = wm::kBytesPerPixel;
  uint32_t lb_size = 0;           // what line_buffer_adjust returned
  uint32_t dram_channels = 0;
  uint32_t heads = 0;             // active CRTCs
  bool dce6 = false;              // Aruba's rules
};

// The model's terms (bytes per ms). Zero when an input they divide by is zero.
uint64_t wm_dram_bandwidth(const WatermarkInput& in);              // channels x 4 x yclk x 0.7
uint64_t wm_dram_bandwidth_for_display(const WatermarkInput& in);  // channels x 4 x yclk x 0.3
uint64_t wm_data_return_bandwidth(const WatermarkInput& in);       // 32 x sclk x 0.8
uint64_t wm_dmif_request_bandwidth(const WatermarkInput& in);      // 32 x dispclk x 0.8; DCE6 min(16 x dispclk, 32 x sclk) x 0.8
uint64_t wm_available_bandwidth(const WatermarkInput& in);         // the minimum of the three above
uint64_t wm_average_bandwidth(const WatermarkInput& in);           // width x bpp x vsc / line time
// Source lines fetched per destination line (2 or 4).
uint32_t wm_max_source_lines(const WatermarkInput& in);
// The latency watermark in ns, uncapped (0 with no heads or with a zero bandwidth or clock).
uint64_t wm_latency_ns(const WatermarkInput& in);
// The time the line buffer hides (ns).
uint64_t wm_latency_hiding_ns(const WatermarkInput& in);
// True when high priority must be forced for this evaluation (the three bandwidth/latency tests of 12.5).
bool wm_needs_high_priority(const WatermarkInput& in);

// The mode of one CRTC as the watermark code sees it.
struct WatermarkMode {
  bool enabled = false;
  uint32_t pixel_clock_khz = 0;
  uint32_t htotal = 0, hdisplay = 0;
  bool interlaced = false;
  uint32_t vsc = wm::kScaleOne, hsc = wm::kScaleOne;
  bool scaling = false;           // the scaler is on (2 vertical taps)
};

struct WatermarkClocks {
  uint32_t mclk_khz = 0, sclk_khz = 0;
};

struct WatermarkSettings {
  WatermarkClocks high;           // DPM: the highest state; otherwise the current clocks
  WatermarkClocks low;            // DPM: the lowest state; otherwise the current clocks
  uint32_t dram_channels = 0;
  uint32_t heads = 0;
  bool force_high_priority = false;   // the user's display priority 2
};

// What is programmed for one CRTC.
struct CrtcWatermarks {
  uint32_t line_time_ns = 0;      // capped at 65535
  uint32_t latency_a = 0, latency_b = 0;   // capped at 65535
  uint32_t priority_a_cnt = 0, priority_b_cnt = 0;   // PRIORITY_A_CNT / PRIORITY_B_CNT values
  uint32_t lb_vblank_lead_lines = 0;       // ceil(line-buffer size / active width)
};

// The watermarks of one CRTC. A disabled CRTC (or no heads) gives zero watermarks with PRIORITY_OFF in both counts. False for an enabled
// mode the model cannot evaluate (a zero pixel clock, width or clock, htotal below hdisplay, no DRAM channel).
[[nodiscard]] bool compute_crtc_watermarks(const AmdEvergreenChip& chip, const WatermarkMode& mode, uint32_t lb_size,
                                           const WatermarkSettings& settings, CrtcWatermarks* out);

// Writes them: the watermark select A then B with the latency pair, the original selection restored, then the priority counts. False
// (nothing written) for a CRTC the chip does not have.
[[nodiscard]] bool program_crtc_watermarks(AmdEvergreenHardware& hw, uint32_t crtc, const CrtcWatermarks& watermarks);

struct BandwidthReport {
  static constexpr uint32_t kMaxCrtcs = 6;
  CrtcWatermarks crtc[kMaxCrtcs];
  uint32_t lb_size[kMaxCrtcs] = {};
  uint32_t heads = 0;
  bool dmif_done = true;          // every DMIF allocation completed in time
};

// 12.5 for the whole display: the heads are counted, the DRAM channel count read (9.1), and for each pair of CRTCs the line buffer is
// split and each CRTC's watermarks computed and programmed. `modes` holds one entry per CRTC of the chip. False (nothing written) when
// `modes` is shorter than the chip's CRTC count or an enabled mode cannot be evaluated.
[[nodiscard]] bool bandwidth_update(AmdEvergreenHardware& hw, ArrayView<const WatermarkMode> modes, const WatermarkClocks& high,
                                    const WatermarkClocks& low, bool force_high_priority, BandwidthReport* report);

}  // namespace hardware::amd_evergreen
