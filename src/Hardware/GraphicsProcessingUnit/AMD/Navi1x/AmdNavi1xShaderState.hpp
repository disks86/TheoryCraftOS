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

// The geometry pipeline and shader-program state of Navi 1x (docs/Hardware/AMD/Navi1x.md 11.1 to 11.5): the VGT_SHADER_STAGES_EN word of
// each pipeline, the program registers of each hardware stage with their resource words, late allocation and GE_PC_ALLOC, NGG subgroup
// sizing, the NGG and legacy geometry registers, and the words of the NGG shader interface (group info, merged wave info, the
// passthrough primitive, the GS allocation message).
//
// Everything here is a pure function of its arguments: it computes register values and writes nothing. A request the hardware cannot
// carry (a field too narrow, a combination 11.1 rules out, a field the Navi1x.Registers.md companion does not have) is refused: the
// function returns false (or an empty Optional) and leaves the output untouched. Register offsets and field positions come from the
// generated AmdNavi1xStateRegisters.hpp.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateEmit.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi1x {

// --- 11.1 VGT_SHADER_STAGES_EN ----------------------------------------------------------------------------------------------------------
struct StageSetup {
  bool tessellation = false;
  bool geometry_shader = false;   // an API geometry shader
  bool ngg = true;                // NGG (the default) or the legacy pipeline
  bool ngg_culling = false;       // the primitive shader culls (or otherwise changes the primitive count)
  bool streamout = false;         // a stage writes streamout outputs (legacy pipeline only on GFX10.1, 11.13)
  bool ordered_wave_id = false;   // the shader needs the ordered wave id (primitive-id ordering; streamout implies it)
  bool hs_wave32 = false, gs_wave32 = false, vs_wave32 = false;   // stages compiled for 32-lane waves
};
// The composition of 11.1 with MAX_PRIMGRP_IN_WAVE = 2, the wave-size bits, PRIMGEN_PASSTHRU_EN (NGG without culling, geometry shader
// or streamout) and NGG_WAVE_ID_EN. Refused: NGG with streamout, a 32-lane legacy geometry shader, culling or a wave id request on the
// legacy pipeline, HS_W32 without tessellation.
[[nodiscard]] Optional<uint32_t> shader_stages_en(const StageSetup& setup);

// --- 11.2 program registers ---------------------------------------------------------------------------------------------------------
enum class HwStage : uint8_t { kPs, kVs, kGs, kHs, kCompute };
struct StageRegisters {
  uint32_t pgm_lo, pgm_hi;     // the program address registers (GS: the ES slot; HS: the LS slot)
  uint32_t rsrc1, rsrc2;
  uint32_t user_data0;         // the first of the 32 user-data registers
  uint32_t rsrc3;              // SPI_SHADER_PGM_RSRC3_* (CU_EN, WAVE_LIMIT); COMPUTE_PGM_RSRC3 for compute
  uint32_t rsrc4;              // SPI_SHADER_PGM_RSRC4_* (upper CU_EN, the GS late allocation), 0 where the stage has none
};
const StageRegisters& stage_registers(HwStage stage);
inline constexpr uint32_t kUserDataRegisters = 32;

// What goes into the two resource words. Counts are the real counts (at least 1).
struct ShaderResources {
  uint32_t vgprs = 1;            // per lane
  uint32_t sgprs = 1;
  bool wave32 = false;
  uint32_t float_mode = 0;       // FLOAT_MODE (8 bits)
  bool dx10_clamp = false;
  bool ieee_mode = false;
  bool mem_ordered = true;
  bool wgp_mode = false;         // HS, GS, compute only
  uint32_t input_vgprs = 0;      // VGPR_COMP_CNT (VS), GS_VGPR_COMP_CNT (GS), LS_VGPR_COMP_CNT (HS); 0..3
  uint32_t es_input_vgprs = 0;   // ES_VGPR_COMP_CNT (GS)
  uint32_t user_sgprs = 0;       // 0..32
  uint32_t exceptions = 0;       // EXCP_EN (9 bits)
  bool scratch = false;
  bool offchip_lds = false;      // OC_LDS_EN: VS, GS, HS
  uint32_t lds_bytes = 0;        // GS, HS and compute: in 512-byte units, rounded up
  uint32_t shared_vgprs = 0;     // 32-lane waves: shared VGPRs, a multiple of 8
  bool tgid_x = false, tgid_y = false, tgid_z = false, tg_size = false;   // compute (TG_SIZE_EN also HS)
  uint32_t tidig_components = 0; // compute: TIDIG_COMP_CNT 0..2
};
inline constexpr uint32_t kLdsGranuleBytes = 512;
struct ResourceWords {
  uint32_t rsrc1 = 0, rsrc2 = 0, rsrc3 = 0;   // rsrc3: compute only (SHARED_VGPR_CNT)
};
// 11.2: RSRC1 (VGPRs as (n-1)/4 for 64 lanes, (n-1)/8 for 32, SGPRs as (n-1)/8, float mode, DX10_CLAMP, IEEE, MEM_ORDERED, WGP_MODE, the
// input VGPR count) and RSRC2 (user SGPRs with USER_SGPR_MSB, exceptions, SCRATCH_EN, OC_LDS_EN, LDS_SIZE, ES_VGPR_COMP_CNT, the shared VGPR
// blocks; compute: TGID_*, TIDIG_COMP_CNT, TG_SIZE_EN, EXCP_EN split over EXCP_EN/EXCP_EN_MSB). Refused when a value does not fit its field
// or the stage has no such field (LDS on PS/VS, WGP mode on PS/VS, shared VGPRs on 64-lane waves, more than 256 VGPRs, ...).
[[nodiscard]] bool encode_resources(HwStage stage, const ShaderResources& resources, ResourceWords* out);

