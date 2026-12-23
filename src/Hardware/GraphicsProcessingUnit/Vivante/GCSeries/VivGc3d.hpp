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

// The 3D pipe's state programming (GCSeries.md section 11), first part: what of a core the 3D state rules look at (VivGc3dCaps), the
// context initialisation stream per HALTI level, the state-change flush rules, vertex fetch (the legacy single and multi-stream states,
// the NFE streams, the legacy and HALTI5 attribute states), the index stream, vertex reuse, the draw command choice, the HALTI5 vertex and
// instance id, and the viewport, scissor and rasterizer states.
//
// Every function appends to a VivGcCommandWriter and returns false, having marked the writer failed, when the request does not fit the core
// (a limit, a missing feature) or the stream ran out of room; nothing it wrote is then to be submitted. Floats are IEEE-754 bit patterns
// (VivGcFloat.hpp): the AArch64 kernel has no floating-point registers. Pure functions of their arguments: safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIdentify.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::viv_gc {

// What of a core the 3D programming rules look at: the 3D driver's view (vendor database or kernel words, VivGc3dView) and the derived
// limits, with the identity fields some rules name.
struct VivGc3dCaps {
  uint32_t model = 0, revision = 0;
  int8_t halti = -1;
  MesaFeatureSet features;
  uint32_t pixel_pipes = 1;
  uint32_t shader_core_count = 1;
  uint32_t stream_count = 1;
  uint32_t vertex_cache_size = 8;
  uint32_t vertex_output_buffer_size = 512;
  uint32_t instruction_count = 256;
  uint32_t num_constants = 168;
  uint32_t register_max = 64;
  uint32_t vertex_elements = 10;
  uint32_t vs_outputs = 16;
  uint32_t max_varyings = 8;
  bool unified_samplers = false;
  bool unified_uniforms = false;
  uint32_t vs_uniforms = 168, ps_uniforms = 64;   // vec4
  // Vendor database values the HALTI5 output buffering formulas use (0 without a vendor entry).
  uint32_t usc_max_pages = 0, l1_cache_size = 0, result_window_max_size = 0;
  bool blt_8bpp_fc_fix = false;   // chipMinorFeatures7 BLT_8BPP_256TILE_FC_FIX (no Mesa feature bit of its own)
  constexpr bool has(MesaFeature f) const { return features.has(f); }
  constexpr bool halti_at_least(int8_t level) const { return halti >= level; }
};
VivGc3dCaps gc3d_caps(const VivGcIdentity& identity);

// --- Context initialisation (section 11 "Context initialisation"): the states every command buffer that does not know the state left by
// another process starts with, HALTI-dependent, then every vertex element config cleared.
[[nodiscard]] bool emit_context_init(VivGcCommandWriter& w, const VivGc3dCaps& caps);

// --- State-change rules (section 11 "State-change rules").
namespace change {
inline constexpr uint32_t kBlend = 1u << 0;             // blend or colour state
inline constexpr uint32_t kDepthStencilAlpha = 1u << 1;
inline constexpr uint32_t kFramebuffer = 1u << 2;
inline constexpr uint32_t kTexture = 1u << 3;
inline constexpr uint32_t kShader = 1u << 4;
inline constexpr uint32_t kUniforms = 1u << 5;
inline constexpr uint32_t kSamplers = 1u << 6;
inline constexpr uint32_t kTileStatus = 1u << 7;
inline constexpr uint32_t kAll = 0xFF;
}  // namespace change
// The flushes and stalls to write before new state of the kinds in `changes`, in this order: SEM + STALL FE->PE (HALTI0+, shader,
// uniforms or samplers changing), GL_FLUSH_CACHE with COLOR / DEPTH / SHADER_L1, SEM + STALL RA->PE when COLOR or DEPTH was flushed, the
// texture flush (TEXTURE, then on HALTI < 5 SEM + STALL FE->PE, then TEXTUREVS on its own), TS_FLUSH_CACHE for a tile-status change.
[[nodiscard]] bool emit_state_change_flush(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t changes);
// Before an RS or BLT operation reads what the PE wrote, and between two RS clears: GL_FLUSH_CACHE COLOR | DEPTH, SEM + STALL RA->PE.
[[nodiscard]] bool emit_flush_for_resolve(VivGcCommandWriter& w);
// SEM + STALL RA->BLT inside its BLT_ENABLE bracket (8 words).
[[nodiscard]] bool emit_stall_ra_blt(VivGcCommandWriter& w);

// --- Vertex fetch (section 11 "Vertex fetch and draws").
struct VivGcVertexStream {
  uint32_t address = 0;
  uint32_t stride = 0;     // bytes
  uint32_t divisor = 0;    // instances per element, 0 = per vertex (HALTI2+)
};
// HALTI < 2: FE_VERTEX_STREAM_BASE_ADDR/CONTROL on single-stream cores, else FE_VERTEX_STREAMS_*(i) (at most 8 and stream_count); HALTI2+:
// the NFE streams (16) with their divisors. Refused: more streams than the core has, a stride beyond the control field, a divisor on a core
// without per-stream divisors.
[[nodiscard]] bool emit_vertex_streams(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcVertexStream> streams);

