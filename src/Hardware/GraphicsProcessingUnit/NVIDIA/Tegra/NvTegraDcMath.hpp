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

// The display controller's arithmetic, without registers (docs/Hardware/Nvidia/Tegra.md 7.2, 9.2, 12.1-12.6): the per-chip features, the fourcc to
// COLOR_DEPTH/BYTE_SWAP map, mode timings, the DDA increments, legacy and new blending, the nvdisplay scaler, the cursor words and the DC clock divider.
// NvTegraDc writes what these return; tests check them against values worked out by hand.
//
//   const tables::DcFeatures* features = dc_features(NvTegraSoc::Tegra124);
//   Optional<NvTegraWindowFormat> format = window_format(tables::fourcc::kXrgb8888, *features);
//   const uint32_t h = dda_increment(src_w, dst_w, 4, false);
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraSoc.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/Tegra/NvTegraTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::nv_tegra {

// The display controller of a SoC (Tegra.Tables.md). Tegra132 has Tegra124's display; Tegra234 and Tegra264 have none of this kind (3.4): null.
const tables::DcFeatures* dc_features(NvTegraSoc soc);
ArrayView<const uint32_t> dc_primary_formats(const tables::DcFeatures& features);
ArrayView<const uint32_t> dc_overlay_formats(const tables::DcFeatures& features);
// The modifiers a window takes (the chip's list; the shared nvdisplay list on Tegra186/194).
ArrayView<const uint64_t> dc_modifiers(const tables::DcFeatures& features);
// Whether a window of this chip takes the format: the overlay list on legacy chips (a superset of the primary list), the shared list on nvdisplay.
bool dc_window_takes(const tables::DcFeatures& features, uint32_t fourcc);
bool dc_window_takes_modifier(const tables::DcFeatures& features, uint64_t modifier);

// How a fourcc is programmed into a window (12.1).
struct NvTegraWindowFormat {
  uint32_t fourcc = 0;
  uint8_t color_depth = 0;   // DC_WIN_COLOR_DEPTH
  uint8_t byte_swap = 0;     // DC_WIN_BYTE_SWAP
  uint8_t planes = 1;        // 1 (RGB, packed YUV), 2 (semi-planar), 3 (planar)
  uint8_t bpp = 4;           // bytes per pixel of plane 0 (offsets and the prescaled width): 2 or 4 for RGB, 2 packed YUV, 1 planar
  uint8_t dda_bpp = 4;       // the bpp the DDA clamp uses (12.2 step 5: planar YUV counts as 2)
  bool yuv = false;
  bool alpha = false;        // the format carries per-pixel alpha (after the legacy alpha-twin rule)
};
// Empty when the format is not one of 12.1. On chips with legacy blending an X format is programmed as its alpha twin (12.1, 16); an opaque format without
// a twin keeps its own depth and the window is opaque.
[[nodiscard]] Optional<NvTegraWindowFormat> window_format(uint32_t fourcc, const tables::DcFeatures& features);

// A display mode (7.2 step 7): every position counts pixels or lines from the start of the active area.
struct NvTegraMode {
  uint32_t clock_khz = 0;
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  bool hsync_negative = false, vsync_negative = false;
  bool interlaced = false;
};
// The timing words of 7.2 step 7. Empty when the mode is not ordered (display <= sync start <= sync end <= total, sync width and active size not 0)
// or a value does not fit its 16-bit half.
struct NvTegraTimings {
  uint32_t sync_width = 0, back_porch = 0, front_porch = 0, active = 0;
};
[[nodiscard]] Optional<NvTegraTimings> mode_timings(const NvTegraMode& mode);

// 12.2 step 5: (in - 1) / max(out - 1, 1) in 20.12 fixed point, clamped to 15.0 vertically and horizontally to 8.0 (bpp 2) or 4.0 (any other bpp).
uint32_t dda_increment(uint32_t in, uint32_t out, uint32_t bpp, bool vertical);

// The blend inputs of one legacy window (12.3): its place from the bottom among the three windows (0..2) and whether it has alpha.
struct NvTegraLegacyBlendInput {
  uint32_t zpos = 0;
  bool alpha = false;
};
struct NvTegraLegacyBlend {
  uint32_t nokey = 0, one_window = 0, two_window_x = 0, two_window_y = 0, three_window = 0;
};
// The five blend words of window `index` (0 = A) given all three windows; X is the next window after `index` in A, B, C order, Y the one after
// (wrapping). The zpos values must be a permutation of 0..2 (normalize_legacy_zpos makes them one).
NvTegraLegacyBlend legacy_blend(uint32_t index, const NvTegraLegacyBlendInput (&windows)[3]);
// Ranks of three zpos requests (ties broken by window order), so that legacy_blend gets 0, 1 and 2.
void normalize_legacy_zpos(const uint32_t (&requested)[3], uint32_t (&ranks)[3]);

// The new blender (Tegra124+ and the hub, 12.3).
struct NvTegraBlend {
  uint32_t match_select = 0, nomatch_select = 0, layer_control = 0;
};
NvTegraBlend new_blend(uint32_t zpos);

// nvdisplay input scaler (12.4 steps 3 and 4).
enum class NvTegraScalerTaps : uint8_t { Five, Two };
// The taps for a plane whose smaller width is `min_width`, from PIPE_CAPC (5-tap maximum) and PIPE_CAPE (2-tap maximum); empty when neither fits.
[[nodiscard]] Optional<NvTegraScalerTaps> scaler_taps(uint32_t min_width, uint32_t capc, uint32_t cape);
uint32_t scaler_taps_value(NvTegraScalerTaps taps);   // DC_WIN_WINDOWGROUP_SET_CONTROL_INPUT_SCALER
// The phase increment of a scaled direction: ((src << 24) + dst / 2) / dst with bit 0 cleared; and its start phase (1 << 23) + incr / 2.
uint32_t scaler_phase_increment(uint32_t src, uint32_t dst);
uint32_t scaler_start_phase(uint32_t increment);

// The cursor (12.5): its size code (bits 25:24 of CURSOR_START_ADDR), empty for a size other than 32, 64, 128 or 256 square.
[[nodiscard]] Optional<uint32_t> cursor_size_code(uint32_t width, uint32_t height);
// DC_DISP_CURSOR_POSITION for a cursor at (x, y) (two's complement off the edges, masked to the head's maximum).
uint32_t cursor_position(int32_t x, int32_t y, bool nvdisplay);

// The DC clock an output asks for (7.2 step 1, 12.6): the rate to ask of the "dc" clock and the shift divider of DISP_CLOCK_CONTROL.
struct NvTegraDcClock {
  uint64_t dc_hz = 0;          // 0: leave the rate as it is
  uint64_t parent_hz = 0;      // 0: leave the "parent" clock as it is
  uint32_t shift_divider = 0;  // pixel clock = dc clock * 2 / (shift_divider + 2)
};
// The divider that makes `pixel_hz` from a DC clock of `dc_hz`: dc * 2 / pixel - 2; empty when the DC clock is slower than the pixel clock or the divider
// does not fit its 8 bits.
[[nodiscard]] Optional<uint32_t> shift_divider_for(uint64_t dc_hz, uint64_t pixel_hz);

// The HDA stream format word of the HDMI/SOR codec scratch register (14.2), decoded with the corrected rate formula base * (mult + 1) / (div + 1).
struct NvTegraHdaFormat {
  bool non_pcm = false;
  uint32_t rate_hz = 0;
  uint32_t bits = 0;
  uint32_t channels = 0;
  bool bits_known = true;   // false: an unknown BITS code, taken as 8 (14.2)
};
NvTegraHdaFormat decode_hda_format(uint32_t format);

}  // namespace hardware::nv_tegra
