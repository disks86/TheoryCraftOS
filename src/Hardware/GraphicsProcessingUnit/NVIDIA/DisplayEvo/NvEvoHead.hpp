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

// NV50+ head arithmetic (docs/Hardware/Nvidia/DisplayEvo.md 12.2.1, 12.2.3, 12.2.4): a DRM-style mode to the engine's raster (counted
// from the sync pulse), interlaced and frame-packed modes, the VERT_BLANK_DMI duration; the viewport with underscan and the scaling modes;
// the dither choice and its encoding for the EVO and NVDisplay field layouts; the procamp saturation words. Pure functions: the head
// methods that carry these values are written by the method layer.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/DisplayEvo/NvEvoStatus.hpp"

namespace hardware::nv_evo {

// A display mode as DRM describes it (full-frame vertical values; for an interlaced mode the translation halves them, 12.2.1).
struct NvEvoMode {
  uint32_t clock_khz = 0;
  uint32_t hdisplay = 0, hsync_start = 0, hsync_end = 0, htotal = 0;
  uint32_t hblank_end = 0;   // 0: htotal (ordinary modes)
  uint32_t vdisplay = 0, vsync_start = 0, vsync_end = 0, vtotal = 0;
  uint32_t vblank_end = 0;   // 0: vtotal
  bool interlaced = false;
  bool frame_packed = false;   // stereo 3D frame packing: the input height doubles (iH += vtotal)
  bool hsync_negative = false, vsync_negative = false;
};

// The engine's raster (RASTER_SIZE, _SYNC_END, _BLANK_END, _BLANK_START, _VERT_BLANK2).
struct NvEvoRaster {
  uint32_t h_active = 0, h_synce = 0, h_blanke = 0, h_blanks = 0;
  uint32_t v_active = 0, v_synce = 0, v_blanke = 0, v_blanks = 0;
  uint32_t v_blank2s = 1, v_blank2e = 0;   // progressive: YSTART 1, YEND 0
  uint32_t blank_dmi_us = 0;               // VERT_BLANK_DMI duration (507d to 887d)
  uint32_t clock_khz = 0;
  // The exact clock in Hz for the classes that take Hz (907d on), 0 to use clock_khz * 1000. A takeover of the VBIOS's head restates its
  // armed clock to the hertz (12.3.6): a value rounded to kHz would be a clock change, and the supervisor would blank the head.
  uint32_t clock_hz = 0;
  bool interlaced = false;
};

// 12.2.1. BadArgument for a mode the translation cannot take: no clock or active area, a sync that does not lie inside the blanking
// (sync start below the active size, sync end not after sync start, total below sync end), or a value above 16 bits.
[[nodiscard]] NvEvoStatus nv_evo_raster(const NvEvoMode& mode, NvEvoRaster& out);

// The pixel clock words of 12.2.1: 507d/827d take kHz in bits 21:0; 907d and later Hz (also for _MAX).
struct NvEvoPixelClock {
  uint32_t value = 0;
  bool hertz = false;
};
[[nodiscard]] NvEvoStatus nv_evo_pixel_clock(NvEvoHeadLayout layout, uint32_t clock_khz, NvEvoPixelClock& out);

// Viewport (12.2.3).
enum class NvEvoScaling : uint8_t { None, Full, Center, Aspect };
enum class NvEvoUnderscan : uint8_t { Off, On, Auto };
struct NvEvoViewportRequest {
  uint32_t input_width = 0, input_height = 0;   // the framebuffer mode size (iW, iH)
  uint32_t mode_width = 0, mode_height = 0;     // the mode's active size (oW, oH to start with)
  uint32_t mode_vtotal = 0;                     // frame packing adds it to the input height
  bool frame_packed = false;
  NvEvoScaling scaling = NvEvoScaling::Full;
  NvEvoUnderscan underscan = NvEvoUnderscan::Off;
  bool hdmi_sink = false;                       // "auto" underscan applies only to an HDMI sink
  uint32_t border_x = 0, border_y = 0;          // underscan borders (0 = not set)
  bool panel_without_edid = false;              // such panels always scale to full screen
};
struct NvEvoViewport {
  uint32_t in_width = 0, in_height = 0;     // VIEWPORT_SIZE_IN
  uint32_t out_width = 0, out_height = 0;   // VIEWPORT_SIZE_OUT (and _MIN / _MAX)
};
// BadArgument for a zero size or borders that leave no picture.
[[nodiscard]] NvEvoStatus nv_evo_viewport(const NvEvoViewportRequest& request, NvEvoViewport& out);

// Dither (12.2.4), in the 507d-style values.
namespace dither_mode {
inline constexpr uint8_t kDynamicErr = 0, kStaticErr = 1, kDynamic2x2 = 2, kStatic2x2 = 3, kTemporal = 4;
}
namespace dither_bits {
inline constexpr uint8_t k6 = 0, k8 = 1, k10 = 2, k12 = 3;
}
struct NvEvoDither {
  bool enable = false;
  uint8_t bits = dither_bits::k6;
  uint8_t mode = dither_mode::kDynamic2x2;
  uint8_t phase = 0;
  bool offset_enable = false;   // NVDisplay only
};
// The "auto" rule: dither (dynamic 2x2) when the framebuffer depth exceeds 3 * output bpc, to 8 bits with at least 8 bpc, else to 6.
NvEvoDither nv_evo_dither_auto(uint32_t framebuffer_depth_bits, uint32_t output_bpc);
// HEAD_SET_DITHER_CONTROL for the head method layout. BadArgument for a value the layout cannot hold (10 or 12 bits before c37d, the
// temporal mode before 907d, a phase above 3, offset enable before c37d).
[[nodiscard]] NvEvoStatus nv_evo_dither_word(NvEvoHeadLayout layout, const NvEvoDither& dither, uint32_t& word);

// Procamp saturation (12.2.4): vibrance 0 to 200 (100 neutral), hue 0 to 180 (90 neutral); 12-bit two's complement words.
struct NvEvoSaturation {
  uint32_t sat_cos = 0;
  uint32_t sat_sine = 0;
};
[[nodiscard]] NvEvoStatus nv_evo_saturation(uint32_t vibrance, uint32_t hue, NvEvoSaturation& out);

}  // namespace hardware::nv_evo
