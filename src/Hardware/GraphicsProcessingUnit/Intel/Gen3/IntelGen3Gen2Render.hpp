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

// The fixed-function 3D engine of the Gen2 chips (i830M, 845G, 852GM/855GM/854, 865G): docs/Hardware/Intel/Gen3.Gen2Render.md, items
// G1 to G6 of the status file. The buffer packets with the i830 alignment rule (4.7, 8), the single-dword mode and enable packets with
// their modify enables (4.1), load state immediate 1 with S2/S3/S7/S8 (4.2) and immediate 2 with the texture map and compact blend stage
// words (4.3), the map blend packets (4.4) and the OpenGL texture environment mapped onto them, texture coordinate routing (4.5), the
// vertex format and vertex packing (4.6), fog (4.8), the transform and W state (4.9), the texture formats with the per-chip limits (5),
// the invariant state and the per-draw emission order (6), the textured copy of section 7 and a diffuse rectangle fill.
//
// Packets whose layout the Gen3 document already gives and that are identical on Gen2 (drawing rectangle, scissor, stipple, constant
// blend colour, fog colour, default values, inline primitives) are the encoders of IntelGen3State3d.hpp. Every encoder checks the whole
// packet before writing its first dword: on failure nothing is emitted.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3State3d.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Texture.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3::gen2 {

inline constexpr uint32_t kUnits = 4;        // texture map units, coordinate sets and blend stages (5)
inline constexpr uint32_t kMaxPitch = 8192;  // 4.7
inline constexpr uint32_t kMaxSize = 2048;   // 4.7, 5

// ---- 4.7 buffers ----
// Destination buffer variables bits 11:8 and 3:2 (4.7).
enum class ColorFormat : uint8_t { R8 = 0, Rgb555 = 1, Rgb565 = 2, Argb8888 = 3, Argb4444 = 8, Argb1555 = 9 };
enum class DepthFormat : uint8_t { Fixed16 = 0, Fixed24Stencil8 = 2 };
uint32_t color_format_bytes(ColorFormat format);   // 1, 2 or 4; 0 for a value that is not a format
uint32_t depth_format_bytes(DepthFormat format);   // 2 or 4; 0 otherwise

// A Gen2 colour or depth buffer: dword-aligned GGTT address below 4 GiB, pitch a multiple of 4 up to 8192, at most 2048 x 2048, rows
// inside the bound size; tiled pitches a power of two and a multiple of the tile width; no Y tiling on the 85x class (8). `cpp` 1, 2, 4.
[[nodiscard]] Status check_render_buffer(const Chip& chip, const RenderBuffer& buffer, uint32_t cpp);
// The MI_NOOPs the i830 (8) needs before a buffer info packet that would start at dword `offset` of the batch: the packet must not
// straddle a 32-byte line, so it starts on an 8-dword boundary. 0 on every other chip.
uint32_t buffer_info_padding(const Chip& chip, uint64_t offset);
inline constexpr uint32_t kBufferInfoDwords = 3;
// Buffer info (BufferId::Color or BufferId::Depth only), preceded by the i830 padding. The writer's count is taken as the offset in the
// batch, so the writer must start at the batch's first dword.
[[nodiscard]] Status emit_buffer_info(const Chip& chip, intel_mem::IntelMemCommandWriter& w, BufferId id, const RenderBuffer& buffer,
                                      uint32_t cpp);

struct DestinationVariables {
  ColorFormat color = ColorFormat::Argb8888;
  DepthFormat depth = DepthFormat::Fixed24Stencil8;
  uint8_t horizontal_bias = 8, vertical_bias = 8;   // bits 23:20, 19:16 (1/16 pixel; drivers use 8)
  bool depth_is_w = false;                          // bit 6
  bool vertical_line_stride = false;                // bit 1 (the Gen3 layout, 4.7)
  bool vertical_line_offset = false;                // bit 0, needs bit 1
};
[[nodiscard]] Status emit_destination_variables(intel_mem::IntelMemCommandWriter& w, const DestinationVariables& vars);
// A drawing rectangle change (8: "changing the drawing rectangle origin needs a pipeline flush"): MI_FLUSH with the render-cache flush
// inhibited, then the 5-dword packet. `origin_changed` false sends the packet alone.
[[nodiscard]] Status emit_drawing_rectangle_change(intel_mem::IntelMemCommandWriter& w, const DrawingRectangle& rect, bool origin_changed);

