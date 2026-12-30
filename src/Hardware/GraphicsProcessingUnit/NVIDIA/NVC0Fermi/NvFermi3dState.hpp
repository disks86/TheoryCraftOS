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

// The draw state of the Fermi 3D class (FERMI_A and the classes based on it, docs/Hardware/Nvidia/NVC0Fermi.md 11.5 and
// NVC0Fermi.Methods3D.md) as method streams on the 3D subchannel: what a draw needs after the screen setup of NvFermiScreen.
//
//   - render targets: SET_COLOR_TARGET_A .. LAYER per target, SET_CT_SELECT, the depth target (SET_ZT_A / B / FORMAT / BLOCK_SIZE /
//     ARRAY_PITCH, SET_ZT_SIZE_A / B / C, SET_ZT_SELECT) and the surface clip (SET_SURFACE_CLIP_HORIZONTAL / VERTICAL);
//   - viewports (SET_VIEWPORT_SCALE / OFFSET, SET_VIEWPORT_CLIP_*), scissors, clears (SET_COLOR_CLEAR_VALUE, SET_Z_CLEAR_VALUE,
//     CLEAR_SURFACE);
//   - constant buffers: SET_CONSTANT_BUFFER_SELECTOR_A / B / C with BIND_GROUP_CONSTANT_BUFFER, and data loaded through
//     LOAD_CONSTANT_BUFFER_OFFSET / LOAD_CONSTANT_BUFFER;
//   - vertex streams (SET_VERTEX_STREAM_A_FORMAT / LOCATION / FREQUENCY, SET_VERTEX_STREAM_LIMIT_A_A / B, SET_VERTEX_STREAM_INSTANCE_A)
//     and attributes (SET_VERTEX_ATTRIBUTE_A);
//   - blending with one state for every target (SET_BLEND_STATE_PER_TARGET = FALSE, the OGL operation and factor values), depth test
//     and write, culling (OGL_SET_CULL / FRONT_FACE / CULL_FACE), colour write masks;
//   - shader cache invalidation (INVALIDATE_SHADER_CACHES), draws (BEGIN / SET_VERTEX_ARRAY_START / DRAW_VERTEX_ARRAY / END and the
//     indexed form SET_INDEX_BUFFER_A-F / DRAW_INDEX_BUFFER, one BEGIN / END pair per instance with INSTANCE_ID FIRST then SUBSEQUENT,
//     the base vertex and base instance through SET_GLOBAL_BASE_VERTEX_INDEX / SET_GLOBAL_BASE_INSTANCE_INDEX), and the report semaphore
//     that fences everything before it (SET_REPORT_SEMAPHORE_A-D: release, one word, after all writes, pipeline location ALL).
//
// Every function checks its request against the fields it writes before writing; it then writes its methods to `out` and sets `count`,
// or answers NoSpace (count unchanged, `out` partly written) when `out` is shorter than the stream; the *_count functions give the
// length. Floats (clear colours, the viewport transform, blend constants) are IEEE-754 bit patterns: no floating point here.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

inline constexpr uint32_t kNvf3dColorTargets = 8;          // SET_COLOR_TARGET_* j = 0 .. 7
inline constexpr uint32_t kNvf3dMaxDimension = 16384;      // 11.5 step 8: scissors 0 .. 16384; the 16-bit clip fields
inline constexpr uint32_t kNvf3dVertexStreams = 32;        // SET_VERTEX_STREAM_A_* j = 0 .. 31
inline constexpr uint32_t kNvf3dVertexAttributes = 32;     // SET_VERTEX_ATTRIBUTE_A i = 0 .. 31
inline constexpr uint32_t kNvf3dConstantSlots = 32;        // BIND_GROUP_CONSTANT_BUFFER SHADER_SLOT[8:4]
inline constexpr uint32_t kNvf3dConstantBufferMaxBytes = 0x10000;   // SELECTOR_A SIZE[16:0]: at most 64 KiB
inline constexpr uint32_t kNvf3dConstantBufferAlign = 256;
inline constexpr uint32_t kNvf3dGobBytes = 512;            // 9.4: a GOB is 64 bytes by 8 rows; block-linear surfaces start on one
inline constexpr uint32_t kNvf3dMaxInstances = 4096;       // one BEGIN / END pair each: a limit of this file, not of the hardware

