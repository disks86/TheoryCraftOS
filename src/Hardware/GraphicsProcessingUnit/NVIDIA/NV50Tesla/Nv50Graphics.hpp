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

// The rendering and compute state of the NV50 family (docs/Hardware/Nvidia/NV50Tesla.md 7.5 and 11, with the method and format tables of
// NV50Tesla.Methods.md / .Formats.md generated into Nv50Methods.hpp): the method streams a channel sends to the M2MF, 2D, 3D and compute
// objects. Every function checks its whole input first (so that PGRAPH never sees a value that does not fit its field, or a combination
// that raises one of the DATA_ERROR codes of 14.3 that the document ties to it), then writes its methods; it writes all of them or none
// (a full pushbuffer leaves the stream as it was). Floating-point state is passed as IEEE-754 bit patterns: nothing here computes with
// floats, so the code builds with the kernel's flags on every architecture.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50CopyEngine.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50IbRing.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NV50Tesla/Nv50Methods.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_nv50 {

// Subchannels as Mesa assigns them (Methods companion): any assignment works once each class is bound with method 0 on it.
inline constexpr uint32_t kNv50Subc3d = 3, kNv50Subc2d = 4, kNv50SubcM2mf = 5, kNv50SubcCompute = 6;

inline constexpr uint32_t kNv50FloatZero = 0x00000000u, kNv50FloatOne = 0x3f800000u;   // IEEE-754 0.0f and 1.0f

enum class Nv50GfxStatus : uint8_t {
  Ok,
  BadArgument,   // a value outside its method field, an address above 40 bits or misaligned, a count out of range
  DataError,     // a combination PGRAPH refuses with the DATA_ERROR code returned beside it (14.3, 11.1, 11.7, 11.9)
  Unsupported,   // not on this chip (a method of a later class), or a case the document sends to another engine
  Overflow,      // the pushbuffer is full: nothing of the call was kept
};
const char* nv50_gfx_status_name(Nv50GfxStatus status);

// The classes a channel binds on this chip (1.1, 11.9) and the companion's chip tag that decides which methods exist.
struct Nv50GfxClasses {
  uint16_t three_d = 0, two_d = 0x502d, m2mf = 0x5039, compute = 0x50c0;
  Nv50ChipTag tag = Nv50ChipTag::All;
};
// 85c0 only on GT215, GT216 and GT218 (Mesa's choice, 11.9); 50c0 everywhere else, MCP89 included.
Nv50GfxClasses nv50_gfx_classes(const Nv50Chip& chip);

// ---- Scratch memory (11.6) ----

struct Nv50ScratchSizes {
  uint32_t tps = 0, tps_pow2 = 0, mps_per_tp = 0;   // popcount(0x1540 bits 15:0), its next power of two, popcount(bits 27:24)
  uint32_t tls_per_thread = 0;   // next power of two of (temporaries x 16) bytes
  uint32_t local_size_log = 0;   // the third LOCAL word: log2(per-thread bytes / 8)
  uint64_t tls_bytes = 0;        // per thread x TPs (pow2) x MPs x 32 warps x 32 threads
  uint64_t stack_bytes = 0;      // TPs (pow2) x MPs x 32 warps x 64 entries x 8 bytes
};
// False for a unit word without a TP or MP, or 0 or more than 128 temporaries.
[[nodiscard]] bool nv50_scratch_sizes(uint32_t graph_units, uint32_t temporaries, Nv50ScratchSizes* out);

// ---- Initial channel state (7.5, 11.9 set-up) ----