// ---- 4.1 modes and enables (every field sent with its modify enable) ----
[[nodiscard]] Status emit_modes1(intel_mem::IntelMemCommandWriter& w, BlendFunc func, BlendFactor src, BlendFactor dst);
[[nodiscard]] Status emit_modes2(intel_mem::IntelMemCommandWriter& w, uint8_t global_depth_bias, CompareFunc alpha_func, uint8_t alpha_reference);
struct ShadeModes {
  bool flat_alpha = false, flat_fog = false, flat_specular = false, flat_color = false;
};
[[nodiscard]] Status emit_modes3(intel_mem::IntelMemCommandWriter& w, CompareFunc depth_func, const ShadeModes& shade, CullMode cull);
[[nodiscard]] Status emit_modes4(intel_mem::IntelMemCommandWriter& w, LogicOp op, uint8_t stencil_test_mask, uint8_t stencil_write_mask);
struct Modes5 {
  bool flush_render_cache = false;    // bit 18
  bool flush_texture_cache = false;   // bit 16
  bool set_sprite_point = false;      // bit 23: change the sprite point texture coordinate mode
  bool sprite_point = false;          // bit 22
};
// The fixed line and point width fields (bits 15:10 and 9:0, whose enables overlap them in the headers) are never written: widths go
// through S3, whose fields do not overlap.
[[nodiscard]] Status emit_modes5(intel_mem::IntelMemCommandWriter& w, const Modes5& modes);
struct Enables1 {
  bool logic_op = false, stencil_test = false, depth_bias = false, specular_add = false, fog = false, alpha_test = false;
  bool color_blend = false, depth_test = false;
};
[[nodiscard]] Status emit_enables1(intel_mem::IntelMemCommandWriter& w, const Enables1& e);
struct Enables2 {
  bool stencil_write = false, texture_cache = true, dither = false, color_write = true, depth_write = false;
  bool write_disable_alpha = false, write_disable_red = false, write_disable_green = false, write_disable_blue = false;
};
[[nodiscard]] Status emit_enables2(intel_mem::IntelMemCommandWriter& w, const Enables2& e);
struct StencilTest {
  StencilOp fail = StencilOp::Keep, depth_fail = StencilOp::Keep, pass = StencilOp::Keep;
  CompareFunc func = CompareFunc::Always;
  uint8_t reference = 0;
};
[[nodiscard]] Status emit_stencil_test(intel_mem::IntelMemCommandWriter& w, const StencilTest& s);
[[nodiscard]] Status emit_independent_alpha_blend(intel_mem::IntelMemCommandWriter& w, const IndependentAlpha& alpha);
// Raster rules with the OpenGL point rule; provoking vertices 0 to 2 (Mesa: line strip 1, fan 2, strip 2).
struct RasterRules {
  uint8_t line_strip = 1, triangle_fan = 2, triangle_strip = 2;
};
[[nodiscard]] Status emit_raster_rules(intel_mem::IntelMemCommandWriter& w, const RasterRules& rules);
// Anti-aliasing widths: 0 = 0.5, 1 = 1.0, 2 = 2.0, 3 = 4.0 pixels.
[[nodiscard]] Status emit_antialiasing(intel_mem::IntelMemCommandWriter& w, uint8_t end_cap_width, uint8_t region_width, bool enable);

