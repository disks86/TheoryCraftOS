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

// Command-stream state of A4xx rendering (docs/Hardware/Qualcomm/AdrenoA4xx.md 11), emitted through the AdrenoCommandStream writer into a user
// command buffer:
//
//   - the batch-start state ("Batch start");
//   - CP_LOAD_STATE4 for shaders, constants, buffer addresses, samplers (in pairs), textures, border-colour bases and SSBO/image descriptors;
//   - vertex fetch and decode with the dummy fetch ("Vertex input");
//   - the render targets, blending, the blend constant, depth/stencil/alpha, the viewport with its WFI, the scissor and the rasterizer
//     ("Render targets, depth and blending"), and rasterizer discard.
//
// Every emitter appends to the writer and reports a bad argument through it (StreamWriter::reject(BadArgument)), so a caller builds the whole
// stream and checks writer.ok() once. Floating-point inputs are binary32 bit patterns (the kernel image has no floating-point registers).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsWriter.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_a4xx {

inline constexpr uint8_t kRegidNone = 0xfc;   // r63.x: "not used"
constexpr uint8_t regid(uint32_t reg, uint32_t component) { return static_cast<uint8_t>(reg * 4 + component); }

enum class Stage : uint8_t { Vertex, Hull, Domain, Geometry, Fragment, Compute };

// The CP_LOAD_STATE4 blocks of a stage (a4xx_state_block).
uint32_t texture_block(Stage stage);
uint32_t shader_block(Stage stage);
// The SSBO block: SSBO (14) for the fragment stage, CS_SSBO (15) for compute; nothing for the other stages, which have no SSBO block.
[[nodiscard]] Optional<uint32_t> ssbo_block(Stage stage);

// --- Batch start ---
// The batch-start table of section 11, in its order; the eight blend-constant registers are written whole (as the section advises), with 0.
void emit_batch_start(adreno_cs::StreamWriter& out);
// UCHE_INVALIDATE0/1 = 0, 0x12.
void emit_uche_invalidate(adreno_cs::StreamWriter& out);

// --- CP_LOAD_STATE4 ---
inline constexpr uint32_t kInstructionsPerUnit = 16;   // 16 instructions = 128 bytes
inline constexpr uint32_t kShaderUnitBytes = 128;
inline constexpr uint32_t kConstantUnitVec4 = 4;      // constlen unit
// The shader at `address` (32-bit, dword aligned) of `units` 16-instruction units into the stage's xS_SHADER block, from memory.
void emit_shader_load(adreno_cs::StreamWriter& out, Stage stage, uint32_t address, uint32_t units);
// The same with the code inline (Mesa's debug form): `code` must be a whole number of 16-instruction units (32 dwords each).
void emit_shader_inline(adreno_cs::StreamWriter& out, Stage stage, ArrayView<const uint32_t> code);
// Constants (whole vec4) at vec4 `first`, inline.
void emit_constants(adreno_cs::StreamWriter& out, Stage stage, uint32_t first, ArrayView<const uint32_t> values);
// Constants from memory: `first` and `vec4_count` must start and end on 4-vec4 boundaries.
void emit_constants_indirect(adreno_cs::StreamWriter& out, Stage stage, uint32_t first, uint32_t vec4_count, uint32_t address);
// Buffer addresses (UBO pointers and the like) passed as constants, one dword each, padded to a whole vec4 with 0xffffffff. At most 64.
inline constexpr uint32_t kMaxAddressConstants = 64;
void emit_buffer_addresses(adreno_cs::StreamWriter& out, Stage stage, uint32_t first, ArrayView<const uint32_t> addresses);
// Samplers (2 dwords each) into the stage's TEX block, state type 0, from slot 0: padded to an even count with a zeroed sampler, and at least
// one (two after padding) when `textures_used`. Nothing is emitted for no samplers and no textures. At most 16 samplers.
inline constexpr uint32_t kMaxSamplers = 16;
void emit_samplers(adreno_cs::StreamWriter& out, Stage stage, ArrayView<const uint32_t> samplers, bool textures_used);
// Texture descriptors (8 dwords each) into the stage's TEX block, state type 1, from slot 0. At most 16 (+ the extra descriptors of section 16).
inline constexpr uint32_t kMaxTextureSlots = 32;
void emit_textures(adreno_cs::StreamWriter& out, Stage stage, ArrayView<const uint32_t> descriptors);
// TPL1_TP_xS_BORDER_COLOR_BASE_ADDR (only when some sampler of the stage uses clamp-to-border); after the samplers.
void emit_border_color_base(adreno_cs::StreamWriter& out, Stage stage, uint32_t address);
// TPL1_TP_TEX_COUNT (VS, HS, DS, GS texture counts) and TPL1_TP_FS_TEX_COUNT (FS count; CS 0x80 with images, otherwise the CS count).
struct TextureCounts {
  uint8_t vs = 0, hs = 0, ds = 0, gs = 0, fs = 0, cs = 0;
  bool cs_images = false;
};
void emit_texture_counts(adreno_cs::StreamWriter& out, const TextureCounts& counts);
// SSBO and image descriptors of the fragment or compute stage: part 0 (4 dwords each, state type 0) and part 1 (2 dwords each, state type 1),
// slots 0..n-1 (storage buffers first, then images). The counts of the two lists must match. At most 32.
inline constexpr uint32_t kMaxSsboSlots = 32;
void emit_ssbos(adreno_cs::StreamWriter& out, Stage stage, ArrayView<const uint32_t> part0, ArrayView<const uint32_t> part1);

