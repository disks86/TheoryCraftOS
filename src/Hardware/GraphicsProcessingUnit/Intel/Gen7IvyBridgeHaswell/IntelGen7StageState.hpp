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

// The per-stage state of docs/Hardware/Intel/Gen7IvyBridgeHaswell.md section 11 (implementation checklist step 18: "the per-stage
// state from the Commands companion"), encoded over the generated layouts (IntelGen7Layouts.hpp) for both generations: the shader
// stages (3DSTATE_VS, _HS, _TE, _DS, _GS, _PS), stream output (3DSTATE_STREAMOUT, _SO_BUFFER), the fixed-function setup (3DSTATE_CLIP,
// _SF, _SBE, _WM, Haswell's _RAST_MULTISAMPLE), the per-stage pointer and constant commands, the dynamic state structures the pointers
// name (SF_CLIP_VIEWPORT, CC_VIEWPORT, SCISSOR_RECT, BLEND_STATE, DEPTH_STENCIL_STATE, COLOR_CALC_STATE) and the remaining small
// commands (3DSTATE_LINE_STIPPLE, _POLY_STIPPLE_PATTERN, _CHROMA_KEY, _MONOFILTER_SIZE, _VF_STATISTICS).
//
// Every encoder fills a whole command (DW0 included) or structure and checks each value against its field: a value that does not fit,
// an offset not aligned to the bits below its field, a count above the chip's limit gives BadArgument; a field that exists only on
// Haswell asked for on Ivy Bridge or Bay Trail gives Unsupported. The output is zeroed first, so a failed encode never leaves a
// half-built command behind. A disabled stage is the command with every body field 0.
//
// Values are in the hardware's units, as the Commands companion types them: offsets in bytes from their STATE_BASE_ADDRESS base, fixed
// point (u3.7, u8.3, u1.16, u0.4) as the raw integer, floats as IEEE single bit patterns (the kernel does no floating point).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Platform.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7RectDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7State.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen7IvyBridgeHaswell/IntelGen7Surface.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen7 {

enum class Stage : uint8_t { Vs, Hs, Ds, Gs, Ps };

// The chip's thread limit of a shader stage (section 1, execution resources).
uint32_t max_stage_threads(const Gen7Variant& variant, Stage stage);
// The Per-Thread Scratch Space field of the 3D stages: log2(bytes) - 10 (0 = 1 KiB to 11 = 2 MiB). False for 0 or a size that is not
// a power of two in that range. (MEDIA_VFE_STATE has its own per-chip encoding: IntelGen7Compute.)
[[nodiscard]] bool stage_scratch_field(uint32_t bytes, uint32_t* field);
// The Sampler Count field: 0 for none, then one step per four samplers (1-4, 5-8, 9-12, 13-16). False above 16.
[[nodiscard]] bool sampler_count_field(uint32_t samplers, uint32_t* field);

// The part every shader stage shares.
struct StageProgram {
  uint32_t kernel = 0;                  // instruction-base offset, 64-byte aligned
  uint32_t binding_table_entries = 0;   // 0..255
  uint32_t samplers = 0;                // 0..16
  uint32_t scratch_bytes = 0;           // per thread: 0 (none) or a power of two from 1 KiB to 2 MiB
  uint32_t scratch_base = 0;            // general-state offset, 1 KiB aligned; 0 without scratch
  uint32_t max_threads = 0;             // 0: the chip's maximum for the stage; otherwise 1 to that maximum
  bool alternate_float = false;         // floating point mode: alternate instead of IEEE 754
  bool vector_mask = false;
  bool single_program_flow = false;     // VS: single vertex dispatch; DS: single domain point dispatch
  bool software_exception = false;
  bool illegal_opcode_exception = false;
  bool mask_stack_exception = false;    // GS and PS only
  bool statistics = true;               // not in 3DSTATE_PS: the statistics bit of 3DSTATE_WM counts pixel shader invocations
  bool accesses_uav = false;            // Haswell only
  bool high_priority = false;           // Haswell (every stage); the GS on both generations
};

// Where a stage's input comes from in its URB entries (units of the hardware: 256-bit rows, GRF numbers).
struct UrbRead {
  uint32_t grf_start = 0;   // dispatch GRF start register for URB data
  uint32_t offset = 0;      // entry read offset
  uint32_t length = 0;      // entry read length
};

