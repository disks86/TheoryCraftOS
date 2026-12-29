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

// Draws of the v9 descriptor format (docs/Hardware/Arm/MaliValhallJm.md 11.4 to 11.6): vertex attributes (per vertex, and per instance with
// power-of-two and other divisors through the magic multiplier), the fragment shader's varyings in the vertex packet (table 61), the vertex packet
// allocation, the Depth/stencil descriptor, Mesa's pixel-kill and ZS-update rules, the 128-byte Draw record and the malloc vertex job (type 11),
// the v9 draw call.
//
//   state::PixelKillInputs inputs;  inputs.fragment = info;  inputs.zs_always_passes = state::depth_stencil_always_passes(zs);
//   state::DrawDesc draw;  draw.kill = state::select_pixel_kill(inputs);  draw.depth_stencil = zs_va;  draw.blend = blend_va;  draw.blend_count = 1;
//   draw.fragment = fragment_environment;
//   state::MallocVertexJobDesc job;  job.draw_mode = desc::DrawMode::kTriangles;  job.index_count = 3;  job.tiler = tiler_context_va;
//   job.idvs_programs = programs_va;  job.vertex = vertex_environment;  job.varying_bytes = 16;  job.draw = draw;
//   if (state::add_malloc_vertex_job(chain, job) != ChainError::None) [[unlikely]] return false;
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmChain.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmFormats.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallJm/MaliValhallJmShaderState.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_valhall_jm::state {

// --- 11.4 Vertex attributes (32-byte Attribute descriptors, table 1; the buffers are Buffer descriptors in table 2)
inline constexpr uint32_t kAttributeBytes = desc::Attribute::kBytes;

struct AttributeDesc {
  formats::PixelFormat format = formats::PixelFormat::kR32G32B32A32_FLOAT;   // a format with the vertex binding
  uint32_t buffer_index = 0;     // the Buffer descriptor's index in the attribute-buffer table
  int32_t offset = 0;            // bytes from the buffer descriptor's address
  uint32_t stride = 0;           // bytes between elements
  bool per_instance = false;
  // Per instance: instances per element. 1 and other powers of two use the shift form, other values the magic multiplier, 0 (every instance
  // reads element 0, Vulkan's zero divisor) is written as stride 0 with shift 0.
  uint32_t divisor = 1;
};
// The NPOT divisor fields of 11.4: r = floor(log2 d), f0 = 2^(32 + r) + d / 2, fi = f0 / d, ff = f0 - fi x d; D = fi - 2^31, R = r, E = ff > d / 2.
struct NpotDivisor {
  uint32_t d = 0, r = 0;
  bool e = false;
};
// For d >= 1 (also computable for powers of two, which use the shift form instead).
Optional<NpotDivisor> npot_divisor(uint32_t divisor);
[[nodiscard]] StateError write_attribute(ByteView out, const AttributeDesc& attribute);

// A varying the fragment shader reads (11.4): type Vertex packet, table 61, frequency vertex, buffer index 0, offset = 1024 + `slot_offset` (the
// varying's offset inside the vertex's varyings), attribute stride = `varying_bytes` (the vertex's total), packet stride = varying_bytes + 16.
[[nodiscard]] StateError write_varying(ByteView out, formats::PixelFormat format, uint32_t slot_offset, uint32_t varying_bytes);

// 11.5 Allocation: packet stride = varying bytes + 16 and attribute stride = varying bytes with varyings, 16 and 0 without. Empty when the
// strides do not fit their 16-bit fields.
struct VertexAllocation {
  uint32_t packet_stride = 16, attribute_stride = 0;
};
Optional<VertexAllocation> vertex_allocation(uint32_t varying_bytes);

// --- 11.6 Depth/stencil descriptor (32 bytes, 32-byte aligned)
inline constexpr uint32_t kDepthStencilBytes = desc::DepthStencil::kBytes;
struct StencilFace {
  uint32_t compare = desc::Func::kAlways;
  uint32_t fail = desc::StencilOp::kKeep, depth_fail = desc::StencilOp::kKeep, depth_pass = desc::StencilOp::kKeep;
  uint8_t value_mask = 0xFF, write_mask = 0xFF, reference = 0;
};
struct DepthStencilState {
  bool depth_test = false;
  uint32_t depth_function = desc::Func::kAlways;   // with the test on
  bool depth_write = false;                        // with the test on (GL and Vulkan write no depth without the test)
  bool stencil_test = false;
  StencilFace front{}, back{};
  bool depth_bias = false;
  uint32_t depth_units = 0, depth_factor = 0, depth_bias_clamp = 0;   // IEEE fp32 bits
  uint32_t depth_clamp_mode = desc::DepthClampMode::kN01;           // [0, 1], or the viewport's bounds (depth clamp)
  bool shader_writes_depth = false, shader_writes_stencil = false;  // depth or stencil from the fragment shader
};
// Whether depth and stencil tests let every fragment through (the test off, or ALWAYS on every face).
bool depth_stencil_always_passes(const DepthStencilState& state);
// Whether the state writes depth or stencil (a write enable with its test on, or a stencil op other than KEEP with a write mask).
bool depth_stencil_writes(const DepthStencilState& state);
// Refused: a function above 7, a stencil op above 7, a clamp mode that is not [0, 1] or bounds.
[[nodiscard]] StateError write_depth_stencil(ByteView out, const DepthStencilState& state);

// --- 11.6 Pixel kill and ZS update (Mesa's rules)
struct FragmentInfo {
  bool present = true;               // false: a draw without a fragment shader (depth-only)
  bool writes_depth = false, writes_stencil = false, writes_sample_mask = false;
  bool can_discard = false;          // discard / demote
  bool side_effects = false;         // stores to memory or images, atomics
  bool reads_zs_tile_buffer = false; // reads depth or stencil of the tile (framebuffer fetch)
  bool reads_colour_tile_buffer = false;
  bool early_fragment_tests = false; // the shader asks for early tests
};
struct PixelKillInputs {
  FragmentInfo fragment{};
  bool alpha_to_coverage = false;
  bool zs_writes = false;            // depth_stencil_writes() of the bound state
  bool occlusion_query = false;
  bool zs_always_passes = true;      // depth_stencil_always_passes() of the bound state
  bool blend_opaque = true;          // every enabled target is written in full without reading the destination
};
struct PixelKill {
  uint32_t kill = desc::PixelKill::kForceEarly;     // Pixel Kill Operation
  uint32_t update = desc::PixelKill::kForceEarly;   // ZS Update Operation
  bool allow_forward_pixel_to_kill = true, allow_forward_pixel_to_be_killed = true;
  bool shader_modifies_coverage = false;
};
// 11.6: the update is late when the shader writes depth or stencil, uses alpha-to-coverage, changes coverage while depth/stencil is written or an
// occlusion query is active, or reads the depth/stencil tile buffer; the kill is late when the shader writes depth/stencil or has side effects;
// otherwise weak early when depth/stencil always passes, else force early; "early fragment tests" forces both early; without a fragment shader
// both are force early and forward pixel kill is allowed both ways. Forward pixel kill (not in the document; Mesa's rule): a fragment may be
// killed by later ones unless it has side effects, and may kill earlier ones only when it writes every channel opaquely, changes no coverage,
// writes no depth/stencil from the shader, reads no tile buffer and has no side effects.
PixelKill select_pixel_kill(const PixelKillInputs& inputs);

// --- 11.6 Draw record (128 bytes, 64-byte aligned)
inline constexpr uint32_t kDrawBytes = desc::Draw::kBytes;
struct DrawDesc {
  PixelKill kill{};
  bool allow_primitive_reorder = false;
  bool overdraw_alpha0 = false, overdraw_alpha1 = false;
  bool clean_fragment_write = false;
  bool primitive_barrier = false;
  bool evaluate_per_sample = false;          // sample-rate shading
  bool aligned_line_ends = false;
  uint32_t occlusion_mode = desc::OcclusionMode::kDisabled;   // Disabled, Predicate or Counter
  uint64_t occlusion = 0;                    // the query's 64-bit counter (8-byte aligned), required with a mode
  bool front_face_ccw = true, cull_front = false, cull_back = false;
  bool multisample = false;
  bool alpha_to_coverage = false, alpha_to_coverage_invert = false;
  bool scissor_to_bounding_box = false;
  uint16_t sample_mask = 0xFFFF;
  uint8_t render_target_mask = 0;            // render targets the shader writes
  // Vertex array: IDVS (malloc vertex) draws read the vertex packet; a fullscreen job's vertices are in memory (64-byte aligned).
  bool vertex_packet = true;
  uint64_t vertex_array = 0;
  uint32_t vertex_packet_stride = 0, vertex_attribute_stride = 0;
  uint32_t minimum_z = 0, maximum_z = 0x3F800000u;   // IEEE fp32 bits (0.0, 1.0)
  uint64_t depth_stencil = 0;                // the Depth/stencil descriptor (32-byte aligned), required
  uint64_t blend = 0;                        // the array of Blend descriptors (16-byte aligned), required with a count
  uint32_t blend_count = 0;                  // 0..8
  bool has_fragment_shader = true;
  ShaderEnvironmentDesc fragment{};          // the fragment Shader Environment (ignored without a fragment shader)
};
[[nodiscard]] StateError write_draw(ByteView out, const DrawDesc& draw);

// --- 11.5 Malloc vertex job (type 11, 384 bytes)
struct ScissorBox {
  uint32_t min_x = 0, min_y = 0, max_x = 0xFFFF, max_y = 0xFFFF;   // pixels, inclusive, 0..65535
};
struct MallocVertexJobDesc {
  uint32_t draw_mode = desc::DrawMode::kTriangles;
  uint32_t index_type = desc::IndexType::kNone;
  uint64_t indices = 0;              // the index buffer (aligned to the index size), required when indexed
  uint32_t index_count = 0;          // indices, or vertices when not indexed
  int32_t base_vertex = 0;           // indexed: the index bias; else the first vertex
  uint32_t first_instance = 0, instance_count = 1;
  bool primitive_restart = false;    // the fixed restart index of the index type (indexed draws only)
  bool flat_shading = false;
  bool depth_clip = true;            // low and high depth cull
  bool writes_point_size = false;    // the vertex shader writes the point size (FP16 array in the packet)
  uint32_t fixed_primitive_size = 0x3F800000u;   // point size or line width, fp32 bits, when the shader does not write it
  uint64_t tiler = 0;                // the Tiler Context (64-byte aligned)
  ScissorBox scissor{};
  // The three IDVS Shader Program descriptors (write_idvs_programs(), 32-byte aligned): the position environment points at [0] for points and at
  // [1] otherwise, the varying environment at [2].
  uint64_t idvs_programs = 0;
  bool varying_shader = true;        // false: no varying shader (no varyings), the secondary shader is off
  ShaderEnvironmentDesc vertex{};    // the vertex stage's resources, storage and push constants; `shader` is set from idvs_programs
  uint32_t varying_bytes = 0;        // bytes of varyings per vertex
  DrawDesc draw{};
};
// Adds the job to `chain` (Dependency 2 on the previous tiling job, as for every tiling job). BadArguments: a draw mode, index type or count the
// rules refuse, a restart without indices, a misaligned or missing address, a scissor outside 16 bits, or a draw record or environment the
// writers refuse.
[[nodiscard]] ChainError add_malloc_vertex_job(MaliValhallJmChainBuilder& chain, const MallocVertexJobDesc& job,
                                               const JobOptions& options = JobOptions(), uint64_t* job_address = nullptr);

// --- 11.5 Fullscreen job (type 12, 128 bytes): a full-screen rectangle. Primitive (scissor array disabled), the address of a Draw record (written
// with write_draw() and `vertex_packet` false: its vertex array is the fullscreen vertex array below), the Tiler Context and the scissor.
struct FullscreenJobDesc {
  // The document names no draw mode or vertex count for the rectangle; the caller gives them (four vertices of a triangle strip by default).
  uint32_t draw_mode = desc::DrawMode::kTriangleStrip;
  uint32_t vertex_count = 4;         // 1..64, the vertices of the fullscreen vertex array
  uint64_t draw = 0;                 // the Draw record (64-byte aligned)
  uint64_t tiler = 0;                // the Tiler Context (64-byte aligned)
  ScissorBox scissor{};
  bool depth_clip = true;            // low and high depth cull
};
// Adds the job to `chain` (Dependency 2 on the previous tiling job). BadArguments: a draw mode the enumeration does not have, a vertex count of 0 or
// above 64, a missing or misaligned Draw record or Tiler Context, a scissor outside 16 bits or upside down.
[[nodiscard]] ChainError add_fullscreen_job(MaliValhallJmChainBuilder& chain, const FullscreenJobDesc& job, const JobOptions& options = JobOptions(),
                                            uint64_t* job_address = nullptr);

// The fullscreen vertex array (11.5): 64 vertices of 32 bytes, the 16-byte positions (x, y, z, w) of all 64 first and the 16-byte texture
// coordinates (s, t, r, q) from byte 1024, 64-byte aligned. Values are IEEE fp32 bit patterns.
inline constexpr uint32_t kFullscreenVertices = 64;
inline constexpr uint32_t kFullscreenVertexArrayBytes = 2048;
inline constexpr uint32_t kFullscreenVertexArrayAlign = 64;
inline constexpr uint32_t kFullscreenTexcoordOffset = 1024;
struct FullscreenVertex {
  uint32_t position[4] = {0, 0, 0, 0x3F800000u};
  uint32_t texcoord[4] = {0, 0, 0, 0x3F800000u};
};
// Writes `vertices` (at most 64) and zeroes the rest of the array. Refused (nothing written): `out` shorter than 2048 bytes, more than 64 vertices.
[[nodiscard]] StateError write_fullscreen_vertices(ByteView out, ArrayView<const FullscreenVertex> vertices);

}  // namespace hardware::mali_valhall_jm::state
