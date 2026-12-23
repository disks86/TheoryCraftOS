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

// Rasterizer, depth, stencil, alpha and blend state of A3xx (docs/Hardware/Qualcomm/AdrenoA3xx.md 11.7, 11.12 user clip planes, 16):
//
//   - the viewport (after a WFI), GRAS_CL_CLIP_CNTL with the barycentrics and gl_FragCoord parts the FS reads, user clip planes (after a WFI);
//   - depth clamp when depth clipping is off: Z_CLAMP_ENABLE, RB_Z_CLAMP_MIN/MAX scaled to the depth buffer's range, and x/y clipped with the window
//     scissor intersected with the viewport;
//   - GRAS_SU_MODE_CONTROL (culling, winding, line width, polygon offset), point size and range, polygon offset scale and units;
//   - PC_PRIM_VTX_CNTL (varying stride, polygon modes, provoking vertex, restart, point size);
//   - the window and screen scissors;
//   - RB_RENDER_CONTROL without BIN_WIDTH (patched in when the batch is flushed: patch_bin_width), RB_DEPTH_CONTROL, RB_STENCIL_CONTROL, the
//     stencil reference/mask registers with 0xff in bits 31:24, RB_ALPHA_REF;
//   - RB_MRT[n].CONTROL / BLEND_CONTROL per render target with the format rules of section 16, and the blend constant colour.
//
// No floating point: every float (viewport, line width, point size, polygon offset, clip planes, alpha reference, blend colour) is an IEEE-754
// single as a bit pattern, computed with emulation::softfloat (the AArch64 kernel has no FP registers).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"

namespace hardware::adreno_a3xx {

inline constexpr uint32_t kMaxUserClipPlanes = 6;
inline constexpr uint32_t kMaxViewport = 4096, kGuardBand = 8192;
inline constexpr uint32_t kMaxScissorCoordinate = 0x7fff;   // 15-bit fields
inline constexpr uint32_t kFloatOne = 0x3f800000;

// --- float bit-pattern helpers (exposed for the tests and the device) ---
// The value as unsigned fixed point with `fraction` bits, rounded to nearest, clamped to [0, max_value] (NaN gives 0).
uint32_t float_to_ufixed(uint32_t bits, uint32_t fraction, uint32_t max_value);
// The value as signed fixed point with `fraction` bits, clamped to [min_value, max_value], two's complement in 32 bits.
uint32_t float_to_sfixed(uint32_t bits, uint32_t fraction, int32_t min_value, int32_t max_value);
// IEEE half of a single (round to nearest even).
uint16_t float_to_half(uint32_t bits);
// clamp(c, 0, 1) * 255, rounded.
uint32_t float_to_unorm8(uint32_t bits);

// --- viewport ---
struct Viewport {
  uint32_t scale[3] = {kFloatOne, kFloatOne, kFloatOne};   // float bits
  uint32_t translate[3] = {0, 0, 0};
};
// CP_WAIT_FOR_IDLE, then GRAS_CL_VPORT_XOFFSET/XSCALE/YOFFSET/YSCALE/ZOFFSET/ZSCALE (offsets x/y minus 0.5).
void emit_viewport(adreno_cs::StreamWriter& out, const Viewport& viewport);

// --- rasterizer ---
enum class PolygonMode : uint8_t { Point = 0, Line = 1, Fill = 2 };   // adreno_pa_su_sc_draw
struct Rect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // inclusive corners
};
struct RasterState {
  bool cull_front = false, cull_back = false;
  bool front_cw = false;                     // clockwise triangles are front-facing
  uint32_t line_width = kFloatOne;
  bool poly_offset = false;                  // polygon offset for filled triangles
  uint32_t poly_offset_scale = 0, poly_offset_units = 0;
  uint32_t point_size = kFloatOne;           // the fixed size when the VS writes none
  PolygonMode front_mode = PolygonMode::Fill, back_mode = PolygonMode::Fill;
  bool provoking_first = false;              // the first vertex provokes (else PROVOKING_VTX_LAST)
  bool clip_halfz = false;                   // [0, 1] clip-space depth (ZERO_GB_SCALE_Z)
  bool depth_clip = true;                    // false: depth clamp instead (11.7)
  uint32_t user_planes = 0;                  // enabled user clip planes (0-6)
  uint32_t plane[kMaxUserClipPlanes][4] = {};   // float bits, x y z w
  bool rasterizer_discard = false;
  bool scissor = false;
  Rect scissor_rect;                         // inclusive, when `scissor`
  bool restart = false;                      // primitive restart (indexed draws)
};

// The inputs of the rasterizer registers that come from elsewhere.
struct RasterContext {
  const ProgramState* program = nullptr;
  uint32_t framebuffer_width = 0, framebuffer_height = 0;
  uint8_t depth_format = fmt::kNone;         // adreno_rb_depth_format of the bound depth buffer (kNone: none)
  bool binning = false;                      // the binning pass (STRIDE_IN_VPC 0)
};

