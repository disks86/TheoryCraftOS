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

// The 3D class KEPLER_A / KEPLER_B (0xa097 / 0xa197, docs/Hardware/Nvidia/NVE0Kepler.md 11.1, 11.4, 11.9 and the method tables of
// NVE0Kepler.Methods3D.md) as method streams on a PGRAPH subchannel. KEPLER_B is KEPLER_A plus two methods this file does not use, so
// every offset is taken from KEPLER_A's table. Pure functions over a push writer; each request is checked against the fields of the
// methods it writes before anything is written, and a group that does not fit the push buffer is taken back whole (OutOfMemory).
//
//   - nvk_3d_bind: SET_OBJECT with the chip's 3D class on the 3D subchannel (0, Mesa's convention, 10.7).
//   - nvk_3d_init: the initial state of 11.9 and what a draw needs set once per channel: SET_TEXTURE_INSTRUCTION_OPERAND = KEPLER_ORDER,
//     SET_MAX_TI_WARPS_PER_BATCH = 3, SET_SHADER_SCHEDULING = OLDEST_THREAD_FIRST, the program region (the shader heap the
//     SET_PIPELINE_PROGRAM offsets count from), local memory sized per warp for 64 warps per SM (11.9), the TIC and TSC pools (11.4)
//     with SET_BINDLESS_TEXTURE naming the constant buffer of the texture handles, the VAB area (256 KiB, 11.9), the window origin at the
//     upper left with +Y down, the viewport transform on and depth clipped to [0, w] (the Vulkan conventions), per-target blend state,
//     and SET_SHADER_EXCEPTIONS off.
//   - render targets (SET_COLOR_TARGET_*, SET_CT_SELECT, SET_ZT_*, SET_ZT_SELECT, the surface clip), viewports and scissors, clears
//     (SET_COLOR_CLEAR_VALUE, SET_Z_CLEAR_VALUE, CLEAR_SURFACE), programs (SET_PIPELINE_SHADER / PROGRAM / REGISTER_COUNT / BINDING),
//     constant buffers (SET_CONSTANT_BUFFER_SELECTOR, BIND_GROUP_CONSTANT_BUFFER, LOAD_CONSTANT_BUFFER), vertex streams and attributes,
//     blending, depth, culling, colour masks, cache invalidations, draws (BEGIN / SET_VERTEX_ARRAY_START / DRAW_VERTEX_ARRAY / END and
//     the index-buffer form with SET_INDEX_BUFFER_A-F and DRAW_INDEX_BUFFER) and the report semaphore that fences the pipeline.
//
// Floats (clear colours, the viewport transform, blend constants) are passed as their IEEE-754 bit patterns: this file is built for the
// AArch64 kernel too, which has no floating-point registers.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/MemoryAndFifo/NvMemFifoPush.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerStatus.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_kepler {