// --- Vertex input ---
inline constexpr uint32_t kMaxVertexSlots = 32;
struct VertexAttribute {
  uint32_t address = 0;       // buffer address + attribute offset
  uint32_t size = 0;          // bytes from `address` to the buffer end (VFD_FETCH_INSTR_2)
  uint32_t stride = 0;        // 0-1023
  formats::ApiFormat format = formats::ApiFormat::R32G32B32A32_FLOAT;
  uint8_t write_mask = 0xf;   // the components the VS reads
  uint8_t regid = 0;          // destination register
  bool instanced = false;
  uint32_t divisor = 1;       // instance step rate (minimum 1)
};
struct VertexInputs {
  ArrayView<const VertexAttribute> attributes;   // in VS input order
  uint8_t vertex_id_regid = kRegidNone, instance_id_regid = kRegidNone, vertex_count_regid = kRegidNone;
  uint32_t dummy_address = 0;                     // any valid GPU address, for the dummy fetch when there are no attributes
};
// The VS input components (VFD_CONTROL_0.TOTALATTRTOVS, SP_VS_CTRL_REG1.INITIALOUTSTANDING): the written components of every attribute.
uint32_t vertex_input_components(const VertexInputs& inputs);
// VFD_FETCH[i] and VFD_DECODE[i] (one each per attribute, or the dummy), VFD_CONTROL_0-4, then the UCHE invalidate. SWITCHNEXT is set on
// every slot but the last, and on the last when a vertex id, instance id or vertex count register follows. Refused: more than 32 attributes,
// a format the fetcher cannot read, a stride above 1023, an empty write mask, a size of 0, no dummy address without attributes.
void emit_vertex_fetch(adreno_cs::StreamWriter& out, const VertexInputs& inputs);

// --- Render targets and blending ---
inline constexpr uint32_t kMaxRenderTargets = 8;
enum class BlendFactor : uint8_t {
  Zero, One, SrcColor, OneMinusSrcColor, SrcAlpha, OneMinusSrcAlpha, DstColor, OneMinusDstColor, DstAlpha, OneMinusDstAlpha,
  ConstantColor, OneMinusConstantColor, ConstantAlpha, OneMinusConstantAlpha, SrcAlphaSaturate,
};
enum class BlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class LogicOp : uint8_t {
  Clear, And, AndReverse, Copy, AndInverted, Noop, Xor, Or, Nor, Equiv, Invert, OrReverse, CopyInverted, OrInverted, Nand, Set,
};
struct BlendTarget {
  bool blend = false;
  BlendFactor rgb_src = BlendFactor::One, rgb_dst = BlendFactor::Zero, alpha_src = BlendFactor::One, alpha_dst = BlendFactor::Zero;
  BlendOp rgb_op = BlendOp::Add, alpha_op = BlendOp::Add;
  uint8_t write_mask = 0xf;
};
struct BlendState {
  BlendTarget targets[kMaxRenderTargets];
  bool independent = false;   // otherwise target 0 applies to all
  bool logic_op_enable = false;
  LogicOp logic_op = LogicOp::Copy;
  bool dither = false;
};
// The render targets' formats, for the blend rules (pure integer: no blending; no alpha: BLEND2 cleared). Empty slots are unbound.
struct TargetFormats {
  Optional<formats::ApiFormat> formats[kMaxRenderTargets];
};
uint32_t logic_op_code(LogicOp op);           // a3xx_rop_code by name
bool logic_op_reads_destination(LogicOp op);  // every op but CLEAR, COPY, COPY_INVERTED and SET
bool format_has_alpha(formats::ApiFormat format);
// RB_MRT[i].CONTROL and BLEND_CONTROL for the 8 slots, then RB_FS_OUTPUT (ENABLE_BLEND per blended target, INDEPENDENT_BLEND, SAMPLE_MASK
// 0xffff). A bound pure-integer target keeps only COMPONENT_ENABLE with ROP COPY. Unbound slots get CONTROL and BLEND_CONTROL 0.
void emit_blend(adreno_cs::StreamWriter& out, const BlendState& state, const TargetFormats& targets);
// The eight interleaved blend-constant registers from RB_BLEND_RED: UINT clamp(0..1) x 0xff, SINT clamp(-1..1) x 0x7f, fp16, then the fp32.
void emit_blend_color(adreno_cs::StreamWriter& out, const uint32_t (&rgba)[4]);