// The compute-unit enable masks of a stage (RSRC3 and RSRC4 CU_EN fields) for a 32-bit CU mask (bits 16-31 go to RSRC4 where the stage
// has it), with WAVE_LIMIT. RSRC4_GS also carries the late-allocation limit (written by late_alloc_registers).
struct CuMaskWords {
  uint32_t rsrc3 = 0, rsrc4 = 0;
};
[[nodiscard]] bool cu_mask_words(HwStage stage, uint32_t cu_mask, uint32_t wave_limit, CuMaskWords* out);

// --- 11.2 late allocation ---------------------------------------------------------------------------------------------------------------
struct LateAllocInput {
  Chip chip = Chip::kNavi10;
  uint32_t good_cus_per_array = 0;   // the fewest good compute units of any shader array
  uint32_t pc_lines = 0;             // parameter-cache lines (section 3, ChipInfo::pc_lines)
  bool ngg = true;
  bool ngg_culling = false;
  bool scratch = false;
  uint32_t param_exports = 0;        // parameter exports of the culling shader (GE_PC_ALLOC multiplier)
  uint32_t cu_mask = 0xFFFFFFFFu;    // the compute units the kernel allows (ANDed into CU_EN)
};
struct LateAlloc {
  uint32_t limit = 0;                // 64-lane waves per shader array; 0: no late allocation
  uint32_t cu_mask = 0;              // the stage's CU_EN mask (CUs 2 and 3 removed with late allocation)
  uint32_t late_alloc_vs = 0;        // SPI_SHADER_LATE_ALLOC_VS (legacy)
  uint32_t rsrc3 = 0, rsrc4 = 0;     // the stage's RSRC3/RSRC4 (VS legacy, GS for NGG) with CU_EN, WAVE_LIMIT 0x3F, the GS limit
  uint32_t ge_pc_alloc = 0;          // GE_PC_ALLOC
};
inline constexpr uint32_t kNggLateAllocCap = 64;
[[nodiscard]] bool late_alloc(const LateAllocInput& input, LateAlloc* out);

// --- 11.4 NGG subgroup sizing -------------------------------------------------------------------------------------------------------
struct NggSizingInput {
  uint32_t vertices_per_primitive = 3;   // vpp: 1, 2 or 3 (the primitive without adjacency)
  bool adjacency = false;
  bool geometry_shader = false;
  uint32_t gs_max_out_vertices = 0;      // per invocation (1..1024 with a geometry shader)
  uint32_t gs_invocations = 1;           // 1..32
  bool tessellation = false;
  uint32_t wave_size = 64;               // 32 or 64
  uint32_t esgs_vertex_stride_bytes = 0; // ES-to-GS vertex stride (geometry shader), a multiple of 4
  uint32_t output_vertex_bytes = 0;      // LDS per output vertex, a multiple of 4
  uint32_t scratch_lds_dwords = 0;
  uint32_t lds_padding_dwords = 0;       // padding kept off the budget (11.4 names it without a size)
};
struct NggSubgroup {
  uint32_t max_es_vertices = 0;
  uint32_t max_gs_primitives = 0;
  uint32_t max_out_vertices = 0;
  bool per_instance = false;             // one geometry-shader instance per subgroup (EN_MAX_VERT_OUT_PER_GS_INSTANCE)
  uint32_t lds_dwords = 0;               // LDS to request
};
inline constexpr uint32_t kNggLanes = 256;
inline constexpr uint32_t kNggLdsDwords = 16 * 1024;
// Steps 1 to 9 of 11.4. Refused for bad inputs, for an output that cannot fit (max output vertices above 256, LDS over budget), and if
// the rounding of step 7 does not settle.
[[nodiscard]] bool size_ngg_subgroup(const NggSizingInput& input, NggSubgroup* out);

