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

// The state and packets of one application draw (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Draw packets", "Vertex input", "Textures",
// "Fixed-function state", 16):
//
//   encoders        RB_DEPTHCONTROL (early Z off when the pixel shader kills or alpha test is on), RB_STENCILREFMASK(_BF), RB_COLORCONTROL,
//                   RB_BLEND_CONTROL (SRC_ALPHA_SATURATE as an alpha factor becomes ONE), PA_SU_SC_MODE_CNTL, the point and line sizes (half the
//                   size in 12.4 fixed point), PA_SU_VTX_CNTL, the polygon offset (2 x the API slope factor)
//   emit_draw_state the fixed-function registers in one fixed order, the viewport copied to VS C65 (translate) and C66 (scale)
//   resources       vertex fetch constants of the streams (Mesa's slots 20 and up), texture fetch constants 0-19, shader constants of a stage
//   emit_draw       per draw: VGT_INDX_OFFSET, TC_CNTL_STATUS = L2_INVALIDATE; A22x: CP_WAIT_FOR_IDLE, the index bounds, CP_DRAW_INDX, then
//                   UNKNOWN_2010 = 0; A20x: the DMA workaround before an indexed draw, CP_DRAW_INDX, then CP_WAIT_FOR_IDLE. Draws above 32766 vertices
//                   are split (DrawSplitter); a split indexed draw advances its index address.
//
// Floats arrive as IEEE bit patterns (the kernel has no floating-point registers); the encoders only move and double them. Arguments are checked
// before anything is appended, and a refusal is recorded on the writer (BadArgument).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a2xx {

// --- Depth, stencil, alpha test ---
struct StencilFace {
  uint8_t func = 7;            // adreno_compare_func (ALWAYS)
  uint8_t fail = 0, zpass = 0, zfail = 0;   // adreno_stencil_op (KEEP)
  uint8_t ref = 0, mask = 0xFF, writemask = 0xFF;
};
struct DepthStencilState {
  bool depth_test = false, depth_write = false;
  uint8_t depth_func = 1;      // adreno_compare_func (LESS)
  bool stencil = false;
  bool two_sided = false;      // BACKFACE_ENABLE: `back` applies to back faces
  StencilFace front, back;
};
struct AlphaTest {
  bool enable = false;
  uint8_t func = 7;            // adreno_compare_func
  uint32_t ref_bits = 0;       // RB_ALPHA_REF: a float
};
// RB_DEPTHCONTROL. EARLY_Z_ENABLE goes with the depth test unless the pixel shader can kill pixels or alpha test is on (16).
uint32_t depth_control(const DepthStencilState& ds, bool ps_kills, bool alpha_test);
// RB_STENCILREFMASK / _BF: REF, MASK, WRITEMASK, and bits 31:24 = 0xff as Mesa writes them.
uint32_t stencil_ref_mask(const StencilFace& face);

// --- Blending and colour output ---
struct BlendState {
  bool enable = false;
  uint8_t color_src = 1, color_dst = 0, color_op = 0;   // adreno_rb_blend_factor (ONE, ZERO), a2xx_rb_blend_opcode (ADD)
  uint8_t alpha_src = 1, alpha_dst = 0, alpha_op = 0;
  uint8_t color_mask = 0xF;    // RB_COLOR_MASK: red bit 0 .. alpha bit 3
  bool logic_op = false;
  uint8_t rop = 12;            // ROP_CODE: the GL logic op number (12 copy), used with logic_op
  bool dither = false;
  uint8_t constant[4] = {0, 0, 0, 0xFF};   // RB_BLEND_RED/GREEN/BLUE/ALPHA as bytes (the restore sequence writes 0, 0, 0, 0xff)
};
// RB_COLORCONTROL: ALPHA_FUNC, ALPHA_TEST_ENABLE, BLEND_DISABLE, ROP_CODE (12 without a logic op), DITHER_MODE (ALWAYS or DISABLE), DITHER_TYPE PIXEL.
uint32_t color_control(const BlendState& blend, const AlphaTest& alpha);
// RB_BLEND_CONTROL; SRC_ALPHA_SATURATE as an alpha factor is written as ONE (16).
uint32_t blend_control(const BlendState& blend);

