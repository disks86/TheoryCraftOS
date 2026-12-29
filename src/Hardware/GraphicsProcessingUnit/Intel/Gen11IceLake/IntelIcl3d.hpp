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

// The 3D pipeline state of Gen11 (docs/Hardware/Intel/Gen11IceLake.md section 11, the Gen8/Gen9 pipeline model of Gen9Skylake.md
// section 11 that it refers to) as encoders over the generated command and structure tables (IntelIclCommands.hpp): what the unit's 3D
// device (IntelIclGraphicsDevice) emits for a draw with a vertex and a pixel shader and no HS, DS, GS or stream output.
//
//  - The URB (11.2, Gen9 11.1): push constants in the first 4 chunks (32 KiB, VS and PS 16 KiB each), the VS's entries after them, the
//    disabled stages at the first valid chunk with no entries.
//  - Stage packets: 3DSTATE_VS (11.1 limits: 364 threads programmed as 363), 3DSTATE_HS/DS/GS/TE/STREAMOUT disabled, 3DSTATE_SBE and
//    SBE_SWIZ (the VUE read past the header and position), 3DSTATE_PS (64 threads per PSD programmed as 63, Wa_1606682166's sampler
//    count 0 in every stage packet), 3DSTATE_PS_EXTRA, 3DSTATE_WM, 3DSTATE_PS_BLEND, 3DSTATE_CLIP, 3DSTATE_SF, 3DSTATE_RASTER.
//  - Indirect state in dynamic state: SF_CLIP_VIEWPORT, CC_VIEWPORT, SCISSOR_RECT (64-byte aligned, 11.5), BLEND_STATE, COLOR_CALC_STATE,
//    SAMPLER_STATE and SAMPLER_BORDER_COLOR_STATE; in surface state: RENDER_SURFACE_STATE and the binding table.
//  - Vertex fetch: VERTEX_BUFFER_STATE, VERTEX_ELEMENT_STATE, 3DSTATE_VF_INSTANCING, 3DSTATE_VF_SGVS, 3DSTATE_INDEX_BUFFER, 3DPRIMITIVE.
//  - Depth: 3DSTATE_DEPTH_BUFFER (a Y-tiled D32_FLOAT surface, or the null surface), HiZ and stencil buffers off, WM_DEPTH_STENCIL.
//
// Every encoder checks its arguments (field ranges, alignment) and the writer's room first and writes nothing on failure. Floats are
// stored as their IEEE bit patterns.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommandField.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen11IceLake/IntelIclTopology.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_icl {

// --- 11.1 limits.
inline constexpr uint32_t kVsMaxThreads = 364;        // programmed as 363
inline constexpr uint32_t kPsMaxThreadsPerPsd = 64;   // programmed as 63
inline constexpr uint32_t kVsMinUrbEntries = 64;
inline constexpr uint32_t kVsMaxUrbEntries = 2384;
// The URB entry is counted in 64-byte rows; entries are allocated in multiples of 8 below 9 rows (Gen9 11.1 step 1).
inline constexpr uint32_t kUrbRowBytes = 64;
inline constexpr uint32_t kUrbChunkBytes = kUrbChunkKib * 1024;
// 11.2: push constants take the first 4 chunks (32 KiB); this unit gives the VS and the PS 16 KiB each.
inline constexpr uint32_t kPushConstantKib = kUrbPushConstantChunks * kUrbChunkKib;
inline constexpr uint32_t kVsPushConstantKib = 16;
inline constexpr uint32_t kPsPushConstantKib = 16;

