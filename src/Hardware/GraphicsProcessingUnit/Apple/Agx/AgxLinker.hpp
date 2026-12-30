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

// The pipeline linker (Agx.md 11.2, 11.5, 11.9 "Calling conventions used by Mesa", 18 item 5): what turns the backend's separately
// compiled parts into the programs one draw runs, and the draw's API bindings into the pass encoder's AgxPassDraw.
//
//   agx_link_vertex     the vertex prolog for the pipeline's vertex formats (AgxVertexProlog.hpp) in front of the vertex program, which
//                       then finds attribute a component c in r(8 + 4a + c); the registers of both merged.
//   agx_link_fragment   the fragment program followed by the epilog for the pass's target formats (agx_fragment_epilog), with the facts of
//                       the linked program (agx_fragment_facts) and the sampler state that reads spilled targets back.
//   agx_varying_state   the coefficient binding table of agx_link_varyings in the bytes fragment shader word 2 points at, and the PPP words
//                       the vertex outputs decide: Output select, Varying counts, Output size, the VDM vertex-unknown word.
//   agx_vertex_uniforms, agx_fragment_uniforms
//                       the uniform registers of the conventions: the vertex block of 6n + 5 halves (attribute base addresses at u(4a),
//                       clamps at u(4n + 2a), base vertex, base instance, draw id), the fragment block of 16 halves (u0..u3 the spilled
//                       target heap, written by the pass; blend constants R, G, B, A at u4, u6, u8, u10; the root table at u12), then
//                       CONST[i].c at constant_base + 8i + 2c and the layer count of each array sampler i at layer_count_base + 2i.
//   AgxGraphicsPipeline the linked vertex program in the USC heap, the fragment program kept for linking, and a cache of fragment variants
//                       keyed by the pass's target formats and sample count (GraphicsPipelineDesc names no formats: the epilog is only
//                       known when the pipeline meets a pass).
//   agx_resolve_draw    one draw of a pipeline, its variant and the draw's bindings as an AgxPassDraw.
//
// Nothing here has a float (blend constants are fp32 bit patterns), so it builds for the AArch64 kernel. Not thread-safe: the 3D device
// serializes its callers.
//
// Facts chosen where the document is silent (listed in the status file): the backend stores vertex outputs in TGSI order, not grouped by
// interpolation as Mesa's linker groups them, so Varying counts names every user slot smooth (the shade model of each coefficient binding
// still says flat or perspective); Output select's varyings bit is set when the vertex program writes any user slot (Mesa ORs the vertex
// and fragment programs' bits); the spilled-target read-back sampler takes the sampler state register after the program's own.
#pragma once
#include <stdint.h>
#include "AgxCodeHeap.hpp"
#include "AgxPass.hpp"
#include "AgxPipelineState.hpp"
#include "AgxShaderBackend.hpp"
#include "AgxVertexProlog.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxMaxSamplerStates = 16;      // compact samplers one stage binds (11.2: count code 4)
inline constexpr uint32_t kAgxMaxTextureStates = 128;     // texture states one Texture record loads (11.2)
inline constexpr uint32_t kAgxMaxFragmentVariants = 64;   // epilog variants one pipeline keeps
inline constexpr uint32_t kAgxMaxUniformHalves = 512;
inline constexpr uint32_t kAgxFragmentBlendUniform = 4;   // u4, u6, u8, u10
inline constexpr uint32_t kAgxFragmentRootUniform = 12;   // u12..u15 (64-bit)

// What one linked stage reads and how big it is.
struct AgxStageLayout {
  uint32_t general_halves = 0;      // the merged register count (USC Registers record)
  uint32_t uniform_halves = 0;      // halves the uniform records load from u0 (the convention, the constants, the layer counts)
  uint32_t convention_halves = 0;   // vertex: 6n + 5; fragment: 16
  uint32_t attribute_count = 0;     // vertex: n
  uint32_t constant_base = 0, constant_rows = 0;
  uint32_t layer_count_base = kAgxNoSlot;
  uint32_t array_samplers = 0;      // bit i: SAMP[i] needs its layer count
  uint32_t texture_states = 0, sampler_states = 0;   // the program's own (a fragment variant may add the read-back sampler)
  uint32_t code_bytes = 0;
};

// The prolog in front of the vertex program `main` (compiled standalone by AgxShaderBackend). `prolog.attribute_count` is set from the
// program; every attribute the program reads must have a format in `prolog` (BadArgument otherwise, as for a prolog refusal). `code`
// receives the linked program.
[[nodiscard]] gpu::ShaderError agx_link_vertex(const gpu::ShaderBinary& main, AgxVertexPrologKey prolog, ByteBuffer& code, AgxStageLayout* out,
                                               const char** message);

// A fragment program linked for one pass.
struct AgxFragmentLink {
  AgxStageLayout stage;
  AgxFragmentFacts facts;
  uint32_t spilled = 0;                       // targets the epilog writes to memory
  uint32_t txf_sampler_state = kAgxNoSlot;    // the sampler state register that must hold agx_txf_sampler() (spilled targets read back)
};