// ---- 4.6 vertex format ----
enum class CoordFormat : uint8_t { Float2 = 0, Float3 = 1, Float4 = 2, Float1 = 3 };
struct VertexFormat {
  PositionFormat position = PositionFormat::Xyz;
  bool point_width = false, diffuse = false, specular_fog = false;
  uint32_t coord_sets = 0;   // 0 to 4
  CoordFormat coords[kUnits] = {CoordFormat::Float2, CoordFormat::Float2, CoordFormat::Float2, CoordFormat::Float2};
  // VFT0 bit 5 (depth offset) is never set: no source says where the dword sits in the vertex (10).
};
[[nodiscard]] bool vertex_format_valid(const VertexFormat& format);
uint32_t vertex_dwords(const VertexFormat& format);
uint32_t coord_dwords(CoordFormat format);
uint32_t vft0_word(const VertexFormat& format);
uint32_t vft1_word(const VertexFormat& format);
[[nodiscard]] Status emit_vertex_format(intel_mem::IntelMemCommandWriter& w, const VertexFormat& format);   // VFT0 then VFT1

struct Vertex {
  float x = 0, y = 0, z = 0, w = 1;    // window coordinates; w is written as given (1/w of the clip-space vertex)
  float point_width = 1;
  uint32_t diffuse = 0;                // ARGB8888
  uint32_t specular = 0;               // RGB in bits 23:0
  uint8_t fog = 0;                     // the fog factor, the specular dword's high byte
  float coords[kUnits][4] = {};
};
// The vertex in the order of 4.6, `vertex_dwords(format)` dwords. False when the format is not valid or `out` is too small.
[[nodiscard]] bool pack_vertex(const VertexFormat& format, const Vertex& v, ArrayView<uint32_t> out);

// ---- 4.2 load state immediate 1 (S2, S3, S7, S8) ----
// S2: the number of texture coordinate sets at bit 12 (0 to 4; the width beyond the values drivers use is not documented, 10).
uint32_t s2_word(uint32_t coord_sets);
struct S3State {
  float point_width = 1.0f, line_width = 1.0f;   // the conversions of Gen3 S4, whose fields sit at the same bits (4.2)
  ShadeModes shade;
  CullMode cull = CullMode::None;
  bool specular_add = false, fog = false, local_depth_bias = false, sprite_points = false, antialiasing = false;
};
uint32_t s3_word(const S3State& state, const VertexFormat& format);
struct S8State {
  bool alpha_test = false;
  CompareFunc alpha_func = CompareFunc::Always;
  uint8_t alpha_reference = 0;
  bool depth_test = false;
  CompareFunc depth_func = CompareFunc::Less;
  bool blend = false;
  BlendFunc blend_func = BlendFunc::Add;
  BlendFactor src = BlendFactor::One, dst = BlendFactor::Zero;
  bool depth_write = false, color_write = true;
};
[[nodiscard]] bool s8_word(const S8State& state, uint32_t* word);
struct Immediate1 {
  bool has_s2 = false, has_s3 = false, has_s7 = false, has_s8 = false;
  uint32_t s2 = 0, s3 = 0, s7 = 0, s8 = 0;   // S7 bit 0: logic op enable
};
[[nodiscard]] Status emit_load_state_immediate1(intel_mem::IntelMemCommandWriter& w, const Immediate1& words);