// The code buffer of 7.5 step 6: 512 KiB per stage (VP, GP, FP) and 0x1000 more.
inline constexpr uint64_t kNv50CodeSegmentBytes = uint64_t{1} << 19;
inline constexpr uint64_t kNv50CodeBufferBytes = (uint64_t{3} << 19) + 0x1000;
inline constexpr uint64_t kNv50UniformBufferBytes = uint64_t{5} << 16;   // slots 123-127, 64 KiB each (7.5 step 8)
inline constexpr uint64_t kNv50TextureTablesBytes = uint64_t{2} << 16;   // TIC (2048 x 32 bytes), then TSC 64 KiB later (step 9)
inline constexpr uint32_t kNv50TicEntries = 2048, kNv50TscEntries = 2048;
inline constexpr uint32_t kNv50CbSlotVp = 123, kNv50CbSlotGp = 124, kNv50CbSlotFp = 125, kNv50CbSlotCompute = 126, kNv50CbSlotAux = 127;
// Where the unit keeps the zero vector VERTEX_RUNOUT_ADDRESS points at: the last 16 bytes of the auxiliary slot 127 (7.5 step 8 says
// only "near the end"; the initial state writes the four zero words there itself).
inline constexpr uint32_t kNv50AuxRunoutOffset = 0xfff0;
// The fence report (11.8, 11.9 step 7): the 3D class's short report at +0, the compute class's at +16.
inline constexpr uint64_t kNv50FenceBytes = 32;

// RAMHT handles of the objects the channel binds (10.7); compute 0 = no compute object.
struct Nv50ChannelObjects {
  uint32_t m2mf = 0, two_d = 0, three_d = 0, compute = 0;
  uint32_t notifier = 0;   // the notifier ctxdma (DMA_NOTIFY)
  uint32_t vm = 0;         // the ctxdma covering the channel's whole VM (every other DMA_* method)
};
// Buffers in the channel's VM (40-bit addresses).
struct Nv50ChannelMemory {
  uint64_t code = 0;        // kNv50CodeBufferBytes, 256-byte aligned
  uint64_t tls = 0;         // TLS buffer (11.6); with compute at least 64 KiB more than the 3D part (11.9 step 5)
  uint64_t tls_bytes = 0;
  uint32_t local_size_log = 0;   // from nv50_scratch_sizes
  uint64_t stack = 0;
  uint64_t uniforms = 0;    // kNv50UniformBufferBytes, 256-byte aligned
  uint64_t textures = 0;    // kNv50TextureTablesBytes, 32-byte aligned
  uint64_t fence = 0;       // kNv50FenceBytes, 16-byte aligned
};
struct Nv50InitialState {
  Nv50GfxClasses classes;
  Nv50ChannelObjects objects;
  Nv50ChannelMemory memory;
  bool compression_tags = false;   // the kernel allocates tags for compressed kinds: ZETA_COMP_ENABLE / RT_COMP_ENABLE = 1 (step 4)
};
// 7.5 steps 1-14 on M2MF (subchannel 5), 2D (4) and 3D (3), then 11.9 steps 1-7 on compute (6) when a compute object is given.
[[nodiscard]] Nv50GfxStatus nv50_emit_initial_state(Nv50PushBuffer& push, const Nv50InitialState& state);

// ---- Render targets (11.1) ----

struct Nv50ColorTarget {
  uint64_t address = 0;
  uint32_t format = 0;         // fmt::SURFACE_FORMAT_*
  bool linear = false;
  uint32_t pitch = 0;          // linear: bytes per row
  uint32_t tile_mode = 0;      // tiled: the level's tile mode (9.6)
  uint32_t layer_stride = 0;   // bytes (written >> 2)
  uint32_t width = 0, height = 0;
};
struct Nv50DepthTarget {
  uint64_t address = 0;
  uint32_t format = 0;         // fmt::ZETA_FORMAT_*
  uint32_t tile_mode = 0;
  uint32_t layer_stride = 0;
  uint32_t width = 0, height = 0;
  uint32_t layers = 1;
  bool three_d = false;        // the depth resource is a 3D texture (Mesa then sets ZETA_ARRAY_MODE bit 16, as for a single layer)
};
struct Nv50Framebuffer {
  Nv50ColorTarget color[8];
  uint32_t color_count = 0;    // 0-8
  bool has_depth = false;
  Nv50DepthTarget depth;
  uint32_t layers = 1;         // RT_ARRAY_MODE layers (1-0xffff)
  bool layers_are_slices = false;   // RT_ARRAY_MODE MODE = 3D
  uint32_t ms_mode = 0;        // MULTISAMPLE_MODE (MS1 = 0)
  uint32_t width = 0, height = 0;   // SCREEN_SCISSOR
};
// RT_CONTROL with the identity map, the targets, the depth buffer (or ZETA_ENABLE = 0), MULTISAMPLE_MODE and SCREEN_SCISSOR. DataError
// with RT_PITCH_WITH_ZETA, RT_PITCH_WITH_MSAA, RT_TYPES_MISMATCH (linear and tiled targets mixed) or RT_BPP128_WITH_MS8.
[[nodiscard]] Nv50GfxStatus nv50_emit_framebuffer(Nv50PushBuffer& push, const Nv50Framebuffer& fb, uint32_t* data_error);

