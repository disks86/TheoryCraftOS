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

// One frame of 3D work as a Gen8 render-engine batch (docs/Hardware/Intel/Gen8Broadwell.md 11, 16.3; the packets of the Commands and
// Structures companions through IntelGen8Packets.hpp): what the 3D device (IntelGen8GraphicsDevice) submits for the render passes of a
// command buffer. The kernels come from the ExecutionUnitIsa unit's back end; what the state around them says is taken from the target
// words of their ShaderMetadata (IntelEuShaderBackend.hpp).
//
// The frame lives in one GGTT-bound block (Gen8FrameMemory) laid out as
//   [0, kFrameBatchBytes)                     the batch, run as a privileged GGTT batch (9.1: every address in it is a GGTT address)
//   [kFrameSurfaceOffset, + kFrameSurfaceBytes) surface states and binding tables (the surface state base; binding table pointers are
//                                             16-bit offsets from it, so the block is 64 KiB)
//   [kFrameDynamicOffset, + kFrameDynamicBytes) dynamic state: viewports, scissors, blend and colour-calc state, sampler states, border
//                                             colours, the pushed constants (absolute addresses: INSTPM of 11.2 step 4)
//   the last 64 bytes                         the post-sync target of the end-of-pipe syncs
// and the instruction base is the device's kernel heap.
//
// The batch: the render-context sequence of 11.2 (PIPELINE_SELECT, L3 row 1, STATE_BASE_ADDRESS, INSTPM, drawing rectangle, sample
// pattern, the zeroed packets, the push-constant split); then per pass the URB split of 11.3 for the pass's largest VUE (all four
// 3DSTATE_URB_xS), 3DSTATE_MULTISAMPLE and the sample mask, the depth packets of 11.5 (a null depth buffer without one), and per draw
// its whole state: viewport (SF_CLIP_VIEWPORT with the viewport extents, CC_VIEWPORT), scissor, COLOR_CALC_STATE, BLEND_STATE, the
// vertex buffers and elements (VF cache key defect of 11.5 tracked across the frame), instancing, SGVs, topology, the index buffer,
// the VS (constants, binding table, samplers, kernel, URB read and output lengths, thread count of 11.5), HS / TE / DS / GS / stream
// output off, CLIP (D3D mode, viewport XY test), SF, RASTER, SBE and SBE_SWIZ (one override per fragment input naming the VUE slot of
// the vertex output with the same semantic, constant 0 when the vertex shader does not write it, flat inputs constant-interpolated), WM,
// WM_DEPTH_STENCIL, the PS (constants, binding table with the render targets first and the textures from kShaderTextureBindingBase,
// samplers, kernel, dispatch width, 62 threads per PSD), PS_EXTRA, PS_BLEND, the depth PMA fix of 16.3, 3DPRIMITIVE. After the last pass
// an end-of-pipe sync with render target, depth and DC flush (11.4 rule 10) and MI_BATCH_BUFFER_END.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8ContextSetup.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8Draw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen8Broadwell/IntelGen8L3Urb.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen8 {

inline constexpr uint32_t kFrameBatchBytes = 512u << 10;
inline constexpr uint32_t kFrameSurfaceOffset = kFrameBatchBytes, kFrameSurfaceBytes = 64u << 10;
inline constexpr uint32_t kFrameDynamicOffset = kFrameSurfaceOffset + kFrameSurfaceBytes, kFrameDynamicBytes = 448u << 10;
inline constexpr uint32_t kFrameBytes = kFrameDynamicOffset + kFrameDynamicBytes;   // 1 MiB
inline constexpr uint32_t kFrameScratchOffset = kFrameBytes - 64;

inline constexpr uint32_t kFrameMaxColorTargets = 8;
inline constexpr uint32_t kFrameMaxTextures = 16;
inline constexpr uint32_t kFrameMaxVertexBuffers = 8;
inline constexpr uint32_t kFrameMaxElements = 16;
inline constexpr uint32_t kFrameMaxSetupInputs = 16;   // the overrides 3DSTATE_SBE_SWIZ has
inline constexpr uint8_t kFrameNoSource = 0xFF;

struct Gen8FrameMemory {
  ArrayView<uint32_t> dwords;   // kFrameBytes / 4 dwords
  uint64_t address = 0;         // the block's GGTT address (4 KiB aligned)
};

