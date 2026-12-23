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

// The per-draw state of section 11 that points at shaders (docs/Hardware/Arm/MaliBifrost.md "Draw descriptor", "Blending", "Renderer state notes";
// MaliBifrost.Descriptors.md "Renderer State", "Shader", "Preload", "Draw", "Viewport", "Uniform Buffer"):
//
//   - ShaderProgram: what the MaliIsa Bifrost back end says about a compiled program (ShaderMetadata and the bifrost_target words of
//     MaliIsaBifrostBackend.hpp), checked against the GPU it will run on and the place its code was put (128-byte alignment, the 16 MiB / 4 GiB rule of
//     section 9).
//   - The Renderer State (64 bytes, then one 16-byte Blend descriptor per render target): the Shader descriptor, the properties (register allocation,
//     the first-clause waits of v7, pixel-kill and ZS-update rules, forward pixel kill, coverage, depth source), depth bias, multisample and depth state,
//     stencil, and the Preload word (the program's preload bits and its FAU uniform count).
//   - The 128-byte Draw descriptor of a job, the 32-byte Viewport, the 8-byte Uniform Buffer, and the 64-bit push-uniform (FAU) words a program reads.
//   - The varying records the back end's numbering needs (record 0 the position, 1 to 35 the linked varyings, 36 the point size), laid out in
//     memory for the vertices of a draw.
//
//   ShaderProgram vs;  if (program_from_metadata(gpu_id, binary.metadata, code_va, &vs) != ProgramError::None) ...
//   RendererStateRequest r;  r.arch = 7;  r.program = &fs;  r.stage = ProgramStage::Fragment;  r.targets = blend_targets;  ...
//   if (write_renderer_state(memory, r) != StateError::None) ...
//   DrawFields d;  d.state = state_va;  d.viewport = viewport_va;  ...  if (!write_draw(draw_bytes, d)) ...
//
// Nothing here computes in floating point: depth values, the viewport and the depth-bias terms are IEEE-754 binary32 bit patterns given by the caller.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostAttributes.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostBlend.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostDescriptorPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_bifrost {

inline constexpr uint32_t kRendererStateBytes = desc::v7::renderer_state::kSize;   // 64 (v6 the same)
static_assert(desc::v6::renderer_state::kSize == desc::v7::renderer_state::kSize);
inline constexpr uint32_t kBlendBytes = desc::common::blend::kSize;                    // 16
inline constexpr uint32_t kViewportBytes = desc::common::viewport::kSize;              // 32
inline constexpr uint32_t kUniformBufferBytes = desc::common::uniform_buffer::kSize;   // 8
inline constexpr uint32_t kShaderCodeAlignment = 128;   // what the back end gives (ShaderMetadata::code_alignment), and the PC's alignment
inline constexpr uint32_t kMaxFauSlots = 64;            // the back end's limit (32 rows of four 32-bit words)
inline constexpr uint32_t kUniformCountLimit = 127;     // the 7-bit Preload "Uniform count"

// The renderer state with its blend descriptors.
constexpr uint32_t renderer_state_bytes(uint32_t targets) { return kRendererStateBytes + kBlendBytes * targets; }

// --- D13: a compiled program.
enum class ProgramStage : uint8_t { Vertex, Fragment };

struct ShaderProgram {
  ProgramStage stage = ProgramStage::Vertex;
  uint32_t arch = 7;               // 6 or 7
  uint64_t code_va = 0;
  uint32_t code_bytes = 0;
  uint32_t preload = 0;            // the stage's Preload bits (Vertex / Fragment Preload)
  uint32_t fau_slots = 0;          // 64-bit FAU uniform slots pushed (the Preload "Uniform count")
  bool registers_32 = false;       // v7: fits the 32-register allocation
  uint32_t wait_bits = 0;          // v7: properties bits 30 and 31 (the first clause's slot 6 / 7 waits)
  uint32_t flags = 0;              // mali_isa::bifrost_target::kFlag*
  uint32_t varying_records = 0;    // the highest varying record read or written + 1
  uint32_t attribute_count = 0;    // vertex: the highest attribute read + 1
  uint32_t attributes_used = 0;    // vertex: bit k when IN[k] is fetched
  uint32_t samplers_used = 0;      // bit n when SAMP[n] is sampled
  bool discards() const;
  bool writes_depth() const;
  bool blends() const;
  bool writes_point_size() const;
};