// One render target for emit_mrt.
struct RenderTarget {
  formats::ApiFormat format = formats::ApiFormat::R8G8B8A8_UNORM;
  uint32_t address = 0;   // system memory: the surface address at the level and layer
  uint32_t pitch = 0;     // system memory: bytes
  uint32_t gmem_base = 0; // GMEM: the buffer's offset in GMEM
  bool srgb = true;       // apply the sRGB bit for an sRGB format
  bool stencil_plane = false;   // a Z32F_S8X24 stencil restore: the separate 8-bit plane, written as S8_UINT (RB4_R8_UNORM)
};
struct MrtState {
  ArrayView<const RenderTarget> targets;   // at most 8, in MRT order
  bool gmem = false;
  uint32_t bin_width = 0;                  // GMEM: pitch and CONTROL3.STRIDE = bin width x cpp
  uint32_t unused_gmem_base[kMaxRenderTargets] = {};   // GMEM: the base of each unused slot
  bool dither = false;
};
// RB_MRT[i].BUF_INFO, BASE, CONTROL3 (one 3-dword packet per slot) for the 8 slots, then RB_RENDER_COMPONENTS. Refused: more than 8 targets, a
// format the RB cannot render, a GMEM pitch that does not fit, a system-memory pitch not a multiple of 16.
void emit_mrt(adreno_cs::StreamWriter& out, const MrtState& state);
// RB_RENDER_COMPONENTS alone: 0xf per bound colour buffer.
uint32_t render_components(uint32_t bound_targets);

// --- Depth, stencil, alpha ---
enum class CompareFunc : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class StencilOp : uint8_t { Keep, Zero, Replace, IncrementClamp, DecrementClamp, Invert, IncrementWrap, DecrementWrap };
struct StencilFace {
  CompareFunc func = CompareFunc::Always;
  StencilOp fail = StencilOp::Keep, zpass = StencilOp::Keep, zfail = StencilOp::Keep;
  uint8_t reference = 0, value_mask = 0xff, write_mask = 0xff;
};
// What the fragment shader does that decides early Z.
struct FragmentDepthUse {
  bool kills = false;
  bool writes_depth = false;
  bool no_early_z = false;              // the shader must not use early Z (side effects)
  bool early_fragment_tests = false;    // the shader requests early fragment tests
  bool reads_frag_coord = false;
};
struct DepthStencilAlpha {
  bool depth_test = false, depth_write = false;
  CompareFunc depth_func = CompareFunc::Less;
  bool depth_clip = true;   // false: Z_CLAMP_ENABLE (and the clip-control bits of emit_rasterizer)
  bool stencil = false, two_sided = false;
  StencilFace front, back;
  bool alpha_test = false;
  CompareFunc alpha_func = CompareFunc::Always;
  uint32_t alpha_ref = 0;   // binary32, 0..1
};
// RB_DEPTH_CONTROL, GRAS_ALPHA_CONTROL, RB_ALPHA_CONTROL, RB_STENCIL_CONTROL, RB_STENCIL_CONTROL2, RB_STENCILREFMASK and _BF. The alpha test is
// dropped when render target 0 is a pure-integer format (`rt0_integer`).
void emit_depth_stencil_alpha(adreno_cs::StreamWriter& out, const DepthStencilAlpha& state, const FragmentDepthUse& fs, bool rt0_integer);

// The depth (and separate stencil) buffer registers: RB_DEPTH_INFO, RB_DEPTH_PITCH, RB_DEPTH_PITCH2, RB_STENCIL_INFO, RB_STENCIL_PITCH and
// GRAS_DEPTH_CONTROL. `depth_format` names a depth format (AdrenoA4xxFormat depth_format()); empty: all registers 0. In GMEM the bases are GMEM
// offsets (4 KiB aligned) and the pitches cpp x bin width.
struct DepthBuffer {
  Optional<formats::ApiFormat> format;
  uint32_t gmem_base = 0;
  uint32_t stencil_gmem_base = 0;   // Z32F_S8X24: the separate stencil plane
  uint32_t bin_width = 0;
};
void emit_depth_buffer(adreno_cs::StreamWriter& out, const DepthBuffer& buffer);