inline constexpr uint32_t kNvKepler3dSubchannel = 0;
inline constexpr uint32_t kNvKepler3dColorTargets = 8;
inline constexpr uint32_t kNvKepler3dViewports = 16;
inline constexpr uint32_t kNvKepler3dVertexStreams = 32;        // SET_VERTEX_STREAM_A_* j = 0 .. 31
inline constexpr uint32_t kNvKepler3dVertexAttributes = 32;     // SET_VERTEX_ATTRIBUTE_A i = 0 .. 31
inline constexpr uint32_t kNvKepler3dBindGroups = 5;            // BIND_GROUP_CONSTANT_BUFFER j = 0 .. 4: vertex, tess init, tess, geometry, pixel
inline constexpr uint32_t kNvKepler3dConstantSlots = 18;        // SHADER_SLOT 0 .. 17 (Mesa's NVC0_MAX_PIPE_CONSTBUFS)
inline constexpr uint32_t kNvKepler3dConstantBufferMaxBytes = 0x10000;   // SELECTOR_A SIZE is 17 bits: at most 64 KiB
inline constexpr uint32_t kNvKepler3dConstantBufferAlignment = 256;
inline constexpr uint32_t kNvKepler3dLoadWords = 16;            // LOAD_CONSTANT_BUFFER i = 0 .. 15 per header group
inline constexpr uint32_t kNvKepler3dVabBytes = 0x40000;        // 256 KiB (11.9), SET_VAB_MEMORY_AREA_C BYTES_256K
inline constexpr uint32_t kNvKepler3dMaxTiWarpsPerBatch = 3;    // 11.9
inline constexpr uint32_t kNvKepler3dWarpsPerSm = 64;           // 11.9: scratch is sized for 64 warps per SM
inline constexpr uint32_t kNvKepler3dLocalWindow = 0xffu << 24; // SET_SHADER_LOCAL_MEMORY_WINDOW (the compute class's window, 11.7)
inline constexpr uint32_t kNvKepler3dProgramAlignment = 0x80;   // 11.9: the first instruction 0x80-aligned ...
inline constexpr uint32_t kNvKepler3dHeaderBytes = 0x50;        // ... after the 0x50-byte SPH, so the header is at 0x30 in a 0x80 block
inline constexpr uint32_t kNvKepler3dMaxSurface = 0x4000;       // the 16-bit clip fields: width and height below 64 Ki, 16 Ki used

// Pipelines of SET_PIPELINE_* (j) and the types they hold.
enum class NvKepler3dStage : uint8_t { Vertex = 1, TessellationInit = 2, Tessellation = 3, Geometry = 4, Pixel = 5 };

struct NvKepler3dSetup {
  uint64_t code_address = 0;        // SET_PROGRAM_REGION: the shader heap, below 2^40
  uint64_t local_address = 0;       // SET_SHADER_LOCAL_MEMORY_A/B: scratch, 16-byte aligned, below 2^40
  uint64_t local_bytes = 0;         // C/D: the whole scratch area (at most 2^38)
  uint32_t local_per_warp = 0;      // E: DEFAULT_SIZE_PER_WARP (26 bits, a multiple of 16)
  uint64_t tic_address = 0;         // SET_TEX_HEADER_POOL_A/B: 32-byte headers, 32-byte aligned
  uint32_t tic_entries = 0;         // 1 .. 2^22 (C holds the maximum index)
  uint64_t tsc_address = 0;         // SET_TEX_SAMPLER_POOL_A/B
  uint32_t tsc_entries = 0;         // 1 .. 2^20
  uint32_t bindless_slot = 0;       // SET_BINDLESS_TEXTURE: the constant buffer of the texture handles (0 .. 17)
  uint64_t vab_address = 0;         // SET_VAB_MEMORY_AREA_A/B: 256 KiB, 256-byte aligned
};

// Scratch per warp and in all for `bytes_per_thread` of local memory per thread (11.9: 32 threads a warp, 64 warps per SM), each rounded
// to 16 bytes. False when the sizes leave the fields (E is 26 bits, C/D 38 bits).
[[nodiscard]] bool nvk_3d_local_memory(uint32_t bytes_per_thread, uint32_t sm_count, uint32_t* per_warp, uint64_t* total);

struct NvKepler3dColorTarget {
  uint64_t address = 0;             // GPU VA, 512-byte (one GOB) aligned, below 2^40
  uint32_t format = 0;              // SET_COLOR_TARGET_FORMAT value (0: the target is disabled)
  uint32_t width = 0, height = 0;   // pixels
  uint32_t block_height = 0;        // log2 GOBs (0 .. 5), the block-linear layout of 9.8
  uint32_t array_pitch = 0;         // bytes between layers >> 2 (SET_COLOR_TARGET_ARRAY_PITCH); 0 for one layer
};

struct NvKepler3dDepthTarget {
  uint64_t address = 0;             // GPU VA, 512-byte aligned, below 2^40
  uint32_t format = 0;              // SET_ZT_FORMAT value
  uint32_t width = 0, height = 0;
  uint32_t block_height = 0;
  uint32_t array_pitch = 0;
};