enum class ProgramError : uint8_t {
  None,
  WrongStage,     // the metadata is of a stage this unit does not run (compute, geometry, ...)
  WrongGpu,       // compiled for another product or architecture than `gpu_id`
  BadMetadata,    // a target word outside what the descriptors hold (preload bits over the uniform count, more than 64 FAU slots, waits on v6, ...)
  BadPlacement,   // the code address is 0, not 128-byte aligned, or the code crosses a 16 MiB or 4 GiB boundary or is empty
};
const char* program_error_name(ProgramError error);
// The program of `metadata` (from MaliIsaBifrostBackend::compile) placed at `code_va`, to run on the GPU whose GPU_ID is `gpu_id`.
[[nodiscard]] ProgramError program_from_metadata(uint32_t gpu_id, const gpu::ShaderMetadata& metadata, uint64_t code_va, ShaderProgram* out);

// The 64-bit FAU slots a program reads, from the back end's uniform list (CONST[index].component and literals) and the constant block (rows of four
// 32-bit words; rows past its end read 0). `out` takes program.fau_slots x 8 bytes. False for a short `out`, more uniforms than slots, or a uniform the
// back end does not emit for Bifrost (Kind::Target).
[[nodiscard]] bool pack_push_uniforms(ArrayView<const gpu::ShaderUniform> uniforms, uint32_t fau_slots, ConstByteView constants, ByteView out);

// --- D12: the Renderer State.
struct StencilFace {
  uint32_t compare = desc::common::func::kAlways;
  uint32_t fail = desc::common::stencil_op::kKeep, depth_fail = desc::common::stencil_op::kKeep, pass = desc::common::stencil_op::kKeep;
  uint8_t reference = 0, read_mask = 0xFF, write_mask = 0xFF;
};

struct DepthStencilState {
  bool depth_test = false;
  uint32_t depth_function = desc::common::func::kAlways;   // with depth_test (without it the test always passes)
  bool depth_write = false;
  bool stencil = false;
  StencilFace front, back;
  bool clip_near = true, clip_far = true;   // discard fragments outside the depth range (depth clipping)
};

struct DepthBias {
  uint32_t units_bits = 0, factor_bits = 0, clamp_bits = 0;   // binary32
  bool front = false, back = false;                           // which faces take it
};

struct RendererStateRequest {
  uint32_t arch = 7;
  ProgramStage stage = ProgramStage::Fragment;
  // The program; null only for a fragment state without a fragment shader (section 11 "Renderer state notes": Mesa's properties).
  const ShaderProgram* program = nullptr;
  // The Shader descriptor's counts: the samplers, textures, attribute records and varying records the draw binds for this stage.
  uint32_t samplers = 0, textures = 0, attributes = 0, varyings = 0;
  uint32_t uniform_buffers = 0;
  // Fragment only.
  DepthStencilState depth_stencil;
  DepthBias bias;
  uint32_t samples = 1;              // the pass's samples (1, 4, 8 or 16)
  uint16_t sample_mask = 0xFFFF;
  bool alpha_to_coverage = false;
  bool point_sprite_origin_max_y = false;
  ArrayView<const BlendTarget> targets;   // one per render target of the pass (at most 8), written after the 64 bytes
};

enum class StateError : uint8_t {
  None,
  BadRequest,         // a program of another stage or architecture, no program for a vertex state, a count past its 16-bit field, a bad function or op
  NeedsBlendShader,   // a target's blending is beyond the fixed-function unit (blend shaders are D11s: an open gap)
  BadBlend,           // a target the blend descriptor cannot describe (BlendMode::Invalid)
  ShortOutput,        // `out` is smaller than renderer_state_bytes(targets)
};
const char* state_error_name(StateError error);

// The forward-pixel-kill and early / late rules this unit applies to a fragment state (also for the tests).
struct FragmentRules {
  uint32_t pixel_kill = 0;       // desc::common::pixel_kill
  uint32_t zs_update = 0;
  bool shader_modifies_coverage = false;
  bool allow_forward_pixel_to_kill = false;
  bool allow_forward_pixel_to_be_killed = false;
  uint32_t depth_source = 0;     // desc::common::depth_source
};
[[nodiscard]] FragmentRules fragment_rules(const RendererStateRequest& request);

// Writes renderer_state_bytes(targets.size()) bytes (cleared first). On failure nothing usable is written.
[[nodiscard]] StateError write_renderer_state(ByteView out, const RendererStateRequest& request);
// The 16-byte Shader descriptor alone (the first 16 bytes of the renderer state).
[[nodiscard]] bool write_shader_descriptor(ByteView out, uint64_t code_va, uint32_t samplers, uint32_t textures, uint32_t attributes, uint32_t varyings);