// --- Viewport, scissor, rasterizer ---
struct Viewport {
  uint32_t x_offset = 0, x_scale = 0, y_offset = 0, y_scale = 0, z_offset = 0, z_scale = 0;   // binary32
  uint32_t depth_min = 0, depth_max = 0x3f800000;                                             // binary32 depth range 0..1
};
// CP_WAIT_FOR_IDLE, the six GRAS_CL_VPORT registers in one packet, then RB_VPORT_Z_CLAMP[0] MIN and MAX scaled to the depth buffer: the raw
// binary32 for a 32-bit float buffer, x 0xffff for 16-bit, x 0xffffff for 24-bit or no depth buffer.
void emit_viewport(adreno_cs::StreamWriter& out, const Viewport& viewport, Optional<formats::ApiFormat> depth_format);
// GRAS_SC_WINDOW_SCISSOR_BR then _TL, inclusive. An empty rectangle is written as TL (1, 1) BR (0, 0). Refused: a corner past 0x7fff.
struct Rect {
  uint32_t x = 0, y = 0, width = 0, height = 0;
};
void emit_scissor(adreno_cs::StreamWriter& out, const Rect& rect);
// GRAS_SC_SCREEN_SCISSOR_TL/BR, inclusive (a non-empty rectangle).
void emit_screen_scissor(adreno_cs::StreamWriter& out, const Rect& rect);

enum class PolygonMode : uint8_t { Fill, Line, Point };
struct Rasterizer {
  bool cull_front = false, cull_back = false;
  bool front_cw = false;
  uint32_t line_width = 0x3f800000;   // binary32
  bool polygon_offset = false;
  uint32_t offset_scale = 0, offset_units = 0, offset_clamp = 0;   // binary32
  bool depth_clip = true;
  bool zero_to_one_depth = false;     // the [0, 1] clip-space depth convention
  bool per_vertex_point_size = false;
  uint32_t point_size = 0x3f800000;   // binary32, the fixed size
  uint32_t point_size_min = 0x3f800000, point_size_max = 0x45800000;   // binary32
  bool flat_first_vertex = false;     // the first vertex provokes
  PolygonMode front_mode = PolygonMode::Fill, back_mode = PolygonMode::Fill;
};
// GRAS_CL_CLIP_CNTL, GRAS_SU_MODE_CONTROL (RENDERING_PASS always set), GRAS_SU_POINT_MINMAX, GRAS_SU_POINT_SIZE, GRAS_SU_POLY_OFFSET_SCALE /
// _OFFSET (units x 2) / _CLAMP, PC_PRIM_VTX_CNTL and PC_PRIM_VTX_CNTL2. `fs_input_components` and `vs_writes_point_size` feed VAROUT and PSIZE;
// `restart` (an indexed draw with primitive restart) sets PRIMITIVE_RESTART.
void emit_rasterizer(adreno_cs::StreamWriter& out, const Rasterizer& state, uint32_t fs_input_components, bool vs_writes_point_size, bool restart);
// PC_PRIM_VTX_CNTL.VAROUT: ceil(components / 16), rounded up to even when above 1.
uint32_t varying_out_count(uint32_t fs_input_components);

// Rasterizer discard around a draw: CP_WAIT_FOR_IDLE and CP_REG_RMW of RB_RENDER_CONTROL setting DISABLE_COLOR_PIPE before, the RMW clearing it
// after.
void emit_rasterizer_discard_begin(adreno_cs::StreamWriter& out);
void emit_rasterizer_discard_end(adreno_cs::StreamWriter& out);

// --- binary32 helpers (exposed for the tests and the other emitters) ---
// clamp(value, lo, hi) x scale, truncated toward zero, as an integer of `bits` bits (signed: two's complement in those bits). NaN gives 0.
uint32_t float_to_scaled(uint32_t value, int32_t lo, int32_t hi, uint32_t scale, uint32_t bits, bool is_signed);
// binary32 to fixed point with `fraction` bits, truncated toward zero and saturated to `bits` bits (signed or not).
uint32_t float_to_fixed(uint32_t value, uint32_t bits, uint32_t fraction, bool is_signed);
uint32_t float_to_half(uint32_t value);

}  // namespace hardware::adreno_a4xx
