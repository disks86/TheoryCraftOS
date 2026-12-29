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

// Shader and geometry-pipeline state of GFX10.3 (docs/Hardware/AMD/Navi2x.md 11.1, 11.2; the GFX10 base is Navi1x.md 11.1 to 11.4):
// register limits and the VGPR/SGPR encodings, the PS compute-unit masks, late allocation of NGG/GS waves with the GS CU mask and the
// parameter-cache oversubscription, the off-chip tessellation buffering, the stage enables of VGT_SHADER_STAGES_EN with the GFX10.3
// passthrough-without-message bit, the NGG/legacy transition rule, PA_CL_NGG_CNTL, GE_CNTL, and the NGG subgroup sizing with the GFX10.3
// minimum of 29 ES vertices together with the registers it feeds. Pure functions of their arguments.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xChip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xGfx.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi2x {

// 11.1, 11.2 limits.
inline constexpr uint32_t kMaxWavesPerSimd = 16;          // GFX10: 20
inline constexpr uint32_t kMaxSgprsPerWave = 108;         // including VCC
inline constexpr uint32_t kMaxVgprsPerWave = 256;
inline constexpr uint32_t kNggMinEsVertices = 29;         // GFX10: 24 - 1 + vertices per primitive
inline constexpr uint32_t kNggVertexReuseDepth = 30;      // PA_CL_NGG_CNTL.VERTEX_REUSE_DEPTH (GFX10: 0)
inline constexpr uint32_t kNggSubgroupLanes = 256;        // work-group target and limit
inline constexpr uint32_t kNggLdsDwords = 16 * 1024;      // LDS budget before scratch
inline constexpr uint32_t kLateAllocLimitMax = 127;       // SPI_SHADER_LATE_ALLOC_GS field maximum
inline constexpr uint32_t kWaveLimitNone = 0x3F;
inline constexpr uint32_t kOffchipWorkGroupsPerSeMax = 128;

// 11.2: VGPRs are allocated in blocks of 8 (wave64) or 16 (wave32). The rounded count, or empty for 0 or more than 256.
[[nodiscard]] Optional<uint32_t> vgpr_allocation(uint32_t vgprs, bool wave32);
// RSRC1.VGPRS (GFX10 encoding: count / 4 - 1 for wave64, count / 8 - 1 for wave32, of the rounded count). Empty as above.
[[nodiscard]] Optional<uint32_t> rsrc1_vgprs(uint32_t vgprs, bool wave32);
// RSRC1.SGPRS ((n - 1) / 8). Empty for 0 or more than 108.
[[nodiscard]] Optional<uint32_t> rsrc1_sgprs(uint32_t sgprs);

// The smallest number of good CUs in any shader array that exists (bit set in active_sa_mask). 0 when no array is active.
uint32_t min_good_cus_per_sa(const GfxTopology& topology);

// 11.2: SPI_SHADER_PGM_RSRC3_PS.CU_EN = the lowest `min_cus` bits, RSRC4_PS.CU_EN = that mask >> 16 (same pixel-wave count per SA).
struct PsCuMasks {
  uint32_t rsrc3_cu_en = 0;
  uint32_t rsrc4_cu_en = 0;
};
PsCuMasks ps_cu_masks(uint32_t min_cus);
// The PS registers with these masks: RSRC3_PS (CU_EN, WAVE_LIMIT 0x3F) and RSRC4_PS.
uint32_t spi_shader_pgm_rsrc3_ps(const PsCuMasks& masks);
uint32_t spi_shader_pgm_rsrc4_ps(const PsCuMasks& masks);

// 11.2: late allocation of NGG/GS waves.
struct LateAlloc {
  uint32_t limit = 0;          // SPI_SHADER_LATE_ALLOC_GS
  uint32_t gs_cu_en = 0xFFFF;  // SPI_SHADER_PGM_RSRC3_GS.CU_EN: CU 1 removed when late allocation is on
  bool enabled() const { return limit != 0; }
};
LateAlloc late_alloc(uint32_t min_cus, bool ngg_culling, bool uses_scratch);
uint32_t spi_shader_pgm_rsrc3_gs(const LateAlloc& late);   // CU_EN, WAVE_LIMIT 0x3F
uint32_t spi_shader_pgm_rsrc4_gs(const LateAlloc& late);   // CU_EN 0xFFFF, SPI_SHADER_LATE_ALLOC_GS
// GE_PC_ALLOC (Navi1x.md 11.2): 0 without late allocation; else OVERSUB_EN and NUM_PC_LINES = pc_lines / 4 (x2 for a culling shader with
// up to 2 parameter exports, x3 with 3 or 4, x4 above) - 1, clamped to the field.
uint32_t ge_pc_alloc(const ChipInfo& chip, const LateAlloc& late, bool ngg_culling, uint32_t parameter_exports);
// RSRC3_HS (CU_EN 0xFFFF in [31:16], WAVE_LIMIT 0x3F) and RSRC4_VS / RSRC4_HS (CU_EN 0xFFFF).
uint32_t spi_shader_pgm_rsrc3_hs();
uint32_t spi_shader_pgm_rsrc4_all_cus();