// ---- Viewport, scissor, clears, fixed function (11.1 step 7, 11.5) ----

struct Nv50Viewport {
  uint32_t index = 0;          // 0-15
  uint32_t x = 0, y = 0, width = 0, height = 0;   // VIEWPORT_HORIZ / VERT (16 bits each)
  uint32_t scale[3] = {0, 0, 0}, translate[3] = {0, 0, 0};   // float bits
  uint32_t depth_near = kNv50FloatZero, depth_far = kNv50FloatOne;
};
[[nodiscard]] Nv50GfxStatus nv50_emit_viewport(Nv50PushBuffer& push, const Nv50Viewport& viewport);
// SCISSOR_ENABLE(index) and SCISSOR_HORIZ/VERT = min | max << 16 (min <= max <= 0xffff).
[[nodiscard]] Nv50GfxStatus nv50_emit_scissor(Nv50PushBuffer& push, uint32_t index, bool enable, uint32_t min_x, uint32_t max_x, uint32_t min_y,
                                              uint32_t max_y);

inline constexpr uint32_t kNv50ClearDepth = 1u << 0, kNv50ClearStencil = 1u << 1, kNv50ClearColor = 0xfu << 2;   // CLEAR_BUFFERS
struct Nv50Clear {
  uint32_t buffers = 0;        // Z, S and the R/G/B/A bits
  uint32_t target = 0;         // render target 0-7
  uint32_t layer = 0;          // 0-0x7ff
  uint32_t color[4] = {0, 0, 0, 0};   // float bits
  uint32_t depth = kNv50FloatOne;
  uint32_t stencil = 0;
};
// The clear values that the buffers use, then CLEAR_BUFFERS.
[[nodiscard]] Nv50GfxStatus nv50_emit_clear(Nv50PushBuffer& push, const Nv50Clear& clear);

struct Nv50Blend {
  uint32_t enable_mask = 0;    // BLEND_ENABLE(i) for render target i
  uint32_t equation_rgb = 0x8006, equation_alpha = 0x8006;   // FUNC_ADD
  uint32_t src_rgb = fmt::BLEND_FACTOR_ONE, dst_rgb = fmt::BLEND_FACTOR_ZERO;
  uint32_t src_alpha = fmt::BLEND_FACTOR_ONE, dst_alpha = fmt::BLEND_FACTOR_ZERO;
  uint32_t color[4] = {0, 0, 0, 0};   // BLEND_COLOR, float bits
};
// The common (not independent) blend state of the Methods companion; factors from the Formats table, equations from BLEND_EQUATION_RGB.
[[nodiscard]] Nv50GfxStatus nv50_emit_blend(Nv50PushBuffer& push, const Nv50Blend& blend);
// DEPTH_TEST_ENABLE, DEPTH_WRITE_ENABLE and DEPTH_TEST_FUNC (NEVER 0x200 .. ALWAYS 0x207).
[[nodiscard]] Nv50GfxStatus nv50_emit_depth(Nv50PushBuffer& push, bool test, bool write, uint32_t func);

