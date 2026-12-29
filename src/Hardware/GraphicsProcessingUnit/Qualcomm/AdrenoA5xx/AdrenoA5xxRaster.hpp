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

// The per-draw rasterizer state of an A5xx that the 3D device (AdrenoA5xxGraphicsDevice) emits around the program and pipeline state, from the
// registers of docs/Hardware/Qualcomm/AdrenoA5xx.Registers.md (section 11 names the blocks; the companion gives the fields):
//
//   viewport_registers / emit_viewport   GRAS_CL_VPORT_X/Y/ZOFFSET_0 and _SCALE_0 (binary32), GRAS_CL_VIEWPORT_ZCLAMP_NEAR/FAR_0
//   viewport_rect                        the pixels a viewport covers (GRAS_SC_VIEWPORT_SCISSOR), clamped to the target
//   emit_scissors                        GRAS_SC_SCREEN_SCISSOR_TL/BR_0 and GRAS_SC_VIEWPORT_SCISSOR_TL/BR_0 (inclusive bottom right)
//   emit_rasterizer                      GRAS_SU_CNTL (cull, front face, line half width), PC_PRIMITIVE_CNTL (STRIDE_IN_VPC, provoking vertex,
//                                        primitive restart), GRAS_SU_POINT_SIZE, GRAS_CL_CNTL
//   emit_constants                       a stage's constant block through CP_LOAD_STATE4 (ST4_CONSTANTS)
//   emit_stream_out_buffers              VPC_SO_BUFFER_BASE / SIZE / OFFSET of the four stream-out buffers
//   stream_out_fit                       how many primitives of a draw the bound stream-out buffers take
//   lod_fixed                            a level of detail (binary32) as the sampler's 1/256 fixed point
//
// No floating point: every float is an IEEE binary32 bit pattern computed with emulation::softfloat.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxDescriptors.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxPipelineState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA5xx/AdrenoA5xxRender.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a5xx {

inline constexpr uint32_t kF32Zero = 0x00000000u, kF32Half = 0x3f000000u, kF32One = 0x3f800000u, kF32MinusOne = 0xbf800000u;

// --- Viewport ---
// A viewport as the 3D interface gives it, every value a binary32 bit pattern: the rectangle in pixels and the depth range.
struct ViewportBits {
  uint32_t x = kF32Zero, y = kF32Zero, width = kF32Zero, height = kF32Zero;
  uint32_t min_depth = kF32Zero, max_depth = kF32One;
};
struct ViewportRegisters {
  uint32_t xoffset = 0, xscale = 0, yoffset = 0, yscale = 0, zoffset = 0, zscale = 0;
  uint32_t zclamp_near = 0, zclamp_far = 0;
};
// window = offset + scale * ndc: x offset = x + w/2, scale = w/2; y the same (+Y down, the target's first row at y = 0); z offset = min, scale =
// max - min (clip-space depth 0..1, GRAS_CL_CNTL ZERO_GB_SCALE_Z); the clamp range is [min(min, max), max(min, max)].
ViewportRegisters viewport_registers(const ViewportBits& viewport);
[[nodiscard]] StateError emit_viewport(adreno_cs::StreamWriter& out, const ViewportRegisters& registers);
// The pixels the viewport covers, [floor(x), ceil(x + w)) by [floor(y), ceil(y + h)), clamped to the target of `width` x `height`. Empty
// (width or height 0) when nothing of it is inside, and for NaN.
GpuRect viewport_rect(const ViewportBits& viewport, uint32_t width, uint32_t height);
// The intersection of two rectangles (empty when they do not meet).
GpuRect intersect(const GpuRect& a, const GpuRect& b);
// GRAS_SC_SCREEN_SCISSOR (the scissor) and GRAS_SC_VIEWPORT_SCISSOR (the viewport's pixels). BadArgument for an empty rectangle (the device does
// not draw then) or one past the 15-bit fields.
[[nodiscard]] StateError emit_scissors(adreno_cs::StreamWriter& out, const GpuRect& scissor, const GpuRect& viewport);

// --- Rasterizer ---
struct RasterizerDesc {
  bool cull_front = false, cull_back = false;
  bool front_cw = false;            // a clockwise triangle (as the window shows it) is front facing
  bool provoking_last = false;      // flat varyings take the primitive's last vertex
  bool primitive_restart = false;   // PC_RESTART_INDEX ends a strip
  uint32_t stride_in_vpc = 0;       // Linkage::stride (7 bits)
  uint32_t line_half_width_q2 = 2;  // 0.5 pixel: 1-pixel lines (8 bits, 2 fractional)
  uint32_t point_size_q4 = 16;      // 1.0 pixel (12.4 unsigned fixed point)
  bool gmem = false;                // GRAS_CL_CNTL keeps the GMEM pass's VP_CLIP_CODE_IGNORE (0x80)
};
[[nodiscard]] StateError emit_rasterizer(adreno_cs::StreamWriter& out, const RasterizerDesc& desc);
uint32_t gras_su_cntl(const RasterizerDesc& desc);
uint32_t pc_primitive_cntl(const RasterizerDesc& desc);

// --- Constants ---
// The bytes (a multiple of 16, at most kMaxGraphicsConstVec4 vec4) into the constant block of `stage` from c0 (CONST[0] is c0, the ir3 unit's
// convention), direct, in loads of at most kConstantChunkVec4 vec4. Nothing is emitted for an empty block.
inline constexpr uint32_t kConstantChunkVec4 = 32;
[[nodiscard]] StateError emit_constants(adreno_cs::StreamWriter& out, ShaderStage stage, ConstByteView bytes);

// --- Stream-out buffers ---
inline constexpr uint32_t kStreamOutBuffers = 4;
struct StreamOutBuffer {
  bool bound = false;
  uint64_t base = 0;     // VPC_SO_BUFFER_BASE: the buffer's GPU address (4-byte aligned)
  uint32_t end = 0;      // VPC_SO_BUFFER_SIZE: where the writes stop, in bytes from the base
  uint32_t offset = 0;   // VPC_SO_BUFFER_OFFSET: where the next write goes, in bytes from the base (at most `end`)
};
// The buffers whose bit is in `used` (bit n: buffer n); an unbound or inconsistent one is BadArgument.
[[nodiscard]] StateError emit_stream_out_buffers(adreno_cs::StreamWriter& out, ArrayView<const StreamOutBuffer> buffers, uint32_t used);
// The primitives of a draw that are written (of `primitives`, each `vertices` vertices), every used buffer taking `stride[n]` bytes per vertex
// from its offset up to its end: a primitive that does not fit in one of them is not written, nor any after it.
uint64_t stream_out_fit(ArrayView<const StreamOutBuffer> buffers, const uint32_t (&stride)[kStreamOutBuffers], uint32_t used, uint64_t primitives,
                        uint32_t vertices);

// --- Sampler levels of detail ---
// A binary32 level of detail in 1/256 units, rounded to nearest and clamped to [lo, hi]; NaN gives lo.
int32_t lod_fixed(uint32_t f32, int32_t lo, int32_t hi);

}  // namespace hardware::adreno_a5xx
