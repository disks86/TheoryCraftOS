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

// The state packets of the Gen3 3D pipeline (docs/Hardware/Intel/Gen3.md 11.1 to 11.7, 11.11, 11.12, 9.6): the invariant block and
// load indirect (11.3), the buffer packets and the drawing rectangle (11.4), load state immediate 1 with S0 to S7 (11.5), the other
// per-draw packets (11.6), the vertex format (11.7), primitives (11.11) and clears (11.12), and the address rules of 9.6 for render
// targets, depth buffers and vertex buffers.
//
// As with the blitter, every encoder checks the whole packet before it writes its first dword: on failure nothing is emitted. The
// enumerations carry the hardware values of the tables of 11.5, so a value is its own encoding.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Tiling.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

// ---- Enumerations of 11.5 (the value is the field encoding) ----
enum class CompareFunc : uint8_t { Always = 0, Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual };
enum class StencilOp : uint8_t { Keep = 0, Zero, Replace, IncrementSaturate, DecrementSaturate, IncrementWrap, DecrementWrap, Invert };
enum class BlendFunc : uint8_t { Add = 0, Subtract, ReverseSubtract, Min, Max };
enum class BlendFactor : uint8_t {
  Zero = 1, One, SrcColor, InvSrcColor, SrcAlpha, InvSrcAlpha, DstAlpha, InvDstAlpha, DstColor, InvDstColor, SrcAlphaSaturate,
  ConstColor, InvConstColor, ConstAlpha, InvConstAlpha
};
enum class LogicOp : uint8_t {
  Clear = 0, Nor, AndInverted, CopyInverted, AndReverse, Invert, Xor, Nand, And, Equivalent, NoOp, OrInverted, Copy, OrReverse, Or, Set
};
enum class CullMode : uint8_t { Both = 0, None = 1, Clockwise = 2, CounterClockwise = 3 };   // S4 bits 14:13

// 11.4 colour buffer formats (destination buffer variables bits 11:8).
enum class ColorFormat : uint8_t {
  R8 = 0, Rgb555 = 1, Rgb565 = 2, Argb8888 = 3, YcrcbSwapY = 4, YcrcbNormal = 5, YcrcbSwapUv = 6, YcrcbSwapUvY = 7, Argb4444 = 8,
  Argb1555 = 9, Argb2101010 = 10
};
// 11.4 depth buffer formats (bits 3:2). Float24 comes from one source only (sna gen3_render.h); it is accepted as the document lists it.
enum class DepthFormat : uint8_t { Fixed16 = 0, Float16 = 1, Fixed24 = 2, Float24 = 3 };

uint32_t color_format_bytes(ColorFormat format);   // 1, 2 or 4
uint32_t depth_format_bytes(DepthFormat format);   // 2 or 4

// ---- 9.6 address rules ----
// Render target, depth buffer, texture and vertex buffer: a GGTT address, dword aligned; each field limits its width. `field_bits` is the
// top bit + 1 of the address field (32 for buffer info 31:2, 29 for map state 28:2, 28 for S0 27:2).
inline constexpr uint32_t kBufferInfoAddressBits = 32, kMapAddressBits = 29, kVertexBufferAddressBits = 28;
[[nodiscard]] bool address_fits(uint64_t address, uint64_t bytes, uint32_t field_bits);

// 11.4 / 11.7: drawing coordinates are limited to 0 to 2047.
inline constexpr uint32_t kCoordinateRange = 2048;

// A colour or depth buffer: GGTT address of its origin, pitch in bytes, bound size, pixel size and tiling. `use_fence`: tell the engine
// to take the tiling from the fence register covering the buffer (buffer info bit 23) in addition to the explicit bits.
struct RenderBuffer {
  uint64_t address = 0;
  uint32_t pitch = 0;
  uint64_t bytes = 0;
  uint32_t width = 0, height = 0;   // pixels
  Tiling tiling = Tiling::None;
  bool use_fence = false;
};

// Whether `buffer` with pixels of `cpp` bytes can be a render target or depth buffer on this chip (Gen3 only): dword aligned GGTT address
// below 4 GiB (buffer info 31:2), pitch a multiple of 4 that fits bits 13:0, rows inside the bound size, width and height at most 2048,
// a tiled pitch that is a power of two, a multiple of the tile width and at most 8192 (9.3). BadArgument / Unsupported otherwise.
[[nodiscard]] Status check_render_buffer(const Chip& chip, const RenderBuffer& buffer, uint32_t cpp);

