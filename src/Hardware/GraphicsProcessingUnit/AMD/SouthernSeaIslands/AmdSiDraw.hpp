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

// Draw state and draw commands of GFX6 and GFX7 (docs/Hardware/AMD/SouthernSeaIslands.md sections 11.1 to 11.4 and 11.7, the registers
// of the StateRegisters companion, generated into AmdSiStateRegisters.hpp, and the draw quirks of section 16):
//   - 11.2 the six graphics stages: program address, RSRC1 / RSRC2 and user data in one SET_SH_REG run, GFX7 RSRC3 (CU enable and wave
//     limit, Mesa's defaults), the stage enables (VGT_SHADER_STAGES_EN, VGT_GS_MODE, VGT_TF_PARAM), the ES/GS and GS/VS ring sizes with
//     the VS_PARTIAL_FLUSH and VGT_FLUSH events before them, and the tessellation factor ring and off-chip buffers;
//   - 11.3 the raster configuration per shader engine through GRBM_GFX_INDEX (harvested parts) or broadcast;
//   - 11.4 primitive type, INDEX_TYPE, NUM_INSTANCES, primitive restart, IA_MULTI_VGT_PARAM with the section-16 rule, DRAW_INDEX_2,
//     DRAW_INDEX_AUTO, the indirect draws (SET_BASE, INDEX_BASE, INDEX_BUFFER_SIZE, DRAW_INDIRECT, DRAW_INDEX_INDIRECT), multi draws as
//     single indirect draws, and the Hawaii stream-out VGT_STREAMOUT_SYNC after every draw;
//   - 11.7 the colour targets (CB_COLORn_*), the depth target (DB_* with the HTILE enables of 11.10), and the once-per-context defaults.
//
// Every function checks its arguments and the writer's room first and writes either all of its packets or nothing.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGfx.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiPm4.hpp"

