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

// The draw state of Sandy Bridge (docs/Hardware/Intel/Gen6SandyBridge.md section 11.4): the indirect objects a draw points at
// (viewports with the guard band, scissor rectangles, BLEND_STATE, COLOR_CALC_STATE, DEPTH_STENCIL_STATE) written into the batch's
// StateBuffer, and the state commands in the order of 11.4 (3DSTATE_VF_STATISTICS, the pointer commands, 3DSTATE_MULTISAMPLE and
// SAMPLE_MASK, 3DSTATE_CLIP, the constant buffers and 3DSTATE_VS with its PIPE_CONTROL, 3DSTATE_GS in its three cases, 3DSTATE_SF
// with its attribute table and the read-length erratum, 3DSTATE_WM with its kernel-pointer rules, the stipples and
// 3DSTATE_DRAWING_RECTANGLE).
//
// Descriptions say what the API asked for; the encoders apply every rule of 11.4 (fields not mentioned there are zero) and refuse
// a value outside its field or the limits of section 1 with BadArgument, writing nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen6SandyBridge/IntelGen6Render.hpp"

namespace hardware::intel_gen6 {

// ---------------------------------------------------------------- viewports and the guard band (11.4 item 3)

enum class ApiMode : uint8_t { OpenGl, Direct3d };   // clip-space z from -1 to 1, or from 0 to 1

struct Viewport {
  float x = 0, y = 0, width = 1, height = 1;   // pixels
  float min_depth = 0, max_depth = 1;
};

struct ViewportTransform {
  float m00 = 0, m11 = 0, m22 = 0, m30 = 0, m31 = 0, m32 = 0;
};
// SF_VIEWPORT's matrix: m00 = width / 2, m11 = height / 2 (negated with `y_flip`, for a framebuffer whose origin is the lower left;
// the translate is then mirrored about `framebuffer_height`), m30/m31 the viewport centre; depth: OpenGL m22 = (max - min) / 2,
// m32 = (max + min) / 2, Direct3D m22 = max - min, m32 = min.
ViewportTransform viewport_transform(const Viewport& viewport, ApiMode mode, bool y_flip, uint32_t framebuffer_height);

struct GuardBand {
  float x_min = 0, x_max = 0, y_min = 0, y_max = 0;
};
// The computation of 11.4 with (x_min, y_min) to (x_max, y_max) the rendered framebuffer area: the odd-dimension erratum, a zero scale,
// the render area, the 16384-pixel square, the conversion to viewport units (with the y flip).
GuardBand guard_band(const ViewportTransform& t, uint32_t x_min, uint32_t y_min, uint32_t x_max, uint32_t y_max);

struct ViewportPointers {
  uint32_t cc = 0, sf = 0, clip = 0;   // offsets from the dynamic state base
};
struct ViewportSet {
  ArrayView<const Viewport> viewports;   // 1 to 16
  ApiMode mode = ApiMode::OpenGl;
  bool y_flip = false;
  uint32_t framebuffer_width = 1, framebuffer_height = 1;   // the render area for the guard band, 1 to 8192
};
// The CC_VIEWPORT, SF_VIEWPORT and CLIP_VIEWPORT arrays (32-byte aligned). BadArgument for a bad set, NoSpace when the buffer is full.
[[nodiscard]] intel_mem::MemStatus write_viewports(StateBuffer& state, const ViewportSet& set, ViewportPointers* out);
inline constexpr uint32_t kViewportPointersDwords = 4;
// 3DSTATE_VIEWPORT_STATE_POINTERS with all three change bits.
[[nodiscard]] intel_mem::MemStatus emit_viewport_pointers(intel_mem::IntelMemCommandWriter& w, const ViewportPointers& pointers);

// ---------------------------------------------------------------- scissor (11.4 item 15)

struct Scissor {
  bool enabled = false;          // off: the full framebuffer
  uint32_t x = 0, y = 0, width = 0, height = 0;
};
// One SCISSOR_RECT per viewport (64-byte aligned array; maxima inclusive, an empty rectangle as a minimum above the maximum, clipped to
// the framebuffer). `scissors.size()` is the viewport count (1 to 16).
[[nodiscard]] intel_mem::MemStatus write_scissors(StateBuffer& state, ArrayView<const Scissor> scissors, uint32_t framebuffer_width,
                                                  uint32_t framebuffer_height, uint32_t* offset);
inline constexpr uint32_t kScissorPointersDwords = 2;
[[nodiscard]] intel_mem::MemStatus emit_scissor_pointers(intel_mem::IntelMemCommandWriter& w, uint32_t offset);

// ---------------------------------------------------------------- blend, colour calculator, depth/stencil (11.4 item 5)

// Values are those of the State companion's enumerations (state::x3d_color_buffer_blend_factor and the others).
struct BlendTarget {
  bool blend = false;
  uint8_t source = 1, destination = 17, function = 0;               // ONE, ZERO, ADD
  bool independent_alpha = false;
  uint8_t source_alpha = 1, destination_alpha = 17, alpha_function = 0;
  bool logic_op = false;
  uint8_t logic_function = 12;                                       // COPY
  uint8_t write_disable = 0;                                         // bit 0 red, 1 green, 2 blue, 3 alpha
  bool pre_blend_clamp = false, post_blend_clamp = false;
  uint8_t clamp_range = 0;                                           // UNORM, SNORM, RTFORMAT
};
struct BlendDesc {
  ArrayView<const BlendTarget> targets;   // one per render target; none: one entry for the null target (at least one, 11.4)
  // The per-draw parts that BLEND_STATE carries in each entry on this generation: written into every entry.
  bool alpha_test = false;
  uint8_t alpha_test_function = 0;
  bool alpha_to_coverage = false, alpha_to_coverage_dither = false, alpha_to_one = false;
  bool dither = false;
};
[[nodiscard]] intel_mem::MemStatus write_blend(StateBuffer& state, const BlendDesc& desc, uint32_t* offset);

struct ColorCalcDesc {
  uint8_t stencil_reference = 0, back_stencil_reference = 0;
  float alpha_reference = 0;          // written as FLOAT32 (alpha test format 1)
  float blend_constant[4] = {0, 0, 0, 0};
};
[[nodiscard]] intel_mem::MemStatus write_color_calc(StateBuffer& state, const ColorCalcDesc& desc, uint32_t* offset);

struct StencilFace {
  uint8_t function = 0;   // ALWAYS
  uint8_t fail = 0, depth_fail = 0, pass = 0;   // KEEP
  uint8_t test_mask = 0xFF, write_mask = 0xFF;
};
struct DepthStencilDesc {
  bool depth_test = false, depth_write = false;
  uint8_t depth_function = 2;   // LESS
  bool stencil_test = false, stencil_write = false, double_sided = false;
  StencilFace front, back;
};
[[nodiscard]] intel_mem::MemStatus write_depth_stencil(StateBuffer& state, const DepthStencilDesc& desc, uint32_t* offset);

// 3DSTATE_CC_STATE_POINTERS: the three pointers with the change bit (or, for COLOR_CALC_STATE, the valid bit) of those that changed.
struct CcPointers {
  uint32_t blend = 0, depth_stencil = 0, color_calc = 0;
  bool blend_changed = false, depth_stencil_changed = false, color_calc_changed = false;
};
inline constexpr uint32_t kCcPointersDwords = 4;
[[nodiscard]] intel_mem::MemStatus emit_cc_pointers(intel_mem::IntelMemCommandWriter& w, const CcPointers& pointers);

// 3DSTATE_BINDING_TABLE_POINTERS and 3DSTATE_SAMPLER_STATE_POINTERS (offsets from the surface / dynamic state base, 32-byte aligned)
// with the change bit of each stage that changed.
struct StagePointers {
  uint32_t vs = 0, gs = 0, ps = 0;
  bool vs_changed = true, gs_changed = true, ps_changed = true;
};
inline constexpr uint32_t kStagePointersDwords = 4;
[[nodiscard]] intel_mem::MemStatus emit_binding_table_pointers(intel_mem::IntelMemCommandWriter& w, const StagePointers& pointers);
[[nodiscard]] intel_mem::MemStatus emit_sampler_pointers(intel_mem::IntelMemCommandWriter& w, const StagePointers& pointers);

// ---------------------------------------------------------------- multisampling (11.4 item 8)

// The standard 4x pattern in 1/16 pixel (the document names the source of the positions without giving them; the status file
// records where they come from).
struct SamplePosition {
  uint8_t x, y;   // 0 to 15
};
inline constexpr SamplePosition kStandard4x[4] = {{6, 2}, {14, 6}, {2, 10}, {10, 14}};
// 3DSTATE_MULTISAMPLE (1 or 4 samples, pixel location CENTER, the 4x positions) and 3DSTATE_SAMPLE_MASK (`mask`, the low bits of
// the sample count).
inline constexpr uint32_t kMultisampleDwords = 3 + 2;
[[nodiscard]] intel_mem::MemStatus emit_multisample(intel_mem::IntelMemCommandWriter& w, uint32_t samples, uint32_t mask,
                                                    const SamplePosition (&positions)[4] = kStandard4x);

// The multisample rasterisation mode that 3DSTATE_SF and 3DSTATE_WM must agree on: OFF_PIXEL for one sample or when multisampling is
// off, ON_PATTERN otherwise.
constexpr uint32_t multisample_rasterization(uint32_t samples, bool multisample_enabled) {
  return samples > 1 && multisample_enabled ? cmd::x3dstate_wm::kMultisampleRasterizationMode_MsrastmodeOnPattern
                                            : cmd::x3dstate_wm::kMultisampleRasterizationMode_MsrastmodeOffPixel;
}

// ---------------------------------------------------------------- provoking vertex (11.4)

enum class ProvokingVertex : uint8_t { First, Last };
struct ProvokingSelects {
  uint32_t triangle_strip_list, triangle_fan, line_strip_list;
};
// First-vertex convention: fan 1, others 0; last-vertex: triangle list/strip 2, fan 2, line 1.
constexpr ProvokingSelects provoking_selects(ProvokingVertex convention) {
  return convention == ProvokingVertex::First ? ProvokingSelects{0, 1, 0} : ProvokingSelects{2, 2, 1};
}

// ---------------------------------------------------------------- 3DSTATE_CLIP (11.4 item 10)

struct ClipDesc {
  ApiMode mode = ApiMode::OpenGl;
  bool enabled = true;                  // false: the clipper is bypassed (clears and blits, 11.11)
  bool depth_clip = true;               // viewport Z clip test
  uint8_t user_clip_distances = 0;      // enable bitmask
  ProvokingVertex provoking = ProvokingVertex::Last;
  uint32_t viewport_count = 1;          // 1 to 16
  bool reject_all = false;              // rasterisation discarded
  bool non_perspective_barycentrics = false;
};
inline constexpr uint32_t kClipDwords = 4;
[[nodiscard]] intel_mem::MemStatus emit_clip(intel_mem::IntelMemCommandWriter& w, const ClipDesc& desc);

// ---------------------------------------------------------------- push constants (11.4)

enum class Stage : uint8_t { Vertex, Geometry, Pixel };
// 3DSTATE_CONSTANT_VS / GS / PS with buffer 0: `bytes` (a multiple of 32, 32 to 1024) at `offset` from the dynamic state base (32-byte
// aligned). bytes == 0: no constants (buffer 0 not valid).
inline constexpr uint32_t kConstantDwords = 5;
[[nodiscard]] intel_mem::MemStatus emit_constants(intel_mem::IntelMemCommandWriter& w, Stage stage, uint32_t offset, uint32_t bytes);

// ---------------------------------------------------------------- kernels and scratch (11.4)

struct Scratch {
  uint32_t bytes_per_thread = 0;   // 0: none; otherwise a power of two from 1 KiB to 2 MiB
  uint64_t address = 0;            // a buffer of bytes_per_thread * maximum thread count, 1 KiB aligned
  uint64_t size = 0;
};
// The per-thread scratch field (log2(bytes) - 10). False when the size is not one the field can hold or the buffer is too small for
// `threads` threads.
[[nodiscard]] bool scratch_field(const Scratch& scratch, uint32_t threads, uint32_t* field);

struct VsDesc {
  bool enabled = true;                 // false only for clears and blits (11.11): the VUE is then the vertex fetcher's output
  uint32_t kernel = 0;                 // offset from the instruction base, 64-byte aligned
  uint32_t binding_table_entries = 0;  // 0 to 255
  bool alternate_float_mode = false;
  uint32_t grf_start = 1;              // dispatch GRF start register for URB data, 0 to 31
  uint32_t urb_read_length = 1;        // pairs of vec4 slots, 1 to 63
  Scratch scratch;
};
// 3DSTATE_VS (maximum threads = tier limit - 1, statistics and enable on; read offset 0), then the PIPE_CONTROL of 11.4 item 11 with
// depth stall, instruction and state cache invalidate (with the preamble a depth stall needs; `scratch_address` is its target).
inline constexpr uint32_t kVsDwords = 6 + kPreambleDwords + 4;
[[nodiscard]] intel_mem::MemStatus emit_vs(intel_mem::IntelMemCommandWriter& w, const TierLimits& limits, const VsDesc& desc,
                                           uint64_t scratch_address);

enum class GsKind : uint8_t { None, User, StreamOutput };
struct GsDesc {
  GsKind kind = GsKind::None;
  uint32_t kernel = 0;
  uint32_t binding_table_entries = 0;
  bool alternate_float_mode = false;
  uint32_t grf_start = 1;              // User: from the kernel; StreamOutput: 2 (forced); None: 1 (forced)
  uint32_t urb_read_length = 1;        // from the kernel, 1 to 63
  bool writes_stream_output = false;   // User: the kernel writes stream output
  bool stream_output_active = false;
  uint32_t vertices_per_primitive = 1; // StreamOutput: the SVBI post-increment value, 1 to 3
  // GS_INVOCATION_COUNT and GS_PRIMITIVES_COUNT (11.10) count this stage's threads: off for the driver's stream-output kernel, which is
  // no geometry shader of the API's.
  bool statistics = true;
  Scratch scratch;
};
inline constexpr uint32_t kGsDwords = 7;
[[nodiscard]] intel_mem::MemStatus emit_gs(intel_mem::IntelMemCommandWriter& w, const TierLimits& limits, const GsDesc& desc);

// ---------------------------------------------------------------- 3DSTATE_SF (11.4 item 13)

// One pixel shader input.
struct SfInput {
  enum class Source : uint8_t {
    Vue,         // VUE slot `slot`
    TwoSided,    // front colour at `slot`, back colour at `slot + 1` (INPUTATTR_FACING)
    Missing,     // not produced by the vertex pipeline: all four components overridden with the primitive ID source
    Header,      // layer or viewport index from the header slot `slot`: the components not in `components` overridden to 0
  };
  Source source = Source::Vue;
  uint32_t slot = 0;          // absolute VUE slot
  uint8_t components = 0xF;   // Header: which components come from the slot (bit 0 x ... bit 3 w)
  bool flat = false;          // constant interpolation
  bool point_sprite = false;
};

enum class FillMode : uint8_t { Solid = 0, Wireframe = 1, Point = 2 };
enum class CullMode : uint8_t { Both = 0, None = 1, Front = 2, Back = 3 };

struct SfDesc {
  ArrayView<const SfInput> inputs;   // 0 to 16
  bool point_sprite_origin_lower_left = false;
  bool viewport_transform = true;    // false for clears and blits (11.11)
  bool front_ccw = true;
  FillMode front_fill = FillMode::Solid, back_fill = FillMode::Solid;
  CullMode cull = CullMode::None;
  bool depth_offset_solid = false, depth_offset_wireframe = false, depth_offset_point = false;
  float depth_offset_constant = 0;   // API units: written doubled
  float depth_offset_scale = 0, depth_offset_clamp = 0;
  float line_width = 1;              // pixels: u3.7
  bool antialiasing = false;
  uint32_t line_end_cap = 1;         // LineEndCapAntialiasingRegionWidth: 0 = 0.5, 1 = 1.0 pixels, 2 = 2.0, 3 = 4.0
  bool last_pixel = false;
  uint32_t samples = 1;
  bool multisample = true;
  float point_width = 1;             // u8.3, 0.125 to 255.875
  bool point_width_from_state = true;
  ProvokingVertex provoking = ProvokingVertex::Last;
};
struct SfPlan {
  uint32_t read_offset = 0;          // in slot pairs
  uint32_t read_length = 1;          // in slot pairs, from the highest selected source (the erratum)
  uint32_t source[16] = {};          // relative source attribute per input
};
// The URB read window and relative sources: offset = half the first slot used, length = ceil((highest selected source + 1) / 2).
[[nodiscard]] bool plan_sf_inputs(ArrayView<const SfInput> inputs, SfPlan* plan);
inline constexpr uint32_t kSfDwords = 20;
[[nodiscard]] intel_mem::MemStatus emit_sf(intel_mem::IntelMemCommandWriter& w, const SfDesc& desc);

// ---------------------------------------------------------------- 3DSTATE_WM (11.4 item 14)

enum class HizOperation : uint8_t { None, DepthClear, DepthResolve, HizResolve };

struct PsKernel {
  bool present = false;
  uint32_t offset = 0;       // from the instruction base, 64-byte aligned
  uint32_t grf_start = 0;    // dispatch GRF start register for constant/setup data, 0 to 127
};
struct WmDesc {
  PsKernel simd8, simd16, simd32;
  uint32_t binding_table_entries = 0;
  bool alternate_float_mode = false;
  // What decides thread dispatch and "kills pixel".
  bool writable_render_target = false;
  bool writes_depth = false, discards = false, writes_sample_mask = false, side_effects = false;
  bool alpha_test = false, alpha_to_coverage = false;
  bool uses_source_depth = false, uses_source_w = false, dual_source_blend = false;
  uint32_t sf_outputs = 0;           // 0 to 16
  uint32_t barycentric_modes = 0;    // the six-bit mask of the barycentric sets
  bool per_sample_shading = false;
  bool line_stipple = false, polygon_stipple = false;
  uint32_t samples = 1;
  bool multisample = true;
  HizOperation hiz = HizOperation::None;
  Scratch scratch;
};
// Which kernel each of the three pointers holds (11.4: pointer 0 the 8-wide kernel, or the only one of 16 and 32; pointer 1 the
// 32-wide kernel and pointer 2 the 16-wide one when another width is also enabled).
struct WmKernelSlots {
  PsKernel slot[3];
};
WmKernelSlots wm_kernel_slots(const WmDesc& desc);
inline constexpr uint32_t kWmDwords = 9;
[[nodiscard]] intel_mem::MemStatus emit_wm(intel_mem::IntelMemCommandWriter& w, const TierLimits& limits, const WmDesc& desc);

// ---------------------------------------------------------------- the rest of 11.4

inline constexpr uint32_t kVfStatisticsDwords = 1;
[[nodiscard]] intel_mem::MemStatus emit_vf_statistics(intel_mem::IntelMemCommandWriter& w, bool enable);
// 3DSTATE_DRAWING_RECTANGLE: (0, 0) to (width - 1, height - 1), origin (0, 0); width and height 1 to 8192.
inline constexpr uint32_t kDrawingRectangleDwords = 4;
[[nodiscard]] intel_mem::MemStatus emit_drawing_rectangle(intel_mem::IntelMemCommandWriter& w, uint32_t width, uint32_t height);
// 3DSTATE_POLY_STIPPLE_PATTERN: the 32 rows of the pattern.
inline constexpr uint32_t kPolyStippleDwords = 33;
[[nodiscard]] intel_mem::MemStatus emit_poly_stipple(intel_mem::IntelMemCommandWriter& w, const uint32_t (&rows)[32]);
// 3DSTATE_LINE_STIPPLE: the 16-bit pattern and the repeat factor (1 to 256) with its inverse in u1.13.
inline constexpr uint32_t kLineStippleDwords = 3;
[[nodiscard]] intel_mem::MemStatus emit_line_stipple(intel_mem::IntelMemCommandWriter& w, uint16_t pattern, uint32_t repeat);

}  // namespace hardware::intel_gen6