struct NvKepler3dFramebuffer {
  NvKepler3dColorTarget color[kNvKepler3dColorTargets];
  uint32_t color_count = 0;         // SET_CT_SELECT TARGET_COUNT; target i draws to SET_COLOR_TARGET i
  bool has_depth = false;
  NvKepler3dDepthTarget depth;
  uint32_t width = 0, height = 0;   // the surface clip (and the area a clear covers)
};

// The transform of viewport `index` (scale and offset as float bits) and its clip rectangle and depth range.
struct NvKepler3dViewport {
  uint32_t scale[3] = {0, 0, 0};
  uint32_t offset[3] = {0, 0, 0};
  uint32_t x = 0, y = 0, width = 0, height = 0;   // SET_VIEWPORT_CLIP_HORIZONTAL / VERTICAL (16-bit fields)
  uint32_t min_z = 0, max_z = 0x3f800000u;        // SET_VIEWPORT_CLIP_MIN_Z / MAX_Z (0.0, 1.0)
};

struct NvKepler3dClear {
  uint32_t target = 0;              // MRT_SELECT: the colour target (0 .. 7)
  uint32_t color_mask = 0;          // bit 0 R, 1 G, 2 B, 3 A: the channels cleared (0: colour not cleared)
  uint32_t color[4] = {0, 0, 0, 0}; // float bits
  bool depth = false;
  uint32_t depth_value = 0;         // float bits
  uint32_t layer = 0;               // RT_ARRAY_INDEX
};

struct NvKepler3dProgram {
  NvKepler3dStage stage = NvKepler3dStage::Vertex;
  uint32_t offset = 0;              // SET_PIPELINE_PROGRAM: the SPH's offset from the program region (0x30 modulo 0x80)
  uint32_t registers = 0;           // SET_PIPELINE_REGISTER_COUNT (1 .. 255)
  uint32_t binding = 0;             // SET_PIPELINE_BINDING GROUP: the constant-buffer group the program reads (0 .. 4)
};

struct NvKepler3dVertexStream {
  uint32_t index = 0;               // 0 .. 31
  bool enable = false;
  uint64_t address = 0;             // GPU VA below 2^40
  uint64_t limit = 0;               // the last byte that may be fetched (SET_VERTEX_STREAM_LIMIT_A, inclusive)
  uint32_t stride = 0;              // 12 bits
  bool per_instance = false;        // SET_VERTEX_STREAM_INSTANCE_A IS_INSTANCED
  uint32_t divisor = 0;             // SET_VERTEX_STREAM_A_FREQUENCY for an instanced stream (0 counts as 1)
};

struct NvKepler3dVertexAttribute {
  uint32_t index = 0;               // 0 .. 31: read by the vertex program at a[0x80 + 16 * index]
  bool active = true;               // SOURCE ACTIVE; inactive attributes read the default (0, 0, 0, 1)
  uint32_t stream = 0;              // 0 .. 31
  uint32_t offset = 0;              // 14 bits
  uint32_t widths = 0;              // COMPONENT_BIT_WIDTHS value
  uint32_t type = 0;                // NUMERICAL_TYPE value
  bool swap_rb = false;
};

struct NvKepler3dBlendTarget {
  bool enable = false;
  uint32_t color_op = 0x8006, color_src = 0x4001, color_dst = 0x4000;   // OGL_FUNC_ADD, OGL_ONE, OGL_ZERO
  uint32_t alpha_op = 0x8006, alpha_src = 0x4001, alpha_dst = 0x4000;
};
struct NvKepler3dBlend {
  NvKepler3dBlendTarget target[kNvKepler3dColorTargets];
  uint32_t targets = 1;             // targets written (1 .. 8)
  uint32_t constant[4] = {0, 0, 0, 0};   // SET_BLEND_CONST_* float bits
};

enum class NvKepler3dIndexSize : uint8_t { U8 = 0, U16 = 1, U32 = 2 };

struct NvKepler3dDraw {
  uint32_t topology = 4;            // BEGIN OP (TRIANGLES)
  uint32_t first = 0, count = 0;
  uint32_t instances = 1, first_instance = 0;
};

