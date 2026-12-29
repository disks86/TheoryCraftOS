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

// The draw side of a render pass on the Mali CSF GPUs (docs/Hardware/Arm/MaliValhallCsf.md 10.10, 11; the Descriptors companion's Blend, Depth/stencil,
// DCD Flags, Primitive Flags, Scissor, Viewport and Draw; MaliValhallJm.md 11.5..11.7 for what the fields mean):
//
//   - Blend descriptors (16 bytes, one per render target, the array 64-byte aligned): the fixed-function equation A + B x C per channel group
//     (MaliValhallJm.md 11.7: an API equation src x Fs (op) dst x Fd maps onto it when one factor is zero or one, when Fs = Fd, when Fs and Fd are
//     complementary, or for 2 x src x dst; anything else needs a blend shader and is Unsupported), the colour mask, Opaque for a replace of all
//     channels, Off for a target that is not written; the blend constant scaled to the 8-bit target and left-aligned in 16 bits.
//   - The Depth/stencil descriptor (32 bytes).
//   - The DCD flag words and the pixel-kill / ZS-update choice of MaliValhallJm.md 11.6; the Primitive Flags (TILER_FLAGS).
//   - The IDVS staging registers and RUN_IDVS (v10/v11) or RUN_IDVS2 (v12+), with malloc enabled (the vertex packets come from the tiler heap).
//   - The per-pass tiler instructions of 10.10: HEAP_SET once per queue, HEAP_OPERATION vertex/tiler started before the first draw, FINISH_TILING and
//     HEAP_OPERATION vertex/tiler completed after the last.
//   - Frame-shader Draw records (the pre/post-frame shaders of the framebuffer, MaliValhallJm.md 11.8).
//
// Register sets (11, the IDVS SR enums): on v10/v11 the position shader runs from set 0 (SRT_0, FAU_0, SPD_0, TSD_0), the varying shader from SPD_1 with
// set 0's SRT, FAU and TSD, and the fragment shader from set 2 (SRT_2, FAU_2, SPD_2, TSD_2: "+4 registers", Fragment SRT/TSD select set). From v12 the
// VERTEX_* and FRAGMENT_* registers name them.
//
// Unit decisions (the document does not say them; recorded in the status file): on v12+ the varying shader's SPD directly follows the position SPD
// (VERTEX_SPD points at the pair, Secondary Shader set); VIEWPORT_LOW holds the Viewport's words 0..1 (the pixel bounds) and VIEWPORT_HIGH words 2..3
// (the depth range); VARY_SIZE is the bytes of one vertex's varying record; DCD Flags 2's Write Mask is the render-target write mask and its Read Mask
// 0 (no tile-buffer reads); a non-indexed draw puts its first vertex in VERTEX_OFFSET and 0 in INDEX_OFFSET.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfPack.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliValhallCsf/MaliCsfStream.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::mali_csf {

inline constexpr uint32_t kBlendBytes = 16;
inline constexpr uint32_t kDepthStencilBytes = 32;
inline constexpr uint32_t kShaderProgramBytes = 32;
inline constexpr uint32_t kFrameShaderDcds = 3;          // pre-frame 0, pre-frame 1, post-frame
inline constexpr uint32_t kDrawRecordBytes = 128;

// ---- Blend ----

enum class BlendFactor : uint8_t { Zero, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstColor, InvDstColor, DstAlpha, InvDstAlpha, Constant, InvConstant };
enum class BlendOp : uint8_t { Add, Subtract, ReverseSubtract };
struct BlendChannel {
  BlendFactor src = BlendFactor::One, dst = BlendFactor::Zero;
  BlendOp op = BlendOp::Add;
};
struct BlendTarget {
  ColorFormat format = ColorFormat::R8G8B8A8Unorm;
  bool enabled = false;          // blending (else the colour replaces the target)
  BlendChannel color, alpha;
  uint32_t write_mask = 0xF;     // bit 0 R .. bit 3 A; 0: the target is not written
  uint16_t constant = 0;         // the blend constant as a 16-bit unorm (one value for every channel)
};