// --- 11.3 NGG and legacy geometry registers --------------------------------------------------------------------------------------------
struct VertexOutputs {
  uint32_t param_exports = 0;            // per-vertex parameter exports
  uint32_t prim_param_exports = 0;       // per-primitive parameter exports (no field on GFX10.1: refused unless 0)
  uint32_t position_exports = 1;         // 1..4
  bool point_size = false, layer = false, viewport_index = false;
  bool per_primitive_layer_viewport_rate = false;   // the primitive export carries layer, viewport or shading rate
  uint8_t clip_distances = 0;            // bit i: clip distance i written and enabled
  uint8_t cull_distances = 0;
  bool next_stage_reads_primitive_id = false;
  bool exports_primitive_id = false;     // a vertex-stage primitive shader exports the primitive id
};
inline constexpr uint32_t kMaxGeometryRegisters = 16;
struct GeometryRegisters {
  RegisterValue values[kMaxGeometryRegisters] = {};
  uint32_t count = 0;
  ArrayView<const RegisterValue> view() const { return ArrayView<const RegisterValue>(values, count); }
  // The value written to `offset`, or absent.
  [[nodiscard]] Optional<uint32_t> find(uint32_t offset) const;
};
struct NggGeometry {
  StageSetup stages;                     // tessellation, geometry shader
  uint32_t gs_max_out_vertices = 0, gs_invocations = 1;
  uint32_t esgs_vertex_stride_bytes = 0;
  VertexOutputs outputs;
  bool tess_or_next_uses_primitive_id = false;   // BREAK_WAVE_AT_EOI: a tessellation stage or the following stage uses the primitive id
};
// The NGG rows of 11.3 for a sized subgroup: SPI_VS_OUT_CONFIG, SPI_SHADER_IDX_FORMAT, SPI_SHADER_POS_FORMAT, PA_CL_VS_OUT_CNTL,
// VGT_PRIMITIVEID_EN, GE_MAX_OUTPUT_PER_SUBGROUP, GE_NGG_SUBGRP_CNTL, VGT_GS_INSTANCE_CNT, VGT_GS_ONCHIP_CNTL, VGT_GS_MAX_VERT_OUT,
// GE_CNTL (with the GFX10 vertex-group hang workaround) and VGT_ESGS_RING_ITEMSIZE.
[[nodiscard]] bool ngg_registers(const NggGeometry& geometry, const NggSubgroup& subgroup, GeometryRegisters* out);
// PA_CL_VS_OUT_CNTL of 11.3 (shared by both pipelines).
uint32_t vs_out_cntl(const VertexOutputs& outputs);
// PA_CL_NGG_CNTL: INDEX_BUF_EDGE_FLAG_ENA when polygons are drawn as points or lines; vertex reuse stays on (VERTEX_REUSE_OFF 0).
uint32_t ngg_cntl(bool polygons_as_points_or_lines);

struct LegacyGeometry {
  bool tessellation = false;
  bool geometry_shader = false;
  uint32_t patches_per_group = 0;        // tessellation: patches per draw group (GE_CNTL.PRIM_GRP_SIZE)
  uint32_t gs_prims_per_subgroup = 0;    // legacy GS: primitives per subgroup
  uint32_t es_verts_per_subgroup = 0;    // legacy GS: VGT_GS_ONCHIP_CNTL
  uint32_t gs_max_out_vertices = 0;
  uint32_t gs_invocations = 1;
  uint32_t stream_components[4] = {};    // components (dwords per vertex) of each stream
  uint32_t esgs_vertex_stride_dwords = 0;
  bool next_uses_primitive_id = false;
};
// The legacy rows of 11.3: GE_CNTL (128 / patches per group / GS primitives, vertex grouping off, BREAK_WAVE_AT_EOI), VGT_GS_ONCHIP_CNTL
// (250/126/126 for a VS after tessellation, the subgroup sizes with a GS), and for a geometry shader the GSVS offsets (cumulative stream
// sizes × max vertices), VGT_GSVS_RING_ITEMSIZE, VGT_GS_VERT_ITEMSIZE_0..3, VGT_GS_MAX_VERT_OUT, VGT_GS_INSTANCE_CNT and
// VGT_ESGS_RING_ITEMSIZE. VGT_GS_MAX_PRIMS_PER_SUBGROUP is not in the companion and is not written (status file).
[[nodiscard]] bool legacy_geometry_registers(const LegacyGeometry& geometry, GeometryRegisters* out);

// --- 11.5 NGG shader interface ----------------------------------------------------------------------------------------------------------
struct GroupInfo {
  uint32_t ordered_wave_id, vertices, primitives;
};
GroupInfo decode_group_info(uint32_t word);
struct MergedWaveInfo {
  uint32_t es_lanes, gs_lanes, gs_wave_id, wave_index, waves;
};
MergedWaveInfo decode_merged_wave_info(uint32_t word);
// The passthrough primitive word: indices 0..2 (9 bits each) with their edge flags; bit 31 marks a culled ("null") primitive.
[[nodiscard]] Optional<uint32_t> passthrough_primitive(const uint32_t indices[3], const bool edge_flags[3], bool culled = false);
// The payload of the "GS allocation request" message (type 9): vertex count [10:0], primitive count [22:12].
[[nodiscard]] Optional<uint32_t> gs_alloc_request(uint32_t vertices, uint32_t primitives);
inline constexpr uint32_t kMsgGsAllocRequest = 9, kMsgGsDone = 3, kMsgGs = 2;
inline constexpr uint32_t kGsOpCut = 1, kGsOpEmit = 2, kGsOpEmitCut = 3;
// The legacy emit/cut message word: message 2 with the op (1 cut, 2 emit, 3 both) in bits 5:4.
[[nodiscard]] Optional<uint32_t> gs_emit_message(uint32_t op);

}  // namespace hardware::amd_navi1x