struct NvKepler3dIndexedDraw {
  uint32_t topology = 4;
  uint64_t address = 0;             // the index buffer, aligned to its index size, below 2^40
  uint64_t limit = 0;               // its last byte (inclusive)
  NvKepler3dIndexSize size = NvKepler3dIndexSize::U16;
  uint32_t first = 0, count = 0;    // in indices
  int32_t base_vertex = 0;          // SET_GLOBAL_BASE_VERTEX_INDEX
  uint32_t instances = 1, first_instance = 0;
};

// SET_OBJECT with the chip's 3D class. BadArgument for a chip without one (or a subchannel above 7).
[[nodiscard]] NvKeplerStatus nvk_3d_bind(nv_memfifo::NvMemFifoPushWriter& push, const NvKeplerChip& chip, uint32_t subchannel = kNvKepler3dSubchannel);
// 11.9 and the once-per-channel state above. BadArgument for an address at or beyond 2^40, a misaligned pool or scratch, a pool size
// outside its field, a bindless slot above 17, a per-warp size not a multiple of 16 or past 26 bits.
[[nodiscard]] NvKeplerStatus nvk_3d_init(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dSetup& setup);
// The render targets of `fb` (colour targets beyond color_count are disabled, the depth target selected or not) and the surface clip.
// BadArgument for a misaligned or out-of-range target, a size of 0 or above kNvKepler3dMaxSurface, a block height above 5, more than
// eight targets, or an enabled target smaller than the clip.
[[nodiscard]] NvKeplerStatus nvk_3d_framebuffer(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dFramebuffer& fb);
// Viewport `index` (0 .. 15). BadArgument for a clip rectangle outside the 16-bit fields.
[[nodiscard]] NvKeplerStatus nvk_3d_viewport(nv_memfifo::NvMemFifoPushWriter& push, uint32_t index, const NvKepler3dViewport& viewport);
// Scissor `index`: on with [xmin, xmax) x [ymin, ymax), or off. BadArgument for an inverted rectangle or one past 16 bits.
[[nodiscard]] NvKeplerStatus nvk_3d_scissor(nv_memfifo::NvMemFifoPushWriter& push, uint32_t index, bool enable, uint32_t xmin, uint32_t xmax,
                                            uint32_t ymin, uint32_t ymax);
// The clear values that apply and CLEAR_SURFACE (inside the surface clip). BadArgument when nothing is cleared, for a target above 7, a
// mask above 4 bits or a layer past 16 bits.
[[nodiscard]] NvKeplerStatus nvk_3d_clear(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dClear& clear);
// One program: SET_PIPELINE_SHADER (enabled, its type), PROGRAM, REGISTER_COUNT, BINDING. BadArgument for an offset not at 0x30 modulo
// 0x80, a register count of 0 or above 255, a group above 4.
[[nodiscard]] NvKeplerStatus nvk_3d_program(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dProgram& program);
// SET_PIPELINE_SHADER(stage) disabled (the vertex stage cannot be: BadArgument).
[[nodiscard]] NvKeplerStatus nvk_3d_disable_program(nv_memfifo::NvMemFifoPushWriter& push, NvKepler3dStage stage);
// SET_CONSTANT_BUFFER_SELECTOR to a buffer and BIND_GROUP_CONSTANT_BUFFER(group) slot `slot` valid (bytes 0: the slot invalid). BadArgument
// for a misaligned buffer, one above 64 KiB or past 2^40, a group above 4 or a slot above 17.
[[nodiscard]] NvKeplerStatus nvk_3d_bind_constants(nv_memfifo::NvMemFifoPushWriter& push, uint32_t group, uint32_t slot, uint64_t address,
                                                   uint32_t bytes);