// The Blend Equation word for `target` and whether it reads the destination. Unsupported when fixed function cannot compute it.
[[nodiscard]] Status blend_equation(uint32_t arch, const BlendTarget& target, uint32_t* equation, bool* reads_destination);
// One 16-byte Blend descriptor for render target `rt` at `memory`.
[[nodiscard]] Status encode_blend(uint32_t arch, const BlendTarget& target, uint32_t rt, ByteView memory);
// The array for every target (64-byte aligned) and the BLEND_DESC value (address | count).
[[nodiscard]] Status encode_blend_array(uint32_t arch, ArrayView<const BlendTarget> targets, DescriptorArena& arena, uint64_t* va, uint64_t* value);

// ---- Depth/stencil ----

enum class CompareFunc : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };   // = enum Func
enum class StencilOperation : uint8_t { Keep, Replace, Zero, Invert, IncrementWrap, DecrementWrap, IncrementClamp, DecrementClamp };   // = enum Stencil Op
struct StencilFace {
  CompareFunc func = CompareFunc::Always;
  StencilOperation fail = StencilOperation::Keep, depth_fail = StencilOperation::Keep, pass = StencilOperation::Keep;
  uint8_t value_mask = 0xFF, write_mask = 0xFF, reference = 0;
};
struct DepthStencilState {
  bool depth_test = false, depth_write = false;
  CompareFunc depth_func = CompareFunc::Always;
  bool stencil_test = false;
  StencilFace front, back;
  bool depth_bias = false;
  uint32_t bias_units_bits = 0, bias_factor_bits = 0, bias_clamp_bits = 0;   // IEEE-754 single bit patterns
  bool clamp_to_viewport = false;      // Depth clamp mode Bounds (else [0, 1])
  bool shader_writes_depth = false;    // Depth source Shader
};
[[nodiscard]] Status encode_depth_stencil(uint32_t arch, const DepthStencilState& state, ByteView memory);
// True when the depth/stencil test always passes and nothing is written (the weak-early case of 11.6).
bool depth_stencil_trivial(const DepthStencilState& state);

// ---- Draw flags ----

struct FragmentInfo {
  bool present = false;                // a fragment shader runs
  bool writes_depth = false, writes_stencil = false;
  bool discards = false, writes_coverage = false;
  bool side_effects = false;           // stores to memory
  bool early_fragment_tests = false;
  bool reads_tile_buffer = false;
};
struct DrawFlags {
  FragmentInfo fragment;
  bool alpha_to_coverage = false;
  bool front_ccw = true, cull_front = false, cull_back = false;
  bool multisample = false;
  uint32_t sample_mask = 0xFFFF;
  uint32_t render_target_mask = 1;     // targets the draw writes
  bool depth_stencil_written = false;  // the depth/stencil state writes depth or stencil
  bool depth_stencil_trivial = true;   // depth_stencil_trivial()
  bool occlusion = false;              // an occlusion counter is active
};
struct DcdWords {
  uint32_t flags0 = 0, flags1 = 0, flags2 = 0;
};
[[nodiscard]] Status encode_dcd_flags(uint32_t arch, const DrawFlags& flags, DcdWords* out);

enum class Topology : uint8_t { Points, Lines, LineStrip, LineLoop, Triangles, TriangleStrip, TriangleFan };
struct PrimitiveInfo {
  Topology topology = Topology::Triangles;
  uint32_t index_bytes = 0;            // 0 (not indexed), 1, 2 or 4
  bool secondary_shader = false;       // a varying shader runs
  bool point_size = false;             // the position shader writes the point size (extended FIFO; FP16 size array on v10..v12)
  bool flat_shading = false;
  bool depth_clip = true;              // Low/High Depth Cull
  bool primitive_restart = false;
};
[[nodiscard]] Status encode_primitive_flags(uint32_t arch, const PrimitiveInfo& info, uint32_t* out);
[[nodiscard]] Status encode_scissor(uint32_t arch, uint32_t min_x, uint32_t min_y, uint32_t max_x, uint32_t max_y, uint64_t* out);