struct VsState {
  bool enable = false;
  StageProgram program;
  UrbRead urb;
  bool vertex_cache_disable = false;
};
inline constexpr uint32_t kVsDwords = 6;
[[nodiscard]] intel_mem::MemStatus encode_vs(const Gen7Variant& variant, const VsState& state, uint32_t (&out)[kVsDwords]);

struct HsState {
  bool enable = false;
  StageProgram program;
  UrbRead urb;
  uint32_t instances = 1;          // 1..16 (the Instance Count field holds instances - 1)
  bool include_vertex_handles = false;
  uint32_t semaphore_handle = 0;   // 12 bits (Haswell 13)
};
inline constexpr uint32_t kHsDwords = 7;
[[nodiscard]] intel_mem::MemStatus encode_hs(const Gen7Variant& variant, const HsState& state, uint32_t (&out)[kHsDwords]);

enum class TessDomain : uint8_t { Quad = 0, Tri = 1, Isoline = 2 };
enum class TessTopology : uint8_t { Point = 0, Line = 1, TriCw = 2, TriCcw = 3 };
enum class TessPartitioning : uint8_t { Integer = 0, OddFractional = 1, EvenFractional = 2 };
struct TeState {
  bool enable = false;
  bool software_tessellation = false;   // TE mode SW_TESS instead of HW_TESS
  TessDomain domain = TessDomain::Quad;
  TessTopology topology = TessTopology::Point;
  TessPartitioning partitioning = TessPartitioning::Integer;
  uint32_t max_factor_odd = 0;          // float bits
  uint32_t max_factor_not_odd = 0;      // float bits
};
inline constexpr uint32_t kTeDwords = 4;
[[nodiscard]] intel_mem::MemStatus encode_te(const TeState& state, uint32_t (&out)[kTeDwords]);

struct DsState {
  bool enable = false;
  StageProgram program;
  UrbRead urb;                      // the patch URB entry read
  bool compute_w = false;
  bool cache_disable = false;
};
inline constexpr uint32_t kDsDwords = 6;
[[nodiscard]] intel_mem::MemStatus encode_ds(const Gen7Variant& variant, const DsState& state, uint32_t (&out)[kDsDwords]);

enum class GsDispatch : uint8_t { Single = 0, DualInstance = 1, DualObject = 2 };
struct GsState {
  bool enable = false;
  StageProgram program;
  UrbRead urb;                      // grf_start is 4 bits here
  bool include_vertex_handles = false;
  uint32_t output_topology = 0;     // 3D_Prim_Topo_Type
  uint32_t output_vertex_size = 0;  // the field's units, 6 bits
  bool discard_adjacency = false;
  bool hint = false;
  bool include_primitive_id = false;
  uint32_t invocations_increment = 0;   // 5 bits
  GsDispatch dispatch = GsDispatch::Single;
  uint32_t default_stream = 0;      // 0..3
  uint32_t instance_control = 0;    // 5 bits
  uint32_t control_data_header_size = 0;   // 4 bits
  bool control_data_sid = false;    // control data format GSCTL_SID instead of GSCTL_CUT
  uint32_t semaphore_handle = 0;    // 12 bits (Haswell 13)
};
// The reorder mode bit is always set (TRAILING): section 11 sets it on both generations.
inline constexpr uint32_t kGsDwords = 7;
[[nodiscard]] intel_mem::MemStatus encode_gs(const Gen7Variant& variant, const GsState& state, uint32_t (&out)[kGsDwords]);

enum class PsRounding : uint8_t { NearestEven = 0, Up = 1, Down = 2, TowardZero = 3 };
enum class PositionOffset : uint8_t { None = 0, Centroid = 2, Sample = 3 };
struct PsState {
  StageProgram program;             // program.kernel is kernel start pointer 0
  uint32_t kernel1 = 0, kernel2 = 0;   // kernel start pointers 1 and 2, 64-byte aligned
  bool dispatch8 = false, dispatch16 = false, dispatch32 = false;   // at least one (the hardware needs a dispatch mode)
  uint32_t grf_start[3] = {};       // dispatch GRF start for constant/setup data of kernels 0, 1, 2 (7 bits each)
  PositionOffset position_offset = PositionOffset::None;
  PsRounding rounding = PsRounding::NearestEven;
  bool denormals_retained = false;
  bool render_target_resolve = false;   // at most one of resolve and fast clear
  bool render_target_fast_clear = false;
  bool dual_source_blend = false;
  bool omask_to_render_target = false;
  bool attributes = false;          // attribute enable
  bool push_constants = false;
  uint32_t sample_mask = 0xff;      // Haswell only: anything else than 0xff on Ivy Bridge / Bay Trail is Unsupported
};
inline constexpr uint32_t kPsDwords = 8;
[[nodiscard]] intel_mem::MemStatus encode_ps(const Gen7Variant& variant, const PsState& state, uint32_t (&out)[kPsDwords]);