// SET_REPORT_SEMAPHORE_D of a fence: OPERATION RELEASE, RELEASE AFTER_ALL_PRECEEDING_WRITES_COMPLETE, PIPELINE_LOCATION ALL,
// STRUCTURE_SIZE ONE_WORD (the payload alone is written).
inline constexpr uint32_t kNvf3dFenceOperation = 0x1000f010u;

struct NvFermi3dColorTarget {
  uint64_t address = 0;          // 40-bit GPU address; block-linear: a GOB multiple
  uint32_t width = 0;            // pixels (block linear) or the pitch in bytes (pitch layout, as SET_COLOR_TARGET_WIDTH takes it)
  uint32_t height = 0;
  uint32_t format = 0;           // a SET_COLOR_TARGET_FORMAT value other than DISABLED (NvFermiClasses.hpp)
  bool pitch = false;            // LAYOUT PITCH; otherwise BLOCKLINEAR with the block height below
  uint8_t block_height_log2 = 0; // 0 .. 5 GOBs (ONE_GOB .. THIRTYTWO_GOBS)
};

struct NvFermi3dDepthTarget {
  uint64_t address = 0;          // 40-bit, a GOB multiple (depth targets are block linear)
  uint32_t width = 0, height = 0;
  uint32_t format = 0;           // a SET_ZT_FORMAT value (ZF32, Z24S8, ...)
  uint8_t block_height_log2 = 0;
};

struct NvFermi3dFramebuffer {
  uint32_t color_count = 0;      // targets 0 .. color_count - 1 (0 .. 8)
  NvFermi3dColorTarget color[kNvf3dColorTargets];
  bool depth_enable = false;
  NvFermi3dDepthTarget depth;
  uint32_t clip_width = 0, clip_height = 0;   // the surface clip: 1 .. kNvf3dMaxDimension
};

struct NvFermi3dViewport {
  uint32_t scale[3] = {};        // SET_VIEWPORT_SCALE_X/Y/Z, float bits
  uint32_t offset[3] = {};       // SET_VIEWPORT_OFFSET_X/Y/Z
  uint32_t x = 0, y = 0, width = 0, height = 0;   // SET_VIEWPORT_CLIP_HORIZONTAL / VERTICAL (x + width, y + height within 16 bits)
  uint32_t min_z = 0, max_z = 0x3f800000u;        // SET_VIEWPORT_CLIP_MIN_Z / MAX_Z, float bits
};

struct NvFermi3dClear {
  uint32_t color_mask = 0;       // bit 0 R, 1 G, 2 B, 3 A
  uint32_t color[4] = {};        // float (or integer) bits per channel
  uint32_t target = 0;           // MRT_SELECT: 0 .. 7
  bool depth = false;
  uint32_t depth_value = 0;      // float bits
};

struct NvFermi3dVertexStream {
  uint32_t index = 0;            // 0 .. 31
  bool enable = false;
  uint64_t address = 0;          // 40-bit
  uint64_t limit = 0;            // the last byte that may be fetched (inclusive), address <= limit < 2^40
  uint32_t stride = 0;           // 12 bits
  bool instanced = false;        // SET_VERTEX_STREAM_INSTANCE_A IS_INSTANCED
  uint32_t divisor = 0;          // SET_VERTEX_STREAM_A_FREQUENCY (instanced streams; 0 for per-vertex)
};

struct NvFermi3dVertexAttribute {
  bool active = false;           // SOURCE ACTIVE (else INACTIVE: the attribute reads as constant)
  uint32_t stream = 0;           // 0 .. 31
  uint32_t offset = 0;           // 14 bits
  uint32_t widths = 0;           // COMPONENT_BIT_WIDTHS named value
  uint32_t type = 0;             // NUMERICAL_TYPE named value (NUM_SNORM .. NUM_FLOAT)
  bool swap_r_b = false;
};

