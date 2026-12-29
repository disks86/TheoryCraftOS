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

// Shader stages, fetch resources, samplers and cache flushes of docs/Hardware/AMD/EvergreenNorthernIslands.md 11.6 - 11.8:
//   - the program registers of the six hardware stages and the fetch shader, VGT_SHADER_STAGES_EN for each pipeline shape;
//   - the 16 constant buffers of a stage (SQ_ALU_CONST_CACHE / SQ_ALU_CONST_BUFFER_SIZE);
//   - the fixed split of the 1024 fetch-resource slots and of the sampler slots per stage;
//   - texture and buffer resources (8 dwords, SET_RESOURCE), samplers (3 dwords, SET_SAMPLER) with the register border colour;
//   - the cache-flush sequence (EVENT_WRITE, WAIT_UNTIL, SURFACE_SYNC) with Cayman's DEALLOC_STATE rule after a dispatch.
//
// A vertex or tessellation-evaluation shader that runs on the ES hardware stage binds its constants, resources and samplers
// through the VS blocks (the ES stage has no blocks of its own in the companion). Builders validate everything first and write
// nothing on failure. Integer only.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenStartState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenSurface.hpp"

namespace hardware::amd_evergreen::shader_state {

enum class StateError : uint8_t {
  Ok,
  BadIndex,        // a constant-buffer, resource or sampler index outside its stage's block
  BadArgument,     // a field the stage does not have, an unknown format or code, a level/layer range outside the surface
  Misaligned,      // an address not 256-byte aligned (or not at the surface's base alignment), or beyond 40 bits
  FieldOverflow,   // a value that does not fit its register field
  BadSamples,      // a sample count that does not match the dimension (MSAA: 2, 4, 8)
  NoRoom,          // the StateWrites list or the word writer is too small
};
const char* state_error_name(StateError error);

// --- 11.6 shader stages ------------------------------------------------------------------------------------------------------

enum class HwStage : uint8_t { PS, VS, GS, ES, HS, LS };
inline constexpr uint32_t kHwStages = 6;
struct ProgramRegisters {
  uint32_t start = 0, resources = 0, resources_2 = 0;
};
ProgramRegisters program_registers(HwStage stage);

// SQ_PGM_RESOURCES_2 of PS and VS: the float rounding and denorm modes (the companion gives no fields for the other stages, so
// they must stay at the default 0).
struct FloatMode {
  uint32_t single_round = 0;   // V_SQ_ROUND_* (0..3)
  uint32_t double_round = 0;
  bool allow_single_denorm_in = false, allow_single_denorm_out = false;
  bool allow_double_denorm_in = false, allow_double_denorm_out = false;
};

struct ShaderProgram {
  uint64_t address = 0;            // GPU address of the code, 256-byte aligned, below 2^40
  uint32_t num_gprs = 0;           // 0..255
  uint32_t stack_size = 0;         // 0..255
  bool dx10_clamp = true;
  bool uncached_first_inst = false;
  bool prime_cache_on_draw = false;   // PS, HS and LS only
  bool clamp_consts = false;          // PS only
  FloatMode float_mode;
};
// SQ_PGM_START_<stage> = address >> 8, SQ_PGM_RESOURCES_<stage> and SQ_PGM_RESOURCES_2_<stage>.
[[nodiscard]] StateError build_shader_program(HwStage stage, const ShaderProgram& program, StateWrites* out);
// SQ_PGM_START_FS: the fetch shader the vertex shader calls.
[[nodiscard]] StateError build_fetch_shader(uint64_t address, StateWrites* out);

// The pipeline shape, and VGT_SHADER_STAGES_EN for it: compute = CS_ON (2); tessellation turns LS and HS on and runs the
// evaluation shader on VS (or on ES under a geometry shader); a geometry shader runs ES -> GS -> the VS copy shader.
struct PipelineShape {
  bool tessellation = false;
  bool geometry = false;
  bool compute = false;   // exclusive with the other two
};
[[nodiscard]] bool shader_stages_en(const PipelineShape& shape, uint32_t* out);

// --- binding stages: constant buffers, fetch resources, samplers --------------------------------------------------------------

// The API stages that own binding blocks. Compute uses the LS constant registers but its own resource and sampler blocks; FS (the
// fetch shader) has resources only.
enum class Stage : uint8_t { PS, VS, GS, HS, LS, CS, FS };
inline constexpr uint32_t kStages = 7;

inline constexpr uint32_t kConstantBuffersPerStage = 16;
inline constexpr uint32_t kConstantBufferUnitBytes = 256;   // 16 constants of 16 bytes (see the status file)
// SQ_ALU_CONST_CACHE_<stage>_<index> = address >> 8 and SQ_ALU_CONST_BUFFER_SIZE_<stage>_<index> = the size in 256-byte units,
// rounded up. `bytes` must be at least 1. FS has no constant buffers (BadIndex).
[[nodiscard]] StateError build_constant_buffer(Stage stage, uint32_t index, uint64_t address, uint64_t bytes, StateWrites* out);

inline constexpr uint32_t kResourceSlots = 1024;
inline constexpr uint32_t kResourceDwords = 8;
struct SlotBlock {
  uint32_t first = 0, count = 0;
};
// 11.6: the stage's fetch-resource block (PS 0-175, VS 176-335, GS 336-495, HS 496-655, LS 656-815, CS 816-991, FS 992-1023).
SlotBlock resource_block(Stage stage);
// The global slot of a stage-relative resource index; false outside the block.
[[nodiscard]] bool resource_slot(Stage stage, uint32_t index, uint32_t* slot);

inline constexpr uint32_t kSamplerSlots = 128;   // 0x3C000 - 0x3C600, 12 bytes each
inline constexpr uint32_t kSamplersPerStage = 18;
inline constexpr uint32_t kSamplerDwords = 3;
// The sampler block of a stage: 18 slots each, PS 0, VS 18, GS 36, HS 54, LS 72, CS 90. FS has none (count 0).
SlotBlock sampler_block(Stage stage);
[[nodiscard]] bool sampler_slot(Stage stage, uint32_t index, uint32_t* slot);
// TD_<stage>_SAMPLER0_BORDER_INDEX: 0xA400 + 0x14 x (PS, VS, GS, HS, LS, CS); 0 for FS.
uint32_t border_color_register(Stage stage);

// --- 11.7 texture resources --------------------------------------------------------------------------------------------------

enum class TextureDim : uint8_t { Tex1D = 0, Tex2D = 1, Tex3D = 2, Cube = 3, Tex1DArray = 4, Tex2DArray = 5, Tex2DMsaa = 6,
                                  Tex2DArrayMsaa = 7 };
inline constexpr uint32_t kSelX = 0, kSelY = 1, kSelZ = 2, kSelW = 3, kSel0 = 4, kSel1 = 5;

struct TextureView {
  const surface::SurfaceLayout* layout = nullptr;   // the miptree (non-null)
  uint64_t base = 0;                 // GPU address of the surface, at the layout's base alignment
  TextureDim dim = TextureDim::Tex2D;
  uint32_t data_format = 0;          // FMT_* code (DATA_FORMAT, word 7)
  uint32_t num_format = 0;           // SQ_NUM_FORMAT_NORM / INT / SCALED
  uint32_t format_comp[4] = {0, 0, 0, 0};   // SQ_FORMAT_COMP_* per channel (0..2)
  bool srf_mode_no_zero = false;     // SRF_MODE_ALL
  bool force_degamma = false;        // sRGB
  uint32_t endian = 0;               // ENDIAN_SWAP (0..3)
  uint32_t swizzle[4] = {kSelX, kSelY, kSelZ, kSelW};
  uint32_t base_level = 0, last_level = 0;   // within the layout's levels (MSAA: 0)
  uint32_t base_array = 0, last_array = 0;   // layers (cube: faces), within the surface
  uint32_t samples = 1;              // MSAA dimensions: 2, 4 or 8; otherwise 1
  bool msaa_depth = false;           // an MSAA depth texture: the mip word is 0
  uint64_t fmask_address = 0;        // MSAA colour: the FMASK surface (256-byte aligned, non-zero)
  uint32_t fmask_bank_height = 1;    // MSAA colour: the FMASK surface's bank height (1, 2, 4, 8)
  bool non_displayable = true;       // NON_DISP_TILING_ORDER for a tiled surface
  uint32_t perf_modulation = 0;      // 0..7
  bool interlaced = false;
  bool depth_sample_order = false;
};
struct ResourceWords {
  uint32_t word[kResourceDwords] = {};
};
// The eight words of a texture resource. MAX_ANISO_RATIO is 4 when the view has more than one level, as Mesa sets it.
[[nodiscard]] StateError texture_resource(const AmdEvergreenChip& chip, const surface::TilingConfig& config,
                                          const TextureView& view, ResourceWords* out);

// --- buffer resources (vertex buffers, buffer textures, constant buffers read through the texture cache) ----------------------
struct BufferView {
  uint64_t address = 0;          // below 2^40
  uint64_t bytes = 0;            // 1 .. 2^32
  uint32_t stride = 0;           // 0..2047
  bool clamp_x = false;
  uint32_t data_format = 0;      // FMT_* code
  uint32_t num_format = 0;       // 0..2
  bool format_comp_signed = false;
  bool srf_mode_no_zero = false;
  uint32_t endian = 0;           // 0..3
  bool uncached = false;
  uint32_t swizzle[4] = {kSelX, kSelY, kSelZ, kSelW};
  uint32_t elements = 0;         // word 4 (Mesa's element count; 0 for a constant buffer)
};
[[nodiscard]] StateError buffer_resource(const BufferView& view, ResourceWords* out);

// SET_RESOURCE of one resource at the global `slot` (header bit 1 set for compute packets).
inline constexpr uint32_t kSetResourceWords = 2 + kResourceDwords;
[[nodiscard]] StateError emit_resource(AmdEvergreenWordWriter& out, uint32_t slot, const ResourceWords& words, bool compute);

// --- samplers ----------------------------------------------------------------------------------------------------------------
inline constexpr uint32_t kBorderTransparentBlack = 0, kBorderOpaqueBlack = 1, kBorderOpaqueWhite = 2, kBorderRegister = 3;
struct SamplerState {
  uint32_t clamp_x = 0, clamp_y = 0, clamp_z = 0;   // SQ_TEX_WRAP .. SQ_TEX_MIRROR_ONCE_BORDER (0..7)
  uint32_t mag_filter = 0, min_filter = 0;          // XY filter (0..3)
  uint32_t z_filter = 0, mip_filter = 0;            // NONE, POINT, LINEAR (0..2)
  uint32_t max_anisotropy = 1;                      // 1, 2, 4, 8 or 16
  uint32_t border_type = kBorderTransparentBlack;
  uint32_t compare_function = 0;                    // SQ_TEX_DEPTH_COMPARE_* (0..7)
  uint32_t chroma_key = 0;                          // 0..2
  int32_t min_lod = 0, max_lod = 15 * 256;          // 1/256 units, clamped to 0..15
  int32_t lod_bias = 0;                             // 1/256 units, clamped to -16..16
  uint32_t lod_bias_sec = 0;                        // raw 6-bit field
  uint32_t perf_mip = 0, perf_z = 0;                // 0..15
  uint32_t aniso_bias = 0;                          // raw 6-bit field
  bool mc_coord_truncate = false, force_degamma = false, truncate_coord = false, disable_cube_wrap = false;
  uint32_t border_color[4] = {0, 0, 0, 0};          // RGBA IEEE bits, used with kBorderRegister
};
struct SamplerWords {
  uint32_t word[kSamplerDwords] = {};
};
[[nodiscard]] StateError sampler_words(const SamplerState& state, SamplerWords* out);
// Words of emit_sampler: SET_SAMPLER, plus a 5-register SET_CONFIG_REG of the border block with a register border colour.
uint32_t sampler_emit_words(const SamplerState& state);
// The sampler `index` of `stage`: SET_SAMPLER at the stage's slot, and with a register border colour the stage's
// TD_<stage>_SAMPLER0_BORDER_INDEX = index followed by RED, GREEN, BLUE, ALPHA. CS packets carry the compute bit.
[[nodiscard]] StateError emit_sampler(AmdEvergreenWordWriter& out, Stage stage, uint32_t index, const SamplerState& state);

// --- 11.8 cache flushes ------------------------------------------------------------------------------------------------------
struct FlushRequest {
  bool ps_partial_flush = false;   // EVENT_WRITE PS_PARTIAL_FLUSH (index 4)
  bool cs_partial_flush = false;   // EVENT_WRITE CS_PARTIAL_FLUSH (index 4)
  bool wait_3d_idle = false;       // WAIT_UNTIL WAIT_3D_IDLE (before the SURFACE_SYNC)
  bool wait_cp_dma_idle = false;   // WAIT_UNTIL WAIT_CP_DMA_IDLE
  uint32_t color_targets = 0;      // colour targets rendered to (bit per target 0-11): colour flush
  bool depth = false;              // depth/stencil rendered to: depth flush
  bool depth_meta = false;         // HTILE written: FLUSH_AND_INV_DB_META and FULL_CACHE_ENA
  uint32_t streamout_buffers = 0;  // stream-out buffers written (bit per buffer 0-3)
  bool constants = false;          // constant buffers changed
  bool vertex_buffers = false;
  bool textures = false;
};

class AmdEvergreenCacheFlusher {
 public:
  explicit AmdEvergreenCacheFlusher(const AmdEvergreenChip& chip)
      : cayman_(chip.cayman_path()), vertex_cache_(chip.has_vertex_cache()) {}
  // A DISPATCH_DIRECT went out: on the Cayman path the next SURFACE_SYNC needs CS_PARTIAL_FLUSH and DEALLOC_STATE first.
  void note_dispatch() { dispatch_pending_ = cayman_; }
  bool dispatch_pending() const { return dispatch_pending_; }