// ---- 11.3 invariant state, load indirect ----
inline constexpr uint32_t kInvariantDwords = 12;
// The invariant block in the order of 11.2 step 2: anti-aliasing widths (1.0 and 1.0), default diffuse 0, default specular 0, default
// Z 0, coordinate set n bound to vertex set n, raster rules (OpenGL point rule, line strip provoking vertex 1, triangle fan 2, texkill
// 4D), depth sub-rectangle disable, and load indirect with no blocks.
[[nodiscard]] Status emit_invariant_state(intel_mem::IntelMemCommandWriter& w);

enum class IndirectBlock : uint8_t { Static = 0, Dynamic = 1, Sampler = 2, Map = 3, Program = 4, Constants = 5 };
inline constexpr uint32_t kIndirectBlocks = 6;
struct IndirectState {
  bool present = false;     // the block's bit in the mask
  bool valid = false;       // block dword bit 0 (the MPEG client sends a present but invalid dynamic block)
  bool force = false;       // bit 1: force load (dynamic block: reset)
  uint64_t address = 0;     // dword aligned
  uint32_t dwords = 0;      // the block's length (not for the dynamic block); 1 to 256
};
// Load indirect state (11.3) with the blocks present in `blocks` (indexed by IndirectBlock), in the order of the mask. `gtt`: header
// bit 14, block addresses are GGTT offsets. With no block present this is the two-dword form of the invariant block.
[[nodiscard]] Status emit_load_indirect(intel_mem::IntelMemCommandWriter& w, const IndirectState (&blocks)[kIndirectBlocks], bool gtt);

// ---- 11.4 buffers ----
enum class BufferId : uint8_t { Color = 3, Auxiliary = 4, MpegIntra = 5, Depth = 7 };
inline constexpr uint32_t kBufferInfoDwords = 3;
// Buffer info for the colour (`cpp` from the format) or depth buffer. Auxiliary and MpegIntra are the MPEG client's (Gen3.MpegMC.md);
// `aux_v` selects the V plane with BufferId::Auxiliary.
[[nodiscard]] Status emit_buffer_info(const Chip& chip, intel_mem::IntelMemCommandWriter& w, BufferId id, const RenderBuffer& buffer,
                                      uint32_t cpp, bool aux_v = false);

struct DestinationVariables {
  ColorFormat color = ColorFormat::Argb8888;
  DepthFormat depth = DepthFormat::Fixed24;
  bool classic_early_depth = false;   // bit 31, class 945 only
  bool d3d_default_color = false;     // bit 30 (0 = OpenGL)
  bool zone_early_depth = false;      // bit 29
  bool lod_preclamp_gl = true;        // bit 28
  uint8_t dither = 0;                 // bits 27:26: 0, 1, 2
  bool linear_gamma_blend = false;    // bit 25
  uint8_t horizontal_bias = 8;        // bits 23:20, 1/16 pixel
  uint8_t vertical_bias = 8;          // bits 19:16
  bool depth_is_w = false;            // bit 6
  bool vertical_line_stride = false;  // bit 1
  bool vertical_line_offset = false;  // bit 0 (needs bit 1)
};
inline constexpr uint32_t kDestinationVariablesDwords = 2;
// Destination buffer variables (11.4). 4:2:2 colour formats are refused (Unsupported): how the hardware writes a 4:2:2 colour buffer
// with the channel select field is not described (section 19); the channel select is always 0.
[[nodiscard]] Status emit_destination_variables(const Chip& chip, intel_mem::IntelMemCommandWriter& w, const DestinationVariables& vars);

struct DrawingRectangle {
  uint32_t xmin = 0, ymin = 0, xmax = 0, ymax = 0;   // inclusive, buffer coordinates
  uint32_t origin_x = 0, origin_y = 0;               // vertex window coordinates are relative to it
  bool disable_depth_offset = false;                 // dword 1 bit 30
  uint8_t dither_x = 0, dither_y = 0;                // bits 27:26, 25:24
};
inline constexpr uint32_t kDrawingRectangleDwords = 5;
[[nodiscard]] Status emit_drawing_rectangle(intel_mem::IntelMemCommandWriter& w, const DrawingRectangle& rect);