// The fragment program (`main_code` with its metadata `main`, compiled with standalone = false) followed by the epilog for `key`
// (key.fragment is set to `main`; key.txf_sampler_state is chosen here when the program writes a spilled target). TooLarge when the read-back sampler has
// no free sampler state or the merged registers exceed 256 halves.
[[nodiscard]] gpu::ShaderError agx_link_fragment(ConstByteView main_code, const gpu::ShaderMetadata& main, AgxEpilogKey key, ByteBuffer& code,
                                                 AgxFragmentLink* out, const char** message);

// The epilog's view of a render target of the pass (`format` a renderable format of AgxFormatTable.hpp): its render format, API
// components, numbers (unorm, snorm, float or integer from the format's type) and integer channel widths. Unsupported for a format that
// cannot be rendered to.
struct AgxTargetBlendState {
  uint8_t write_mask = 0xF;   // API channels R, G, B, A in bits 0..3
  AgxBlend blend;
};
[[nodiscard]] Status agx_epilog_target(const AgxFormatInfo& format, const AgxTargetBlendState& state, AgxEpilogTarget* out);

// ------------------------------------------------------------------------------------------------------------------- varyings

inline constexpr uint32_t kAgxCfTableBytes = 4 + 4 * kAgxMaxCoefficientBindings;

struct AgxVaryingState {
  AgxVaryingLink link;
  uint8_t cf_table[kAgxCfTableBytes] = {};
  uint32_t cf_bytes = 0;
  cs::OutputSelect output_select;
  cs::VaryingCounts counts_32, counts_16;
  uint32_t output_size = 0;                   // 32-bit vertex output slots (PPP Output size, VDM vertex outputs)
  cs::VDMStateVertexUnknown vertex_unknown;   // the provoking vertex of flat inputs
  ConstByteView table() const { return ConstByteView(cf_table, cf_bytes); }
};

// For a vertex and a fragment program of this backend and the provoking vertex (agx_provoking_vertex). Invalid as agx_link_varyings.
[[nodiscard]] Status agx_varying_state(const gpu::ShaderMetadata& vertex, const gpu::ShaderMetadata& fragment, uint32_t provoking_vertex,
                                       AgxVaryingState* out);

// ------------------------------------------------------------------------------------------------------------------- uniforms

// One attribute's buffer: the address of element 0 (the buffer's address plus the attribute's offset) and the last element that may be
// read (the prolog clamps to it).
struct AgxVertexBufferBinding {
  uint64_t base = 0;
  uint32_t clamp = 0;
};

struct AgxVertexUniformInputs {
  ArrayView<const AgxVertexBufferBinding> attributes;   // attribute a at [a]; at least the layout's attribute count
  uint32_t base_vertex = 0, base_instance = 0;
  uint32_t draw_id = 0;                                  // 16 bits
  ConstByteView constants;                               // the constant block: rows of four 32-bit values; missing rows read 0
  ArrayView<const uint32_t> layer_counts;                // per sampler: layers (cubes for a cube array) of its view, >= 1
};

struct AgxFragmentUniformInputs {
  uint32_t blend_constants[4] = {};                      // fp32 bits
  uint64_t root_table = 0;
  ConstByteView constants;
  ArrayView<const uint32_t> layer_counts;
};

// Writes the uniforms of the layout into `out` (replacing its contents, layout.uniform_halves halves). Invalid when an attribute or a
// layer count the layout needs is missing, a layer count is 0, or the layout's halves exceed 512; Range for a draw id above 16 bits.
[[nodiscard]] Status agx_vertex_uniforms(const AgxStageLayout& layout, const AgxVertexUniformInputs& in, ByteBuffer& out);
[[nodiscard]] Status agx_fragment_uniforms(const AgxStageLayout& layout, const AgxFragmentUniformInputs& in, ByteBuffer& out);

// ------------------------------------------------------------------------------------------------------------------- pipeline

struct AgxGraphicsPipelineDesc {
  const gpu::ShaderBinary* vertex = nullptr;     // compiled by AgxShaderBackend (standalone)
  const gpu::ShaderBinary* fragment = nullptr;   // compiled with standalone = false
  AgxVertexPrologKey prolog;                     // the vertex input formats (attribute_count is taken from the program)
  AgxRasterPipeline raster;
  AgxTargetBlendState targets[kAgxMaxRenderTargets];
};

// The target formats of a pass, which select a fragment variant.
struct AgxPassFormats {
  uint32_t samples = 1;
  const AgxFormatInfo* formats[kAgxMaxRenderTargets] = {};
};
[[nodiscard]] AgxPassFormats agx_pass_formats(const AgxPassSetup& setup);

struct AgxFragmentVariant {
  AgxPassFormats formats;
  AgxTilebufferLayout layout;
  AgxFragmentLink link;
  AgxCode code;
};