// The URB of a pipeline whose only vertex stage is the VS.
struct IclUrbPlan {
  uint32_t vs_start = 0;        // 8 KiB chunks
  uint32_t vs_entries = 0;      // a multiple of the granularity, kVsMinUrbEntries .. kVsMaxUrbEntries
  uint32_t vs_entry_rows = 0;   // 64-byte rows (the packet takes rows - 1)
};
// The plan for VUEs of `vue_bytes` (header, position and the outputs; 16 bytes a slot). BadArgument for 0 or a VUE larger than the
// packet's 512 rows; NoSpace when the URB after the push constants cannot hold the VS minimum.
[[nodiscard]] intel_mem::MemStatus plan_urb(const IclTopology& topology, uint32_t vue_bytes, IclUrbPlan* out);
// The five 3DSTATE_PUSH_CONSTANT_ALLOC_xS (VS 0..16 KiB, PS 16..32 KiB, HS/DS/GS none) and the four 3DSTATE_URB_xS of `plan`.
[[nodiscard]] intel_mem::MemStatus emit_urb(intel_mem::IntelMemCommandWriter& w, const IclUrbPlan& plan);

// --- Shader stages.
struct IclVsState {
  uint64_t kernel_offset = 0;     // from instruction base, 64-byte aligned
  uint32_t binding_entries = 0;   // 0 .. 255
  uint32_t scratch_encoding = 0;  // MEDIA_VFE_STATE-style per-thread scratch size code (0 .. 11) when scratch is used
  uint64_t scratch_offset = 0;    // 1 KiB aligned scratch base (general state offset); 0: no scratch
  uint32_t urb_read_length = 0;   // vertex elements read, in pairs (256-bit units): 1 .. 63
  uint32_t grf_start = 0;         // dispatch GRF start register for URB data (0 .. 31)
  uint32_t vue_slots = 0;         // the VUE written (header and position included): 2 .. 32
  bool statistics = true;
};
// 3DSTATE_VS (SIMD8, enabled, 363 threads, the VUE's output read offset 1 and length past the header and position).
[[nodiscard]] intel_mem::MemStatus emit_vs(intel_mem::IntelMemCommandWriter& w, const IclVsState& vs);
// 3DSTATE_HS, 3DSTATE_TE, 3DSTATE_DS, 3DSTATE_GS and 3DSTATE_STREAMOUT, all disabled.
[[nodiscard]] intel_mem::MemStatus emit_disabled_stages(intel_mem::IntelMemCommandWriter& w);

// One fragment input as 3DSTATE_SBE / SBE_SWIZ see it.
struct IclSbeInput {
  int32_t vue_slot = -1;   // the VS output's VUE slot (2 ..); -1: no VS output feeds it, the input reads (0, 0, 0, 0)
  bool flat = false;       // constant interpolation from the provoking vertex
};
inline constexpr uint32_t kSbeMaxInputs = 16;   // 3DSTATE_SBE_SWIZ's 16 attributes
// 3DSTATE_SBE and 3DSTATE_SBE_SWIZ for `inputs` (0 .. 16): VUE read offset 1 (past header and position), the read length covering the
// highest slot read, the swizzle naming each input's slot relative to the offset. BadArgument for a slot below 2 or past the VUE.
[[nodiscard]] intel_mem::MemStatus emit_sbe(intel_mem::IntelMemCommandWriter& w, ArrayView<const IclSbeInput> inputs, uint32_t vue_slots);

struct IclPsState {
  uint64_t kernel_offset = 0;     // SIMD8 kernel, from instruction base, 64-byte aligned
  uint32_t binding_entries = 0;   // 0 .. 255
  uint32_t scratch_encoding = 0;
  uint64_t scratch_offset = 0;
  uint32_t grf_start = 0;         // dispatch GRF start register for constant/setup data (0 .. 127)
  bool push_constants = false;
  uint32_t barycentric_modes = 0; // WM barycentric bits (bit 0 perspective pixel ...)
  bool source_depth = false;
  bool source_w = false;
  bool kills = false;
  bool computed_depth = false;
  bool writes_render_target = true;   // false: the kernel's single write goes to the null target
  bool attributes = false;            // setup inputs present
  bool statistics = true;
};
// 3DSTATE_PS, 3DSTATE_PS_EXTRA and 3DSTATE_WM.
[[nodiscard]] intel_mem::MemStatus emit_ps(intel_mem::IntelMemCommandWriter& w, const IclPsState& ps);

