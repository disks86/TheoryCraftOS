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

// The GFX11 draw state of the unit's 3D device, as register writes (state::RegList) and draw packets: the NGG pipeline of Navi3x.md 11.1
// on the GFX10.3 model of Navi1x.md 11.1 to 11.5 and 11.9, and the viewport, rasteriser, depth-stencil and blend rules of Navi1x.md 11.14
// with the GFX11 register layouts of Navi3x.Registers.md (AmdNavi3xRenderRegisters.hpp). Everything builds words; nothing touches the
// device. Floats are IEEE bit patterns (uint32_t) and every float operation goes through emulation::softfloat, so this also builds
// into kernels without floating point.
//
//   ngg_subgroup()            11.4 without a geometry shader: the ES vertices and GS primitives of a subgroup, the output vertices
//   vertex_stage_registers()  the primitive shader in the GS slot (11.1 to 11.3): VGT_SHADER_STAGES_EN, the program and resource
//                             registers, the subgroup registers, the output configuration; for both shader ABIs of the GcnIsa unit
//   pixel_stage_registers()   the pixel shader and its interface (11.2, 11.14)
//   raster / depth / blend / viewport registers (11.14), with the RB+ (SX) registers GFX11 has
//   emit_* draw packets       11.9: the primitive type, the index type, NUM_INSTANCES, DRAW_INDEX_AUTO, DRAW_INDEX_2
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xState.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi3x::gd {

// --- 11.4 NGG subgroup sizing ---------------------------------------------------------------------------------------------------
struct NggSubgroup {
  uint32_t es_verts = 0;       // max ES vertices per subgroup
  uint32_t gs_prims = 0;       // max GS primitives per subgroup
  uint32_t max_out_verts = 0;  // GE_MAX_OUTPUT_PER_SUBGROUP
  uint32_t lds_bytes = 0;      // the LDS a subgroup requests
};
inline constexpr uint32_t kNggLanes = 256;            // the work-group target and limit
inline constexpr uint32_t kNggLdsDwords = 16 * 1024;  // the LDS budget
// Without a geometry shader. `vertices_per_prim` 1..3, `wave_size` 32 or 64, `lds_dwords_per_vertex` the output vertex's LDS (0 when
// the shader keeps nothing there, as the attribute-ring shaders of GFX11 do). Absent on a bad argument.
[[nodiscard]] Optional<NggSubgroup> ngg_subgroup(uint32_t vertices_per_prim, uint32_t wave_size, uint32_t lds_dwords_per_vertex);

// --- 11.2 late allocation -----------------------------------------------------------------------------------------------------
struct LateAlloc {
  uint32_t waves = 0;        // SPI_SHADER_PGM_RSRC4_GS.SPI_SHADER_LATE_ALLOC_GS
  uint32_t ge_pc_alloc = 0;  // GE_PC_ALLOC
};
// The NGG rule of 11.2 for a shader that does not cull: none with 2 or fewer good CUs per shader array or with scratch; otherwise
// good CUs x 4 waves, at most 64, and GE_PC_ALLOC OVERSUB_EN with pc_lines / 4 - 1 lines.
LateAlloc late_alloc(uint32_t good_cus_per_array, bool scratch, uint32_t pc_lines);
inline constexpr uint32_t kPcLines = 1024;   // 11.7: the parameter-cache line count Mesa uses on GFX11

// --- 11.1 to 11.3 the vertex stage (primitive shader) -------------------------------------------------------------------------
// The register ABIs of the GcnIsa unit's GFX11 code (AmdIsaShaderBackend: kAbiRdna3Ngg from the RDNA 3 compiler, kAbiTgsiNgg from the
// unit's own); they differ in the user SGPRs and in who sends the GS allocation request.
enum class VsAbi : uint8_t {
  kRdna3,   // 6 user SGPRs: constants, table, attribute ring address (lo, hi); ES_VGPR_COMP_CNT 0; PRIMGEN_PASSTHRU_NO_MSG
  kTgsi,    // 8 user SGPRs: constants, table, the attribute ring's whole buffer descriptor; the shader sends GS_ALLOC_REQ itself
};
inline constexpr uint32_t kRdna3VsUserSgprs = 6, kTgsiVsUserSgprs = 8, kPsUserSgprs = 4;
struct VertexStage {
  VsAbi abi = VsAbi::kRdna3;
  uint64_t code_address = 0;      // 256-byte aligned, below 2^48 (PGM_LO_ES and PGM_HI_ES)
  uint32_t vgprs = 1, sgprs = 1;  // used
  uint32_t user_sgprs = 0;        // what the code expects: must match the ABI
  uint32_t vgpr_comp_cnt = 0;     // ES_VGPR_COMP_CNT (kTgsi; 0 for kRdna3)
  uint32_t param_exports = 0;     // parameters stored to the attribute ring (0..32)
  uint32_t vertices_per_prim = 3; // of the topology (11.4)
  LateAlloc late;
};
[[nodiscard]] bool vertex_stage_registers(const VertexStage& stage, state::RegList& out);

// --- 11.2 / 11.14 the pixel stage -----------------------------------------------------------------------------------------------
struct PixelInput {
  uint32_t param = 0;       // the vertex shader's parameter it reads (SPI_PS_INPUT_CNTL_n.OFFSET), kUnlinked when none feeds it
  bool flat = false;
};
inline constexpr uint32_t kUnlinked = 0x20;   // OFFSET 32 and above: no parameter (the input reads DEFAULT_VAL 0)
inline constexpr uint32_t kMaxPixelInputs = 32;
struct PixelStage {
  uint64_t code_address = 0;      // 256-byte aligned, below 2^48
  uint32_t vgprs = 1, sgprs = 1;
  uint32_t user_sgprs = 0;        // must be kPsUserSgprs
  uint32_t input_ena = 0;         // SPI_PS_INPUT_ENA (and ADDR); at least one interpolation input (11.2)
  ArrayView<const PixelInput> inputs;   // input n is SPI_PS_INPUT_CNTL_n
  uint32_t col_format = 0;        // SPI_SHADER_COL_FORMAT
  uint32_t z_format = 0;          // SPI_SHADER_Z_FORMAT
  uint32_t color_mask = 0;        // CB_SHADER_MASK: 4 bits a target exported
  bool kills = false, writes_depth = false;
};
[[nodiscard]] bool pixel_stage_registers(const PixelStage& stage, state::RegList& out);

// --- 11.14 rasteriser -------------------------------------------------------------------------------------------------------------
enum class Cull : uint8_t { kNone, kFront, kBack };
struct Raster {
  Cull cull = Cull::kNone;
  bool front_clockwise = false;
  bool provoking_last = false;    // PROVOKING_VTX_LAST (flat shading takes the last vertex)
  bool depth_clip = true;         // ZCLIP_NEAR/FAR_DISABLE when off
  uint32_t line_width = 0x3F800000u;   // float bits (1.0)
  uint32_t point_size = 0x3F800000u;   // float bits (1.0)
};
[[nodiscard]] bool raster_registers(const Raster& raster, state::RegList& out);

// --- 11.14 depth and stencil --------------------------------------------------------------------------------------------------
struct StencilFace {
  uint32_t func = 7;              // CompareFrag
  uint32_t fail = 0, depth_fail = 0, pass = 0;   // StencilOp
  uint8_t reference = 0, test_mask = 0xFF, write_mask = 0xFF;
};
struct DepthStencil {
  bool depth_test = false, depth_write = false;
  uint32_t depth_func = 7;        // CompareFrag
  bool stencil = false, two_sided = false;
  StencilFace front, back;
};
[[nodiscard]] bool depth_stencil_registers(const DepthStencil& ds, state::RegList& out);
// DB_STENCILREFMASK (and _BF) of a face.
[[nodiscard]] Optional<uint32_t> stencil_refmask(const StencilFace& face);

// --- 11.14 colour and blend (target 0) with the RB+ registers -------------------------------------------------------------------
struct Blend {
  bool enable = false;
  uint32_t color_src = 1, color_dst = 0, color_func = 0;   // BlendOp, CombFunc
  uint32_t alpha_src = 1, alpha_dst = 0, alpha_func = 0;
  uint32_t write_mask = 0xF;      // CB_TARGET_MASK of target 0
  bool target_written = true;     // the pixel shader exports colour 0
  uint32_t constant[4] = {};      // CB_BLEND_RED..ALPHA (float bits)
};
[[nodiscard]] bool blend_registers(const Blend& blend, state::RegList& out);

// --- 11.14 viewport, guard band, scissor ------------------------------------------------------------------------------------------
struct Viewport {
  uint32_t x = 0, y = 0, width = 0, height = 0;   // float bits
  uint32_t min_depth = 0, max_depth = 0x3F800000u;
  int32_t scissor_x = 0, scissor_y = 0;
  uint32_t scissor_width = 0, scissor_height = 0;
  uint32_t max_point_or_line = 0x3F800000u;   // float bits: the largest point size or line width (the discard guard band)
};
// PA_CL_VPORT_* 0, PA_SC_VPORT_ZMIN/ZMAX_0, PA_SU_VTX_CNTL, PA_SU_HARDWARE_SCREEN_OFFSET, the four guard-band registers and
// PA_SC_VPORT_SCISSOR_0. False for a viewport that is not finite, an extent of NaN or a scissor the corners cannot hold.
[[nodiscard]] bool viewport_registers(const Viewport& viewport, state::RegList& out);

// --- 11.9 draw packets ------------------------------------------------------------------------------------------------------------
// VGT_PRIMITIVE_TYPE (VGT_DI_PRIM_TYPE) and VGT_GS_OUT_PRIM_TYPE (the primitive the passthrough shader emits: points, line strips or
// triangle strips), both user-config registers.
[[nodiscard]] bool emit_primitive_type(amd_core::AmdCorePm4Writer& w, uint32_t prim_type);
// SET_UCONFIG_REG_INDEX VGT_INDEX_TYPE with index 2 (the "index_type" index, Navi3x.Commands.md).
[[nodiscard]] bool emit_index_type(amd_core::AmdCorePm4Writer& w, uint32_t index_type);
[[nodiscard]] bool emit_num_instances(amd_core::AmdCorePm4Writer& w, uint32_t instances);
[[nodiscard]] bool emit_draw_index_auto(amd_core::AmdCorePm4Writer& w, uint32_t vertices);
// DRAW_INDEX_2: `max_indices` past `address` (2-byte aligned), `count` indices.
[[nodiscard]] bool emit_draw_index_2(amd_core::AmdCorePm4Writer& w, uint32_t max_indices, uint64_t address, uint32_t count);

}  // namespace hardware::amd_navi3x::gd