class AgxGraphicsPipeline {
 public:
  AgxGraphicsPipeline(allocators::IAllocator& allocator, AgxCodeHeap& heap)
      : allocator_(allocator), heap_(heap), fragment_code_(allocator), variants_(allocator) {}
  ~AgxGraphicsPipeline() { release(); }
  AgxGraphicsPipeline(const AgxGraphicsPipeline&) = delete;
  AgxGraphicsPipeline& operator=(const AgxGraphicsPipeline&) = delete;

  // Links the vertex stage into the code heap, keeps the fragment program for its variants and links the varyings for the three provoking
  // vertices. The message says why a link was refused. Invalid for a pipeline already created or programs of the wrong stage; the link's
  // error (as a Status: BadArgument -> Invalid, TooLarge -> Range, Unsupported -> Unsupported, OutOfMemory) otherwise.
  [[nodiscard]] Status create(const AgxGraphicsPipelineDesc& desc, const char** message);
  // The fragment variant for `formats` (linked and uploaded on first use). Range when kAgxMaxFragmentVariants are in use; the link's
  // error otherwise. The variant lives as long as the pipeline.
  [[nodiscard]] Status variant(const AgxPassFormats& formats, const AgxFragmentVariant** out, const char** message);
  // The varyings for a provoking vertex 0..2 (agx_provoking_vertex).
  [[nodiscard]] const AgxVaryingState* varyings(uint32_t provoking_vertex) const { return provoking_vertex < 3 ? &varyings_[provoking_vertex] : nullptr; }
  void release();

  bool created() const { return vertex_code_.valid(); }
  // Whether `variant` is one of this pipeline's.
  bool owns(const AgxFragmentVariant* variant) const;
  const AgxCode& vertex_code() const { return vertex_code_; }
  const AgxStageLayout& vertex_layout() const { return vertex_layout_; }
  const gpu::ShaderMetadata& vertex_metadata() const { return vertex_metadata_; }
  const gpu::ShaderMetadata& fragment_metadata() const { return fragment_metadata_; }
  const AgxRasterPipeline& raster() const { return raster_; }
  uint32_t variant_count() const { return static_cast<uint32_t>(variants_.count()); }

 private:
  allocators::IAllocator& allocator_;
  AgxCodeHeap& heap_;
  gpu::ShaderMetadata vertex_metadata_, fragment_metadata_;
  ByteBuffer fragment_code_;
  AgxCode vertex_code_;
  AgxStageLayout vertex_layout_;
  AgxRasterPipeline raster_;
  AgxTargetBlendState targets_[kAgxMaxRenderTargets];
  AgxVaryingState varyings_[3];
  List<UniquePointer<AgxFragmentVariant>> variants_;
};

// ------------------------------------------------------------------------------------------------------------------- draws

struct AgxDrawBindings {
  // Vertex stage.
  ArrayView<const AgxVertexBufferBinding> attributes;
  uint32_t base_vertex = 0, base_instance = 0, draw_id = 0;
  ConstByteView vertex_constants;
  ArrayView<const uint32_t> vertex_layer_counts;
  ConstByteView vertex_textures;              // 24-byte descriptors for texture state registers 0..
  ConstByteView vertex_samplers;              // 8-byte samplers for sampler state registers 0..
  // Fragment stage.
  AgxFragmentUniformInputs fragment;          // (constants and layer counts of the fragment program)
  ConstByteView fragment_textures, fragment_samplers;
  // Fixed function.
  AgxDrawRaster raster;                       // primitive class, fan, discard, visibility and occlusion index
  AgxViewportBits viewport;
  bool has_scissor = false;
  AgxScissorRect scissor;
  AgxDraw draw;
  // Scratch per thread of the stages (10.7): 0 for the backend's programs, which never spill.
  uint32_t vertex_scratch_dwords = 0, fragment_scratch_dwords = 0;
};

// The bytes an AgxPassDraw points at; keep it alive until AgxPassEncoder::draw() returned.
struct AgxResolvedDraw {
  explicit AgxResolvedDraw(allocators::IAllocator& allocator)
      : vertex_uniforms(allocator), fragment_uniforms(allocator), fragment_samplers(allocator) {}
  ByteBuffer vertex_uniforms, fragment_uniforms, fragment_samplers;
  AgxPassDraw draw;
};

// One draw: the codes and register counts, the uniforms, the descriptors (the variant's read-back sampler added), the coefficient table,
// and the fixed-function PPP words (agx_pipeline_ppp with the varyings' words). Invalid when the pipeline is not created, the variant
// is not one of its own, a stage binds fewer textures or samplers than its program reads, or the uniforms cannot be written; the
// errors of agx_pipeline_ppp.
[[nodiscard]] Status agx_resolve_draw(const AgxGraphicsPipeline& pipeline, const AgxFragmentVariant& variant, const AgxDrawBindings& bindings,
                                      AgxResolvedDraw* out);

}  // namespace hardware::agx