// --- Rasteriser.
enum class IclCull : uint8_t { None, Back, Front };
struct IclRasterState {
  IclCull cull = IclCull::Back;
  bool front_ccw = true;        // the front face winds counter-clockwise on screen (+Y down)
  bool depth_clip = true;       // clip against 0 <= z <= w (else clamp)
  bool provoking_last = false;  // flat inputs and the provoking vertex: the last of the primitive (else the first)
  bool statistics = true;
};
// 3DSTATE_CLIP (clipping on, Direct3D clip space 0 <= z <= w, the guard band and viewport XY tests), 3DSTATE_SF (viewport transform,
// 1-pixel lines and points) and 3DSTATE_RASTER (scissor on, solid fill, no multisampling).
[[nodiscard]] intel_mem::MemStatus emit_raster(intel_mem::IntelMemCommandWriter& w, const IclRasterState& raster);

// --- Viewport, scissor (dynamic state). The CPU view `dwords` is written; `offset` is where it lies from dynamic state base.
struct IclViewport {
  float x = 0, y = 0, width = 0, height = 0;
  float min_depth = 0, max_depth = 1;
};
// SF_CLIP_VIEWPORT (16 dwords) of a viewport, with the guard band the whole 16384 x 16384 drawing area expressed in NDC.
// BadArgument for a width or height that is not positive and finite.
[[nodiscard]] bool build_sf_clip_viewport(const IclViewport& v, ArrayView<uint32_t> dwords);
// CC_VIEWPORT (2 dwords): the depth range, min <= max.
[[nodiscard]] bool build_cc_viewport(const IclViewport& v, ArrayView<uint32_t> dwords);
// SCISSOR_RECT (2 dwords): the inclusive rectangle [x0, x1] x [y0, y1] (a 0-pixel rectangle is x0 = 1, x1 = 0: nothing drawn).
[[nodiscard]] bool build_scissor(int32_t x, int32_t y, uint32_t width, uint32_t height, ArrayView<uint32_t> dwords);
// The pointer packets: 3DSTATE_VIEWPORT_STATE_POINTERS_SF_CLIP (64-byte aligned), _CC (32-byte), 3DSTATE_SCISSOR_STATE_POINTERS (64-byte,
// 11.5).
[[nodiscard]] intel_mem::MemStatus emit_viewport_pointers(intel_mem::IntelMemCommandWriter& w, uint32_t sf_clip, uint32_t cc, uint32_t scissor);

// --- Blending (dynamic state).
struct IclBlendTarget {
  bool enable = false;
  uint32_t src_color = 0, dst_color = 0, src_alpha = 0, dst_alpha = 0;   // 3D_Color_Buffer_Blend_Factor values
  uint32_t color_op = 0, alpha_op = 0;                                   // 3D_Color_Buffer_Blend_Function values
  uint8_t write_mask = 0xF;                                              // bit 0 red, 1 green, 2 blue, 3 alpha
};
inline constexpr uint32_t kMaxRenderTargets = 8;
// BLEND_STATE: the header dword and one 2-dword entry per target (`dwords` holds 1 + 2 x targets.size()); independent alpha blending
// where some target's alpha factors differ from its colour factors. BadArgument for a factor or function the enumerations lack.
[[nodiscard]] bool build_blend_state(ArrayView<const IclBlendTarget> targets, ArrayView<uint32_t> dwords);
// COLOR_CALC_STATE (6 dwords) with the blend constant colour (red, green, blue, alpha).
[[nodiscard]] bool build_color_calc_state(const float (&constant)[4], ArrayView<uint32_t> dwords);
// 3DSTATE_BLEND_STATE_POINTERS (64-byte aligned, valid), 3DSTATE_CC_STATE_POINTERS (64-byte aligned, valid) and 3DSTATE_PS_BLEND from
// target 0 (`has_target`: a colour target exists).
[[nodiscard]] intel_mem::MemStatus emit_blend(intel_mem::IntelMemCommandWriter& w, uint32_t blend_offset, uint32_t cc_offset,
                                              const IclBlendTarget& target0, bool has_target);