// ---- 4.4 blend stages ----
enum class Pipe : uint8_t { Color = 0, Alpha = 1, Kill = 2 };
enum class BlendOp : uint8_t {
  Arg1 = 1, Arg2 = 2, Modulate = 3, Add = 6, AddSigned = 7, Blend = 8, BlendAndAdd = 9, Subtract = 0xa, Dot3 = 0xb, Dot4 = 0xc,
  ModulateAndAdd = 0xd, Modulate2xAndAdd = 0xe, Modulate4xAndAdd = 0xf
};
enum class BlendSource : uint8_t {
  One = 0, Factor = 1, Accumulator = 2, Diffuse = 3, Specular = 4, Current = 5, Texel0 = 6, Texel1 = 7, Texel2 = 8, Texel3 = 9,
  StageFactor = 0xe
};
struct BlendArg {
  BlendSource source = BlendSource::One;
  bool invert = false, replicate_alpha = false;
};
struct BlendPipe {
  BlendOp op = BlendOp::Arg1;
  BlendArg arg0, arg1, arg2;   // arg0 is the interpolant of BLEND (the headers' ARG0, the compact words' argument 3)
  uint8_t scale = 0;           // 0 = 1x, 1 = 2x, 2 = 4x
  bool accumulate = false;     // write the accumulator instead of the current result
};
struct BlendStage {
  BlendPipe color, alpha;
  bool last = false;
};
// The operations with a documented formula; BLEND_AND_ADD and the three MODULATE_AND_ADD forms are named only (10).
bool blend_op_defined(BlendOp op);
// The single-dword packets of one pipe: the operation, then the arguments the operation reads (ARG1; ARG2; ARG1 and ARG2; for BLEND
// ARG0, ARG1 and ARG2). Unsupported for an operation without a formula; BadArgument for a stage above 3, a scale above 2 or a source
// that is not a code of 4.4.
[[nodiscard]] Status emit_blend_pipe(intel_mem::IntelMemCommandWriter& w, uint32_t stage, Pipe pipe, const BlendPipe& p, bool last);
// Colour pipe, then alpha pipe, with the last-stage bit on both when `stage.last`.
[[nodiscard]] Status emit_blend_stage(intel_mem::IntelMemCommandWriter& w, uint32_t stage_index, const BlendStage& stage);
// Per-stage colour factor (0x1d/0x90 + stage) and the global colour factor (0x1d/0x01).
[[nodiscard]] Status emit_stage_color_factor(intel_mem::IntelMemCommandWriter& w, uint32_t stage, uint32_t argb);
[[nodiscard]] Status emit_color_factor(intel_mem::IntelMemCommandWriter& w, uint32_t argb);
// The compact TBnC/TBnA words of immediate 2 (4.3). The compact form has no select field for argument 3/0 and documents only the
// sources one, factor, diffuse, specular and texels: BLEND, an argument 0, the other sources and the counter stage are Unsupported
// there (use emit_blend_stage). Argument 0's replicate-alpha bit (TBnC bit 5) is never set.
[[nodiscard]] Status blend_stage_words(const BlendStage& stage, uint32_t* tbc, uint32_t* tba);
// One stage passing the diffuse colour and alpha (6 step 9: operation ARG1, argument 1 = diffuse, last stage).
BlendStage diffuse_stage();