// --- Stream output ----------------------------------------------------------------------------------------------------------------

struct StreamOutState {
  bool enable = false;              // SO function enable
  bool rendering_disable = false;
  uint32_t render_stream = 0;       // 0..3
  bool reorder_trailing = false;
  bool statistics = false;
  uint32_t buffer_mask = 0;         // SO buffer enables 0..3
  uint32_t read_offset[4] = {};     // per stream, 0 or 1
  uint32_t read_length[4] = {};     // per stream, 5 bits
};
inline constexpr uint32_t kStreamOutDwords = 3;
[[nodiscard]] intel_mem::MemStatus encode_streamout(const StreamOutState& state, uint32_t (&out)[kStreamOutDwords]);

struct SoBuffer {
  uint32_t index = 0;       // 0..3
  uint32_t address = 0;     // dword aligned
  uint32_t bytes = 0;       // the end address is address + bytes rounded up to a dword (exclusive): > 0, no 4 GiB wrap
  uint32_t pitch = 0;       // bytes, 12 bits
  uint8_t mocs = 0;
};
inline constexpr uint32_t kSoBufferDwords = 4;
[[nodiscard]] intel_mem::MemStatus encode_so_buffer(const SoBuffer& buffer, uint32_t (&out)[kSoBufferDwords]);

// --- Fixed-function setup ---------------------------------------------------------------------------------------------------------

enum class CullMode : uint8_t { Both = 0, None = 1, Front = 2, Back = 3 };
enum class ClipMode : uint8_t { Normal = 0, RejectAll = 3, AcceptAll = 4 };
struct ProvokingVertex {
  uint32_t triangle_fan = 0;        // 0..2
  uint32_t line = 0;                // 0..1
  uint32_t triangle = 0;            // 0..2
};
struct ClipState {
  bool enable = false;
  ClipMode mode = ClipMode::Normal;
  bool api_d3d = false;
  bool statistics = true;
  uint32_t user_clip_cull_mask = 0;   // 8 bits
  uint32_t user_clip_test_mask = 0;   // 8 bits
  CullMode cull = CullMode::None;
  bool early_cull = false;
  bool subpixel_4bit = false;
  bool front_ccw = false;
  ProvokingVertex provoking;
  bool non_perspective_barycentric = false;
  bool perspective_divide_disable = false;
  bool guardband_test = false;
  bool viewport_z_test = false;
  bool viewport_xy_test = false;
  uint32_t max_viewport_index = 0;    // 0..15
  bool force_zero_rta_index = false;
  uint32_t min_point_width = 0;       // u8.3
  uint32_t max_point_width = 0;       // u8.3, at least the minimum
};
inline constexpr uint32_t kClipDwords = 4;
[[nodiscard]] intel_mem::MemStatus encode_clip(const ClipState& state, uint32_t (&out)[kClipDwords]);

enum class FillMode : uint8_t { Solid = 0, Wireframe = 1, Point = 2 };
struct SfState {
  bool front_ccw = false;
  bool viewport_transform = true;
  FillMode front_fill = FillMode::Solid, back_fill = FillMode::Solid;
  bool depth_offset_point = false, depth_offset_wireframe = false, depth_offset_solid = false;
  bool statistics = true;
  bool legacy_depth_bias = false;
  DepthFormat depth_format = DepthFormat::D16Unorm;   // the bound depth buffer's (D16 when none: section 11)
  uint32_t msaa_raster_mode = 0;      // 0..3 (OFF_PIXEL, OFF_PATTERN, ON_PIXEL, ON_PATTERN)
  bool scissor = false;
  uint32_t line_end_cap_width = 0;    // 0..3 (0.5, 1, 2, 4 pixels)
  uint32_t line_width = 0;            // u3.7
  CullMode cull = CullMode::None;
  bool antialiasing = false;
  uint32_t point_width = 0;           // u8.3
  bool point_width_from_state = false;
  bool subpixel_4bit = false;
  bool aa_line_distance_true = false;
  ProvokingVertex provoking;
  bool last_pixel = false;
  uint32_t depth_offset_constant = 0, depth_offset_scale = 0, depth_offset_clamp = 0;   // float bits
  bool rt_independent_rasterization = false;   // Haswell only
  bool line_stipple = false;                   // Haswell only (Ivy Bridge / Bay Trail: 3DSTATE_WM)
};
inline constexpr uint32_t kSfDwords = 7;
[[nodiscard]] intel_mem::MemStatus encode_sf(const Gen7Variant& variant, const SfState& state, uint32_t (&out)[kSfDwords]);