// A 2D surface: a render target, a depth buffer (D32_FLOAT, Y-tiled) or a texture.
struct Gen8FrameSurface {
  uint64_t address = 0;
  uint32_t width = 0, height = 0;   // pixels
  uint32_t pitch = 0;               // bytes
  uint32_t format = 0;              // the Surface Format value (IntelGen8Formats.hpp)
  uint32_t tile_mode = 0;           // RENDER_SURFACE_STATE Tile Mode (linear, X, Y)
  uint32_t levels = 1;              // mip levels (textures)
  uint32_t qpitch = 0;              // rows between array slices / the mip tail (Surface QPitch), 0 for one slice
  uint32_t mocs = 0;
};

struct Gen8FrameSampler {
  uint32_t min_filter = 0, mag_filter = 0;   // MAPFILTER: 0 nearest, 1 linear
  uint32_t mip_filter = 0;                   // MIPFILTER: 0 none, 1 nearest, 3 linear
  uint32_t address_u = 0, address_v = 0, address_w = 0;   // Texture Coordinate Mode
  float lod_bias = 0, min_lod = 0, max_lod = 14;
  float border[4] = {0, 0, 0, 0};            // SAMPLER_BORDER_COLOR_STATE (11.5: the values unconverted)
};

struct Gen8FrameTexture {
  Gen8FrameSurface surface;
  Gen8FrameSampler sampler;
};

struct Gen8FrameKernel {
  uint64_t offset = 0;                         // from the instruction base, 64-byte aligned
  const gpu::ShaderMetadata* metadata = nullptr;
};

struct Gen8FrameElement {
  uint32_t buffer = 0;          // vertex buffer index
  uint32_t offset = 0;          // bytes in the vertex
  uint32_t format = 0;          // Source Element Format
  uint32_t components = 4;      // 1 to 4 delivered; the rest 0, 0, 1 (1 as an integer for an integer format)
  bool integer = false;
  bool per_instance = false;
  uint32_t step_rate = 1;
};

struct Gen8FrameBlend {
  bool enable = false;
  uint32_t source = 1, destination = 17, source_alpha = 1, destination_alpha = 17;   // BLENDFACTOR (ONE, ZERO)
  uint32_t color_function = 0, alpha_function = 0;                                     // BLENDFUNCTION (ADD)
  uint32_t write_mask = 0xF;   // bit 0 red, 1 green, 2 blue, 3 alpha
};

struct Gen8FrameDraw {
  Gen8FrameKernel vs, ps;
  Gen8VertexBuffer buffers[kFrameMaxVertexBuffers];
  uint32_t buffer_count = 0;
  // Element e of 3DSTATE_VERTEX_ELEMENTS is what the vertex kernel expects as its element e (ShaderLink::location of its inputs).
  Gen8FrameElement elements[kFrameMaxElements];
  uint32_t element_count = 0;
  bool indexed = false;
  Gen8IndexFormat index_format = Gen8IndexFormat::Word;
  uint64_t index_address = 0;
  uint32_t index_bytes = 0;
  uint32_t topology = 4;   // 3D_Prim_Topo_Type (TRILIST)
  uint32_t vertex_count = 0, first = 0, instance_count = 1, first_instance = 0;
  int32_t base_vertex = 0;
  uint32_t cull_mode = 1;           // CULLMODE (NONE)
  bool front_counter_clockwise = true;
  bool provoking_last = false;      // flat inputs take the last vertex (GL) instead of the first
  bool depth_clip = true;
  bool depth_test = false, depth_write = false;
  uint32_t depth_function = 4;      // COMPAREFUNCTION (LEQUAL)
  Gen8FrameBlend blend[kFrameMaxColorTargets];
  float blend_constant[4] = {0, 0, 0, 0};
  float viewport[6] = {0, 0, 1, 1, 0, 1};   // x, y, width, height, min depth, max depth
  uint32_t scissor[4] = {0, 0, 0, 0};       // x0, y0, x1, y1, inclusive
  ConstByteView vs_constants, ps_constants; // the CONST block each kernel reads (16 bytes a row)
  Gen8FrameTexture textures[kFrameMaxTextures];
  uint32_t texture_count = 0;
  // For each fragment setup input (ShaderLink::location of the fragment kernel's inputs): the VUE slot it reads (2 and up), or
  // kFrameNoSource for constant 0; and whether it is flat.
  uint8_t setup_source[kFrameMaxSetupInputs] = {};
  uint32_t flat_inputs = 0;
};

struct Gen8FramePass {
  Gen8FrameSurface color[kFrameMaxColorTargets];
  uint32_t color_count = 0;
  bool has_depth = false;
  Gen8FrameSurface depth;           // D32_FLOAT, Y-tiled
  uint32_t width = 0, height = 0;   // the render area
  ArrayView<const Gen8FrameDraw> draws;
};