// ---- Shaders (11.2) ----

enum class Nv50Stage : uint8_t { Vertex, Geometry, Fragment };
// The stage's segment base in the code buffer (7.5 step 6).
constexpr uint64_t nv50_code_segment(uint64_t code, Nv50Stage stage) { return code + (uint64_t{static_cast<uint8_t>(stage)} << 19); }

struct Nv50VertexProgram {
  uint32_t offset = 0;              // in the VP segment, 0x40-aligned
  uint32_t attr_enable[2] = {0, 0}; // VP_ATTR_EN(0..1)
  uint32_t temps = 0;               // VP_REG_ALLOC_TEMP (1-128)
  uint32_t results = 0;             // VP_REG_ALLOC_RESULT (o[] words the program writes, 0-128)
  uint32_t map_size = 0;            // VP_RESULT_MAP_SIZE (0-68): the interpolant slots the map feeds (Nv50ShaderLink.hpp)
  uint8_t result_map[68] = {};      // VP_RESULT_MAP bytes, `map_size` of them
};
struct Nv50GeometryProgram {
  bool enable = false;
  uint32_t offset = 0, temps = 0, results = 0;
  uint32_t output_primitive = 0;    // GP_OUTPUT_PRIMITIVE_TYPE: POINTS 1, LINE_STRIP 2, TRIANGLE_STRIP 3
  uint32_t vertex_count = 0;        // GP_VERTEX_OUTPUT_COUNT
  uint8_t result_map[128] = {};     // GP_RESULT_MAP bytes (32 words used: see the GP_RESULT_MAP gap)
};
struct Nv50FragmentProgram {
  uint32_t offset = 0, temps = 0;
  uint32_t results = 0;             // FP_RESULT_COUNT
  bool multiple_results = false, exports_z = false, uses_kill = false;   // FP_CONTROL
  uint32_t interp_count = 0, interp_offset = 0, interp_nonflat = 0, position_mask = 0;   // FP_INTERPOLANT_CTRL
  uint32_t multisample = 0;         // FP_MULTISAMPLE (8597+): written only when nonzero or on a GT215-family chip
};
[[nodiscard]] Nv50GfxStatus nv50_emit_vertex_program(Nv50PushBuffer& push, const Nv50VertexProgram& vp);
[[nodiscard]] Nv50GfxStatus nv50_emit_geometry_program(Nv50PushBuffer& push, const Nv50GeometryProgram& gp);
[[nodiscard]] Nv50GfxStatus nv50_emit_fragment_program(Nv50PushBuffer& push, const Nv50GfxClasses& classes, const Nv50FragmentProgram& fp);

// SIFC upload (11.7) of `data` to `address`: chunks of at most 0x8000 bytes, each through an R8_UNORM linear destination (pitch 262144,
// width 65536, height 1) at the address rounded down to 256 bytes with the rest as SIFC_DST_X, the pixels as SIFC_DATA words (the last
// one zero-padded). Leaves the 2D destination set to the last chunk's.
[[nodiscard]] Nv50GfxStatus nv50_emit_sifc_upload(Nv50PushBuffer& push, uint64_t address, ArrayView<const uint8_t> data);
// A program into its stage's segment at a 0x40-aligned offset, then CODE_CB_FLUSH = 0 on the 3D class (11.2).
[[nodiscard]] Nv50GfxStatus nv50_emit_program_upload(Nv50PushBuffer& push, uint64_t code, Nv50Stage stage, uint32_t offset,
                                                     ArrayView<const uint8_t> program);