enum class VertexNormalize : uint8_t { Off = 0, SignExtend = 1, On = 2 };
struct VivGcVertexElement {
  uint8_t stream = 0;
  uint8_t type = 0;          // FE_DATA_TYPE (reg::kFeDataType*)
  uint8_t components = 4;    // 1..4 (packed 10:10:10:2 and BGRA types: 4)
  VertexNormalize normalize = VertexNormalize::Off;
  bool pure_integer = false; // read as integers by the shader (HALTI5 scale = integer 1)
  uint8_t endian = 0;
  uint16_t offset = 0;       // byte offset in the vertex
};
// The size in bytes of an element of FE_DATA_TYPE `type` with `components` components; 0 for an unknown type.
uint32_t vertex_element_bytes(uint32_t type, uint32_t components);
// The attribute states: FE_VERTEX_ELEMENT_CONFIG(i) before HALTI5, NFE_GENERIC_ATTRIB_CONFIG0/1 and SCALE on HALTI5. NONCONSECUTIVE is set
// on the last element of each run of adjacent elements of one stream, and END is measured from the start of that run. Refused: no elements
// or more than the core has, a stream index beyond the streams, an unknown type, components outside 1..4, a START or END beyond its field.
[[nodiscard]] bool emit_vertex_elements(VivGcCommandWriter& w, const VivGc3dCaps& caps, ArrayView<const VivGcVertexElement> elements);

struct VivGcIndexBuffer {
  uint32_t address = 0;
  uint32_t index_size = 2;        // bytes: 1, 2 or 4 (4 needs HAS_32BIT_INDICES)
  uint32_t first_index = 0;       // folded into the base address
  bool primitive_restart = false;
  uint32_t restart_index = 0xFFFFFFFF;
};
[[nodiscard]] bool emit_index_buffer(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcIndexBuffer& indices);

// GL_VERTEX_ELEMENT_CONFIG before a draw on cores without NEW_GPIPE (nothing on the others).
[[nodiscard]] bool emit_vertex_reuse(VivGcCommandWriter& w, const VivGc3dCaps& caps, cmd::Primitive primitive);

struct VivGcDraw {
  cmd::Primitive primitive = cmd::Primitive::Triangles;
  bool indexed = false;
  uint32_t count = 0;            // vertices, or indices for an indexed draw
  uint32_t first_vertex = 0;     // non-indexed draws
  uint32_t base_vertex = 0;      // indexed draws (added to each index)
  uint32_t instance_count = 1;
};
// The primitive count of `vertices` vertices of `primitive` (an incomplete last primitive is dropped).
uint32_t primitive_count(cmd::Primitive primitive, uint32_t vertices);
// The draw command: DRAW_INSTANCED on HALTI2+, else DRAW_PRIMITIVES or DRAW_INDEXED_PRIMITIVES with a primitive count. A draw of no
// complete primitive or no instance writes nothing and succeeds (nothing is drawn, as the API defines). Refused: instancing before HALTI2,
// line loops without LINE_LOOP, quads (no core draws them), a count beyond the command's field.
[[nodiscard]] bool emit_draw(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcDraw& draw);
// FE_HALTI5_ID_CONFIG: vertex and instance id delivered in temporary `temp` (x: vertex id, y: instance id), or off. HALTI5 only.
[[nodiscard]] bool emit_vertex_instance_id(VivGcCommandWriter& w, const VivGc3dCaps& caps, bool enabled, uint32_t temp);

// --- Viewport, scissor, rasterizer (section 11 "Viewport, scissor, rasterizer").
struct VivGcViewport {
  uint32_t scale[3] = {0, 0, 0};       // float bits (gallium's viewport scale and translate)
  uint32_t translate[3] = {0, 0, 0};
};
// PA_VIEWPORT_SCALE/OFFSET X and Y in 16.16, Z as 2 x scale_z and translate_z - scale_z, PE_DEPTH_NEAR 0.0 and FAR 1.0.
[[nodiscard]] bool emit_viewport(VivGcCommandWriter& w, const VivGcViewport& viewport);
struct VivGcRect32 {
  uint32_t left = 0, top = 0, right = 0, bottom = 0;   // pixels, right and bottom exclusive
};
// The scissor clamped to the viewport's rectangle (and the framebuffer), SE_SCISSOR_* and SE_CLIP_* in 16.16 with the margins of the
// status file's gap list. An empty intersection gives an empty scissor (nothing is drawn).
[[nodiscard]] bool emit_scissor(VivGcCommandWriter& w, const VivGcRect32& scissor, const VivGcRect32& viewport_rect);

enum class CullFace : uint8_t { None, Front, Back, FrontAndBack };
enum class FillMode : uint8_t { Point, Wireframe, Solid };
struct VivGcRasterizer {
  CullFace cull = CullFace::None;
  bool front_ccw = true;
  FillMode fill = FillMode::Solid;
  bool flat_shade = false;
  bool flat_shade_first = false;       // provoking vertex first
  bool half_pixel_center = true;
  bool point_size_per_vertex = false;
  bool point_sprite = false;
  bool line_last_pixel = false;
  uint32_t line_width = f32::kOne;     // float bits, in pixels
  uint32_t point_size = f32::kOne;
  bool polygon_offset = false;
  uint32_t offset_scale = 0;           // float bits
  uint32_t offset_units = 0;
  uint32_t depth_bits = 24;            // of the bound depth buffer (16 or 24; 0 = none): the bias unit
};
// PA_CONFIG (culling, fill, shading, point size and sprite, WIDE_LINE on cores with WIDE_LINE), PA_SYSTEM_MODE, PA_LINE_WIDTH and
// PA_POINT_SIZE (half the width and size), PA_WIDE_LINE_WIDTH0/1 on WIDE_LINE cores, SE_CONFIG, SE_DEPTH_SCALE and SE_DEPTH_BIAS (offset
// units x 2 in units of the depth buffer's resolution). Refused: culling both faces (the caller discards the draw instead).
[[nodiscard]] bool emit_rasterizer(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcRasterizer& rasterizer);
// Whether the vertex shader must divide z by w itself (model < 0x1000 except GC880).
constexpr bool vs_needs_z_div(const VivGc3dCaps& caps) { return caps.model < 0x1000 && caps.model != kModelGc880; }

}  // namespace hardware::viv_gc
