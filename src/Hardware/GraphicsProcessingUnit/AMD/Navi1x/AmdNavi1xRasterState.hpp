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

// Rasteriser, depth-stencil and colour-blend state of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.14 "Rasteriser", "Depth and stencil",
// "Colour and blend"): PA_SU_SC_MODE_CNTL, PA_CL_CLIP_CNTL, point and line sizes, line stipple, PA_SC_MODE_CNTL_0, the edge rules and the
// polygon offset by depth format; DB_DEPTH_CONTROL, DB_STENCIL_CONTROL, the reference masks and the depth bounds; CB_BLEND_i_CONTROL,
// the blend constant, the target and shader masks, CB_COLOR_CONTROL, DB_ALPHA_TO_MASK and the GFX10 CB_DCC_CONTROL.
//
// Floating-point inputs are binary32 bit patterns, handled with emulation::softfloat (no floating-point registers in the kernel). Pure
// functions; a request the registers cannot carry is refused and the output is left untouched.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"

namespace hardware::amd_navi1x {

// --- rasteriser -----------------------------------------------------------------------------------------------------------------------
enum class CullMode : uint8_t { kNone, kFront, kBack, kFrontAndBack };
enum class PolygonMode : uint8_t { kPoint = 0, kLine = 1, kFill = 2 };   // the POLYMODE_*_PTYPE codes
enum class DepthFormat : uint8_t { kNone, kUnorm16, kUnorm24, kFloat32 };
struct RasterSetup {
  CullMode cull = CullMode::kNone;
  bool front_clockwise = false;     // FACE
  bool flat_first_vertex = false;   // first-vertex flat shading (PROVOKING_VTX_LAST = 0)
  PolygonMode front_mode = PolygonMode::kFill, back_mode = PolygonMode::kFill;
  bool offset_front = false, offset_back = false, offset_points_lines = false;
  bool perpendicular_msaa_lines = false;   // wide multisampled lines with perpendicular end caps
  // PA_CL_CLIP_CNTL.
  bool zero_to_one_depth = true;
  bool depth_clip = true;
  bool rasterizer_discard = false;
  uint32_t clip_planes = 0;         // UCP_ENA_0..5
  bool window_space = false;
  // Points and lines (binary32).
  uint32_t point_size = 0x3F800000;
  bool point_size_per_vertex = false;
  uint32_t point_size_min = 0, point_size_max = 0x45800000;   // 0, 4096 (used with point_size_per_vertex)
  uint32_t line_width = 0x3F800000;
  bool line_stipple = false;
  uint32_t stipple_pattern = 0;     // 16 bits
  uint32_t stipple_factor = 1;      // 1..256
  bool msaa = false;                // multisampling, or smooth lines and polygons
  bool bottom_left_rule = false;    // the bottom-left edge rule instead of top-left
  // Polygon offset (binary32).
  uint32_t offset_clamp = 0, offset_slope = 0, offset_units = 0;
  DepthFormat depth_format = DepthFormat::kNone;
};
// PA_SU_SC_MODE_CNTL, PA_CL_CLIP_CNTL, PA_SU_POINT_SIZE, PA_SU_POINT_MINMAX, PA_SU_LINE_CNTL, PA_SC_LINE_STIPPLE, PA_SC_MODE_CNTL_0,
// PA_SC_EDGERULE, and with a depth format PA_SU_POLY_OFFSET_DB_FMT_CNTL, _CLAMP, _FRONT_SCALE, _FRONT_OFFSET, _BACK_SCALE, _BACK_OFFSET.
using RasterRegisters = RegisterList<14>;
// Refused: clip planes beyond 6, a stipple factor outside 1..256 or a pattern beyond 16 bits, a polygon offset enabled without a depth
// format, a NaN or infinite size or offset, an unknown enumeration value.
[[nodiscard]] bool raster_registers(const RasterSetup& setup, RasterRegisters* out);
// A size in 12.4 fixed point of its half (size × 8), held to 16 bits; negative and NaN give 0.
uint32_t half_size_12_4(uint32_t size);
// The PA_SC_EDGERULE word of the top-left or bottom-left rule.
uint32_t edge_rule(bool bottom_left);

// --- depth and stencil ----------------------------------------------------------------------------------------------------------------
struct StencilFace {
  uint32_t func = 7;                // CompareFrag
  uint32_t fail = 0, depth_pass = 0, depth_fail = 0;   // StencilOp
  uint32_t reference = 0, test_mask = 0xFF, write_mask = 0xFF;
};
struct DepthStencilSetup {
  bool depth_test = false, depth_write = false;
  uint32_t depth_func = 7;          // CompareFrag
  bool depth_bounds = false;
  uint32_t bounds_min = 0, bounds_max = 0x3F800000;   // binary32
  bool stencil = false;
  bool two_sided = false;           // BACKFACE_ENABLE: the back face uses `back`, else `front` for both
  StencilFace front, back;
};
// DB_DEPTH_CONTROL, DB_STENCIL_CONTROL, DB_STENCILREFMASK, DB_STENCILREFMASK_BF, DB_DEPTH_BOUNDS_MIN, DB_DEPTH_BOUNDS_MAX.
using DepthStencilRegisters = RegisterList<6>;
[[nodiscard]] bool depth_stencil_registers(const DepthStencilSetup& setup, DepthStencilRegisters* out);

// --- colour and blend -----------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kBlendTargets = 8;
inline constexpr uint32_t kRop3Copy = 0xCC;
struct BlendTarget {
  bool enable = false;
  uint32_t color_src = 1, color_dst = 0, color_func = 0;   // BlendOp, BlendOp, CombFunc
  uint32_t alpha_src = 1, alpha_dst = 0, alpha_func = 0;
  uint32_t write_mask = 0;          // CB_TARGET_MASK nibble (0: target absent or not written)
  uint32_t shader_components = 0;   // CB_SHADER_MASK nibble: components the pixel shader exports
};
struct BlendSetup {
  BlendTarget targets[kBlendTargets];
  uint32_t constant[4] = {};        // CB_BLEND_RED..ALPHA, binary32
  bool logic_op_enable = false;
  uint32_t logic_op = 12;           // the 4-bit truth table (12 = copy)
  bool alpha_to_mask = false, alpha_to_mask_dither = true;
  uint32_t samples_log2 = 0;        // framebuffer samples
};
// CB_BLEND0..7_CONTROL, CB_BLEND_RED..ALPHA, CB_TARGET_MASK, CB_SHADER_MASK, CB_COLOR_CONTROL, DB_ALPHA_TO_MASK, CB_DCC_CONTROL.
using BlendRegisters = RegisterList<17>;
[[nodiscard]] bool blend_registers(const BlendSetup& setup, BlendRegisters* out);
inline constexpr uint32_t kDccOverwriteCombinerWatermark = 6;

}  // namespace hardware::amd_navi1x