// --- Depth.
struct IclDepthState {
  uint64_t address = 0;   // 0: no depth buffer (the null surface)
  uint32_t pitch = 0;     // bytes, a multiple of 128 (Y tiles)
  uint32_t width = 0, height = 0;
  uint32_t mocs = 0;
  bool test = false;
  bool write = false;
  uint32_t compare = 0;   // 3D_Compare_Function
};
// 3DSTATE_DEPTH_BUFFER (D32_FLOAT, 2D), 3DSTATE_HIER_DEPTH_BUFFER and 3DSTATE_STENCIL_BUFFER zero, 3DSTATE_CLEAR_PARAMS not valid,
// 3DSTATE_WM_DEPTH_STENCIL. BadArgument for an unaligned address or pitch, a size outside 1 .. 16384, or a test without a buffer.
[[nodiscard]] intel_mem::MemStatus emit_depth(intel_mem::IntelMemCommandWriter& w, const IclDepthState& depth);

// --- Surfaces (surface state).
enum class IclTile : uint8_t { Linear, Y };
struct IclSurface {
  uint64_t address = 0;
  uint32_t format = 0;        // surface format number (IntelIclFormats.hpp)
  uint32_t width = 0, height = 0;
  uint32_t pitch = 0;         // bytes
  IclTile tile = IclTile::Linear;
  uint32_t levels = 1;        // mip levels (1 .. 15)
  uint32_t mocs = 0;
  bool render_target = false; // (a render target view: one level, base 0)
};
// RENDER_SURFACE_STATE (16 dwords), 2D, horizontal and vertical alignment 4 (an uncompressed surface without an auxiliary surface,
// Gen9 11.2), channels unswizzled. BadArgument for a pitch or size outside the fields, a linear pitch not a multiple of 4 bytes, an
// unaligned Y-tiled pitch (128 bytes) or address.
[[nodiscard]] bool build_surface_state(const IclSurface& s, ArrayView<uint32_t> dwords);
// The null surface state (SURFTYPE_NULL), for a binding table entry that must exist but has no surface.
void build_null_surface_state(ArrayView<uint32_t> dwords);
// A BINDING_TABLE_STATE entry for the surface state at `offset` from surface state base (64-byte aligned).
[[nodiscard]] bool build_binding_entry(uint32_t offset, uint32_t* entry);
// 3DSTATE_BINDING_TABLE_POINTERS_VS/HS/DS/GS/PS: `vs_table` and `ps_table` 32-byte aligned offsets below 64 KiB from surface state base
// (GT_MODE keeps the Gen9 15:5 format, 11.4 step 6), the other stages' tables at `empty_table`. Each preceded by the five
// 3DSTATE_CONSTANT_xS (Wa_1604061319), which the caller passes as their dword images.
struct IclConstants {
  uint64_t vs_address = 0;   // absolute (CS_DEBUG_MODE2 bit 4, 11.4 step 7), 32-byte aligned; 0 with length 0
  uint32_t vs_length = 0;    // 256-bit units
  uint64_t ps_address = 0;
  uint32_t ps_length = 0;
  uint32_t mocs = 0;
};
[[nodiscard]] intel_mem::MemStatus emit_constants_and_binding_tables(intel_mem::IntelMemCommandWriter& w, const IclConstants& constants,
                                                                     uint32_t vs_table, uint32_t ps_table);

// --- Samplers (dynamic state).
struct IclSampler {
  bool linear_min = false, linear_mag = false;
  uint32_t mip = 0;            // sampler_state::kMipModeFilter_* value
  uint32_t address_u = 0, address_v = 0, address_w = 0;   // enums::texture_coordinate_mode values
  float min_lod = 0, max_lod = 14, lod_bias = 0;
  uint32_t border_offset = 0;  // the SAMPLER_BORDER_COLOR_STATE's offset from dynamic state base (64-byte aligned)
};
// SAMPLER_STATE (4 dwords). BadArgument for an address mode the enumeration lacks, an LOD outside 0..14 or a bias outside -16..16.
[[nodiscard]] bool build_sampler(const IclSampler& s, ArrayView<uint32_t> dwords);
// SAMPLER_BORDER_COLOR_STATE (4 dwords) of a float colour.
[[nodiscard]] bool build_border_color(const float (&rgba)[4], ArrayView<uint32_t> dwords);
// 3DSTATE_SAMPLER_STATE_POINTERS_PS (32-byte aligned offset from dynamic state base).
[[nodiscard]] intel_mem::MemStatus emit_ps_samplers(intel_mem::IntelMemCommandWriter& w, uint32_t offset);