struct SbeAttribute {
  uint32_t source = 0;              // 0..31
  uint32_t swizzle_select = 0;      // 0..3 (INPUTATTR, _FACING, _W, _FACING_W)
  uint32_t constant_source = 0;     // 0..3 (0000, 0001 float, 1111 float, primitive ID)
  bool swizzle_control = false;
  uint32_t override_mask = 0;       // component overrides x, y, z, w (bit 0 = x)
};
inline constexpr uint32_t kSbeOverrides = 16, kMaxSbeAttributes = 32;
struct SbeState {
  uint32_t attributes = 0;          // number of SF output attributes, 0..32
  UrbRead urb;                      // offset and length only (grf_start unused); length 5 bits
  bool swizzle_enable = false;
  bool swizzle_high = false;        // the overrides apply to attributes 16..31 (SWIZ_16_31)
  bool point_origin_lower_left = false;
  SbeAttribute overrides[kSbeOverrides];
  uint32_t point_sprite_enables = 0;
  uint32_t constant_interpolation = 0;
  uint32_t wrap_shortest[kSbeOverrides] = {};   // 4 bits each
};
inline constexpr uint32_t kSbeDwords = 14;
[[nodiscard]] intel_mem::MemStatus encode_sbe(const SbeState& state, uint32_t (&out)[kSbeDwords]);

enum class EarlyDepthStencil : uint8_t { Normal = 0, PsExec = 1, PrePs = 2 };
enum class ComputedDepth : uint8_t { Off = 0, On = 1, OnGreaterEqual = 2, OnLessEqual = 3 };
enum class ZwInterpolation : uint8_t { Pixel = 0, Centroid = 2, Sample = 3 };
struct WmState {
  bool thread_dispatch = false;
  bool statistics = true;
  uint32_t msaa_raster_mode = 0;          // 0..3
  bool per_pixel_dispatch = true;         // multisample dispatch mode: per pixel (false: per sample)
  bool point_rule_upper_right = false;
  bool line_stipple = false;
  bool polygon_stipple = false;
  uint32_t line_aa_width = 0;             // 0..3
  uint32_t line_end_cap_width = 0;        // 0..3
  bool uses_input_coverage = false;
  uint32_t barycentric_modes = 0;         // 6 bits: perspective pixel/centroid/sample, linear pixel/centroid/sample
  ZwInterpolation position_zw = ZwInterpolation::Pixel;
  bool uses_source_w = false;
  bool uses_source_depth = false;
  EarlyDepthStencil early_depth = EarlyDepthStencil::Normal;
  ComputedDepth computed_depth = ComputedDepth::Off;
  bool kills_pixel = false;
  bool legacy_diamond_line = false;
  bool depth_clear = false, depth_resolve = false, hiz_resolve = false;   // at most one
  bool rt_independent_rasterization = false;   // Haswell only
  bool ps_uav_only = false;                    // Haswell only
};
inline constexpr uint32_t kWmDwords = 3;
[[nodiscard]] intel_mem::MemStatus encode_wm(const Gen7Variant& variant, const WmState& state, uint32_t (&out)[kWmDwords]);

// Haswell 3DSTATE_RAST_MULTISAMPLE: the rasterization sample count (1, 2, 4, 8 or 16) and the position of each of those samples in
// sixteenths of a pixel (u0.4: 0..15; IntelGen7Surface's SamplePosition); samples past the count are 0. Unsupported elsewhere.
inline constexpr uint32_t kRastSamples = 16, kRastMultisampleDwords = 6;
[[nodiscard]] intel_mem::MemStatus encode_rast_multisample(const Gen7Variant& variant, ArrayView<const SamplePosition> positions,
                                                           uint32_t (&out)[kRastMultisampleDwords]);

// --- Pointer and constant commands --------------------------------------------------------------------------------------------------

