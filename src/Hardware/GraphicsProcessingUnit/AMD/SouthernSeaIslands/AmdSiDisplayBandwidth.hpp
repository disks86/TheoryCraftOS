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

// Line buffer, DMIF and latency watermarks of the display engine (docs/Hardware/AMD/SouthernSeaIslands.md section 12.1, with the
// Evergreen formulas of EvergreenNorthernIslands.md 12.5 that 12.1 names): run for every CRTC after each mode set and whenever the set of
// active CRTCs or the power state changes.
//
// Integer arithmetic throughout (the AArch64 kernel has no floating point): bandwidths are bytes per millisecond (a clock in kHz times
// bytes per clock), times in nanoseconds, scale factors in thousandths. Every quotient truncates, as the drivers' fixed-point code does at
// the same places up to its 12 fraction bits (open gap: the last unit of a watermark may differ from theirs).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiDisplay.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiRegisterAccess.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_si {

// One CRTC's mode as 12.1 needs it.
struct DisplayMode {
  bool active = false;
  uint32_t pixel_clock_khz = 0;
  uint32_t htotal = 0;
  uint32_t hactive = 0;           // the source width (4 bytes per pixel)
  bool interlaced = false;
  // The scaler: source over destination in thousandths (1000 = none) and the vertical taps (1 without scaling, 2 with: 12.5).
  uint32_t vertical_scale_milli = 1000;
  uint32_t horizontal_scale_milli = 1000;
  uint32_t vertical_taps = 1;
};

struct BandwidthClocks {
  uint32_t sclk_khz = 0;
  uint32_t mclk_khz = 0;
};

struct BandwidthInputs {
  uint32_t dispclk_khz = 0;
  uint32_t mc_shared_chmap = 0;   // MC_SHARED_CHMAP as read (NOOFCHAN with the 9.7 decoding)
  BandwidthClocks high;           // watermark A: the highest DPM state's clocks, or the current ones without DPM
  BandwidthClocks low;            // watermark B: the lowest DPM state's clocks, or the current ones without DPM
};

inline constexpr uint32_t kDisplayBytesPerPixel = 4;
inline constexpr uint32_t kWatermarkCap = 65535;
inline constexpr uint32_t kPriorityMarkMask = 0x7FFF;
inline constexpr uint32_t kDce8LineBufferSize = 0x6B0;   // LB_MEMORY_CTRL.LB_MEMORY_SIZE
inline constexpr uint32_t kDmifPipeStride = 0x20;          // PIPEn_DMIF_BUFFER_CONTROL
inline constexpr driver::RegisterField kLbMemoryConfigField{20, 2};
inline constexpr driver::RegisterField kLbMemorySizeField{0, 12};
inline constexpr driver::RegisterField kDmifBuffersAllocatedField{0, 3};
inline constexpr driver::RegisterField kDce6WatermarkSelectField{16, 2};
inline constexpr driver::RegisterField kDce8WatermarkSelectField{8, 2};

// The line-buffer choice of 12.1 for one CRTC.
struct LineBufferPlan {
  uint32_t config = 0;          // DC_LB_MEMORY_CONFIG (DCE 6) / LB_MEMORY_CONFIG (DCE 8)
  uint32_t size_pixels = 0;     // what the watermark code takes as the line-buffer size (0 for a CRTC that is off)
  uint32_t dmif_buffers = 0;    // DMIF_BUFFERS_ALLOCATED
};
// DCE 6: half (config 0) when the paired CRTC (0/1, 2/3, 4/5) is active, else whole (2); DCE 8: by the active width.
LineBufferPlan line_buffer_plan(const ChipInfo& info, const DisplayMode& mode, bool partner_active);

// One latency watermark (12.1, EvergreenNorthernIslands.md 12.5).
struct Watermark {
  uint32_t latency_ns = 0;      // capped at 65535
  uint32_t priority_mark = 0;   // DCE 6: the PRIORITY_x_CNT mark (14:0)
  bool always_on = false;       // DCE 6: PRIORITY_ALWAYS_ON (the line buffer cannot hide the latency, or the bandwidth is short)
};
// The pieces, for the tests: bandwidths in bytes per ms.
struct BandwidthTerms {
  uint64_t dram = 0, dram_for_display = 0, data_return = 0, dmif_request = 0, available = 0, average = 0;
  uint64_t line_time_ns = 0, active_time_ns = 0, latency_ns = 0, hiding_ns = 0, fill_bandwidth = 0, fill_time_ns = 0;
  uint32_t source_lines = 0;
};
// The mode must be valid (validate_display_mode) and the clocks non-zero; `heads` is the number of active CRTCs (at least 1).
Watermark compute_watermark(Generation generation, const DisplayMode& mode, uint32_t heads, uint32_t line_buffer_pixels, uint32_t dispclk_khz,
                            uint32_t channels, const BandwidthClocks& clocks, BandwidthTerms* terms = nullptr);
// htotal * 1 000 000 / pixel clock (ns), capped at 65535.
uint32_t display_line_time_ns(const DisplayMode& mode);
// An active mode with a pixel clock, 0 < hactive <= htotal (both below 2^16), scale factors 1 to 16 000 and 1 to 8 taps.
bool validate_display_mode(const DisplayMode& mode);

struct CrtcBandwidth {
  LineBufferPlan line_buffer;
  uint32_t line_time_ns = 0;
  Watermark a, b;
  uint32_t lines_ahead = 0;     // ceil(line-buffer size / active width): the lines the buffer holds ahead of the active area
  bool dmif_timed_out = false;  // DMIF_BUFFERS_ALLOCATED_COMPLETED never came (not fatal, as in the drivers)
};
struct DisplayBandwidthReport {
  CrtcBandwidth crtc[kMaxCrtcs];
  uint32_t heads = 0;
  uint32_t channels = 0;
};

enum class BandwidthStatus : uint8_t {
  Ok,
  NoDisplay,     // Hainan, or more modes than the chip has CRTCs
  BadMode,       // an active mode validate_display_mode() refuses
  BadClocks,     // a zero display, engine or memory clock while a CRTC is active
  BadChannels,   // MC_SHARED_CHMAP holds a channel code 9.7 does not list
};
const char* bandwidth_status_name(BandwidthStatus status);

// The whole of 12.1 for `modes` (one per CRTC from 0; CRTCs past the end are off). Nothing is written unless every input is accepted.
// Order per CRTC: line buffer, DMIF buffers and their completion poll, watermark A then B under the select register (restored), and on
// DCE 6 the priority marks.
[[nodiscard]] BandwidthStatus program_display_bandwidth(AmdSiRegisterAccess& access, const ChipInfo& info, ArrayView<const DisplayMode> modes,
                                                        const BandwidthInputs& inputs, DisplayBandwidthReport* report);

}  // namespace hardware::amd_si
