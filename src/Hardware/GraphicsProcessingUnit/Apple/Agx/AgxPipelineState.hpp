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

// The fixed-function state of a draw (Agx.md 11.1 and 11.6), from the pipeline's raster state (AgxRasterPipeline), what the linked
// fragment program does (AgxFragmentFacts, AgxShaderBackend.hpp), and what the draw makes (G6's first part; pure functions, no device):
//   - agx_pipeline_ppp: Fragment control and control 2, front and back Face, Face 2 and Stencil, Depth bias / scissor indices, Cull
//     (the provoking vertex is agx_provoking_vertex's, the vertex agx_link_varyings gives flat inputs), Cull 2 and the occlusion index.
//   - agx_viewport_record, agx_viewport_bounds, agx_scissor_record, agx_region_clip_record, agx_depth_bias_record: the per-viewport
//     records (the PPP Viewport and Region clip, the ISP_SCISSOR_BASE and ISP_DBIAS_BASE array entries) and the render command's
//     DBIAS_IS_INT.
// The AArch64 kernel has no floating-point registers (-mgeneral-regs-only), so nothing here has a float: every value is an IEEE fp32 bit
// pattern computed with emulation::softfloat, and the state is the unit's own (graphics::GraphicsPipelineDesc has floats and its header
// does not compile for AArch64; AgxPipelineDesc.hpp translates it where it does).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxStateRecords.hpp"

namespace hardware::agx {

// What a draw's vertices make once the input assembler has reduced them (strips and fans are triangles, line strips lines).
enum class AgxPrimitiveClass : uint8_t { Triangles, Lines, Points };

// The stencil test of one face: passes when (reference & compare_mask) <compare> (stored & compare_mask).
struct AgxStencilFace {
  cs::ZSFunc compare = cs::ZSFunc::kAlways;
  cs::StencilOp fail = cs::StencilOp::kKeep, depth_fail = cs::StencilOp::kKeep, pass = cs::StencilOp::kKeep;
  uint8_t compare_mask = 0xFF, write_mask = 0xFF, reference = 0;
};

// The raster state of a graphics pipeline.
struct AgxRasterPipeline {
  bool cull_front = false, cull_back = true;
  bool front_ccw = true;                 // the front face is counter-clockwise as seen on screen (y down, Vulkan's convention)
  bool depth_test = false, depth_write = false;
  cs::ZSFunc depth_function = cs::ZSFunc::kLequal;
  bool stencil_enable = false;
  bool two_sided_stencil = false;        // back faces take `back` (else `front`)
  AgxStencilFace front, back;
  cs::PolygonMode front_fill = cs::PolygonMode::kFill, back_fill = cs::PolygonMode::kFill;
  uint32_t line_sixteenths = 16;         // the width of the pipeline's lines in 1/16 pixel; 0 for lines the hardware cannot draw
  bool depth_bias = false;               // triangles are biased by the three values below (fp32 bits)
  uint32_t depth_bias_constant = 0, depth_bias_slope = 0, depth_bias_clamp = 0;
  bool depth_clip = true;                // without: depth is clamped to the viewport's range
  bool provoking_last = false;
  bool points_lower_left = false;        // a point sprite's coordinate runs up from the bottom (GL's lower-left origin)
};

// What the draw adds to the pipeline.
struct AgxDrawRaster {
  AgxPrimitiveClass primitive = AgxPrimitiveClass::Triangles;
  bool triangle_fan = false;             // (the provoking vertex of a fan with the first vertex provoking is vertex 1)
  bool rasterizer_discard = false;
  cs::VisibilityMode visibility = cs::VisibilityMode::kNone;
  uint32_t occlusion_index = 0;          // the counter in ISP_OCLQRY_BASE (below kAgxMaxOcclusionCounters) when visibility is not none
  uint32_t scissor_index = 0;            // the first of the draw's Scissor records in ISP_SCISSOR_BASE (16 bits)
  uint32_t depth_bias_index = 0;         // its Depth bias record in ISP_DBIAS_BASE (16 bits)
  bool needs_primitive_id = false;       // the fragment program reads a primitive ID the vertex program does not write
};
inline constexpr uint32_t kAgxMaxOcclusionCounters = 1u << 15;
inline constexpr uint32_t kAgxMaxStateRecords = 1u << 16;   // scissor and depth bias records one render command can index

// Sets the words named above in `out` (and their has_ flags); the other words are left as they are. Invalid for an enumeration or index
// out of range or a zero line width on a pipeline without lines; Unsupported for lines the hardware cannot draw (line_sixteenths 0)
// and for different front and back fill modes (Agx.md 11.1: two-sided polygon mode does not work on G13).
[[nodiscard]] Status agx_pipeline_ppp(const AgxRasterPipeline& pipeline, const AgxFragmentFacts& fragment, const AgxDrawRaster& draw,
                                      AgxPppState* out);

// A viewport as fp32 bits: x and y from the top left, depth min_depth + z (max_depth - min_depth).
struct AgxViewportBits {
  uint32_t x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = 0x3F800000;
};
// The Viewport record (Vulkan's transform).
void agx_viewport_record(const AgxViewportBits& viewport, cs::Viewport* out);

// An API scissor rectangle.
struct AgxScissorRect {
  int32_t x = 0, y = 0;
  uint32_t width = 0, height = 0;
};
// The pixel bounds a viewport draws into: the viewport (either way round) intersected with the API scissor when there is one and with
// the render area, [min, max) in pixels. The viewport's edges are widened to whole pixels; an empty intersection has max = min.
struct AgxPixelBounds {
  uint32_t min_x = 0, max_x = 0, min_y = 0, max_y = 0;
};
[[nodiscard]] AgxPixelBounds agx_viewport_bounds(const AgxViewportBits& viewport, const AgxScissorRect* scissor, uint32_t width,
                                                 uint32_t height);
// The Scissor record of those bounds; the depth range is the viewport's when depth is clamped (no depth clip), else [0, 1] (Mesa's
// Vulkan driver: the record and Cull's depth clip and clamp act together).
void agx_scissor_record(const AgxPixelBounds& bounds, const AgxViewportBits& viewport, bool depth_clip, cs::Scissor* out);
// The Region clip of those bounds (Invalid past 16384 pixels).
[[nodiscard]] Status agx_region_clip_record(const AgxPixelBounds& bounds, cs::RegionClip* out);

// The Depth bias record of the pipeline and whether the render command needs DBIAS_IS_INT. On a unorm depth image (`unorm_bits` 16 or
// 24) the constant is in units of the whole depth range, the constant over 2^bits, with DBIAS_IS_INT; a float image (0) takes the
// constant itself, which the hardware scales by the depth's exponent. Invalid for other widths.
[[nodiscard]] Status agx_depth_bias_record(const AgxRasterPipeline& pipeline, uint32_t unorm_bits, cs::DepthBias* out, bool* is_int);

}  // namespace hardware::agx