// --- the Draw descriptor.
struct DrawFields {
  bool front_ccw = true, cull_front = false, cull_back = false;
  uint32_t flat_shading_vertex = 0;   // ProvokingVertex::draw_flat_shading_vertex
  uint32_t instance_size = 1;         // the padded vertex count of an instanced draw (the (2 x odd + 1) << shift form), else 1
  int32_t offset_start = 0;           // the first vertex (non-indexed) or the lowest index plus the base vertex (indexed)
  uint64_t position = 0;              // the positions (varying record 0's buffer)
  uint64_t uniform_buffers = 0, textures = 0, samplers = 0, push_uniforms = 0;
  uint64_t state = 0;                 // the Renderer State (64-byte aligned, required)
  uint64_t attribute_buffers = 0, attributes = 0, varying_buffers = 0, varyings = 0;
  uint64_t viewport = 0;              // 32-byte aligned (required for a tiler job's draw)
  uint64_t thread_storage = 0;        // the Local Storage descriptor (64-byte aligned, required)
};
// The 128 bytes (cleared first). False for a short view, a missing or misaligned state / thread storage, a pointer misaligned for what it points at
// (textures and samplers 32, buffer records 16, records, uniform buffers and push uniforms 8, positions 16, the viewport 32), or an instance size that is
// not of the padded form.
[[nodiscard]] bool write_draw(ByteView out, const DrawFields& fields);

// --- Viewport: the clip box in pixels (binary32), the depth range, and the inclusive scissor.
struct ViewportFields {
  uint32_t min_x_bits = 0, min_y_bits = 0, max_x_bits = 0, max_y_bits = 0;
  uint32_t min_z_bits = 0, max_z_bits = 0x3F800000u;
  uint32_t scissor_min_x = 0, scissor_min_y = 0, scissor_max_x = 0, scissor_max_y = 0;   // inclusive, at most 65535
};
[[nodiscard]] bool write_viewport(ByteView out, const ViewportFields& fields);
// The binary32 bits of an unsigned integer below 2^24 (exact). Larger values are rounded toward zero to 24 significant bits.
uint32_t float_bits_of(uint32_t value);

// --- Uniform buffer: `bytes` at `va` (16-byte aligned), in entries of 16 bytes (1 to 4096).
[[nodiscard]] bool write_uniform_buffer(ByteView out, uint64_t va, uint64_t bytes);

// --- Varyings: the records the back end numbers (MaliIsaBifrostBackend.hpp "Vertex outputs"): record 0 the position (four binary32, its own buffer, which
// the Draw's Position points at), records 1 to 35 the linked varyings (four binary32 each, interleaved in one buffer), record 36 the point size (one
// binary32, its own buffer). Each buffer holds `vertices` entries: the draw's vertices, or the padded count times the instances of an instanced draw.
inline constexpr uint32_t kVaryingRecordCount = 37;
inline constexpr uint32_t kPointSizeVaryingRecord = 36;
inline constexpr uint32_t kVaryingBufferAlignment = 64;

struct VaryingLayout {
  uint32_t records = 0;            // attribute records written (1 to 37)
  uint32_t linked = 0;             // linked records 1 .. linked (each 16 bytes in the linked buffer)
  bool point_size = false;
  uint32_t vertices = 0;
  uint32_t buffer_count = 0;       // buffer records written, the zero terminator included
  uint64_t position_offset = 0, linked_offset = 0, point_size_offset = 0;   // from the start of the varying memory
  uint32_t linked_stride = 0;
  uint64_t bytes = 0;              // the varying memory (a multiple of 64)
};
// `records`: the most of the two programs' varying records; `point_size`: the vertex program writes record 36. False for no vertices, a record count
// past 37, or memory past 32-bit sizes.
[[nodiscard]] bool plan_varyings(uint32_t records, bool point_size, uint32_t vertices, VaryingLayout* out);
// The buffer records (16 bytes each, buffer_count of them) and the attribute records (8 bytes each, `records`) of a layout whose memory is at `memory_va`
// (64-byte aligned). Records the programs do not use point at the linked buffer (never read).
[[nodiscard]] AttributeError write_varyings(uint32_t arch, const VaryingLayout& layout, uint64_t memory_va, ByteView buffer_records, ByteView attribute_records);

}  // namespace hardware::mali_bifrost