// Constant buffers (7.5 step 8): CB_DEF of a slot, and data through CB_ADDR / CB_DATA (on the 3D or the compute class).
[[nodiscard]] Nv50GfxStatus nv50_emit_cb_define(Nv50PushBuffer& push, bool compute, uint32_t slot, uint64_t address, uint32_t bytes);
[[nodiscard]] Nv50GfxStatus nv50_emit_cb_data(Nv50PushBuffer& push, bool compute, uint32_t slot, uint32_t offset, ArrayView<const uint32_t> words);
// SET_PROGRAM_CB on the 3D class: slot `slot` as c[index] of `stage`.
[[nodiscard]] Nv50GfxStatus nv50_emit_program_cb(Nv50PushBuffer& push, Nv50Stage stage, uint32_t index, uint32_t slot, bool valid);

// ---- Textures and samplers (11.3) ----

enum class Nv50TextureKind : uint8_t { Tiled, Pitch, Buffer };
struct Nv50TextureView {
  Nv50TextureKind kind = Nv50TextureKind::Tiled;
  uint64_t address = 0;          // Buffer: the buffer's address plus the view's offset
  uint32_t components = 0;       // TIC_0 COMPONENTS_SIZES
  uint8_t data_type[4] = {fmt::TIC_TYPE_UNORM, fmt::TIC_TYPE_UNORM, fmt::TIC_TYPE_UNORM, fmt::TIC_TYPE_UNORM};   // R G B A
  uint8_t swizzle[4] = {fmt::TIC_SOURCE_R, fmt::TIC_SOURCE_G, fmt::TIC_SOURCE_B, fmt::TIC_SOURCE_A};             // X Y Z W sources
  uint32_t texture_type = 1;     // TIC_2 TEXTURE_TYPE (TWO_D); Pitch and Buffer set their own
  uint32_t tile_mode = 0;        // Tiled: 9.6 tile mode (bits 7:4 height, 11:8 depth)
  uint32_t width = 0, height = 1, depth = 1;   // Buffer: width = elements
  uint32_t pitch = 0;            // Pitch: bytes per row
  uint32_t last_level = 0;       // of the whole resource (G84+) ...
  uint32_t view_first_level = 0, view_last_level = 0;   // ... and of the view (G80 uses the view's last level in word 5)
  uint32_t ms_x = 0, ms_y = 0;   // log2 of the sample grid (width << ms_x, height << ms_y)
  bool filter_resolve = false;   // the 8-sample filter-resolve view of Mesa's blitter (word 3 = 0x20000000)
  bool srgb = false, normalized = true;
};
[[nodiscard]] Nv50GfxStatus nv50_tic_entry(const Nv50GfxClasses& classes, const Nv50TextureView& view, uint32_t out[8]);

struct Nv50SamplerState {
  uint32_t wrap_u = fmt::TSC_WRAP_CLAMP_TO_EDGE, wrap_v = fmt::TSC_WRAP_CLAMP_TO_EDGE, wrap_p = fmt::TSC_WRAP_CLAMP_TO_EDGE;
  bool depth_compare = false;
  uint32_t compare_func = 0;     // NEVER 0 .. ALWAYS 7
  uint32_t max_anisotropy = 0;   // 0 = 1:1 .. 7 = 16:1
  bool srgb = false;
  uint32_t mag_filter = 2, min_filter = 2, mip_filter = 1;   // LINEAR, LINEAR, NONE
  int32_t lod_bias = 0;          // in 1/256 (signed 5.8, -4096..4095)
  uint32_t min_lod = 0, max_lod = 0xfff;   // in 1/256 (4.8)
  uint32_t border[4] = {0, 0, 0, 0};       // float bits
  uint8_t srgb_border[3] = {0, 0, 0};
};
[[nodiscard]] Nv50GfxStatus nv50_tsc_entry(const Nv50SamplerState& sampler, uint32_t out[8]);