enum class NvFermiBlendOp : uint8_t { Add, Subtract, ReverseSubtract, Min, Max };
enum class NvFermiBlendFactor : uint8_t {
  Zero, One, SrcColor, OneMinusSrcColor, SrcAlpha, OneMinusSrcAlpha, DstAlpha, OneMinusDstAlpha, DstColor, OneMinusDstColor,
  SrcAlphaSaturate, ConstantColor, OneMinusConstantColor, ConstantAlpha, OneMinusConstantAlpha, Src1Color, OneMinusSrc1Color,
  Src1Alpha, OneMinusSrc1Alpha,
};
inline constexpr uint32_t kNvfBlendFactors = 19;
inline constexpr uint32_t kNvfBlendOps = 5;
// The OGL value of SET_BLEND_COLOR_OP / _SOURCE_COEFF (the alpha and destination methods take the same values); 0 outside the enum.
uint32_t nvf_blend_op_value(NvFermiBlendOp op);
uint32_t nvf_blend_factor_value(NvFermiBlendFactor factor);

struct NvFermi3dBlend {
  uint32_t enable_mask = 0;      // SET_BLEND(i) for targets i = 0 .. 7
  NvFermiBlendOp color_op = NvFermiBlendOp::Add, alpha_op = NvFermiBlendOp::Add;
  NvFermiBlendFactor color_src = NvFermiBlendFactor::One, color_dst = NvFermiBlendFactor::Zero;
  NvFermiBlendFactor alpha_src = NvFermiBlendFactor::One, alpha_dst = NvFermiBlendFactor::Zero;
  uint32_t constant[4] = {};     // SET_BLEND_CONST_RED .. ALPHA, float bits
};

enum class NvFermiCompare : uint8_t { Never, Less, Equal, LessEqual, Greater, NotEqual, GreaterEqual, Always };
enum class NvFermiCullFace : uint8_t { Front, Back, FrontAndBack };
// BEGIN OP topologies the device uses (the named values of NVC0Fermi.Methods3D.md 0x1618).
enum class NvFermiTopology : uint8_t { Points = 0, Lines = 1, LineLoop = 2, LineStrip = 3, Triangles = 4, TriangleStrip = 5, TriangleFan = 6 };
enum class NvFermiIndexSize : uint8_t { U8 = 0, U16 = 1, U32 = 2 };

struct NvFermi3dDraw {
  NvFermiTopology topology = NvFermiTopology::Triangles;
  uint32_t first = 0, count = 0;
  uint32_t instances = 1, first_instance = 0;   // 1 .. kNvf3dMaxInstances
};

struct NvFermi3dIndexedDraw {
  NvFermiTopology topology = NvFermiTopology::Triangles;
  uint64_t address = 0;          // the index buffer (40-bit, aligned to the index size)
  uint64_t limit = 0;            // its last byte (inclusive)
  NvFermiIndexSize size = NvFermiIndexSize::U16;
  uint32_t first = 0, count = 0; // in indices; first + count must lie inside [address, limit]
  int32_t vertex_offset = 0;     // SET_GLOBAL_BASE_VERTEX_INDEX
  uint32_t instances = 1, first_instance = 0;
};

[[nodiscard]] NvFermiStatus nvf_3d_framebuffer_methods(const NvFermi3dFramebuffer& fb, ArrayView<NvFermiPushMethod> out, uint32_t* count);
[[nodiscard]] NvFermiStatus nvf_3d_viewport_methods(uint32_t index, const NvFermi3dViewport& viewport, ArrayView<NvFermiPushMethod> out,
                                                    uint32_t* count);
// SET_SCISSOR_ENABLE / HORIZONTAL / VERTICAL of viewport `index`: [xmin, xmax) x [ymin, ymax), max at most kNvf3dMaxDimension.
[[nodiscard]] NvFermiStatus nvf_3d_scissor_methods(uint32_t index, bool enable, uint32_t xmin, uint32_t xmax, uint32_t ymin, uint32_t ymax,
                                                   ArrayView<NvFermiPushMethod> out, uint32_t* count);
