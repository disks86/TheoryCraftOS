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

// Fixed-function 3D state of R300-R500 and RS4xx-RS7xx (docs/Hardware/AMD/R300.md 11.1, 11.5-11.7, 11.13-11.15, 11.17): the cache
// flush before a render-target change and the invariant state, render targets (colour pitch/format, US_OUT_FMT, depth, the dummy
// depth buffer), viewport, VTE and guard band, scissor, clip rectangles and the screen door, rasterizer state with the provoking-vertex
// rules, depth/stencil/alpha and blending with the Z-top rule, multisample positions and the resolve, and occlusion queries.
//
// Each part is an encode step (a description to register words, checked against the chip) and an append step (the words as type-0
// packets in Mesa's emission order of 11, with the relocations of 17.2 when the buffers are relocated). Floats are IEEE binary32 bit
// patterns (the AArch64 kernel has no floating point; arithmetic goes through emulation::softfloat).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Layout.hpp"

namespace hardware::amd_r300 {

// IEEE binary32 bit patterns used by the state.
namespace f32 {
inline constexpr uint32_t kZero = 0x00000000, kHalf = 0x3F000000, kOne = 0x3F800000, kDepthScale = 0x4B7FFFFF;   // 16777215.0
}

namespace state_reg {
inline constexpr uint32_t kWaitUntil = 0x1720, kVportXscale = 0x1D98, kVapCntl = 0x2080, kVapVteCntl = 0x20B0;
inline constexpr uint32_t kVapVfMaxVtxIndx = 0x2134, kVapVfMinVtxIndx = 0x2138, kVapVtxStateCntl = 0x2180;
inline constexpr uint32_t kVapPscSgnNormCntl = 0x21DC, kVapTexToColorCntl = 0x2218, kVapClipCntl = 0x221C, kVapGbVertClipAdj = 0x2220;
inline constexpr uint32_t kVapPvsStateFlush = 0x2284, kVapPvsVtxTimeout = 0x2288;
inline constexpr uint32_t kGbEnable = 0x4008, kGbMspos0 = 0x4010, kGbMspos1 = 0x4014, kGbSelect = 0x401C, kGbAaConfig = 0x4020;
inline constexpr uint32_t kSuTexWrapPs3 = 0x4114, kGaPointS0 = 0x4200, kGaPointSize = 0x421C, kGaPointMinmax = 0x4230;
inline constexpr uint32_t kGaLineCntl = 0x4234, kGaLineStippleConfig = 0x4238, kGaColorControlPs3 = 0x4258;
inline constexpr uint32_t kGaLineStippleValue = 0x4260, kGaColorControl = 0x4278, kGaPolyMode = 0x4288, kGaRoundMode = 0x428C;
inline constexpr uint32_t kGaOffset = 0x4290, kSuTexWrap = 0x42A0, kSuPolyOffsetFrontScale = 0x42A4, kSuPolyOffsetEnable = 0x42B4;
inline constexpr uint32_t kSuCullMode = 0x42B8, kSuDepthScale = 0x42C0, kSuDepthOffset = 0x42C4, kSuRegDest = 0x42C8;
inline constexpr uint32_t kScEdgeRule = 0x43A8, kScCliprectTl0 = 0x43B0, kScClipRule = 0x43D0, kScScissorsTl = 0x43E0;
inline constexpr uint32_t kScScissorsBr = 0x43E4, kScScreendoor = 0x43E8;
inline constexpr uint32_t kUsOutFmt0 = 0x46A4;
inline constexpr uint32_t kFgFogBlend = 0x4BC0, kFgAlphaFunc = 0x4BD4, kFgAlphaValue = 0x4BE0, kFgZbregDest = 0x4BE8;
inline constexpr uint32_t kRb3dCctl = 0x4E00, kRb3dCblend = 0x4E04, kRb3dAblend = 0x4E08, kRb3dColorChannelMask = 0x4E0C;
inline constexpr uint32_t kRb3dBlendColor = 0x4E10, kRb3dRopCntl = 0x4E18, kRb3dColorOffset0 = 0x4E28, kRb3dColorPitch0 = 0x4E38;
inline constexpr uint32_t kRb3dDstcacheCtlstat = 0x4E4C, kRb3dDitherCtl = 0x4E50, kRb3dAaresolveOffset = 0x4E80;
inline constexpr uint32_t kRb3dAaresolvePitch = 0x4E84, kRb3dAaresolveCtl = 0x4E88, kRb3dDiscardLte = 0x4EA0, kRb3dDiscardGte = 0x4EA4;
inline constexpr uint32_t kRb3dConstantColorAr = 0x4EF8, kRb3dConstantColorGb = 0x4EFC;
inline constexpr uint32_t kZbCntl = 0x4F00, kZbZstencilCntl = 0x4F04, kZbStencilRefMask = 0x4F08, kZbFormat = 0x4F10, kZbZtop = 0x4F14;
inline constexpr uint32_t kZbZcacheCtlstat = 0x4F18, kZbDepthOffset = 0x4F20, kZbDepthPitch = 0x4F24, kZbZpassData = 0x4F58;
inline constexpr uint32_t kZbZpassAddr = 0x4F5C, kZbStencilRefMaskBf = 0x4FD4;
}  // namespace state_reg

enum class StateStatus : uint8_t {
  Ok,
  BadTarget,     // a render-target count, size, pitch, format or address the chip cannot take
  BadValue,      // a field value outside its encoding (a function, a factor, a point size, a shading mode)
  BadSamples,    // a sample count without a position table (3), or multisampling the target cannot hold
  NoMemory,      // the command writer failed
};
const char* state_status_name(StateStatus status);

// ---------------------------------------------------------------------------------------------------------------------------- 11.1
// The 9-word flush before a render-target change: scissor reset to the full `width` x `height` target, colour and Z cache flush and
// free, WAIT_UNTIL 3D idle clean.
void append_cache_flush(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t width, uint32_t height);
// The invariant values of 11.1, once per command stream. `clip_rule` is SC_CLIP_RULE (0xAAAA when clip rectangles do not exclude).
void append_invariant_state(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t clip_rule = 0xAAAA);
// VAP_CNTL of a chip without a vertex engine (11.1: slots 10, controllers 5, FPUs 2, max vertices 5).
uint32_t vap_cntl_without_vertex_engine();

// ---------------------------------------------------------------------------------------------------------------------------- 11.13
struct ColorTarget {
  BufferRef buffer;
  uint32_t pitch_pixels = 0;        // even, 2 to 0x3FFE
  uint32_t format = 6;              // RB3D_COLORPITCH format code (11.13)
  bool macro = false;
  MicroTile micro = MicroTile::Linear;
  uint32_t endian_swap = 0;         // bits 20:19
};
// US_OUT_FMT_n of 11.13.
struct OutputFormat {
  uint32_t packing = 0;             // bits 4:0 (15: unused target)
  uint8_t source[4] = {3, 2, 1, 0}; // C0..C3: 0 alpha, 1 red, 2 green, 3 blue (default: ARGB8888 with blue in the low byte)
  uint32_t signed_mask = 0;         // bits 19:16
  bool round_adjust = false;        // bit 20
};
inline constexpr uint32_t kOutFmtUnused = 15;
[[nodiscard]] bool encode_out_format(const OutputFormat& format, uint32_t* out);

enum class DepthFormat : uint8_t { Z16 = 0, Z16Float13E3 = 1, Z24S8 = 2 };
struct DepthTarget {
  BufferRef buffer;
  DepthFormat format = DepthFormat::Z24S8;
  uint32_t pitch_pixels = 0;        // multiple of 4, 4 to 0x3FFC
  bool macro = false;
  MicroTile micro = MicroTile::Linear;
  uint32_t endian_swap = 0;
};

struct FramebufferState {
  uint32_t width = 0, height = 0;
  uint32_t color_count = 0;         // 0 to 4
  ColorTarget color[4];
  OutputFormat output[4];           // one per bound target; the others are written as unused
  bool has_depth = false;
  DepthTarget depth;
  bool aa_compression = false;      // RB3D_CCTL bit 9 (multisampled targets with CMASK)
  bool cmask = false;               // bit 10 (the CMASK owner only)
  bool independent_channel_masks = false;   // bit 12
  bool disable_write_compression = false;   // bit 13
  uint32_t samples = 1;             // the targets' sample count (for the R500 multisample width limits of 11.15)
  bool fp16_targets = false;        // the colour targets are half-float (for the 11.15 limits)
};

struct FramebufferRegisters {
  uint32_t cctl = 0;
  uint32_t color_count = 0;
  uint32_t color_pitch[4] = {};     // with the tiling bits (the kernel replaces them when the stream does not keep its own)
  uint32_t out_fmt[4] = {};
  bool has_depth = false;
  uint32_t zb_format = 0, zb_pitch = 0;
};
[[nodiscard]] StateStatus encode_framebuffer(const AmdR300Chip& chip, const FramebufferState& state, FramebufferRegisters* out);
// RB3D_CCTL, the colour offsets and pitches (each address register followed by its relocation; each pitch followed by one too when
// the buffer is relocated and the stream does not keep its tiling bits), US_OUT_FMT_0..3, then ZB_FORMAT and the depth offset and
// pitch when a depth buffer is bound.
void append_framebuffer(AmdR300CommandWriter& writer, const FramebufferState& state, const FramebufferRegisters& regs,
                        const StreamForm& form);
// 11.13: the depth buffer bound for occlusion queries when none is: format 0, pitch 4, square micro tiling (Z writes stay off).
DepthTarget dummy_depth_target(const BufferRef& buffer);

// ---------------------------------------------------------------------------------------------------------------------------- 11.5
struct ViewportState {
  uint32_t scale[3] = {f32::kOne, f32::kOne, f32::kOne};    // X, Y, Z
  uint32_t offset[3] = {f32::kZero, f32::kZero, f32::kZero};
  bool window_space = false;        // vertices already in window coordinates (CPU transform path)
  bool guard_band = true;           // false writes 1.0 to all four adjust registers
  uint32_t largest_point_or_line = f32::kZero;   // pixels; 0 for triangles; capped at 6
  bool d3d_clip_space = false;      // VAP_CNTL bit 22 (applied by the vertex program set-up)
  uint32_t user_clip_planes = 0;    // bits 5:0
  bool user_planes_cull_only = false;
  bool boundary_edge_flags = false;
  bool clipping_disabled = false;   // bit 16, for pre-transformed vertices
  bool r500_color2_as_texcoord = false, r500_color3_as_texcoord = false;
};
struct ViewportRegisters {
  uint32_t vport[6] = {};           // XSCALE, XOFFSET, YSCALE, YOFFSET, ZSCALE, ZOFFSET
  uint32_t vte_cntl = 0;
  uint32_t guard_band[4] = {};      // VERT_CLIP, VERT_DISC, HORZ_CLIP, HORZ_DISC
  uint32_t clip_cntl = 0;
};
[[nodiscard]] StateStatus encode_viewport(const AmdR300Chip& chip, const ViewportState& state, ViewportRegisters* out);
// 11.5 guard band of one axis: clip = min((16383 + o) / s, (16383 - o) / s) with s = |scale| (0.5 if zero), discard =
// min(1 + d / (2 s), clip), d the point/line size capped at 6.
void guard_band_axis(uint32_t scale, uint32_t offset, uint32_t point_or_line, uint32_t* clip, uint32_t* discard);
// SE_VPORT_*, VTE_CNTL, the PVS flush (11.5: the guard band changes through the PVS), the guard band, VAP_CLIP_CNTL.
void append_viewport(AmdR300CommandWriter& writer, const ViewportRegisters& regs);

// ---------------------------------------------------------------------------------------------------------------------------- 11.6
struct ScissorRect {
  uint32_t x0 = 0, y0 = 0, x1 = 0, y1 = 0;   // [x0, x1) x [y0, y1): exclusive bottom-right, as APIs give it
};
// SC_SCISSORS_TL/BR (and the clip-rectangle pair) of a rectangle: X in 12:0, Y in 25:13, bottom-right inclusive, with the 1440 offset
// before the R500 group. False for an empty rectangle or one beyond the 13-bit fields.
[[nodiscard]] bool encode_scissor(const AmdR300Chip& chip, const ScissorRect& rect, uint32_t* tl, uint32_t* br);
[[nodiscard]] StateStatus append_scissor(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const ScissorRect& rect);
// Up to four clip rectangles and the 16-bit SC_CLIP_RULE truth table.
[[nodiscard]] StateStatus append_clip_rects(AmdR300CommandWriter& writer, const AmdR300Chip& chip, ArrayView<const ScissorRect> rects,
                                            uint32_t clip_rule);
// SC_SCREENDOOR: the API sample mask (up to 6 bits) replicated four times into 24 bits.
uint32_t screendoor_of(uint32_t sample_mask);

// ---------------------------------------------------------------------------------------------------------------------------- 11.7
enum class Primitive : uint8_t {
  None = 0, Points = 1, Lines = 2, LineStrip = 3, Triangles = 4, TriangleFan = 5, TriangleStrip = 6, TriangleType2 = 7,
  RectList = 8, Points3 = 9, Lines3 = 10, PointSprites = 11, LineLoop = 12, Quads = 13, QuadStrip = 14, Polygon = 15,
};
enum class Shading : uint8_t { Solid = 0, Flat = 1, Gouraud = 2 };
enum class PolyFill : uint8_t { Point = 0, Line = 1, Triangle = 2 };

struct RasterizerState {
  uint32_t point_size = f32::kOne;                 // pixels
  uint32_t point_min = f32::kZero, point_max = 0x45800000;   // pixels (4096.0)
  uint32_t line_width = f32::kOne;                 // pixels
  uint32_t line_end_type = 0;                      // 0 horizontal, 1 vertical, 2 square, 3 computed
  bool line_stipple = false;
  uint32_t stipple_factor = 1;                     // GL repeat factor 1-256
  uint32_t stipple_pattern = 0xFFFF;
  bool two_sided_poly_mode = false;                // front/back fill modes apply
  PolyFill front_fill = PolyFill::Triangle, back_fill = PolyFill::Triangle;
  bool geometry_round_nearest = true, color_round_nearest = true;
  bool clamp_rgb_fp20 = false, clamp_alpha_fp20 = false;
  Shading shading = Shading::Gouraud;              // every colour, RGB and alpha
  bool flatshade_first = false;                    // the API's provoking-vertex convention
  bool cull_front = false, cull_back = false, front_clockwise = false;
  bool offset_front = false, offset_back = false;
  uint32_t offset_scale = f32::kZero, offset_units = f32::kZero;   // API values
  bool depth_16bit = false;                        // the bound depth buffer is 16-bit (offset scaling)
  bool point_sprite_flip_t = false;                // GA_POINT_T0/T1 = 1, 0 instead of 0, 1
  bool point_stuffing = false, line_stuffing = false, triangle_stuffing = false;
  uint32_t texcoord_stuffing = 0;                  // 2 bits per coordinate set (0 keep, 1 S,T, 2 S,T,R), sets 0-7
};
struct RasterizerRegisters {
  uint32_t point_size = 0, point_minmax = 0, line_cntl = 0, stipple_config = 0, stipple_value = 0, poly_mode = 0, round_mode = 0;
  uint32_t color_control_base = 0;                 // shading fields; the provoking vertex is put in per draw
  uint32_t cull_mode = 0, poly_offset_enable = 0, poly_offset[4] = {};   // FRONT_SCALE, FRONT_OFFSET, BACK_SCALE, BACK_OFFSET
  uint32_t point_coords[4] = {};                   // S0, T0, S1, T1
  uint32_t gb_enable = 0;
  bool flatshade_first = false;
};
[[nodiscard]] StateStatus encode_rasterizer(const AmdR300Chip& chip, const RasterizerState& state, RasterizerRegisters* out);
void append_rasterizer(AmdR300CommandWriter& writer, const RasterizerRegisters& regs);
// The provoking-vertex code (GA_COLOR_CONTROL bits 17:16) for a primitive under the API convention.
uint32_t provoking_vertex(Primitive primitive, bool flatshade_first);
// GA_COLOR_CONTROL for one draw.
uint32_t color_control_for(const RasterizerRegisters& regs, Primitive primitive);
// A size in pixels as the 1/6-pixel 16-bit field (saturating).
uint32_t sixths_of_pixel(uint32_t pixels_f32);

// ---------------------------------------------------------------------------------------------------------------------------- 11.14
enum class CompareFunc : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class StencilOp : uint8_t { Keep = 0, Zero = 1, Replace = 2, IncrClamp = 3, DecrClamp = 4, Invert = 5, IncrWrap = 6, DecrWrap = 7 };
// The ZB_ZSTENCILCNTL function code and the FG_ALPHA_FUNC code of an API function (the two tables order them differently).
uint32_t depth_function_code(CompareFunc func);
uint32_t alpha_function_code(CompareFunc func);

struct StencilFace {
  CompareFunc func = CompareFunc::Always;
  StencilOp fail = StencilOp::Keep, zpass = StencilOp::Keep, zfail = StencilOp::Keep;
  uint8_t ref = 0, value_mask = 0xFF, write_mask = 0xFF;
};
struct DepthStencilAlphaState {
  bool depth_test = false, depth_write = false;
  CompareFunc depth_func = CompareFunc::Less;
  bool stencil = false, two_sided = false;
  StencilFace front, back;
  bool alpha_test = false;
  CompareFunc alpha_func = CompareFunc::Always;
  uint32_t alpha_ref = f32::kZero;       // [0, 1]
  bool alpha_to_coverage = false;
  bool alpha_to_coverage_3of6 = false;   // bit 17 (else 2-of-4)
  bool alpha_dither = false;             // bit 20
  bool fp16_target = false;              // R500: compare against the half-float value (bit 28, FG_ALPHA_VALUE)
};
struct DepthStencilAlphaRegisters {
  uint32_t zb_cntl = 0, zstencil_cntl = 0, stencil_ref_mask = 0, stencil_ref_mask_bf = 0, alpha_func = 0, alpha_value = 0;
  bool r500 = false;
};
[[nodiscard]] StateStatus encode_depth_stencil_alpha(const AmdR300Chip& chip, const DepthStencilAlphaState& state,
                                                     DepthStencilAlphaRegisters* out);
void append_depth_stencil_alpha(AmdR300CommandWriter& writer, const DepthStencilAlphaRegisters& regs);

// 11.14 Z-top rule: whether the depth test may run before the fragment shader.
struct ZTopInputs {
  bool shader_writes_depth = false;
  bool query_active_on_miscounting_chip = false;
  bool depth_or_stencil_writes = false;
  bool alpha_test_or_kill = false;
};
bool ztop_allowed(const ZTopInputs& inputs);
void append_ztop(AmdR300CommandWriter& writer, bool enable);

enum class BlendFactor : uint8_t {
  Zero = 32, One = 33, SrcColor = 34, InvSrcColor = 35, DstColor = 36, InvDstColor = 37, SrcAlpha = 38, InvSrcAlpha = 39,
  DstAlpha = 40, InvDstAlpha = 41, SrcAlphaSaturate = 42, ConstColor = 43, InvConstColor = 44, ConstAlpha = 45, InvConstAlpha = 46,
};
enum class BlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
struct BlendChannel {
  BlendOp op = BlendOp::Add;
  BlendFactor src = BlendFactor::One, dst = BlendFactor::Zero;
};
struct BlendState {
  bool enable = false;
  BlendChannel color, alpha;
  uint32_t color_mask[4] = {0xF, 0xF, 0xF, 0xF};   // per target: bit 0 blue, 1 green, 2 red, 3 alpha (framebuffer order)
  bool independent_masks = false;
  bool logic_op = false;
  uint32_t rop = 0;                                // 4-bit raster operation
  uint32_t color_dither = 0, alpha_dither = 0;     // 0 truncate, 1 round, 2 lookup table
  uint32_t discard_src = 0;                        // bits 5:3 code (0 never)
  uint32_t constant[4] = {};                       // R, G, B, A as floats
  bool fp16_target = false;                        // unclamped combines, half-float constant on R500
  bool micro_tiled_target = false;                 // target 0 is micro-tiled (the pre-R500 masked-write rule)
  bool r500_no_dst_read_alpha0 = false, r500_no_dst_read_alpha1 = false;
};
struct BlendRegisters {
  uint32_t cblend = 0, ablend = 0, channel_mask = 0, rop_cntl = 0, dither_ctl = 0;
  uint32_t blend_color = 0;                        // R300/R400 groups
  uint32_t constant_ar = 0, constant_gb = 0;       // R500 group
  bool r500 = false;
};
[[nodiscard]] StateStatus encode_blend(const AmdR300Chip& chip, const BlendState& state, BlendRegisters* out);
void append_blend(AmdR300CommandWriter& writer, const BlendRegisters& regs);
// Float [0, 1] to the R500 10-bit constant (value x 1023.9, truncated) and to an 8-bit channel (rounded).
uint32_t constant_10bit(uint32_t value_f32);
uint32_t channel_8bit(uint32_t value_f32);

// ---------------------------------------------------------------------------------------------------------------------------- 11.15
struct MultisampleRegisters {
  uint32_t aa_config = 0, mspos0 = 0, mspos1 = 0;
};
// GB_AA_CONFIG and the two position registers for 1, 2, 4 or 6 samples (3 has no position table: BadSamples).
[[nodiscard]] StateStatus encode_multisample(uint32_t samples, MultisampleRegisters* out);
void append_multisample(AmdR300CommandWriter& writer, const MultisampleRegisters& regs);
// 11.15 R500 width limits of multisampled targets (FP16 at 6 samples 1360, FP16 at 4 samples 2048, 32-bit at 6 samples 2720); true
// when `width` fits (always on chips before R500, which do not multisample FP16 targets: false for those).
bool multisample_width_ok(const AmdR300Chip& chip, uint32_t width, uint32_t samples, bool fp16);
struct ResolveTarget {
  BufferRef buffer;                 // 32-byte aligned
  uint32_t pitch_pixels = 0;        // even
  bool gamma_22 = false;
};
// Resolve set-up before the full-target quad (offset with its relocation, pitch, control = resolve | average alpha [| gamma]).
[[nodiscard]] StateStatus append_resolve_begin(AmdR300CommandWriter& writer, const ResolveTarget& target);
// After the quad: RB3D_AARESOLVE_CTL back to 0.
void append_resolve_end(AmdR300CommandWriter& writer);

// ---------------------------------------------------------------------------------------------------------------------------- 11.17
// The pipe topology of one chip as the query needs it.
struct QueryPipes {
  uint32_t pipes = 1;              // raster pipes (GB_PIPE_SELECT, 7.5)
  uint32_t z_pipes = 1;            // RV530 Z pipes
};
// The SU_REG_DEST bit of pipe `pipe` (bit 0 first; the second pipe is bit 3 on R300, R350, RV350, RV380 and bit 1 elsewhere; bits 2
// and 3 the third and fourth).
uint32_t pipe_select_bit(const AmdR300Chip& chip, uint32_t pipe);
// Start: all pipes selected, ZB_ZPASS_DATA = 0.
[[nodiscard]] StateStatus append_query_begin(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const QueryPipes& pipes);
// End: for each pipe, that pipe alone and ZB_ZPASS_ADDR = `result` + 4 x pipe (each with its relocation); then all pipes (0xF).
// `result` must be 4-byte aligned and hold one dword per pipe.
[[nodiscard]] StateStatus append_query_end(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const QueryPipes& pipes,
                                           const BufferRef& result);
// The number of result dwords a query writes, and their sum once the fence has passed.
uint32_t query_result_dwords(const AmdR300Chip& chip, const QueryPipes& pipes);
uint64_t query_result_sum(ArrayView<const uint32_t> results);

}  // namespace hardware::amd_r300