// BIND_TIC / BIND_TSC of a stage (3D, stages 0-2) or of the compute class (stage ignored).
[[nodiscard]] Nv50GfxStatus nv50_emit_bind_texture(Nv50PushBuffer& push, bool compute, uint32_t stage, uint32_t slot, uint32_t tic, bool valid);
[[nodiscard]] Nv50GfxStatus nv50_emit_bind_sampler(Nv50PushBuffer& push, bool compute, uint32_t stage, uint32_t slot, uint32_t tsc, bool valid);
// TIC_FLUSH / TSC_FLUSH (all, or one entry with SPECIFIC) and, when the GPU wrote a texture, SERIALIZE and TEX_CACHE_CTL = 0x20.
[[nodiscard]] Nv50GfxStatus nv50_emit_texture_flush(Nv50PushBuffer& push, bool compute, int32_t tic_entry, int32_t tsc_entry, bool gpu_written);

// ---- Vertex input and drawing (11.4) ----

struct Nv50VertexBuffer {
  uint32_t slot = 0;             // 0-15
  bool enable = true;
  uint64_t address = 0, size = 0;   // LIMIT = address + size - 1
  uint32_t stride = 0;           // 0-0xfff
  bool per_instance = false;
  uint32_t divisor = 0;
};
[[nodiscard]] Nv50GfxStatus nv50_emit_vertex_buffer(Nv50PushBuffer& push, const Nv50VertexBuffer& buffer);
struct Nv50VertexAttrib {
  uint32_t index = 0;            // 0-15
  uint32_t buffer = 0, offset = 0;   // offset 0-0x3fff
  uint32_t format = 0, type = 0;     // VERTEX_ARRAY_ATTRIB FORMAT / TYPE values
  bool constant = false, bgra = false;
};
[[nodiscard]] Nv50GfxStatus nv50_emit_vertex_attribs(Nv50PushBuffer& push, ArrayView<const Nv50VertexAttrib> attribs);
// VERTEX_ARRAY_FLUSH = 0, after the arrays changed.
[[nodiscard]] Nv50GfxStatus nv50_emit_vertex_flush(Nv50PushBuffer& push);

struct Nv50Draw {
  uint32_t primitive = 4;        // VERTEX_BEGIN_GL PRIMITIVE: POINTS 0 .. TRIANGLE_STRIP_ADJACENCY 0xd (TRIANGLES 4)
  uint32_t first = 0, count = 0;
  uint32_t instances = 1, first_instance = 0;
};
// One VERTEX_BEGIN_GL / VERTEX_BUFFER_FIRST / COUNT / VERTEX_END_GL per instance, INSTANCE_NEXT from the second on; VB_INSTANCE_BASE.
[[nodiscard]] Nv50GfxStatus nv50_emit_draw(Nv50PushBuffer& push, const Nv50Draw& draw);
enum class Nv50IndexSize : uint8_t { U8, U16, U32 };
// An indexed draw with the indices in the pushbuffer (VB_ELEMENT_U32 / U16 two per word / U8 four per word; a tail that does not fill a
// word goes through VB_ELEMENT_U32), VB_ELEMENT_BASE = base_vertex and the primitive restart state.
struct Nv50IndexedDraw {
  uint32_t primitive = 4;
  ArrayView<const uint8_t> indices;   // little-endian elements of `size`
  Nv50IndexSize size = Nv50IndexSize::U32;
  int32_t base_vertex = 0;
  uint32_t instances = 1, first_instance = 0;
  bool restart = false;
  uint32_t restart_index = 0;
};
[[nodiscard]] Nv50GfxStatus nv50_emit_draw_indexed(Nv50PushBuffer& push, const Nv50IndexedDraw& draw);
// An indexed draw that reads its indices from the index buffer itself (11.4, the second form): per instance VERTEX_BEGIN_GL, then for
// each run of at most kNv50IbMaxWords words U8_SETUP = (start & 3) << 30 | count or U16_SETUP = (odd start) << 31 | count (none for
// U32), a long non-increasing header to the element method, the IB entry for the index words (NOT_MAIN), and the setup method back to 0;
// then VERTEX_END_GL. The primitive restart state and the bases as in the inline form. The words after the last IB entry stay in the
// pushbuffer for the next flush. All or nothing on the pushbuffer and the ring (Overflow when either is full).
struct Nv50IndexBufferDraw {
  uint32_t primitive = 4;
  uint64_t address = 0;        // the index buffer in the channel's VM, aligned to the element size
  Nv50IndexSize size = Nv50IndexSize::U32;
  uint32_t first = 0, count = 0;   // elements [first, first + count) of the buffer; count 1 .. 0x3fffffff (the SETUP COUNT field)
  int32_t base_vertex = 0;
  uint32_t instances = 1, first_instance = 0;
  bool restart = false;
  uint32_t restart_index = 0;
  bool gpu_written = false;    // the GPU wrote the indices (stream out, compute): their IB entries carry the no-prefetch bit
};
[[nodiscard]] Nv50GfxStatus nv50_emit_draw_index_buffer(Nv50IbWriter& ib, const Nv50IndexBufferDraw& draw);