// ---- The draw ----

// A shader's descriptors: the SPD, the resource table (address | entry count), the FAU register value and the Local Storage descriptor.
struct ShaderBinding {
  uint64_t spd_va = 0, srt = 0, fau = 0, tsd_va = 0;
};

struct IdvsDraw {
  ShaderBinding vertex;                // the position shader (and the resources, FAU and storage the varying shader shares)
  uint64_t varying_spd_va = 0;         // 0: no varying shader; on v12+ it must be vertex.spd_va + 32
  ShaderBinding fragment;              // spd_va 0: no fragment shader
  uint64_t tiler_context_va = 0;
  uint64_t scissor = 0;                // encode_scissor()
  uint32_t viewport_min_x = 0, viewport_min_y = 0, viewport_max_x = 0, viewport_max_y = 0;   // v12+: pixels
  uint32_t min_depth_bits = 0, max_depth_bits = 0x3F80'0000u;   // IEEE-754 singles (the depth clamps)
  uint64_t index_buffer_va = 0;
  uint32_t index_buffer_bytes = 0;
  uint32_t count = 0;                  // indices (indexed) or vertices
  uint32_t instance_count = 1;
  uint32_t first_index = 0;            // indexed draws
  int32_t vertex_offset = 0;           // the base vertex (indexed) or the first vertex
  uint32_t first_instance = 0;
  uint32_t varying_bytes = 0;
  uint64_t blend = 0;                  // encode_blend_array()'s value
  uint64_t zsd_va = 0;
  uint64_t occlusion_va = 0;
  uint32_t primitive_flags = 0;        // encode_primitive_flags()
  DcdWords dcd;
  uint32_t primitive_size_bits = 0x3F80'0000u;   // the fixed point size or line width (IEEE-754 single)
};
// Writes every IDVS staging register of the architecture and RUN_IDVS / RUN_IDVS2 (malloc enabled). InvalidArgument for a missing piece (no tiler
// context, SPD, ZSD or blend; an index buffer without index_bytes in the flags) or a misaligned address; Unsupported when the stream fails.
[[nodiscard]] Status encode_idvs(uint32_t arch, const IdvsDraw& draw, CsBuilder& stream);

// HEAP_SET with the heap context in `address_reg` (even; loaded here). Once per queue, before the first pass.
[[nodiscard]] Status encode_heap_set(CsBuilder& stream, uint32_t address_reg, uint64_t heap_context_va);
// HEAP_OPERATION vertex/tiler started (before a pass's first draw).
[[nodiscard]] Status encode_tiling_start(uint32_t arch, CsBuilder& stream, uint32_t other_slot);
// FINISH_TILING, then HEAP_OPERATION vertex/tiler completed once the endpoint work has drained.
[[nodiscard]] Status encode_tiling_finish(uint32_t arch, CsBuilder& stream, uint32_t endpoint_slot, uint32_t other_slot);

// One frame-shader Draw record (the framebuffer's pre/post-frame shaders) at `memory` (128 bytes, 64-byte aligned): a fragment shader with its
// resources, FAU and storage, the DCD flags, the blend array and the ZSD. v10/v11 embed a Shader Environment; v12+ have the pointers.
struct FrameShaderDraw {
  ShaderBinding fragment;
  DcdWords dcd;
  uint64_t blend = 0;
  uint64_t zsd_va = 0;
};
[[nodiscard]] Status encode_frame_shader_draw(uint32_t arch, const FrameShaderDraw& draw, ByteView memory);

}  // namespace hardware::mali_csf