  // The CP_COHER_CNTL bits of the request (0: no SURFACE_SYNC). False for a target or buffer mask outside its range.
  [[nodiscard]] bool coher_cntl(const FlushRequest& request, uint32_t* out) const;
  // Words of emit_flush (0 for a bad request or one that flushes nothing).
  uint32_t flush_words(const FlushRequest& request) const;
  // 1. Cayman after a dispatch: CS_PARTIAL_FLUSH and DEALLOC_STATE; 2. PS/CS partial flushes; 3. WAIT_UNTIL; 4. DB meta flush;
  // 5. CACHE_FLUSH_AND_INV_EVENT for a colour, depth or stream-out flush; 6. SURFACE_SYNC (size 0xFFFFFFFF, base 0, poll 10).
  // `compute` marks the packets as compute (header bit 1). False, with nothing written, for a bad request or too little room.
  [[nodiscard]] bool emit_flush(AmdEvergreenWordWriter& out, const FlushRequest& request, bool compute = false);

 private:
  bool cayman_ = false;
  bool vertex_cache_ = true;
  bool dispatch_pending_ = false;
};

inline constexpr uint32_t kSurfaceSyncPollInterval = 10;
inline constexpr uint32_t kPacketComputeBit = 1u << 1;

}  // namespace hardware::amd_evergreen::shader_state