// Rendering into the image at (x, y), `width` x `height`, of `buffer` (a mip level or cube face inside a larger buffer, 11.4, 18.18):
// sets `rect` (origin and minimum at the image, maximum at its last pixel) and `*address` (the buffer info address). When the image
// reaches past row 2047 the address moves forward by a whole number of tile rows (a multiple of 8 rows) and y down by as much.
// BadArgument when the image leaves the buffer or its x range leaves 0 to 2047 (no source gives a remedy for x).
[[nodiscard]] Status place_image(const Chip& chip, const RenderBuffer& buffer, uint32_t cpp, uint32_t x, uint32_t y, uint32_t width,
                                 uint32_t height, DrawingRectangle* rect, uint64_t* address);

// ---- 11.5 load state immediate 1 ----
enum class PositionFormat : uint8_t { Xyz = 1, Xyzw = 2, Xy = 3, Xyw = 4 };
enum class TexCoordFormat : uint8_t { Float2 = 0, Float3 = 1, Float4 = 2, Float1 = 3, Half2 = 4, Half4 = 5, None = 0xf };
inline constexpr uint32_t kTexCoordSets = 8;

// 11.7: the components of a vertex, in their fixed order.
struct VertexFormat {
  PositionFormat position = PositionFormat::Xyz;
  bool point_width = false;    // S4 bit 12
  bool diffuse = false;        // S4 bit 10
  bool specular_fog = false;   // S4 bit 11
  bool fog_parameter = false;  // S4 bit 2
  TexCoordFormat texcoords[kTexCoordSets] = {TexCoordFormat::None, TexCoordFormat::None, TexCoordFormat::None, TexCoordFormat::None,
                                             TexCoordFormat::None, TexCoordFormat::None, TexCoordFormat::None, TexCoordFormat::None};
};
uint32_t vertex_dwords(const VertexFormat& format);   // the S1 width and pitch
uint32_t texcoord_dwords(TexCoordFormat format);
uint32_t position_dwords(PositionFormat format);
// S2 (11.5): 4 bits per coordinate set.
uint32_t s2_word(const VertexFormat& format);
// The S4 vertex format bits (12, 11, 10, 8:6, 2) of `format`.
uint32_t s4_vertex_bits(const VertexFormat& format);

// S0 (vertex buffer for indirect primitives): GGTT address below 256 MiB, dword aligned (bits 27:2). False otherwise.
[[nodiscard]] bool s0_word(uint64_t address, bool disable_auto_cache_invalidate, uint32_t* word);
// S1: width and pitch in dwords (1 to 63), highest valid vertex index (0 in the reference). False when a field does not fit.
[[nodiscard]] bool s1_word(uint32_t width, uint32_t pitch, uint32_t max_index, uint32_t* word);
// S3: per coordinate set, wrap-shortest S/T/R and perspective-correction disable.
struct TexCoordFlags {
  bool wrap_shortest_s = false, wrap_shortest_t = false, wrap_shortest_r = false, no_perspective = false;
};
uint32_t s3_word(const TexCoordFlags (&sets)[kTexCoordSets]);

struct RasterState {
  float point_size = 1.0f;     // pixels: field = clamp(round(size), 1, 255)
  float line_width = 1.0f;     // pixels: field = clamp(trunc(width * 2), 1, 15)
  bool flat_shade = false;     // bits 18, 16 and 15 together (11.5)
  bool flat_shade_fog = false; // bit 17
  CullMode cull = CullMode::None;
  bool force_default_diffuse = false, force_default_specular = false;
  // S4 bits 9 and 3 (per-vertex depth offset) are never set: 11.7 does not say where the depth offset sits in a vertex.
  bool sprite_points = false;        // bit 1
  bool line_antialias = false;       // bit 0
};
uint32_t point_width_field(float size);
uint32_t line_width_field(float width);
// S4 from the raster state and the vertex format.
uint32_t s4_word(const RasterState& raster, const VertexFormat& format);
// 11.5: the hardware culls by winding in window coordinates (y down). `front_ccw`: front faces wind counter-clockwise as the target is
// seen with row 0 at the top (an API whose y axis points up and whose image is shown upright keeps its convention; one rendering upside
// down must pass the opposite). Culling the back culls the other winding; both culls everything; neither culls nothing.
CullMode cull_mode_for(bool cull_front, bool cull_back, bool front_ccw);