// OpenGL texture environment (ARB_texture_env_combine) on one stage, with Mesa's mapping (4.4): source 0 to ARG1, source 1 to ARG2,
// source 2 to ARG0; REPLACE = ARG1, MODULATE, ADD, ADD_SIGNED, INTERPOLATE = BLEND, SUBTRACT, DOT3_RGB = DOT3, DOT3_RGBA = DOT4 on the
// colour pipe and DOT4 of three factor arguments on the alpha pipe (with the global factor 0x80808080). CONSTANT becomes the stage factor.
enum class TexEnvMode : uint8_t { Replace, Modulate, Add, AddSigned, Interpolate, Subtract, Dot3Rgb, Dot3Rgba };
enum class TexEnvSource : uint8_t { Texture, Texture0, Texture1, Texture2, Texture3, Constant, PrimaryColor, Previous };
enum class TexEnvOperand : uint8_t { SrcColor, OneMinusSrcColor, SrcAlpha, OneMinusSrcAlpha };
struct TexEnvCombine {
  TexEnvMode rgb = TexEnvMode::Modulate, alpha = TexEnvMode::Modulate;
  TexEnvSource rgb_source[3] = {TexEnvSource::Texture, TexEnvSource::Previous, TexEnvSource::Constant};
  TexEnvOperand rgb_operand[3] = {TexEnvOperand::SrcColor, TexEnvOperand::SrcColor, TexEnvOperand::SrcAlpha};
  TexEnvSource alpha_source[3] = {TexEnvSource::Texture, TexEnvSource::Previous, TexEnvSource::Constant};
  TexEnvOperand alpha_operand[3] = {TexEnvOperand::SrcAlpha, TexEnvOperand::SrcAlpha, TexEnvOperand::SrcAlpha};
  uint32_t rgb_scale = 1, alpha_scale = 1;   // 1, 2 or 4
  uint32_t constant_argb = 0;
};
struct TexEnvStage {
  BlendStage stage;
  bool uses_stage_factor = false;    // send emit_stage_color_factor(constant_argb) for this stage
  bool needs_half_factor = false;    // DOT3_RGBA: the global colour factor must be 0x80808080 (the invariant state's value)
};
// `unit` is the texture unit of the stage (TEXTURE reads its texel); `first`: PREVIOUS is the diffuse colour; `alpha_one_units` bit n:
// map n is an XRGB/XBGR or RGB-only DXT1 surface sampled through its alpha format, whose alpha is replaced by one (5).
// BadArgument for a mode, source or operand the extension does not allow (DOT3 as an alpha mode, a colour operand on the alpha side,
// a scale other than 1, 2, 4, a unit above 3). Unsupported for DOT3_RGBA with a colour operand of an alpha_one map: DOT4 would read
// the twin format's alpha, which the ONE substitute cannot replace.
[[nodiscard]] Status texenv_stage(const TexEnvCombine& env, uint32_t unit, bool first, bool last, uint8_t alpha_one_units, TexEnvStage* out);

// ---- 4.3 immediate 2, 5 texture formats ----
struct TexelCode {
  uint8_t surface = 0;     // TMnS1 bits 8:6
  uint8_t texel = 0;       // bits 5:3
  bool alpha_one = false;  // sampled through its alpha-carrying twin: the blend stage must use ONE for its alpha (5)
};
// The Gen2 code of a texture format (5). Unsupported for formats Gen2 cannot sample: the 16-bit intensity/luminance/alpha, 2101010,
// GR1616 and X8 24-bit formats of Gen3, and the formats left open (indexed, bump, DIB, 4:1:1, FXT1: absent from TextureFormat or refused
// here). XRGB8888/XBGR8888 are native on the 865G only; on the other chips they are sampled as ARGB/ABGR with alpha_one (as the X
// driver does); DXT1 without alpha is DXT1 with alpha_one.
[[nodiscard]] Status texel_code(const Chip& chip, TextureFormat format, TexelCode* out);

struct MapDesc {
  const TextureLayout* layout = nullptr;   // from texture_layout_gen2
  uint64_t address = 0;                    // GGTT address of the buffer
  uint64_t bytes = 0;                      // bound bytes
  uint32_t pitch = 0;                      // bytes: the layout's or an enlarged one
  Tiling tiling = Tiling::None;
  bool use_fence = false;                  // TMnS0 bit 1
  uint32_t base_level = 0;                 // the level TMnS0 points at (see map_words)
  TexFilter min = TexFilter::Linear, mag = TexFilter::Linear;   // nearest or linear
  MipFilter mip = MipFilter::None;
  uint32_t max_anisotropy = 1;             // above 1: anisotropic (at most 2x on these chips)
  float lod_bias = 0.0f, min_lod = 0.0f, max_lod = 1000.0f;
  uint32_t border_argb = 0;
  bool vertical_line_stride = false, vertical_line_offset = false;   // TMnS2 bits 13, 12
};
struct MapWords {
  uint32_t tm[5] = {};
  bool alpha_one = false;
};
// TMnS0 to TMnS4 (4.3) with the LOD rules of 4.3 per chip: minimum LOD in 4.4 (0 to 11), the maximum LOD in 4.2 with the pre-clamp bit
// on 855GM/865G (0 to 11.75) or a whole level on i830/845G (0 to 11), both raised to the minimum rounded up and limited to the levels
// the layout holds above the base. TMnS0 points at the base level's image (4.3, as Mesa does). The hardware walks the levels below it
// as a tree laid out from the base: for 2D maps the 915 layout stacks the levels, so the rest of the tree is exactly that; for cube
// maps the face steps depend on the base size, so a cube map with base_level > 0 and mip filtering is BadArgument (only the base image
// is read without mip filtering). On a tiled map the base image must start a tile row. The cube face enable is set
// on every map (as Mesa does) and the map format bit for cube maps. BadArgument when an address, pitch or size does not fit its field.
[[nodiscard]] Status map_words(const Chip& chip, const MapDesc& map, MapWords* out);

