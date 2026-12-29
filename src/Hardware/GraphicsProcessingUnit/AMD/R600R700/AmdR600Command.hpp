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

#pragma once

// The 3D command-stream builder of an R600/R700 (docs/Hardware/AMD/R600R700.md 11.1 to 11.9 and 11.11 to 11.13, with the rendering
// rows of section 16). It writes a user stream of the form the kernel checker takes (AmdR600Cs): every buffer address is an
// offset inside a buffer, followed by a relocation NOP whose payload is the buffer's index in the stream's relocation list * 4.
// The caller names buffers by its own handles; relocations() lists them in index order for the submission.
//
// A builder call that refuses its arguments appends nothing and records the error (status()); one that runs out of memory may leave
// a partial sequence. Either way the error is sticky, later calls append nothing, and the stream must not be submitted.
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Formats.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Surface.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r600 {

// Floating-point values travel as IEEE-754 single-precision bit patterns: kernel code on AArch64 is built without FP registers
// (-mgeneral-regs-only), so the builder does its float arithmetic with emulation::softfloat.
using AmdR600F32 = uint32_t;
inline constexpr AmdR600F32 kF32Zero = 0, kF32Half = 0x3F000000u, kF32One = 0x3F800000u;

enum class AmdR600CmdStatus : uint8_t {
  Ok,
  BadArgument,     // a value out of its field, a misaligned offset, a format the target cannot take
  NotOnThisChip,   // a feature the family does not have
  OutOfMemory,
};
const char* cmd_status_name(AmdR600CmdStatus status);

// A place in one of the caller's buffers.
struct AmdR600BufferRef {
  uint32_t handle = 0;
  uint64_t offset = 0;
};

// 11.1 pools of one chip.
struct AmdR600Pools {
  uint16_t ps_gprs, vs_gprs, temp_gprs, gs_gprs, es_gprs;
  uint16_t ps_threads, vs_threads, gs_threads, es_threads;
  uint16_t ps_stack, vs_stack, gs_stack, es_stack;
};
const AmdR600Pools& pools_of(const AmdR600Chip& chip);

// 11.2 colour target. Pitch and height are in elements (blocks); pitch a multiple of 8, pitch * height of 64.
struct AmdR600ColourTarget {
  AmdR600BufferRef buffer;
  AmdR600FormatId format = 0;
  AmdR600ArrayMode mode = AmdR600ArrayMode::LinearAligned;
  uint32_t pitch = 0;
  uint32_t height = 0;
  uint32_t first_slice = 0, last_slice = 0;
  bool cmask = false;              // CMASK at `cmask_at` (CLEAR_ENABLE)
  bool fmask = false;              // also FMASK at `fmask_at` (FRAG_ENABLE, multisampled targets)
  AmdR600BufferRef cmask_at, fmask_at;
  uint32_t cmask_block_max = 0, fmask_tile_max = 0;
};
struct AmdR600DepthTarget {
  AmdR600BufferRef buffer;
  AmdR600FormatId format = 0;
  AmdR600ArrayMode mode = AmdR600ArrayMode::Tiled1DThin;   // never linear
  uint32_t pitch = 0, height = 0;
  uint32_t first_slice = 0, last_slice = 0;
  bool htile = false;
  AmdR600BufferRef htile_at;
  AmdR600F32 clear_depth = kF32One;
};

// 11.4.
struct AmdR600Blend {
  bool enable = false;
  uint8_t colour_src = 1, colour_func = 0, colour_dst = 0;   // CB_BLENDn_CONTROL codes (factor ONE / ZERO, DST_PLUS_SRC)
  bool separate_alpha = false;
  uint8_t alpha_src = 1, alpha_func = 0, alpha_dst = 0;
};
struct AmdR600BlendState {
  AmdR600Blend target[8];
  bool independent = false;        // per-target state (PER_MRT_BLEND; target 0's state on R600 itself)
  uint8_t logic_op = 0xC;          // GL logic op 4-bit code; COPY (0xC) gives ROP3 0xCC
  bool logic_op_enable = false;
  bool multiwrite = false;
  bool alpha_to_coverage = false, alpha_to_coverage_dither = false;
  uint32_t colour_mask = 0xF;      // CB_TARGET_MASK, 4 bits per target
  AmdR600F32 constant[4] = {0, 0, 0, 0};
};
struct AmdR600StencilFace {
  uint8_t func = 7, fail = 0, zpass = 0, zfail = 0;   // DB_DEPTH_CONTROL codes
  uint8_t ref = 0, read_mask = 0xFF, write_mask = 0xFF;
};
struct AmdR600DepthStencilState {
  bool depth_test = false, depth_write = false;
  uint8_t depth_func = 1;          // LESS
  bool stencil = false, two_sided = false;
  AmdR600StencilFace front, back;
  bool alpha_test = false;
  uint8_t alpha_func = 7;
  AmdR600F32 alpha_ref = kF32Zero;
};
// The pixel shader facts DB_SHADER_CONTROL needs.
struct AmdR600PixelShaderOutputs {
  bool exports_depth = false, exports_stencil = false, exports_mask = false, kills = false, coverage_to_mask = false;
};

// 11.5.
enum class AmdR600Cull : uint8_t { None, Front, Back, Both };
struct AmdR600RasterState {
  AmdR600Cull cull = AmdR600Cull::None;
  bool front_cw = false;
  uint8_t fill_front = 2, fill_back = 2;   // 0 points, 1 lines, 2 triangles
  bool offset_point = false, offset_line = false, offset_fill = false;
  AmdR600F32 offset_units = kF32Zero, offset_scale = kF32Zero, offset_clamp = kF32Zero;
  bool provoking_last = true;
  bool flat_shade = false;
  bool point_sprite = false, sprite_upper_left = false;
  AmdR600F32 point_size = kF32One, point_min = kF32Zero, point_max = 0x46000000u /* 8192 */, line_width = kF32One;
  bool scissor = false;
  bool multisample = false, line_stipple = false;
  uint16_t stipple_pattern = 0xFFFF;
  uint8_t stipple_repeat = 1;
  uint8_t clip_plane_enable = 0;  // bits 5:0
  bool clip_halfz = false, depth_clamp = false, rasterizer_discard = false;
  bool sample_shading = false;     // the pixel shader runs per sample (RV770 8x: TILE_COVER_DISABLE, section 16)
};
struct AmdR600Viewport {
  AmdR600F32 x = 0, y = 0, width = 0, height = 0, min_depth = 0, max_depth = kF32One;
};
struct AmdR600Scissor {
  uint32_t x = 0, y = 0, width = 8192, height = 8192;
};

// 11.6.
enum class AmdR600ProgramStage : uint8_t { Pixel, Vertex, Geometry, Export, Fetch };
struct AmdR600PixelInputs {
  uint8_t count = 0;               // interpolated parameters
  uint8_t semantic[32] = {};
  bool flat[32] = {};
  bool position = false;
  uint8_t position_gpr = 0;
  bool front_face = false;
  uint8_t front_face_gpr = 0;
};

// 11.6 geometry pipeline.
struct AmdR600GeometryState {
  bool enabled = false;            // a geometry shader is bound (VGT_GS_MODE scenario G); off: everything below is ignored
  uint32_t max_vertices = 1;       // output vertices per input primitive, 1 to 1024 (CUT_MODE, R7xx VGT_GS_MAX_VERT_OUT)
  uint32_t output_primitive = 2;   // VGT_GS_OUT_PRIM_TYPE: 0 points, 1 line strip, 2 triangle strip
  uint32_t vertex_itemsize = 0;    // SQ_GS_VERT_ITEMSIZE, words of one GS output vertex
  uint32_t esgs_itemsize = 0;      // SQ_ESGS_RING_ITEMSIZE, words of one ES output vertex
  uint32_t gsvs_itemsize = 0;      // SQ_GSVS_RING_ITEMSIZE, words; rounded up per chip (gsvs_itemsize_rounded)
  bool primitive_id = false;       // a stage reads the primitive id (VGT_PRIMITIVEID_EN, also without a geometry shader)
};
// Section 16: SQ_GSVS_RING_ITEMSIZE rounded up to 32 words on RV610 and to 16 on R600, RV630, RV670, RV620 and RV635; RS780 and the
// R7xx chips take it as it is.
uint32_t gsvs_itemsize_rounded(const AmdR600Chip& chip, uint32_t words);

// 11.7.
struct AmdR600TextureView {
  AmdR600BufferRef base;           // level 0
  AmdR600BufferRef mips;           // level 1 (the base buffer again when there are no mips)
  AmdR600FormatId format = 0;
  uint8_t dim = 1;                 // SQ_TEX_DIM codes
  AmdR600ArrayMode mode = AmdR600ArrayMode::LinearAligned;
  bool depth_tile = false;         // TILE_TYPE 1 (non-displayable, depth/stencil)
  uint32_t pitch = 0, width = 1, height = 1, depth = 1;
  uint8_t base_level = 0, last_level = 0;
  uint32_t first_layer = 0, last_layer = 0;
  uint8_t swizzle[4] = {0, 1, 2, 3};
  bool stencil = false;            // a depth/stencil format sampled as its stencil
};
struct AmdR600Sampler {
  uint8_t wrap[3] = {0, 0, 0};     // SQ_TEX_WRAP...
  uint8_t mag = 1, min = 1, mip = 0;
  uint8_t max_aniso = 0;           // 0..4 for 1x..16x
  uint8_t border = 0;              // border colour type; 3 = register
  AmdR600F32 border_colour[4] = {0, 0, 0, 0};
  uint8_t compare = 0;             // depth compare function; 0 never = off
  bool compare_enable = false;
  bool array_target = false;
  AmdR600F32 min_lod = kF32Zero, max_lod = 0x41700000u /* 15 */, lod_bias = kF32Zero;
};

// 11.8.
struct AmdR600Draw {
  uint32_t primitive = 4;          // DI_PT_* code
  uint32_t count = 0;
  uint32_t instances = 1;
  int32_t index_bias = 0;
  uint32_t start_instance = 0;
  bool indexed = false;
  bool index32 = false;
  AmdR600BufferRef indices;        // the first index to draw
  bool restart = false;
  uint32_t restart_index = 0xFFFFFFFF;
  bool predicated = false;
};
inline constexpr uint32_t kPrimPointList = 1, kPrimLineList = 2, kPrimLineStrip = 3, kPrimTriList = 4, kPrimTriFan = 5,
                          kPrimTriStrip = 6, kPrimRectList = 0x11;

// 11.9.
inline constexpr uint32_t kFlushConstants = 1u << 0, kFlushVertexBuffers = 1u << 1, kFlushTextures = 1u << 2, kFlushColour = 1u << 3,
                          kFlushDepth = 1u << 4, kFlushStreamOut = 1u << 5, kFlushColourMeta = 1u << 6, kFlushDepthMeta = 1u << 7,
                          kFlushWait3d = 1u << 8, kFlushWaitDma = 1u << 9, kFlushPartialPs = 1u << 10;

// 11.11.
enum class AmdR600Query : uint8_t { Occlusion, PipelineStatistics, StreamOutStatistics, Timestamp, TimeElapsed };

class AmdR600CommandStream {
 public:
  AmdR600CommandStream(const AmdR600Chip& chip, allocators::IAllocator& allocator);

  AmdR600CmdStatus status() const { return status_; }
  ArrayView<const uint32_t> words() const { return words_.view(); }
  ArrayView<uint32_t> writable_words() { return words_.view(); }
  // The caller's buffer handles in relocation order (index i: relocation NOP payload i * 4).
  ArrayView<const uint32_t> relocations() const { return relocs_.view(); }

  // --- Packets ---
  void config(uint32_t reg, ArrayView<const uint32_t> values);
  void context(uint32_t reg, ArrayView<const uint32_t> values);
  void config1(uint32_t reg, uint32_t value) { config(reg, ArrayView<const uint32_t>(&value, 1)); }
  void context1(uint32_t reg, uint32_t value) { context(reg, ArrayView<const uint32_t>(&value, 1)); }
  void ctl_const(uint32_t reg, ArrayView<const uint32_t> values);
  void loop_const(uint32_t reg, uint32_t value);
  void bool_const(uint32_t reg, uint32_t value);
  void event(uint32_t type, uint32_t index);
  void wait_until(uint32_t bits);

  // --- 11.1 ---
  void start_of_stream();
  // SQ_GPR_RESOURCE_MGMT_1/2: the pools' split, or one that gives a geometry shader `gs` GPRs (and the ES as many), after a
  // 3D-idle wait. The pixel and vertex shares shrink evenly.
  void gpr_split(uint32_t gs_gprs = 0);
  void end_of_stream();

  // --- 11.2 / 11.3 ---
  void colour_target(uint32_t n, const AmdR600ColourTarget& target);
  void colour_target_off(uint32_t n);
  void depth_target(const AmdR600DepthTarget& target);
  void depth_target_off();
  // Window scissor, CB_SHADER_CONTROL, CB_COLOR_CONTROL / CB_TARGET_MASK for the targets now bound, and (RV610 to RS880)
  // SURFACE_BASE_UPDATE for the bases changed since the last call. Call it after binding the targets.
  void framebuffer(uint32_t width, uint32_t height, uint32_t colour_buffers);
  void multisample(uint32_t samples, uint8_t sample_mask);

  // --- 11.4 / 11.5 ---
  void blend(const AmdR600BlendState& state);
  void depth_stencil(const AmdR600DepthStencilState& state, const AmdR600PixelShaderOutputs& ps, bool htile_bound,
                     bool integer_target);
  void occlusion_counting(bool active, bool precise);
  void rasterizer(const AmdR600RasterState& state, uint32_t depth_bits, bool depth_float);
  void viewports(ArrayView<const AmdR600Viewport> viewports, ArrayView<const AmdR600Scissor> scissors, bool scissor_enable);
  void clip_planes(ArrayView<const AmdR600F32> planes);   // 4 floats per plane, at most 6
  void guard_band_primitive(uint32_t primitive, AmdR600F32 line_width, AmdR600F32 point_size);

  // --- 11.6 / 11.7 ---
  void shader(AmdR600ProgramStage stage, AmdR600BufferRef program, const AmdR600ProgramInfo& info);
  void pixel_inputs(const AmdR600PixelInputs& inputs, uint32_t colour_exports, bool exports_depth);
  void vertex_outputs(ArrayView<const uint8_t> semantics, uint32_t vs_out_cntl);
  // VGT_GS_MODE, VGT_GS_OUT_PRIM_TYPE, VGT_VTX_CNT_EN, VGT_GS_MAX_VERT_OUT (R7xx), the three item sizes, VGT_PRIMITIVEID_EN and, with a
  // geometry shader, VGT_GS_PER_ES / VGT_ES_PER_GS / VGT_GS_PER_VS. Also decides the section 16 SMX wait after draws.
  void geometry(const AmdR600GeometryState& state);
  // The ES->GS and GS->VS rings (256-byte aligned bases, sizes multiples of 256 bytes), between a 3D-idle wait with VGT_FLUSH before
  // and after (11.6).
  void geometry_rings(AmdR600BufferRef esgs, uint64_t esgs_bytes, AmdR600BufferRef gsvs, uint64_t gsvs_bytes);
  void vertex_buffer(uint32_t slot, AmdR600BufferRef buffer, uint32_t bytes, uint32_t stride);
  void constant_buffer(AmdR600ProgramStage stage, uint32_t n, AmdR600BufferRef buffer, uint32_t bytes);
  void texture(AmdR600ProgramStage stage, uint32_t slot, const AmdR600TextureView& view);
  void sampler(AmdR600ProgramStage stage, uint32_t slot, const AmdR600Sampler& sampler);

  // --- 11.8 / 11.9 ---
  void draw(const AmdR600Draw& draw);
  void flush(uint32_t what);

  // --- 11.11 to 11.13 ---
  void query_begin(AmdR600Query query, AmdR600BufferRef result);
  void query_end(AmdR600Query query, AmdR600BufferRef result);
  // Marks the result slots of disabled backends written (0x80000000 in the high words), as 11.11 asks before first use.
  void occlusion_prepare(AmdR600BufferRef result, uint32_t enabled_backends);
  void streamout_begin(ArrayView<const AmdR600BufferRef> buffers, ArrayView<const uint32_t> sizes_words,
                       ArrayView<const uint32_t> strides_words, ArrayView<const uint32_t> offsets_words, AmdR600BufferRef* append_from);
  void streamout_end(ArrayView<const AmdR600BufferRef> filled_sizes);
  void draw_auto(uint32_t primitive, uint32_t stride_bytes, AmdR600BufferRef filled_size);
  void predication(AmdR600BufferRef result, uint32_t operation, bool draw_if_visible, bool wait, uint32_t blocks);
  void predication_off();

  // --- 10.7 ---
  // One CP_DMA packet copying `bytes` (1 .. 0x1FFFFF) from `src` to `dst`, CP_SYNC when `sync`; relocations source then destination.
  void cp_dma(AmdR600BufferRef dst, AmdR600BufferRef src, uint32_t bytes, bool sync);

  // --- 11.15 helper draws ---
  // CB_COLOR_CONTROL.SPECIAL_OP and CB_TARGET_MASK / CB_SHADER_MASK forced to the given values (EXPAND_SAMPLES, RESOLVE_BOX)
  // until cb_special_off(); the R6xx per-draw re-emission (section 16) repeats the forced values.
  void cb_special(uint32_t special_op, uint32_t target_mask, uint32_t shader_mask);
  void cb_special_off();
  // Bits ORed into DB_RENDER_CONTROL and DB_RENDER_OVERRIDE (copy, compress-disable, clear-enable, NOOP_CULL_DISABLE), and HiZ forced
  // off, until db_special_off(); both re-emit the two registers.
  void db_special(uint32_t control_bits, uint32_t override_bits, bool force_hiz_off);
  void db_special_off() { db_special(0, 0, false); }

 private:
  bool reserve(uint64_t words);
  void put(uint32_t word) { (void)words_.push_back(word); }   // after reserve()
  bool relocation(uint32_t handle);
  bool fail(AmdR600CmdStatus status);
  bool ok() const { return status_ == AmdR600CmdStatus::Ok; }
  void set_regs(uint32_t opcode, uint32_t base, uint32_t start, uint32_t end, uint32_t reg, ArrayView<const uint32_t> values);
  void context_reloc(uint32_t reg, uint32_t value, uint32_t handle);
  void split_address(uint32_t opcode, uint32_t pre_count, const uint32_t* pre, AmdR600BufferRef where, uint32_t high_bits,
                     uint32_t post_count, const uint32_t* post);

  void emit_cb_misc();
  void emit_sc_mode();
  void emit_db_misc();
  void emit_guard_band();
  void draw_tail();
  void query_point(AmdR600Query query, AmdR600BufferRef result, bool begin);

  const AmdR600Chip& chip_;
  List<uint32_t> words_;
  List<uint32_t> relocs_;
  AmdR600CmdStatus status_ = AmdR600CmdStatus::Ok;
  // State other calls depend on.
  uint32_t base_updates_ = 0;      // SURFACE_BASE_UPDATE bits pending
  uint32_t su_sc_mode_ = 0;        // PA_SU_SC_MODE_CNTL of the rasterizer state (R6xx re-emits it per draw)
  uint32_t blend_control_ = 0;     // CB_COLOR_CONTROL without SPECIAL_OP
  uint32_t cb_color_control_ = 0, cb_target_mask_ = 0;
  uint32_t colour_mask_ = 0xFFFFFFFFu, shader_mask_ = 0xF;
  uint32_t stipple_ = 0;
  uint32_t sc_mode_ = 0;           // PA_SC_MODE_CNTL of the rasterizer state, without TILE_COVER_DISABLE
  bool sc_mode_valid_ = false, sample_shading_ = false;
  uint32_t samples_ = 1;
  uint8_t bound_targets_ = 0, integer_targets_ = 0, streamout_buffers_ = 0;
  bool htile_bound_ = false, alpha_test_ = false, occlusion_active_ = false, occlusion_precise_ = false;
  bool stipple_enabled_ = false, clip_halfz_ = false, geometry_bound_ = false, streamout_active_ = false;
  AmdR600F32 discard_distance_ = kF32Zero, discard_watermark_ = kF32Zero;
  AmdR600Viewport guard_viewport_;
  bool guard_valid_ = false;
  // 11.15 overrides.
  bool cb_special_active_ = false;
  uint32_t cb_special_op_ = 0, cb_special_target_ = 0, cb_special_shader_ = 0;
  uint32_t db_special_control_ = 0, db_special_override_ = 0;
  bool db_special_hiz_off_ = false;
};

// 11.5 guard band: the four adjust values (vertical clip, vertical discard, horizontal clip, horizontal discard).
struct AmdR600GuardBand {
  AmdR600F32 vert_clip, vert_disc, horz_clip, horz_disc;
};
AmdR600GuardBand guard_band(const AmdR600Viewport& viewport, AmdR600F32 discard_distance);

// 11.3 sample locations packed for `samples` (1, 2, 4, 8): word 0 and (8 samples) word 1.
void sample_locations(uint32_t samples, uint32_t* word0, uint32_t* word1, uint32_t* max_distance);

}  // namespace hardware::amd_r600