// ---- 2D engine and M2MF (11.7) ----

struct Nv50Surface2d {
  uint64_t address = 0;
  uint32_t format = 0;           // fmt::SURFACE_FORMAT_*
  bool linear = true;
  uint32_t pitch = 0;            // linear
  uint32_t tile_mode = 0;        // tiled: BLOCK_DIMENSIONS
  uint32_t depth = 1, layer = 0;
  uint32_t width = 0, height = 0;
};
[[nodiscard]] Nv50GfxStatus nv50_emit_2d_surface(Nv50PushBuffer& push, bool destination, const Nv50Surface2d& surface);
// A blit of the source rectangle onto the destination rectangle (scaled in 32.32 fixed point; the blit runs on BLIT_SRC_Y_INT).
struct Nv50Blit {
  uint32_t dst_x = 0, dst_y = 0, dst_w = 0, dst_h = 0;
  uint32_t src_x = 0, src_y = 0, src_w = 0, src_h = 0;
  bool bilinear = false, corner_origin = true;
};
[[nodiscard]] Nv50GfxStatus nv50_emit_2d_blit(Nv50PushBuffer& push, const Nv50Blit& blit);
// A solid rectangle [x0, x1) x [y0, y1) in `color` of `color_format` (DRAW_SHAPE RECTANGLES, one DRAW_POINT32 pair per corner).
[[nodiscard]] Nv50GfxStatus nv50_emit_2d_fill(Nv50PushBuffer& push, uint32_t color_format, uint32_t color, uint32_t x0, uint32_t y0, uint32_t x1,
                                              uint32_t y1);

struct Nv50M2mfSide {
  uint64_t address = 0;          // linear: the first byte of the copy; tiled: the surface's start
  bool linear = true;
  uint32_t pitch = 0;            // linear: bytes per line
  uint32_t tile_mode = 0;        // tiled (9.6)
  uint32_t row_bytes = 0, height = 0, depth = 1, z = 0;   // tiled: TILING_PITCH (width x cpp), TILING_HEIGHT, DEPTH, POSITION_Z
  uint32_t x_bytes = 0, y = 0;   // tiled: the copy origin
};
struct Nv50M2mfCopy {
  Nv50M2mfSide src, dst;
  uint32_t line_bytes = 0, lines = 0;
};
// The rectangle copy of 11.7 steps 1-3: set-up of both sides, then passes of at most 2047 lines. A tiled row wider than 65536 bytes is
// Unsupported (Mesa uses the 2D engine, step 5); DataError M2MF_LINE_LENGTH_EXCEEDS_PITCH_IN / _OUT for a linear side whose pitch is
// shorter than a line of a multi-line copy.
[[nodiscard]] Nv50GfxStatus nv50_emit_m2mf_copy(Nv50PushBuffer& push, const Nv50M2mfCopy& copy, uint32_t* data_error);
// A linear copy of `bytes` bytes (step 4): passes of up to 128 KiB, line count 1.
[[nodiscard]] Nv50GfxStatus nv50_emit_m2mf_linear(Nv50PushBuffer& push, uint64_t src, uint64_t dst, uint64_t bytes);