// --- Rasterizer ---
enum class FillMode : uint8_t { Points = 0, Lines = 1, Triangles = 2 };   // adreno_pa_su_sc_draw
struct RasterState {
  bool cull_front = false, cull_back = false;
  bool front_clockwise = false;   // FACE: 1 = clockwise is front
  FillMode front_fill = FillMode::Triangles, back_fill = FillMode::Triangles;   // POLYMODE dual when either is not triangles
  // POLY_OFFSET_FRONT_ENABLE 11, _BACK_ENABLE 12, _PARA_ENABLE 13 (front faces, back faces, and the third enable the document names without
  // describing; a driver turning polygon offset on for filled primitives sets all three, as Mesa does).
  bool offset_front = false, offset_back = false, offset_para = false;
  uint32_t offset_slope_bits = 0, offset_units_bits = 0;   // the API values (floats); the slope is doubled, the same pair for both faces
  bool provoking_last = false;
  bool pixel_center_ogl = true;   // PA_SU_VTX_CNTL.PIX_CENTER
  uint32_t point_size_16ths = 16, point_min_16ths = 0, point_max_16ths = 131071;   // in 1/16 pixel (largest 8192 - 1/16)
  uint32_t line_width_16ths = 16;
  bool line_stipple = false;
  uint16_t stipple_pattern = 0xFFFF;
  uint8_t stipple_repeat = 0;     // PA_SC_LINE_STIPPLE.REPEAT_COUNT: factor - 1
  bool clip_disable = false;      // PA_CL_CLIP_CNTL.CLIP_DISABLE
  bool dx_clip_space = false;     // PA_CL_CLIP_CNTL.DX_CLIP_SPACE_DEF (z in [0, w])
};
// PA_SU_SC_MODE_CNTL with VTX_WINDOW_OFFSET_ENABLE (tiles are moved to the GMEM origin through PA_SC_WINDOW_OFFSET; 0 in sysmem leaves them).
uint32_t mode_control(const RasterState& raster);
// Half the size in unsigned 12.4 fixed point (PA_SU_POINT_SIZE, PA_SU_POINT_MINMAX, PA_SU_LINE_CNTL.WIDTH): size_16ths / 2. Empty above 0xffff.
[[nodiscard]] Optional<uint32_t> half_size_field(uint32_t size_16ths);
uint32_t vtx_cntl(const RasterState& raster);
// 2 x f as float bits (exact: the exponent goes up by one, a subnormal shifts; infinity and NaN stay, an overflow gives infinity).
uint32_t float_bits_times_two(uint32_t bits);

struct ViewportState {
  uint32_t scale[3] = {0x3F800000u, 0x3F800000u, 0x3F000000u};   // x, y, z (floats)
  uint32_t offset[3] = {0x3F800000u, 0x3F800000u, 0x3F000000u};
};
struct ScissorRect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // window scissor, bottom-right exclusive, 0 .. 0x7fff
};

struct DrawState {
  ViewportState viewport;
  ScissorRect scissor;
  RasterState raster;
  DepthStencilState depth_stencil;
  AlphaTest alpha;
  BlendState blend;
  bool ps_kills = false;       // the pixel shader can discard
};
// Whether every field fits its register (enum values in range, scissor within 0x7fff and not inverted, sizes within 12.4).
bool draw_state_valid(const DrawState& state);
// The viewport (PA_CL_VPORT_*, VS C65 = (xoffset, yoffset, zoffset, 0), C66 = (xscale, yscale, zscale, 0)), PA_CL_VTE_CNTL = VTX_W0_FMT | the
// six enables, PA_CL_CLIP_CNTL, the guard band (1.0 each), the window scissor, PA_SU_SC_MODE_CNTL, the polygon offset, point and line sizes,
// PA_SU_VTX_CNTL, PA_SC_LINE_STIPPLE, RB_DEPTHCONTROL, the stencil masks (back first), RB_ALPHA_REF, RB_COLORCONTROL, RB_BLEND_CONTROL, the blend
// constant and RB_COLOR_MASK.
void emit_draw_state(StreamWriter& out, const DrawState& state);

// --- Resources ---
struct VertexBuffer {
  uint32_t address = 0, size_bytes = 0;   // vertex_constant() rules
};
// Streams 0 .. n-1 at fetch slot 20 + i / 3, sub-slot i % 3 (at most kMaxVertexStreams), in one CP_SET_CONSTANT per slot.
void emit_vertex_buffers(StreamWriter& out, ArrayView<const VertexBuffer> buffers);
inline constexpr uint32_t kMaxTextures = kFirstVertexStreamSlot;   // texture constants 0-19 (20 and up hold vertex streams)
// Texture constants from `first`, six dwords each (texture_constant()); the range stays below slot 20.
void emit_texture_constants(StreamWriter& out, uint32_t first, ArrayView<const uint32_t> constants);
// Shader constants Cn.. of a stage (four dwords each) from its base (VS 0x20, PS 0x120 in the restore sequence's split); a stage has 256.
void emit_shader_constants(StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> vec4s);

// --- The draw ---
struct DrawCall {
  Primitive prim = Primitive::TriList;
  IndexSource source = IndexSource::AutoIndex;   // AUTO_INDEX or DMA (an index buffer); immediate indices are given as a buffer
  IndexSize index_size = IndexSize::Bits16;
  uint32_t first = 0;          // AUTO_INDEX: the first vertex (VGT_INDX_OFFSET); DMA: the first index of the buffer
  uint32_t count = 0;          // vertices or indices, 1 .. 2^31
  uint32_t index_address = 0;  // DMA: the index buffer (aligned to the index size)
  bool bounds_known = false;   // A22x VGT_MIN/MAX_VTX_INDX from the indices, else 0 / 0xffffffff
  uint32_t min_index = 0, max_index = 0xFFFFFFFFu;
  uint32_t num_instances = 0;  // A22x NUM_INSTANCES (as the initiator field, 0-255)
  FaceCull face_cull = FaceCull::None;   // A20x FACE_CULL_SELECT
  uint32_t dummy_indices_address = 0;    // A20x: the helper buffer's zero indices (helper + 64), for the DMA workaround
};
// Whether the draw is possible on the chip: LINELOOP only on A22x, a splittable primitive or at most 32766 vertices, an index buffer in the 32-bit
// space and aligned, the A20x dummy indices for DMA draws.
bool draw_call_valid(const ChipInfo& chip, const DrawCall& draw);
void emit_draw(StreamWriter& out, const ChipInfo& chip, const DrawCall& draw);

}  // namespace hardware::adreno_a2xx