namespace hardware::amd_si {

enum class DrawStatus : uint8_t {
  Ok,
  BadProgram,       // code address unaligned or too wide, user data above 16 or fewer than RSRC2.USER_SGPR
  BadArgument,      // a field outside its range (a reserved stage value, a size that does not fit, a count of 0)
  BadAddress,       // an address unaligned or beyond the packet's width; GFX6 index buffer at 0 (section 16)
  WrongGeneration,  // a register or packet the generation lacks (GFX7 RSRC3 on GFX6, WD_SWITCH_ON_EOP off Hawaii)
  NoRoom,           // the writer has failed or lacks room; nothing was written
};
const char* draw_status_name(DrawStatus status);

// 11.4: EVENT_WRITE event index (bits 11:8) by kind of event.
inline constexpr uint32_t kEventIndexOther = 0;
inline constexpr uint32_t kEventIndexZpassDone = 1;
inline constexpr uint32_t kEventIndexSamplePipelineStat = 2;
inline constexpr uint32_t kEventIndexSampleStreamoutStats = 3;
inline constexpr uint32_t kEventIndexPartialFlush = 4;
inline constexpr uint32_t kEventIndexEndOfPipe = 5;
inline constexpr uint32_t kEventIndexCacheFlush = 7;
// SET_BASE base index 1: the draw / dispatch argument buffer (11.4, 11.5).
inline constexpr uint32_t kSetBaseDrawIndirect = 1;

// One register write of a list (range and byte offset).
struct RegisterValue {
  RegisterRange range;
  uint32_t offset;
  uint32_t value;
};

// --- 11.2 shader stages ---
enum class ShaderStage : uint8_t { Ps, Vs, Gs, Es, Hs, Ls };
inline constexpr uint32_t kShaderStageCount = 6;
inline constexpr uint32_t kStageUserDataCount = 16;
// SPI_SHADER_PGM_LO_<stage>; HI, RSRC1, RSRC2 and USER_DATA_0 follow at +4, +8, +0xC and +0x10; GFX7 RSRC3 is at LO - 4 (11.2).
uint32_t stage_program_register(ShaderStage stage);

struct StageProgram {
  uint64_t code_address = 0;        // 256-byte aligned; LO = bits 39:8, HI = bits 47:40 (below 2^40 on GFX6, 2^48 on GFX7)
  uint32_t rsrc1 = 0;
  uint32_t rsrc2 = 0;
  uint32_t user_data[kStageUserDataCount] = {};
  uint32_t user_data_count = 0;     // at least RSRC2.USER_SGPR (bits 5:1), at most 16
  bool write_rsrc3 = false;         // GFX7 only
  uint32_t rsrc3 = 0;
};
// 11.2: Mesa's GFX7 RSRC3: CU enable all ones and wave limit 0x3F for PS, LS and ES; wave limit 0x3F for HS. Returns false for VS and
// GS, which the document gives no value for (the register keeps its reset value).
[[nodiscard]] bool default_rsrc3(ShaderStage stage, uint32_t* value);
[[nodiscard]] DrawStatus write_stage_program(AmdSiPm4Writer& writer, ShaderStage stage, const StageProgram& program);

// VGT_SHADER_STAGES_EN (LS_EN 1:0, HS_EN 2, ES_EN 4:3, GS_EN 5, VS_EN 7:6, DYNAMIC_HS 8), VGT_GS_MODE, VGT_TF_PARAM. The reserved values
// of LS_EN, ES_EN and VS_EN (3) are refused.
struct StageSetup {
  uint32_t shader_stages_en = 0;
  uint32_t gs_mode = 0;
  uint32_t tf_param = 0;
};
[[nodiscard]] DrawStatus write_stage_setup(AmdSiPm4Writer& writer, const StageSetup& setup);

// The GS rings (11.2): sizes in bytes (multiples of 256), item sizes in words (15 bits). The ring addresses live in the buffer
// descriptors the shaders read (the companion has no ring base register on these chips).
struct GsRings {
  uint64_t esgs_bytes = 0;
  uint64_t gsvs_bytes = 0;
  uint32_t esgs_itemsize = 0;
  uint32_t gsvs_itemsize = 0;
  uint32_t gs_vert_itemsize[4] = {};
};
[[nodiscard]] DrawStatus write_gs_rings(AmdSiPm4Writer& writer, const GsRings& rings);

// Tessellation (11.2): VGT_TF_RING_SIZE (16-bit SIZE), VGT_HS_OFFCHIP_PARAM (buffering 7 bits on GFX6, 9 on GFX7; granularity 0 = 8K, 1 =
// 4K, 2 = 2K, 3 = 1K words), VGT_TF_MEMORY_BASE (address >> 8, 256-byte aligned). The VS_PARTIAL_FLUSH and VGT_FLUSH pair is written first,
// as for the GS rings, since these are global (configuration / user-configuration) registers.
struct TessRings {
  uint64_t tf_ring_address = 0;
  uint32_t tf_ring_size = 0;
  uint32_t offchip_buffering = 0;
  uint32_t offchip_granularity = 0;
};
// Mesa's off-chip buffer size (11.2): 8192 words, 4096 on Hawaii, as the granularity code (0 or 1).
uint32_t default_offchip_granularity(Chip chip);
[[nodiscard]] DrawStatus write_tess_rings(AmdSiPm4Writer& writer, const TessRings& rings);

// --- 11.3 raster configuration ---
// PA_SC_RASTER_CONFIG for each shader engine (the RbConfig of 7.6 step 5): one broadcast write when every engine has the same value, else
// GRBM_GFX_INDEX per engine (SH and instance broadcast) and the broadcast restored. GFX7 also writes PA_SC_RASTER_CONFIG_1 = the chip's
// value of 11.3 (broadcast).
[[nodiscard]] DrawStatus write_raster_config(AmdSiPm4Writer& writer, Chip chip, const RbConfig& rbs);

// --- 11.4 draws ---
enum class IndexSize : uint8_t { U16 = 0, U32 = 1 };
// VGT_DI_PRIM_TYPE: point list 1 to polygon 21 (7, 8, 14 and 15 unused); the 2D types (22 to 28) are refused.
[[nodiscard]] bool valid_primitive_type(uint32_t type);
[[nodiscard]] DrawStatus write_primitive_type(AmdSiPm4Writer& writer, uint32_t type);
// INDEX_TYPE: size in bit 0, byte swap (VGT_DMA_SWAP_MODE, 0 to 3) in bits 3:2.
[[nodiscard]] DrawStatus write_index_type(AmdSiPm4Writer& writer, IndexSize size, uint32_t swap = 0);
[[nodiscard]] DrawStatus write_num_instances(AmdSiPm4Writer& writer, uint32_t instances);
[[nodiscard]] DrawStatus write_primitive_restart(AmdSiPm4Writer& writer, bool enable, uint32_t index);

// IA_MULTI_VGT_PARAM (11.4, section 16). `primgroup_size_field` is written to PRIMGROUP_SIZE (bits 15:0) as given. GFX6 chips with one
// shader engine that draw with instancing and a primitive ID get SWITCH_ON_EOI and PARTIAL_VS_WAVE_ON (section 16). WD_SWITCH_ON_EOP
// exists on Hawaii only.
struct IaMultiVgtParam {
  uint32_t primgroup_size_field = 0;
  bool partial_vs_wave_on = false;
  bool switch_on_eop = false;
  bool partial_es_wave_on = false;
  bool switch_on_eoi = false;
  bool wd_switch_on_eop = false;
  bool primitive_id_with_instancing = false;
};
[[nodiscard]] DrawStatus ia_multi_vgt_param(Chip chip, const IaMultiVgtParam& param, uint32_t* value);
[[nodiscard]] DrawStatus write_ia_multi_vgt_param(AmdSiPm4Writer& writer, Chip chip, const IaMultiVgtParam& param);

// After-draw work of section 16: the Hawaii VGT hang with stream-out enabled needs EVENT_WRITE VGT_STREAMOUT_SYNC after every draw.
struct DrawOptions {
  bool streamout_enabled = false;
  bool predicate = false;           // the packet obeys SET_PREDICATION (header bit 0)
  uint32_t major_mode = 0;          // VGT_DRAW_INITIATOR.MAJOR_MODE (0 or 1)
};

struct IndexedDraw {
  uint64_t index_buffer = 0;        // aligned to the index size; never 0 on GFX6 (section 16)
  IndexSize index_size = IndexSize::U16;
  uint32_t max_indices = 0;         // the indices the buffer holds (bounds clamping)
  uint32_t count = 0;               // 1 to max_indices
};
// DRAW_INDEX_2 (5 body words: max, address low, high, count, initiator with source select DMA).
[[nodiscard]] DrawStatus write_draw_indexed(AmdSiPm4Writer& writer, Chip chip, const IndexedDraw& draw, const DrawOptions& options = {});
// DRAW_INDEX_AUTO (2 body words: count, initiator with source select auto index; `use_opaque` sets bit 6 for stream-out draws).
[[nodiscard]] DrawStatus write_draw_auto(AmdSiPm4Writer& writer, Chip chip, uint32_t count, bool use_opaque, const DrawOptions& options = {});

struct IndirectDraw {
  uint64_t arguments = 0;           // the argument buffer (SET_BASE base index 1), 4-byte aligned
  uint32_t offset = 0;              // of this draw's arguments in it, 4-byte aligned
  uint32_t base_vertex_register = 0;     // the SH register (byte offset, 0xB000 to 0xBFFC) receiving the base vertex
  uint32_t start_instance_register = 0;  // and the one receiving the start instance
  bool indexed = false;
  uint64_t index_buffer = 0;        // indexed: INDEX_BASE (aligned to the index size, not 0 on GFX6)
  IndexSize index_size = IndexSize::U16;
  uint32_t index_count = 0;         // indexed: INDEX_BUFFER_SIZE (at least 1)
};
// SET_BASE, then (indexed) INDEX_BASE and INDEX_BUFFER_SIZE, then DRAW_INDIRECT / DRAW_INDEX_INDIRECT (offset, base-vertex register index,
// start-instance register index, initiator).
[[nodiscard]] DrawStatus write_draw_indirect(AmdSiPm4Writer& writer, Chip chip, const IndirectDraw& draw, const DrawOptions& options = {});
// `count` indirect draws `stride` bytes apart (stride a non-zero multiple of 4): the set-up once, then one DRAW_INDIRECT /
// DRAW_INDEX_INDIRECT per draw. The MULTI packets are not used (status file: their enable bits and firmware needs are not documented).
[[nodiscard]] DrawStatus write_draw_indirect_multi(AmdSiPm4Writer& writer, Chip chip, const IndirectDraw& first, uint32_t count, uint32_t stride,
                                                   const DrawOptions& options = {});
// The initiator the draws use.
uint32_t draw_initiator(uint32_t source_select, uint32_t major_mode, bool use_opaque);

// --- 11.7 render targets ---
inline constexpr uint32_t kColorTargets = 8;
inline constexpr uint32_t kColorTargetStride = 0x3C;
struct ColorTarget {
  uint64_t base = 0;                // 256-byte aligned
  uint32_t pitch = 0;               // in elements, a multiple of 8 (TILE_MAX = pitch / 8 - 1, 11 bits)
  uint32_t height = 0;              // pitch * height a multiple of 64 (SLICE TILE_MAX = pitch * height / 64 - 1, 22 bits)
  uint32_t slice_start = 0, slice_max = 0;   // CB_COLORn_VIEW (11 bits each)
  uint32_t fmask_pitch = 0;         // 0: FMASK_TILE_MAX = TILE_MAX; else a multiple of 8
  uint32_t info = 0;                // CB_COLORn_INFO as built by color_info()
  uint32_t attrib = 0;              // CB_COLORn_ATTRIB as built by color_attrib()
  uint64_t cmask = 0;               // 256-byte aligned, 0 when none
  uint32_t cmask_slice = 0;         // CB_COLORn_CMASK_SLICE TILE_MAX
  uint64_t fmask = 0;               // 256-byte aligned, 0: the colour base (no FMASK)
  uint32_t fmask_slice = 0;         // 0: the slice TILE_MAX
  uint32_t clear_word[2] = {};
};
struct ColorInfo {
  uint32_t format = 0;              // ColorFormat (1 to 22, not the reserved 13, 15)
  uint32_t number_type = 0;         // SurfaceNumber
  uint32_t comp_swap = 0;           // SurfaceSwap
  uint32_t endian = 0;
  bool linear_general = false;
  bool fast_clear = false;          // 11.10: only on a tiled level 0 with CMASK
  bool compression = false;         // FMASK compression
  bool blend_clamp = false, blend_bypass = false, simple_float = false, round_mode = false;
};
[[nodiscard]] DrawStatus color_info(const ColorInfo& info, uint32_t* value);
// ATTRIB: tile mode index (0 to 31), FMASK tile mode index, log2 samples (0 to 3) and log2 fragments, force destination alpha 1.
[[nodiscard]] DrawStatus color_attrib(uint32_t tile_mode_index, uint32_t fmask_tile_mode_index, uint32_t log2_samples, uint32_t log2_fragments,
                                      bool force_dst_alpha_1, uint32_t* value);
[[nodiscard]] DrawStatus write_color_target(AmdSiPm4Writer& writer, uint32_t index, const ColorTarget& target);
// CB_TARGET_MASK / CB_SHADER_MASK (4 bits per target).
[[nodiscard]] DrawStatus write_target_masks(AmdSiPm4Writer& writer, uint32_t target_mask, uint32_t shader_mask);

struct DepthTarget {
  uint64_t z_base = 0;              // 256-byte aligned (read and write bases)
  uint64_t stencil_base = 0;        // 256-byte aligned; ignored without stencil
  uint32_t pitch = 0, height = 0;   // in pixels, multiples of 8 (DB_DEPTH_SIZE in tile units, 11 bits each)
  uint32_t slice_start = 0, slice_max = 0;   // DB_DEPTH_VIEW (11 bits each)
  uint32_t depth_info = 0;          // DB_DEPTH_INFO (the GFX7 address-format fields; 0 on GFX6)
  uint32_t z_format = 0;            // ZFormat 1 to 3
  bool stencil = false;             // STENCIL_8
  uint32_t log2_samples = 0;        // 0 to 3
  uint32_t tile_mode_index = 0;     // 0 to 7
  uint32_t stencil_tile_mode_index = 0;
  uint32_t tile_split = 0, stencil_tile_split = 0;   // TileSplit codes 0 to 6
  uint64_t htile = 0;               // 11.10: 256-byte aligned, 0 when none
  bool last_clear_depth_zero = false;   // 11.10: ZRANGE_PRECISION stays 0 when the last clear value was 0
};
// DB_DEPTH_INFO .. DB_DEPTH_SLICE (one run), DB_DEPTH_VIEW and, with HTILE, DB_HTILE_DATA_BASE, DB_HTILE_SURFACE (FULL_CACHE) and the
// Z / stencil enables of 11.10 (TILE_SURFACE_ENABLE and ALLOW_EXPCLEAR; depth-only TILE_STENCIL_DISABLE; stencil ALLOW_EXPCLEAR only
// single-sampled), DB_RENDER_OVERRIDE2 (DECOMPRESS_Z_ON_FLUSH with 4 or more samples).
[[nodiscard]] DrawStatus write_depth_target(AmdSiPm4Writer& writer, const DepthTarget& target);
// The DB_Z_INFO / DB_STENCIL_INFO / DB_RENDER_OVERRIDE2 values write_depth_target writes.
[[nodiscard]] DrawStatus depth_target_values(const DepthTarget& target, uint32_t* z_info, uint32_t* stencil_info, uint32_t* render_override2);

// --- 11.7 per-context defaults ---
// Everything 11.7 lists, written whether or not the context came from a clear state (section 16: user-space CLEAR_STATE hangs GFX6 and,
// with radeon, GFX7): the generic, window and screen scissors, the tessellation levels, the NaN/Inf, compare-state, preload, primitive-ID
// reset, stream-out buffer configuration, GS ratios, vertex counter, border-colour base (256-byte aligned), GFX6 PA_CL_ENHANCE, line
// stipple, vertex reuse and deallocation, the raster configuration of 11.3, the index limits and instance step rate.
[[nodiscard]] DrawStatus write_context_defaults(AmdSiPm4Writer& writer, Chip chip, const RbConfig& rbs, uint64_t border_color_base);

}  // namespace hardware::amd_si