inline constexpr uint32_t kPointerDwords = 2;
// 3DSTATE_BINDING_TABLE_POINTERS_xS: a surface-state offset, 32-byte aligned and below 64 KiB.
[[nodiscard]] intel_mem::MemStatus encode_binding_table_pointer(Stage stage, uint32_t offset, uint32_t (&out)[kPointerDwords]);
// 3DSTATE_SAMPLER_STATE_POINTERS_xS: a dynamic-state offset, 32-byte aligned.
[[nodiscard]] intel_mem::MemStatus encode_sampler_state_pointer(Stage stage, uint32_t offset, uint32_t (&out)[kPointerDwords]);
enum class StatePointer : uint8_t {
  SfClipViewport,   // 64-byte aligned
  CcViewport,       // 32-byte aligned
  Scissor,          // 32-byte aligned
  Blend,            // 64-byte aligned (bit 0 must be one)
  DepthStencil,     // 64-byte aligned (bit 0 must be one)
  ColorCalc,        // 64-byte aligned (bit 0 must be one)
};
[[nodiscard]] intel_mem::MemStatus encode_state_pointer(StatePointer which, uint32_t offset, uint32_t (&out)[kPointerDwords]);
// 3DSTATE_CONSTANT_xS with the slot rules of section 11 (encode_constants).
inline constexpr uint32_t kConstantDwords = 7;
[[nodiscard]] intel_mem::MemStatus encode_constant_command(const Gen7Variant& variant, Stage stage, ArrayView<const ConstantRange> ranges,
                                                           uint8_t mocs, uint32_t (&out)[kConstantDwords]);

// --- Dynamic state structures -----------------------------------------------------------------------------------------------------

// SF_CLIP_VIEWPORT (16 dwords, 64 bytes): the viewport transform and the guardband, float bits.
struct SfClipViewport {
  uint32_t m00 = 0, m11 = 0, m22 = 0, m30 = 0, m31 = 0, m32 = 0;
  uint32_t guardband_x_min = 0, guardband_x_max = 0, guardband_y_min = 0, guardband_y_max = 0;
};
inline constexpr uint32_t kSfClipViewportDwords = 16, kMaxViewports = 16;
void encode_sf_clip_viewport(const SfClipViewport& viewport, uint32_t (&out)[kSfClipViewportDwords]);
// CC_VIEWPORT (2 dwords): the depth range, float bits.
inline constexpr uint32_t kCcViewportDwords = 2;
void encode_cc_viewport(uint32_t min_depth, uint32_t max_depth, uint32_t (&out)[kCcViewportDwords]);
// SCISSOR_RECT (2 dwords): inclusive pixel bounds, 16 bits each.
inline constexpr uint32_t kScissorDwords = 2;
[[nodiscard]] intel_mem::MemStatus encode_scissor(uint32_t x_min, uint32_t y_min, uint32_t x_max, uint32_t y_max,
                                                  uint32_t (&out)[kScissorDwords]);

// One BLEND_STATE entry (2 dwords; BLEND_STATE is one per render target, up to 8). Factors and functions are the values of the
// 3D_Color_Buffer_Blend_Factor / _Function enumerations, the tests of 3D_Compare_Function, the logic op of 3D_Logic_Op_Function.
struct BlendEntry {
  bool blend = false;
  bool independent_alpha = false;
  uint32_t src_color = 1, dst_color = 17, color_function = 0;   // ONE, ZERO, ADD
  uint32_t src_alpha = 1, dst_alpha = 17, alpha_function = 0;
  bool pre_blend_clamp = false, post_blend_clamp = false;
  uint32_t clamp_range = 0;           // 0..2 (UNORM, SNORM, RT format)
  bool dither = false;
  uint32_t dither_x = 0, dither_y = 0;   // 0..3
  bool alpha_test = false;
  uint32_t alpha_test_function = 0;
  bool logic_op = false;
  uint32_t logic_op_function = 0;
  uint32_t write_disable = 0;         // bit 0 red, 1 green, 2 blue, 3 alpha
  bool alpha_to_coverage = false, alpha_to_coverage_dither = false, alpha_to_one = false;
};
inline constexpr uint32_t kBlendEntryDwords = 2, kMaxRenderTargets = 8;
[[nodiscard]] intel_mem::MemStatus encode_blend_entry(const BlendEntry& entry, uint32_t (&out)[kBlendEntryDwords]);