// Words written into the buffer at `address` (selected, `bytes` long) from byte `offset` on, in the command stream: SET_CONSTANT_BUFFER_SELECTOR
// then LOAD_CONSTANT_BUFFER_OFFSET and LOAD_CONSTANT_BUFFER (increase-once headers, 16 words each). BadArgument for words that run past
// the buffer or an offset not a multiple of 4.
[[nodiscard]] NvKeplerStatus nvk_3d_load_constants(nv_memfifo::NvMemFifoPushWriter& push, uint64_t address, uint32_t bytes, uint32_t offset,
                                                   ArrayView<const uint32_t> words);
[[nodiscard]] NvKeplerStatus nvk_3d_vertex_stream(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dVertexStream& stream);
[[nodiscard]] NvKeplerStatus nvk_3d_vertex_attributes(nv_memfifo::NvMemFifoPushWriter& push, ArrayView<const NvKepler3dVertexAttribute> attributes);
[[nodiscard]] NvKeplerStatus nvk_3d_blend(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dBlend& blend);
// SET_DEPTH_TEST, SET_DEPTH_WRITE, SET_DEPTH_FUNC (an OGL_* value 0x200 .. 0x207).
[[nodiscard]] NvKeplerStatus nvk_3d_depth(nv_memfifo::NvMemFifoPushWriter& push, bool test, bool write, uint32_t func);
// OGL_SET_CULL, OGL_SET_FRONT_FACE (CW 0x900 / CCW 0x901), OGL_SET_CULL_FACE (0x404 / 0x405 / 0x408).
[[nodiscard]] NvKeplerStatus nvk_3d_cull(nv_memfifo::NvMemFifoPushWriter& push, bool enable, uint32_t front_face, uint32_t cull_face);
// SET_CT_WRITE(target): bit 0 R, 1 G, 2 B, 3 A.
[[nodiscard]] NvKeplerStatus nvk_3d_color_write(nv_memfifo::NvMemFifoPushWriter& push, uint32_t target, uint32_t mask);
// INVALIDATE_TEXTURE_HEADER_CACHE and INVALIDATE_SAMPLER_CACHE (all lines), and INVALIDATE_TEXTURE_DATA_CACHE when `data` (a texture
// was drawn into since it was last read).
[[nodiscard]] NvKeplerStatus nvk_3d_invalidate_textures(nv_memfifo::NvMemFifoPushWriter& push, bool data);
// INVALIDATE_SHADER_CACHES with INSTRUCTION, DATA and CONSTANT (after new code or constants were written by the CPU).
[[nodiscard]] NvKeplerStatus nvk_3d_invalidate_shaders(nv_memfifo::NvMemFifoPushWriter& push);
// A non-indexed draw: SET_GLOBAL_BASE_INSTANCE_INDEX, then per instance BEGIN (INSTANCE_ID FIRST for the first, SUBSEQUENT after),
// SET_VERTEX_ARRAY_START, DRAW_VERTEX_ARRAY, END. BadArgument for a topology above PATCH (0xe), no vertices or no instances, or
// first + count past 2^32.
[[nodiscard]] NvKeplerStatus nvk_3d_draw(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dDraw& draw);
// An indexed draw: SET_INDEX_BUFFER_A-E, SET_GLOBAL_BASE_VERTEX_INDEX, SET_GLOBAL_BASE_INSTANCE_INDEX, then per instance BEGIN,
// SET_INDEX_BUFFER_F (first), DRAW_INDEX_BUFFER (count), END. BadArgument as for nvk_3d_draw and for a misaligned buffer or indices
// that run past `limit`.
[[nodiscard]] NvKeplerStatus nvk_3d_draw_indexed(nv_memfifo::NvMemFifoPushWriter& push, const NvKepler3dIndexedDraw& draw);
// SET_REPORT_SEMAPHORE_A-D: `payload` written to `address` (4-byte aligned, below 2^40) as one word once every earlier write of the
// pipeline has completed (RELEASE, AFTER_ALL_PRECEEDING_WRITES_COMPLETE, PIPELINE_LOCATION ALL, ONE_WORD).
[[nodiscard]] NvKeplerStatus nvk_3d_fence(nv_memfifo::NvMemFifoPushWriter& push, uint64_t address, uint32_t payload);

}  // namespace hardware::nv_kepler