struct StencilFace {
  CompareFunc func = CompareFunc::Always;
  StencilOp fail = StencilOp::Keep, depth_fail = StencilOp::Keep, pass = StencilOp::Keep;
  uint8_t reference = 0, test_mask = 0xff, write_mask = 0xff;
};
struct PixelState {
  bool write_disable_alpha = false, write_disable_red = false, write_disable_green = false, write_disable_blue = false;
  bool force_default_point_size = false;   // S5 bit 27
  bool last_pixel = false;                 // bit 26
  bool global_depth_offset = false;        // bit 25
  bool fog = false;                        // bit 24
  bool stencil_test = false, stencil_write = false;
  StencilFace front;
  bool dither = false;                     // bit 1
  bool logic_op_enable = false;            // bit 0
  // S6
  bool alpha_test = false;
  CompareFunc alpha_func = CompareFunc::Always;
  uint8_t alpha_reference = 0;
  bool depth_test = false;
  CompareFunc depth_func = CompareFunc::Less;
  bool blend = false;
  BlendFunc blend_func = BlendFunc::Add;
  BlendFactor src_factor = BlendFactor::One, dst_factor = BlendFactor::Zero;
  bool depth_write = false;
  bool color_write = true;
  uint8_t provoking_vertex = 2;            // bits 1:0: 0 first, 2 last
};
uint32_t s5_word(const PixelState& state);
// False when the blend factors or the provoking vertex value are not encodings of 11.5.
[[nodiscard]] bool s6_word(const PixelState& state, uint32_t* word);
uint32_t float_bits(float value);

// Header `0x7d040000 | mask << 4 | (count - 1)`: `mask` bit n says Sn is present; `words` holds the present words in ascending order.
inline constexpr uint32_t kMaxLoadStateWords = 8;
[[nodiscard]] Status emit_load_state_immediate1(intel_mem::IntelMemCommandWriter& w, uint8_t mask, ArrayView<const uint32_t> words);

// ---- 11.6 other per-draw packets ----
[[nodiscard]] Status emit_modes4(intel_mem::IntelMemCommandWriter& w, LogicOp op, uint8_t stencil_test_mask, uint8_t stencil_write_mask);
struct IndependentAlpha {
  bool enable = false;
  BlendFunc func = BlendFunc::Add;
  BlendFactor src = BlendFactor::One, dst = BlendFactor::Zero;
};
[[nodiscard]] Status emit_independent_alpha_blend(intel_mem::IntelMemCommandWriter& w, const IndependentAlpha& alpha);
[[nodiscard]] Status emit_constant_blend_color(intel_mem::IntelMemCommandWriter& w, uint32_t argb);
// Back-face stencil ops and masks (0x08, 0x09). `two_sided` false sends the ops header with only bit 1 (two-sided off) and no masks.
[[nodiscard]] Status emit_back_stencil(intel_mem::IntelMemCommandWriter& w, bool two_sided, const StencilFace& back);
// 11.5: the two-sided state has no winding switch: the front set applies to one fixed winding. When the API's front face is counter-
// clockwise in hardware window terms, the API's front and back sets are exchanged.
void stencil_faces_for(bool front_ccw, const StencilFace& api_front, const StencilFace& api_back, StencilFace* hw_front, StencilFace* hw_back);
// Stipple (0x83) with a 4 x 4 pattern in bits 15:0.
[[nodiscard]] Status emit_stipple(intel_mem::IntelMemCommandWriter& w, bool enable, uint16_t pattern);
// 11.6: a 32 x 32 API pattern (row 0 first) reduced to 4 x 4: the low 4 bits of rows 0, 4, 8, 12 to bits 15:12, 11:8, 7:4, 3:0.
uint16_t stipple_reduce(const uint32_t (&rows)[32]);
[[nodiscard]] Status emit_scissor_enable(intel_mem::IntelMemCommandWriter& w, bool enable);
// Inclusive, drawing-rectangle-relative; each coordinate below 2048, min <= max.
[[nodiscard]] Status emit_scissor_rectangle(intel_mem::IntelMemCommandWriter& w, uint32_t xmin, uint32_t ymin, uint32_t xmax, uint32_t ymax);
[[nodiscard]] Status emit_depth_offset_scale(intel_mem::IntelMemCommandWriter& w, float slope_scale);
[[nodiscard]] Status emit_fog_color(intel_mem::IntelMemCommandWriter& w, uint8_t red, uint8_t green, uint8_t blue);
enum class FogFunction : uint8_t { PerVertex = 0, PixelExp = 1, PixelExp2 = 2, PixelLinear = 3 };
// Fog mode (0x89): C1 in units of 1/8192 (16 bits), C2 and the density in units of 1/65536. Negative constants are not encodable
// here: whether the fields are signed is not documented (section 19).
[[nodiscard]] Status emit_fog_mode(intel_mem::IntelMemCommandWriter& w, FogFunction function, bool index_w, uint32_t c1, uint32_t c2,
                                   uint32_t density);