struct Gen8FrameSetup {
  uint64_t instruction_base = 0;    // the kernel heap (4 KiB aligned)
  uint32_t mocs = 0;
  // The scratch space of the vertex and pixel kernels that spill (11.6): a kernel's per-thread size (kScratchBytes, rounded up to the
  // field's power of two) times the stage's thread limit must fit; 0 bytes: no kernel may spill.
  uint64_t vs_scratch = 0, ps_scratch = 0;   // 1 KiB aligned
  uint64_t vs_scratch_bytes = 0, ps_scratch_bytes = 0;
};

// Links a vertex kernel's outputs to a fragment kernel's setup inputs by TGSI semantic and index: setup_source and flat_inputs of a
// draw. An input no output matches reads constant 0 (as an unwritten varying does). BadArgument for kernels of the wrong stages or a
// setup input past kFrameMaxSetupInputs.
[[nodiscard]] MemStatus gen8_link_stages(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& fs, Gen8FrameDraw* draw);

class IntelGen8FrameEncoder {
 public:
  IntelGen8FrameEncoder(const Gen8DeviceInfo& device, const Gen8FrameMemory& memory, const Gen8FrameSetup& setup);

  // The whole frame. BadArgument for a pass or draw the state cannot express (a kernel of the wrong stage, a field that does not fit,
  // more inputs than SBE takes, no draws' render area, ...); NoSpace when the batch or a heap is full. On failure the batch holds
  // nothing usable (its first dword is MI_BATCH_BUFFER_END).
  [[nodiscard]] MemStatus encode(ArrayView<const Gen8FramePass> passes);
  // The batch's length in dwords after encode().
  uint32_t batch_dwords() const { return batch_dwords_; }
  uint64_t batch_address() const { return memory_.address; }
  uint64_t surface_base() const { return memory_.address + kFrameSurfaceOffset; }
  uint64_t dynamic_base() const { return memory_.address + kFrameDynamicOffset; }
  uint64_t scratch() const { return memory_.address + kFrameScratchOffset; }

  // The URB entry size (64-byte units) and the VUE read length a vertex kernel needs (exposed for the tests).
  static uint32_t vue_entry_units(const gpu::ShaderMetadata& vs);

 private:
  [[nodiscard]] MemStatus encode_pass(IntelMemCommandWriter& w, const Gen8FramePass& pass);
  [[nodiscard]] MemStatus encode_draw(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& draw);
  [[nodiscard]] MemStatus emit_urb(IntelMemCommandWriter& w, const Gen8FramePass& pass);
  [[nodiscard]] MemStatus emit_viewport_state(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& draw);
  [[nodiscard]] MemStatus emit_blend_state(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& draw);
  [[nodiscard]] MemStatus emit_vertex_input(IntelMemCommandWriter& w, const Gen8FrameDraw& draw);
  [[nodiscard]] MemStatus emit_vs(IntelMemCommandWriter& w, const Gen8FrameDraw& draw);
  [[nodiscard]] MemStatus emit_fixed_stages(IntelMemCommandWriter& w, const Gen8FrameDraw& draw);
  [[nodiscard]] MemStatus emit_ps(IntelMemCommandWriter& w, const Gen8FramePass& pass, const Gen8FrameDraw& draw);
  [[nodiscard]] MemStatus emit_constants(IntelMemCommandWriter& w, uint32_t header, const Gen8FrameKernel& kernel, ConstByteView constants);
  [[nodiscard]] MemStatus emit_surface_state(const Gen8FrameSurface& s, bool render_target, uint32_t* offset);
  [[nodiscard]] MemStatus emit_null_surface(uint32_t width, uint32_t height, uint32_t* offset);
  [[nodiscard]] MemStatus emit_samplers(const Gen8FrameDraw& draw, uint32_t* offset);

  // Space in a heap: `bytes` at `alignment` (a power of two), its offset from the heap's base and its dwords. False when full.
  [[nodiscard]] bool take_surface(uint32_t bytes, uint32_t alignment, uint32_t* offset, ArrayView<uint32_t>* dwords);
  [[nodiscard]] bool take_dynamic(uint32_t bytes, uint32_t alignment, uint32_t* offset, ArrayView<uint32_t>* dwords);

  const Gen8DeviceInfo& device_;
  Gen8Limits limits_;
  Gen8FrameMemory memory_;
  Gen8FrameSetup setup_;
  uint32_t surface_used_ = 0, dynamic_used_ = 0;
  uint32_t batch_dwords_ = 0;
  uint32_t urb_bytes_ = 0;
  Gen8VfCacheTracker vf_cache_;
  Gen8PmaFixTracker pma_;
};

}  // namespace hardware::intel_gen8