// The clear values, then CLEAR_SURFACE. BadArgument for a clear of nothing, a mask above 4 bits or a target of 8 or more.
[[nodiscard]] NvFermiStatus nvf_3d_clear_methods(const NvFermi3dClear& clear, ArrayView<NvFermiPushMethod> out, uint32_t* count);
// Binds `bytes` at `address` as constant slot `slot` of bind group `group` (0 vertex .. 4 pixel). BadArgument for a group of 5 or
// more, a slot of 32 or more, an address that is not 256-aligned or leaves the 40-bit space, or a size of 0, above 64 KiB or not a
// multiple of 256. `bytes` 0 with `address` 0 unbinds the slot (VALID FALSE, one method).
[[nodiscard]] NvFermiStatus nvf_3d_constant_buffer_methods(uint32_t group, uint32_t slot, uint64_t address, uint32_t bytes,
                                                           ArrayView<NvFermiPushMethod> out, uint32_t* count);
// Loads `words` at byte `offset` of the buffer at `address` (`bytes` long): the selector, LOAD_CONSTANT_BUFFER_OFFSET, then every word
// through LOAD_CONSTANT_BUFFER element 0 (the offset advances by 4 with each word, as Mesa sends them: status file). BadArgument for the
// buffer as above, an offset that is not 4-aligned, no words, or words that do not fit the buffer.
[[nodiscard]] NvFermiStatus nvf_3d_constant_load_methods(uint64_t address, uint32_t bytes, uint32_t offset, ArrayView<const uint32_t> words,
                                                         ArrayView<NvFermiPushMethod> out, uint32_t* count);
[[nodiscard]] NvFermiStatus nvf_3d_vertex_stream_methods(const NvFermi3dVertexStream& stream, ArrayView<NvFermiPushMethod> out,
                                                         uint32_t* count);
// Attributes 0 .. attributes.size() - 1. BadArgument for more than 32, a stream of 32 or more, an offset beyond 14 bits, a width or a
// type that is not a named value.
[[nodiscard]] NvFermiStatus nvf_3d_vertex_attribute_methods(ArrayView<const NvFermi3dVertexAttribute> attributes,
                                                            ArrayView<NvFermiPushMethod> out, uint32_t* count);
[[nodiscard]] NvFermiStatus nvf_3d_blend_methods(const NvFermi3dBlend& blend, ArrayView<NvFermiPushMethod> out, uint32_t* count);
[[nodiscard]] NvFermiStatus nvf_3d_depth_methods(bool test, bool write, NvFermiCompare func, ArrayView<NvFermiPushMethod> out, uint32_t* count);
[[nodiscard]] NvFermiStatus nvf_3d_cull_methods(bool enable, bool front_ccw, NvFermiCullFace face, ArrayView<NvFermiPushMethod> out,
                                                uint32_t* count);
// SET_CT_WRITE(target) with the R, G, B, A enables of `mask` (bit 0 R .. bit 3 A).
[[nodiscard]] NvFermiStatus nvf_3d_color_write_methods(uint32_t target, uint32_t mask, ArrayView<NvFermiPushMethod> out, uint32_t* count);
// INVALIDATE_SHADER_CACHES with INSTRUCTION, DATA and CONSTANT: after new code or constants were written by the CPU or the copy engine.
[[nodiscard]] NvFermiStatus nvf_3d_invalidate_shader_methods(ArrayView<NvFermiPushMethod> out, uint32_t* count);
[[nodiscard]] NvFermiStatus nvf_3d_draw_methods(const NvFermi3dDraw& draw, ArrayView<NvFermiPushMethod> out, uint32_t* count);
[[nodiscard]] NvFermiStatus nvf_3d_indexed_draw_methods(const NvFermi3dIndexedDraw& draw, ArrayView<NvFermiPushMethod> out, uint32_t* count);
// The fence: `payload` written to `address` (4-byte aligned, 40-bit) once every earlier method's writes completed.
[[nodiscard]] NvFermiStatus nvf_3d_fence_methods(uint64_t address, uint32_t payload, ArrayView<NvFermiPushMethod> out, uint32_t* count);

// Stream lengths (0 for a request the function refuses).
uint32_t nvf_3d_framebuffer_count(const NvFermi3dFramebuffer& fb);
uint32_t nvf_3d_draw_count(const NvFermi3dDraw& draw);
uint32_t nvf_3d_indexed_draw_count(const NvFermi3dIndexedDraw& draw);

}  // namespace hardware::nv_fermi