// ---- Queries and fences (11.8) ----

// QUERY_GET values Mesa uses (11.8 table).
inline constexpr uint32_t kNv50QueryFence = 0x1000f010, kNv50QueryOcclusion = 0x0100f002, kNv50QueryPrimitivesGenerated = 0x06805002,
                          kNv50QueryPrimitivesEmitted = 0x05805002, kNv50QueryTimestamp = 0x00005002, kNv50QueryEndMarker = 0x00005010,
                          kNv50QueryStreamOutOffset = 0x0d005002;
struct Nv50QueryGet {
  uint32_t mode = 0;             // 0 write, 1 sync, 2 write variant
  bool unk4 = false;
  uint32_t unit = 0xf;           // CROP
  bool sync_greater = false;     // SYNC_COND
  bool counter = false;          // TYPE
  uint32_t select = 0;           // QUERY_SELECT / COUNTER_SELECT
  bool interrupt = false, short_report = false;
  uint32_t index = 0;            // GT200+ (bits 7:5)
};
// The QUERY_GET word from its fields; false for a field that does not fit or an index before GT200.
[[nodiscard]] bool nv50_query_get_word(const Nv50GfxClasses& classes, const Nv50QueryGet& get, uint32_t* out);
// QUERY_ADDRESS, QUERY_SEQUENCE and QUERY_GET on the 3D class. A long report needs a 16-byte aligned address, a short one 4 bytes.
[[nodiscard]] Nv50GfxStatus nv50_emit_query(Nv50PushBuffer& push, uint64_t address, uint32_t sequence, uint32_t get);
// The fence: the sequence written when the pipe is idle (kNv50QueryFence, short form).
[[nodiscard]] Nv50GfxStatus nv50_emit_fence(Nv50PushBuffer& push, uint64_t address, uint32_t sequence);
// The stream-out offset report of buffer i (GT200 and later).
[[nodiscard]] Nv50GfxStatus nv50_emit_streamout_offset_query(Nv50PushBuffer& push, const Nv50GfxClasses& classes, uint64_t address,
                                                             uint32_t sequence, uint32_t buffer);
// COUNTER_ENABLE (a mask of the COUNTER_ENABLE bits) and COUNTER_RESET (one of its values).
[[nodiscard]] Nv50GfxStatus nv50_emit_counters(Nv50PushBuffer& push, const Nv50GfxClasses& classes, uint32_t enable_mask, uint32_t reset);
// Conditional rendering: COND_ADDRESS and COND_MODE (NEVER 0, ALWAYS 1, RES_NON_ZERO 2, EQUAL 3, NOT_EQUAL 4).
[[nodiscard]] Nv50GfxStatus nv50_emit_condition(Nv50PushBuffer& push, uint64_t address, uint32_t mode);

// ---- Compute (11.9) ----

struct Nv50ComputeLaunch {
  uint32_t program_offset = 0;   // in the FP code segment the 3D class set up (Mesa's rule, 11.9)
  uint32_t shared_bytes = 0;
  uint32_t registers = 0;        // CP_REG_ALLOC_TEMP
  ArrayView<const uint32_t> params;   // USER_PARAM(1 .. n), n <= 63
  uint32_t block[3] = {1, 1, 1};
  uint32_t grid[3] = {1, 1, 1};
  uint32_t barriers = 1;
};
// Steps 1-5 of "Launching a grid": the program, the parameters, the block and grid, one LAUNCH per z slice, SERIALIZE. Every value is
// checked against its method field (block and grid dimensions and the thread count 16 bits, barriers 8 bits, at most 63 parameters).
// PGRAPH's own limits behind DATA_ERROR 0x27-0x2e (shared memory, registers, warps) are not given by the document and are left to it.
[[nodiscard]] Nv50GfxStatus nv50_emit_compute_launch(Nv50PushBuffer& push, const Nv50ComputeLaunch& launch);

}  // namespace hardware::nv_nv50