struct StencilFace {
  uint32_t function = 0;              // 3D_Compare_Function
  uint32_t fail = 0, depth_fail = 0, pass = 0;   // 3D_Stencil_Operation
  uint32_t test_mask = 0xff, write_mask = 0xff;
};
struct DepthStencil {
  bool depth_test = false;
  uint32_t depth_function = 0;
  bool depth_write = false;
  bool stencil_test = false;
  bool stencil_write = false;
  bool double_sided = false;
  StencilFace front, back;
};
inline constexpr uint32_t kDepthStencilDwords = 3;
[[nodiscard]] intel_mem::MemStatus encode_depth_stencil(const DepthStencil& state, uint32_t (&out)[kDepthStencilDwords]);

struct ColorCalc {
  uint32_t stencil_reference = 0, back_stencil_reference = 0;   // 8 bits
  bool alpha_reference_float = false;   // alpha test format: FLOAT32 instead of UNORM8
  uint32_t alpha_reference = 0;         // 0..255 (UNORM8) or float bits
  bool round_disable = false;
  uint32_t blend_constant[4] = {};      // float bits, RGBA
};
inline constexpr uint32_t kColorCalcDwords = 6;
[[nodiscard]] intel_mem::MemStatus encode_color_calc(const ColorCalc& state, uint32_t (&out)[kColorCalcDwords]);

// --- Small commands ---------------------------------------------------------------------------------------------------------------

struct LineStipple {
  uint32_t pattern = 0xffff;          // 16 bits
  uint32_t repeat = 1;                // 1..511
  bool modify_current = false;
  uint32_t current_index = 0;         // 0..15
  uint32_t current_repeat = 0;        // 9 bits
};
// The inverse repeat count (u1.16) is computed: round(65536 / repeat).
inline constexpr uint32_t kLineStippleDwords = 3;
[[nodiscard]] intel_mem::MemStatus encode_line_stipple(const LineStipple& stipple, uint32_t (&out)[kLineStippleDwords]);
inline constexpr uint32_t kPolyStippleRows = 32, kPolyStipplePatternDwords = 33;
void encode_poly_stipple_pattern(const uint32_t (&rows)[kPolyStippleRows], uint32_t (&out)[kPolyStipplePatternDwords]);
inline constexpr uint32_t kChromaKeyDwords = 4;
[[nodiscard]] intel_mem::MemStatus encode_chroma_key(uint32_t table_index, uint32_t low, uint32_t high, uint32_t (&out)[kChromaKeyDwords]);
inline constexpr uint32_t kMonofilterDwords = 2;
[[nodiscard]] intel_mem::MemStatus encode_monofilter_size(uint32_t width, uint32_t height, uint32_t (&out)[kMonofilterDwords]);
uint32_t encode_vf_statistics(bool enable);

// --- Re-emission after a state change -----------------------------------------------------------------------------------------------

inline constexpr uint32_t kStages = 5, kStatePointers = 6;
// The pointers and constants a pipeline uses, for re-emission (bit n of a mask is Stage / StatePointer n).
struct PipelinePointers {
  uint32_t binding_table_stages = 0;
  uint32_t binding_table[kStages] = {};
  uint32_t sampler_stages = 0;
  uint32_t sampler_state[kStages] = {};
  uint32_t state_mask = 0;
  uint32_t state[kStatePointers] = {};
  uint32_t constant_stages = 0;
  ConstantRange constants[kStages][kConstantSlots] = {};
  uint32_t constant_count[kStages] = {};
  uint8_t constant_mocs = 0;
};
inline constexpr uint32_t kPipelinePointersMaxDwords = 2 * kStages + 2 * kStages + 2 * kStatePointers + kConstantDwords * kStages;
// The commands the emitter's dirty bits ask for after STATE_BASE_ADDRESS or a push-constant allocation (section 11): kBindingTables
// the binding table pointers, kDynamicPointers the sampler and state pointers, kConstants the constant commands; with `all`, every
// pointer the set names. On success the bits are cleaned. All or nothing: BadArgument (a pointer or range that does not encode, a
// mask naming a stage that does not exist) and NoSpace leave the writer and the dirty bits as they were.
[[nodiscard]] intel_mem::MemStatus emit_pipeline_pointers(intel_mem::IntelMemCommandWriter& writer, IntelGen7StateEmitter& emitter,
                                                          const PipelinePointers& pointers, bool all);

}  // namespace hardware::intel_gen7