// --- Vertex fetch.
struct IclVertexBuffer {
  uint32_t index = 0;          // 0 .. 32
  uint64_t address = 0;
  uint32_t size = 0;           // bytes the VF may read
  uint32_t pitch = 0;          // 0 .. 2048 (the 12-bit field)
  uint32_t mocs = 0;
};
// 3DSTATE_VERTEX_BUFFERS with 1 .. 33 buffers.
[[nodiscard]] intel_mem::MemStatus emit_vertex_buffers(intel_mem::IntelMemCommandWriter& w, ArrayView<const IclVertexBuffer> buffers);

struct IclVertexElement {
  bool valid = true;           // false: no source (components from `components`)
  uint32_t buffer = 0;
  uint32_t format = 0;         // surface format number with the "vertex" capability
  uint32_t offset = 0;         // 0 .. 2047
  uint32_t components[4] = {}; // enums::gfx3d_vertex_component_control values
  bool per_instance = false;
  uint32_t step_rate = 1;      // per-instance: instances per element (InstanceDataStepRate)
};
inline constexpr uint32_t kMaxVertexElements = 34;   // 3DSTATE_VERTEX_ELEMENTS
// 3DSTATE_VERTEX_ELEMENTS, then a 3DSTATE_VF_INSTANCING per element. BadArgument for 0 or more than kMaxVertexElements, a format
// without the vertex capability, an offset past the field.
[[nodiscard]] intel_mem::MemStatus emit_vertex_elements(intel_mem::IntelMemCommandWriter& w, ArrayView<const IclVertexElement> elements);
// 3DSTATE_VF_SGVS: the vertex ID and instance ID into components of `element` (kNone: not written).
inline constexpr uint32_t kSgvNone = 0xFFFFFFFFu;
[[nodiscard]] intel_mem::MemStatus emit_sgvs(intel_mem::IntelMemCommandWriter& w, uint32_t element, uint32_t vertex_id_component,
                                             uint32_t instance_id_component);
// 3DSTATE_INDEX_BUFFER (`dword_indices`: 32-bit, else 16-bit).
[[nodiscard]] intel_mem::MemStatus emit_index_buffer(intel_mem::IntelMemCommandWriter& w, uint64_t address, uint32_t size, bool dword_indices,
                                                     uint32_t mocs);
struct IclDraw {
  uint32_t topology = 0;       // enums::gfx3d_prim_topo_type
  bool indexed = false;
  uint32_t count = 0;          // vertices (indices) per instance
  uint32_t first = 0;          // first vertex or first index
  int32_t base_vertex = 0;     // indexed: added to each index
  uint32_t instances = 1;
  uint32_t first_instance = 0;
};
// 3DSTATE_VF_TOPOLOGY, then 3DPRIMITIVE. BadArgument for 0 instances or a topology outside the enumeration.
[[nodiscard]] intel_mem::MemStatus emit_draw(intel_mem::IntelMemCommandWriter& w, const IclDraw& draw);

// The "set once per batch" 3D packets that follow the 11.4 initialisation: 3DSTATE_MULTISAMPLE (1 sample, pixel centre),
// 3DSTATE_SAMPLE_MASK (sample 0), 3DSTATE_VF (no cut index), 3DSTATE_VF_STATISTICS, 3DSTATE_WM_HZ_OP zero.
[[nodiscard]] intel_mem::MemStatus emit_static_3d(intel_mem::IntelMemCommandWriter& w);

}  // namespace hardware::intel_icl