[[nodiscard]] Status emit_modes5(intel_mem::IntelMemCommandWriter& w, bool flush_render_cache, bool flush_texture_cache);
// Default diffuse / specular (ARGB8888) and default Z (a float) (11.3).
[[nodiscard]] Status emit_default_values(intel_mem::IntelMemCommandWriter& w, uint32_t diffuse, uint32_t specular, float z);

// ---- 11.11 primitives ----
enum class PrimitiveType : uint8_t {
  TriangleList = 0, TriangleStrip = 1, TriangleStripReversed = 2, TriangleFan = 3, Polygon = 4, LineList = 5, LineStrip = 6,
  RectList = 7, PointList = 8, Dib = 9, ClearRect = 0xa, ZoneInit = 0xd
};
// Whether `count` vertices form whole primitives of `type` (lists: multiples of 3 or 2, strips and fans at least 3 or 2).
bool vertex_count_valid(PrimitiveType type, uint32_t count);
// Inline primitive: `vertices` holds whole vertices of `vertex_dwords` dwords each. DIB, clear rectangle and zone init are refused
// (Unsupported): the first two are not described (section 19), a clear goes through emit_clear.
[[nodiscard]] Status emit_inline_primitive(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, uint32_t vertex_dwords,
                                           ArrayView<const uint32_t> vertices);
// Indirect sequential: `count` vertices from `first` (relative to S0 with the S1 pitch). The reference keeps the start below 0x1ffff.
[[nodiscard]] Status emit_indirect_sequential(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, uint32_t first, uint32_t count);
// Indirect indexed: 16-bit indices, two per dword, low half first. `variable`: the count field is 0 and the list ends with 0xffff (which
// no index may then equal).
[[nodiscard]] Status emit_indirect_indexed(intel_mem::IntelMemCommandWriter& w, PrimitiveType type, ArrayView<const uint16_t> indices,
                                           bool variable = false);

// ---- 11.12 clears ----
struct ClearRequest {
  bool color = false, depth = false, stencil = false;
  ColorFormat color_format = ColorFormat::Argb8888;
  DepthFormat depth_format = DepthFormat::Fixed24;
  uint32_t color_argb = 0;      // ARGB8888 (or the target's own channel order when the output swizzle fix-up is active)
  float depth_value = 1.0f;     // 0 to 1
  uint8_t stencil_value = 0;
  bool scissored = false;       // keep the current scissor
  uint32_t x1 = 0, y1 = 0, x2 = 0, y2 = 0;   // the rectangle, x2/y2 exclusive, drawing-rectangle relative
};
// The clear-rectangle sequence of 11.12: scissor disable unless scissored, clear parameters (all six dwords filled), the primitive with
// three two-float vertices (x2, y2), (x1, y2), (x1, y1). BadArgument when the colour and depth buffers differ in bits per pixel and
// both are cleared (clear_plan splits them), or nothing is cleared, or the rectangle is empty or leaves 0 to 2048.
[[nodiscard]] Status emit_clear(intel_mem::IntelMemCommandWriter& w, const ClearRequest& request);
// 11.12 rules: up to two sequences; the stencil bit is added to a 32-bit depth clear unless the format keeps a real stencil plane whose
// contents must be kept (`keep_stencil`). Returns the number of requests written to `out`.
uint32_t clear_plan(const ClearRequest& request, bool keep_stencil, ClearRequest (&out)[2]);
// Dword 2 of the clear parameters: the colour in the buffer's own pixel format (16-bit values repeated in both halves).
uint32_t pack_native_color(ColorFormat format, uint32_t argb);
// Dword 3: the depth in the buffer's format (24-bit fixed in bits 23:0, 16-bit fixed repeated). The float formats give 0 (only zone init
// reads the dword, and zone init is not emitted).
uint32_t pack_native_depth(DepthFormat format, float depth);

// ---- 11.2 flushes ----
// MI_FLUSH | bit 0: before a colour or depth buffer change (flush the render cache, invalidate the map cache).
[[nodiscard]] Status emit_flush_for_buffer_change(intel_mem::IntelMemCommandWriter& w);
// MI_FLUSH | bit 2: before changing only the drawing rectangle offset or toggling early depth (pipeline flush, render cache untouched).
[[nodiscard]] Status emit_pipeline_flush(intel_mem::IntelMemCommandWriter& w);

}  // namespace hardware::intel_gen3
