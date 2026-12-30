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

// Viewports, guard band and viewport scissors of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.14 "Viewport and guard band" and "Scissors"):
// the six scale and offset terms and the depth clamp of each viewport, PA_CL_VTE_CNTL, the quantisation mode in PA_SU_VTX_CNTL, the
// hardware screen offset, the four guard-band registers and the PA_SC_VPORT_SCISSOR_i rectangles.
//
// Floating-point values are IEEE binary32 bit patterns and every operation on them goes through emulation::softfloat: the AArch64
// kernel has no floating-point registers (contract section 8). Pure functions; a request that cannot be programmed is refused and the
// output is left untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_navi1x {

inline constexpr uint32_t kMaxViewports = 16;
inline constexpr uint32_t kViewportStride = 24;        // PA_CL_VPORT_XSCALE_i
inline constexpr uint32_t kViewportDepthStride = 8;    // PA_SC_VPORT_ZMIN_i / ZMAX_i
inline constexpr uint32_t kViewportScissorStride = 8;  // PA_SC_VPORT_SCISSOR_i_TL / _BR
inline constexpr int32_t kMaxScissorCoordinate = 16384;
inline constexpr int32_t kMaxScreenOffset = 8176;

// One API viewport (binary32 bit patterns): origin, size (a negative height flips Y), depth range.
struct Viewport {
  uint32_t x = 0, y = 0, width = 0, height = 0;
  uint32_t min_depth = 0, max_depth = 0x3F800000;   // 0.0, 1.0
};
// The API scissor of a viewport, in pixels; disabled: the whole viewport.
struct Scissor {
  bool enabled = false;
  int32_t x = 0, y = 0;
  int32_t width = 0, height = 0;
};
struct ViewportSetup {
  ArrayView<const Viewport> viewports;   // 1..16
  ArrayView<const Scissor> scissors;     // empty, or one per viewport
  bool zero_to_one_depth = true;   // a [0, 1] clip-space depth (else [-1, 1])
  bool window_space = false;       // positions are in window space: no viewport transform, 16.8 quantisation
  bool half_pixel_center = true;   // PIX_CENTER
  uint32_t max_point_line_size = 0x3F800000;   // d of the discard guard band: the largest point size or line width (binary32)
};

// The integer rectangle a viewport covers: floor(offset - |scale|) .. ceil(offset + |scale|), per axis.
struct ViewportRect {
  int32_t min_x = 0, min_y = 0, max_x = 0, max_y = 0;
};
[[nodiscard]] bool viewport_rect(const Viewport& viewport, ViewportRect* out);
// 11.14 step 2: QUANT_MODE for the largest absolute coordinate m: 7 (12.12) up to 1024, 6 (14.10) up to 4096, else 5 (16.8).
uint32_t quant_mode_for(uint32_t largest_coordinate);
inline constexpr uint32_t kQuant12_12 = 7, kQuant14_10 = 6, kQuant16_8 = 5;
// The guard-band range of a quantisation mode (65536, 16384 or 4096, halved).
uint32_t guard_band_range(uint32_t quant_mode);

// Every register of the two parts, in the order of 11.14: PA_CL_VTE_CNTL, PA_SU_VTX_CNTL, PA_SU_HARDWARE_SCREEN_OFFSET, the four guard-band
// registers (written together), then per viewport the six scale/offset terms, ZMIN/ZMAX and the scissor's TL and BR.
using ViewportRegisters = RegisterList<7 + kMaxViewports * 10>;
// Refused: no viewport or more than 16, a scissor count that is neither 0 nor the viewport count, a NaN or infinite value, a viewport
// beyond the 32-bit integer range, a negative scissor size.
[[nodiscard]] bool viewport_registers(const ViewportSetup& setup, ViewportRegisters* out);

// The guard band alone (11.14 step 4), as binary32 bit patterns, for a union rectangle already shifted by the screen offset.
struct GuardBand {
  uint32_t clip_x = 0, clip_y = 0, discard_x = 0, discard_y = 0;
};
GuardBand guard_band(const ViewportRect& shifted, uint32_t quant_mode, uint32_t max_point_line_size);

}  // namespace hardware::amd_navi1x