// 11.1: VGT_HS_OFFCHIP_PARAM. Work groups = min(4 x min good CUs per SA x SAs per SE, 128) per SE x the SEs (all SEs together on
// GFX10.3); OFFCHIP_BUFFERING = work groups - 1. Granularity 0 = 8K, 1 = 4K, 2 = 2K, 3 = 1K dwords. Empty for a bad granularity or a
// topology without CUs.
struct OffchipParam {
  uint32_t value = 0;
  uint32_t work_groups = 0;
};
[[nodiscard]] Optional<OffchipParam> vgt_hs_offchip_param(const GfxTopology& topology, uint32_t granularity);

// 11.1: a transition between NGG and the legacy pipeline needs a VGT_FLUSH event on Navi 21 (as on all of GFX10).
bool ngg_transition_needs_vgt_flush(Chip chip, bool from_ngg, bool to_ngg);

// VGT_SHADER_STAGES_EN (Navi1x.md 11.1, with GFX10.3's PRIMGEN_PASSTHRU_NO_MSG on the chips of 11.1).
struct StageConfig {
  bool tessellation = false;
  bool geometry_shader = false;      // an API geometry shader
  bool ngg = true;
  bool ngg_passthrough = false;      // neither culls nor changes the primitive count, no GS, no streamout
  bool ngg_wave_id = false;          // the ordered wave id is needed (streamout, primitive-id ordering)
  bool hs_wave32 = false, gs_wave32 = false, vs_wave32 = false;
};
// Empty for a combination the hardware does not have: passthrough with a geometry shader, a 32-lane legacy geometry shader.
[[nodiscard]] Optional<uint32_t> vgt_shader_stages_en(Chip chip, const StageConfig& config);
// Whether a passthrough NGG shader must still send the "allocate GS space" message (Navi 21, 22, Van Gogh).
inline bool ngg_passthrough_needs_alloc_message(Chip chip) { return !ngg_passthrough_no_msg(chip); }

// PA_CL_NGG_CNTL: VERTEX_REUSE_DEPTH 30; INDEX_BUF_EDGE_FLAG_ENA when polygons are drawn as points or lines.
uint32_t pa_cl_ngg_cntl(bool polygons_as_points_or_lines);
// GE_CNTL for NGG (no VERT_GRP_SIZE - 5 workaround on GFX10.3) and for the legacy pipeline (VERT_GRP_SIZE 256).
uint32_t ge_cntl_ngg(uint32_t max_es_vertices, uint32_t max_gs_primitives, bool break_wave_at_eoi);
uint32_t ge_cntl_legacy(uint32_t primitive_group_size, bool break_wave_at_eoi);

// The NGG subgroup sizing of Navi1x.md 11.4 with the GFX10.3 minimum of 29 ES vertices.
struct NggSubgroupInput {
  uint32_t vertices_per_primitive = 3;   // 1 to 6 (adjacency counts its extra vertices)
  bool adjacency = false;
  bool tessellation = false;
  bool geometry_shader = false;
  uint32_t gs_max_out_vertices = 0;      // with a geometry shader: per invocation (at least 1)
  uint32_t gs_invocations = 1;
  uint32_t wave_size = 64;               // 32 or 64
  uint32_t esgs_vertex_stride_bytes = 0; // with a geometry shader
  uint32_t output_vertex_bytes = 0;      // LDS per output vertex
  uint32_t scratch_lds_dwords = 0;       // the shader's own LDS (culling, streamout), padding included
};
struct NggSubgroup {
  uint32_t max_es_vertices = 0;
  uint32_t max_gs_primitives = 0;
  uint32_t max_out_vertices = 0;
  uint32_t prim_amp_factor = 1;
  bool max_vert_out_per_gs_instance = false;
  uint32_t lds_dwords = 0;               // what the subgroup requests, scratch included
};
// Empty when the input is invalid or nothing fits (one primitive's output above the LDS budget even per instance, more than 256 output
// vertices).
[[nodiscard]] Optional<NggSubgroup> ngg_subgroup(const NggSubgroupInput& input);
// The registers the sizing feeds (Navi1x.md 11.3).
struct NggRegisters {
  uint32_t vgt_gs_onchip_cntl = 0;
  uint32_t ge_max_output_per_subgroup = 0;
  uint32_t ge_ngg_subgrp_cntl = 0;
  uint32_t vgt_gs_instance_cnt = 0;
  uint32_t ge_cntl = 0;
};
NggRegisters ngg_registers(const NggSubgroup& subgroup, const NggSubgroupInput& input, bool break_wave_at_eoi);

}  // namespace hardware::amd_navi2x