uint32_t clip_control(const RasterState& raster, const ShaderInfo& fs);
uint32_t su_mode_control(const RasterState& raster);
uint32_t prim_vtx_control(const RasterState& raster, const RasterContext& context);
// RB_Z_CLAMP_MIN / MAX: the viewport's z range scaled to the depth buffer's integer range.
void z_clamp_range(const Viewport& viewport, bool clip_halfz, uint8_t depth_format, uint32_t* min_out, uint32_t* max_out);
// The window scissor: the scissor (or the framebuffer), intersected with the viewport's x/y extent when depth clipping is off. False when empty.
bool window_scissor(const RasterState& raster, const Viewport& viewport, const RasterContext& context, Rect* out);

// GRAS_CL_CLIP_CNTL, the user planes (after a WFI), GRAS_SU_MODE_CONTROL, GRAS_SU_POINT_MINMAX / SIZE, the polygon offset, PC_PRIM_VTX_CNTL, the
// window scissor and (depth clip off) RB_Z_CLAMP_MIN/MAX. Refuses (BadArgument) more than 6 planes, planes with depth clipping off (that needs
// clipping in the shader, which the compiler does not do), no program, an empty framebuffer.
void emit_rasterizer(adreno_cs::StreamWriter& out, const RasterState& raster, const Viewport& viewport, const RasterContext& context);
// GRAS_SC_SCREEN_SCISSOR_TL/BR: the bin or framebuffer rectangle.
void emit_screen_scissor(adreno_cs::StreamWriter& out, const Rect& rect);

// --- depth, stencil, alpha ---
struct StencilFace {
  bool enabled = false;
  uint32_t func = 7;                         // adreno_compare_func (the API's order: never ... always)
  uint32_t fail = 0, zpass = 0, zfail = 0;   // adreno_stencil_op
  uint8_t ref = 0, mask = 0xff, write_mask = 0xff;
};
struct DepthStencilState {
  bool depth_test = false, depth_write = false;
  uint32_t depth_func = 1;                   // adreno_compare_func
  StencilFace front, back;                   // back: used when back.enabled (two-sided)
  bool alpha_test = false;
  uint32_t alpha_func = 7;
  uint32_t alpha_ref = 0;                    // float bits
};
uint32_t depth_control(const DepthStencilState& dsa, const RasterState& raster, const ShaderInfo& fs);
uint32_t stencil_control(const DepthStencilState& dsa);
uint32_t stencil_refmask(const StencilFace& face);
uint32_t alpha_ref(uint32_t ref_bits);
// RB_DEPTH_CONTROL, RB_STENCIL_CONTROL, RB_STENCILREFMASK(_BF), RB_ALPHA_REF.
void emit_depth_stencil_alpha(adreno_cs::StreamWriter& out, const DepthStencilState& dsa, const RasterState& raster, const ShaderInfo& fs);

// --- render control ---
struct RenderControlInputs {
  bool gmem = false;                         // ENABLE_GMEM (GMEM rendering)
  bool disable_color = false;                // rasterizer discard or the binning pass
  bool dual_source = false;
};
// RB_RENDER_CONTROL with BIN_WIDTH 0.
uint32_t render_control(const RenderControlInputs& inputs, const DepthStencilState& dsa, const ShaderInfo& fs);
// ORs BIN_WIDTH (the bin width, or in bypass mode the colour pitch in pixels; a multiple of 32 up to 8160) into a RENDER_CONTROL value.
[[nodiscard]] bool patch_bin_width(uint32_t* render_control_value, uint32_t bin_width);

// --- blending ---
struct BlendTarget {
  bool blend = false;
  uint32_t rgb_src = 1, rgb_dst = 0, rgb_op = 0;       // adreno_rb_blend_factor, a3xx_rb_blend_opcode (0 add ... 4 max)
  uint32_t alpha_src = 1, alpha_dst = 0, alpha_op = 0;
  uint8_t write_mask = 0xf;
};
struct BlendState {
  BlendTarget target[kMaxColourTargets];
  bool logic_op = false;
  uint32_t rop = 12;                                  // a3xx_rop_code (ROP_COPY)
  bool dither = false;
  uint32_t color[4] = {0, 0, 0, 0};                   // float bits, the constant colour
};
uint32_t mrt_control(const BlendState& blend, uint32_t target, Format format);
uint32_t mrt_blend_control(const BlendState& blend, uint32_t target, Format format);
// RB_MRT[n].CONTROL and BLEND_CONTROL for the four targets (Format::Count: unbound) and RB_BLEND_RED..ALPHA. Refuses a factor, opcode or ROP out of
// its field.
void emit_blend(adreno_cs::StreamWriter& out, const BlendState& blend, const RenderTargetFormat (&targets)[kMaxColourTargets]);

}  // namespace hardware::adreno_a3xx