struct Immediate2 {
  bool has_factor = false;
  uint32_t factor = 0;
  bool has_stage[kUnits] = {};
  uint32_t tbc[kUnits] = {}, tba[kUnits] = {};
  bool has_map[kUnits] = {};
  uint32_t tm[kUnits][5] = {};
};
// Header `0x7d030000 | mask | (words - 1)`, words in mask order (factor, stages 0 to 3, maps 0 to 3). BadArgument with nothing present.
[[nodiscard]] Status emit_load_state_immediate2(intel_mem::IntelMemCommandWriter& w, const Immediate2& state);

// ---- 4.5 coordinate routing ----
enum class CoordType : uint8_t { Cartesian = 0, Homogeneous = 1, Vector = 2 };
enum class CoordMode : uint8_t { Wrap = 0, Mirror = 1, ClampEdge = 2, WrapShortest = 3, ClampBorder = 4 };
struct CoordSet {
  uint32_t unit = 0;
  bool normalized = true;
  CoordType type = CoordType::Cartesian;
  CoordMode u = CoordMode::Wrap, v = CoordMode::Wrap;
};
[[nodiscard]] Status emit_map_coord_set(intel_mem::IntelMemCommandWriter& w, const CoordSet& set);
// Unit n's coordinate source: 0 keep, 1 default, 8 + k vertex set k.
[[nodiscard]] Status emit_coord_set_bindings(intel_mem::IntelMemCommandWriter& w, const uint8_t (&sources)[kUnits]);
// Bump mapping off, coordinate set and map index as given.
[[nodiscard]] Status emit_map_texture_stream(intel_mem::IntelMemCommandWriter& w, uint32_t unit, uint32_t coord_set, uint32_t map_index);
[[nodiscard]] Status emit_map_cube(intel_mem::IntelMemCommandWriter& w, uint32_t unit, bool cube);
[[nodiscard]] Status emit_map_coord_transform_disabled(intel_mem::IntelMemCommandWriter& w, uint32_t coord_set);

// ---- 4.8 fog, 4.9 transform ----
// Fog mode: function enable, the function, source Z or W, C1 (16 bits at bit 4), C2 and the density, with the Gen3 scales (C1 1.0 =
// 1 << 13, the others 1 << 16) and unsigned only: the Gen2 scale and the sign are not documented (10).
[[nodiscard]] Status emit_fog_mode(intel_mem::IntelMemCommandWriter& w, FogFunction function, bool source_w, uint32_t c1, uint32_t c2,
                                   uint32_t density);
// The vertex transform with the viewport transform and the perspective divide off (the only form any driver sends: vertices are in
// window coordinates; the matrix form's matrix layout is not documented beyond its load code).
[[nodiscard]] Status emit_vertex_transform_disabled(intel_mem::IntelMemCommandWriter& w);
[[nodiscard]] Status emit_w_state(intel_mem::IntelMemCommandWriter& w, float far_w);

// ---- 6 invariant state and the per-draw order ----
// The invariant block of section 6 in its order (items 1 to 9). `color_blend`: the Enables 1 colour blend bit (X driver on, Mesa off).
[[nodiscard]] Status emit_invariant_state(intel_mem::IntelMemCommandWriter& w, bool color_blend);

struct UnitState {
  bool enabled = false;
  MapDesc map;
  CoordSet coords;   // .unit is overwritten with the unit's index
  bool cube = false;
};
struct DrawState {
  RasterRules raster;
  BlendFunc blend_func = BlendFunc::Add;
  BlendFactor src = BlendFactor::One, dst = BlendFactor::Zero;
  uint8_t global_depth_bias = 0;
  CompareFunc alpha_func = CompareFunc::Always;
  uint8_t alpha_reference = 0;
  CompareFunc depth_func = CompareFunc::Less;
  ShadeModes shade;
  CullMode cull = CullMode::None;
  LogicOp logic_op = LogicOp::Copy;
  uint8_t stencil_test_mask = 0xff, stencil_write_mask = 0xff;
  Modes5 modes5;
  IndependentAlpha independent_alpha;
  StencilTest stencil;
  Enables1 enables1;
  Enables2 enables2;
  uint8_t aa_end_cap = 1, aa_region = 1;
  bool aa_lines = false;
  uint8_t fog_red = 0, fog_green = 0, fog_blue = 0;
  uint32_t constant_blend_color = 0;
  VertexFormat vertex;
  uint8_t coord_sources[kUnits] = {8, 9, 10, 11};
  // Buffers
  RenderBuffer color;
  bool has_depth = false;
  RenderBuffer depth;
  DestinationVariables destination;
  bool scissor = false;
  uint32_t scissor_xmin = 0, scissor_ymin = 0, scissor_xmax = 0, scissor_ymax = 0;
  DrawingRectangle rect;
  bool rect_origin_changed = true;
  bool stipple = false;
  uint16_t stipple_pattern = 0;
  UnitState units[kUnits];
  uint32_t stages = 1;               // blend stages 1 to 4; the last gets the last-stage bit
  BlendStage stage[kUnits];
  bool stage_factor[kUnits] = {};
  uint32_t stage_factor_argb[kUnits] = {};
};
// The per-draw state in mesa-amber's order (6): raster rules; Modes 1 to 5, independent alpha, stencil test, Enables 1 and 2,
// anti-aliasing, fog colour, constant blend colour, VFT0, VFT1, coordinate set bindings; colour buffer info, depth buffer info,
// destination variables, scissor rectangle and enable, drawing rectangle (behind the flush when its origin changed); stipple; for each
// enabled unit immediate 2 with its map words, the map coordinate set and the map cube packet; then the blend stages (with their stage
// factors). The primitives follow (emit_inline_primitive). Checks everything first: nothing is written on failure.
[[nodiscard]] Status emit_draw_state(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const DrawState& state);

// ---- 7 textured copy, and a diffuse fill ----
struct CopyRequest {
  RenderBuffer destination;
  ColorFormat destination_format = ColorFormat::Argb8888;
  MapDesc source;                       // single level, nearest filters
  uint32_t dst_x = 0, dst_y = 0;        // destination rectangle, pixels
  uint32_t src_x = 0, src_y = 0;        // source rectangle, texels
  uint32_t width = 0, height = 0;
};
// The sequence of section 7 (invariant state included), ending with the 3-vertex rectangle list (bottom-right, bottom-left, top-left;
// X, Y, U, V) with normalised coordinates at the rectangle's texel edges.
[[nodiscard]] Status emit_textured_copy(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const CopyRequest& request);

struct FillRequest {
  RenderBuffer destination;
  ColorFormat destination_format = ColorFormat::Argb8888;
  uint32_t x = 0, y = 0, width = 0, height = 0;
  uint32_t argb = 0;
};
// Invariant state, the colour buffer, destination variables and drawing rectangle, and a rectangle list of XY + diffuse vertices passed
// through blend stage 0 (9 step 2). The clear-rectangle primitive is not used: Gen2 has no clear parameters packet in any source.
[[nodiscard]] Status emit_fill(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const FillRequest& request);

}  // namespace hardware::intel_gen3::gen2
