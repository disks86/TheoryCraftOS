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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xShaderState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPipeRegisters.hpp"

namespace hardware::amd_navi2x {
namespace {

constexpr uint32_t round_up(uint32_t value, uint32_t step) { return (value + step - 1) / step * step; }
constexpr uint32_t min_u(uint32_t a, uint32_t b) { return a < b ? a : b; }
constexpr uint32_t max_u(uint32_t a, uint32_t b) { return a > b ? a : b; }

// The working state of the sizing (Navi1x.md 11.4 steps 5 to 7).
struct Sizing {
  uint32_t es = kNggSubgroupLanes, gs = kNggSubgroupLanes;
  uint32_t es_lds = 0, prim_lds = 0, budget = 0, vpp = 3;
  uint32_t gs_limit = kNggSubgroupLanes;   // step 3: 256 / out_per_prim with a geometry shader (re-applied by every clamp of step 7)
  bool geometry_shader = false, adjacency = false;

  void clamp() {
    gs = min_u(gs, gs_limit);
    if (es_lds) es = min_u(es, budget / es_lds);
    if (prim_lds) gs = min_u(gs, budget / prim_lds);
    es = min_u(es, gs * vpp);
    uint32_t feed = es;
    if (geometry_shader) feed = adjacency ? es / vpp / 2 : es / vpp;
    gs = min_u(gs, feed);
  }
  uint64_t lds_total() const { return uint64_t{es} * es_lds + uint64_t{gs} * prim_lds; }
};

}  // namespace

Optional<uint32_t> vgpr_allocation(uint32_t vgprs, bool wave32) {
  if (vgprs == 0 || vgprs > kMaxVgprsPerWave) [[unlikely]] return {};
  const uint32_t rounded = round_up(vgprs, wave32 ? 16u : 8u);
  if (rounded > kMaxVgprsPerWave) [[unlikely]] return {};
  return rounded;
}

Optional<uint32_t> rsrc1_vgprs(uint32_t vgprs, bool wave32) {
  const Optional<uint32_t> rounded = vgpr_allocation(vgprs, wave32);
  if (!rounded) [[unlikely]] return {};
  return *rounded / (wave32 ? 8u : 4u) - 1u;
}

Optional<uint32_t> rsrc1_sgprs(uint32_t sgprs) {
  if (sgprs == 0 || sgprs > kMaxSgprsPerWave) [[unlikely]] return {};
  return (sgprs - 1u) / 8u;
}

uint32_t min_good_cus_per_sa(const GfxTopology& t) {
  uint32_t best = 0;
  bool any = false;
  for (uint32_t index = 0; index < kMaxArrays; ++index) {
    if ((t.active_sa_mask >> index & 1u) == 0) continue;
    const uint32_t cus = 2u * static_cast<uint32_t>(__builtin_popcount(t.active_wgp[index]));
    best = any ? min_u(best, cus) : cus;
    any = true;
  }
  return best;
}

PsCuMasks ps_cu_masks(uint32_t min_cus) {
  const uint32_t mask = min_cus >= 32 ? 0xFFFFFFFFu : (1u << min_cus) - 1u;
  return PsCuMasks{mask & 0xFFFFu, mask >> 16};
}

uint32_t spi_shader_pgm_rsrc3_ps(const PsCuMasks& m) {
  return pipe::kSpiShaderPgmRsrc3Ps_CuEn.place(m.rsrc3_cu_en) | pipe::kSpiShaderPgmRsrc3Ps_WaveLimit.place(kWaveLimitNone);
}

uint32_t spi_shader_pgm_rsrc4_ps(const PsCuMasks& m) { return pipe::kSpiShaderPgmRsrc4Ps_CuEn.place(m.rsrc4_cu_en); }

LateAlloc late_alloc(uint32_t min_cus, bool ngg_culling, bool uses_scratch) {
  if (min_cus <= 2 || uses_scratch) return LateAlloc{};
  const uint32_t limit = min_u(min_cus * (ngg_culling ? 10u : 4u), kLateAllocLimitMax);
  return LateAlloc{limit, 0xFFFFu & ~(1u << 1)};   // GFX10.3 removes CU 1 (GFX10 removed CUs 2 and 3)
}

uint32_t spi_shader_pgm_rsrc3_gs(const LateAlloc& late) {
  return pipe::kSpiShaderPgmRsrc3Gs_CuEn.place(late.gs_cu_en) | pipe::kSpiShaderPgmRsrc3Gs_WaveLimit.place(kWaveLimitNone);
}

uint32_t spi_shader_pgm_rsrc4_gs(const LateAlloc& late) {
  return pipe::kSpiShaderPgmRsrc4Gs_CuEn.place(0xFFFF) | pipe::kSpiShaderPgmRsrc4Gs_SpiShaderLateAllocGs.place(late.limit);
}

uint32_t ge_pc_alloc(const ChipInfo& chip, const LateAlloc& late, bool ngg_culling, uint32_t parameter_exports) {
  if (!late.enabled()) return 0;
  uint32_t lines = chip.pc_lines / 4u;
  if (ngg_culling) lines *= parameter_exports <= 2 ? 2u : parameter_exports <= 4 ? 3u : 4u;
  if (lines == 0) [[unlikely]] return 0;
  const uint32_t field_max = (1u << pipe::kGePcAlloc_NumPcLines.bits) - 1u;
  return pipe::kGePcAlloc_OversubEn.place(1) | pipe::kGePcAlloc_NumPcLines.place(min_u(lines - 1u, field_max));
}

uint32_t spi_shader_pgm_rsrc3_hs() {
  return pipe::kSpiShaderPgmRsrc3Hs_CuEn.place(0xFFFF) | pipe::kSpiShaderPgmRsrc3Hs_WaveLimit.place(kWaveLimitNone);
}

uint32_t spi_shader_pgm_rsrc4_all_cus() {
  static_assert(pipe::kSpiShaderPgmRsrc4Hs_CuEn.shift == 0 && pipe::kSpiShaderPgmRsrc4Vs_CuEn.shift == 0);
  return pipe::kSpiShaderPgmRsrc4Hs_CuEn.place(0xFFFF);
}

Optional<OffchipParam> vgt_hs_offchip_param(const GfxTopology& t, uint32_t granularity) {
  const uint32_t min_cus = min_good_cus_per_sa(t);
  if (granularity > 3 || min_cus == 0 || t.shader_engines == 0 || t.arrays_per_se == 0) [[unlikely]] return {};
  const uint32_t per_se = min_u(4u * min_cus * t.arrays_per_se, kOffchipWorkGroupsPerSeMax);
  const uint32_t groups = per_se * t.shader_engines;
  const uint32_t field_max = (1u << pipe::kVgtHsOffchipParam_OffchipBuffering.bits);
  if (groups > field_max) [[unlikely]] return {};
  return OffchipParam{pipe::kVgtHsOffchipParam_OffchipBuffering.place(groups - 1u) |
                          pipe::kVgtHsOffchipParam_OffchipGranularity.place(granularity),
                      groups};
}

bool ngg_transition_needs_vgt_flush(Chip chip, bool from_ngg, bool to_ngg) { return chip == Chip::kNavi21 && from_ngg != to_ngg; }

Optional<uint32_t> vgt_shader_stages_en(Chip chip, const StageConfig& c) {
  if (c.ngg && c.ngg_passthrough && c.geometry_shader) [[unlikely]] return {};
  if (!c.ngg && c.geometry_shader && c.gs_wave32) [[unlikely]] return {};   // the legacy GS runs 64-lane waves only
  namespace ls = pipe::en::VgtStagesLsEn;
  namespace hs = pipe::en::VgtStagesHsEn;
  namespace es = pipe::en::VgtStagesEsEn;
  namespace gs = pipe::en::VgtStagesGsEn;
  namespace vs = pipe::en::VgtStagesVsEn;
  uint32_t v = 0;
  if (c.tessellation) {
    v |= pipe::kVgtShaderStagesEn_LsEn.place(ls::kLsStageOn) | pipe::kVgtShaderStagesEn_HsEn.place(hs::kHsStageOn) |
         pipe::kVgtShaderStagesEn_DynamicHs.place(1);
  }
  if (c.ngg) {
    v |= pipe::kVgtShaderStagesEn_EsEn.place(c.tessellation ? es::kEsStageDs : es::kEsStageReal) | pipe::kVgtShaderStagesEn_PrimgenEn.place(1);
    if (c.geometry_shader) v |= pipe::kVgtShaderStagesEn_GsEn.place(gs::kGsStageOn);
    if (c.ngg_passthrough) {
      v |= pipe::kVgtShaderStagesEn_PrimgenPassthruEn.place(1) |
           pipe::kVgtShaderStagesEn_PrimgenPassthruNoMsg.place(ngg_passthrough_no_msg(chip) ? 1u : 0u);
    }
    if (c.ngg_wave_id) v |= pipe::kVgtShaderStagesEn_NggWaveIdEn.place(1);
  } else if (c.geometry_shader) {
    v |= pipe::kVgtShaderStagesEn_EsEn.place(c.tessellation ? es::kEsStageDs : es::kEsStageReal) |
         pipe::kVgtShaderStagesEn_GsEn.place(gs::kGsStageOn) | pipe::kVgtShaderStagesEn_VsEn.place(vs::kVsStageCopyShader);
  } else if (c.tessellation) {
    v |= pipe::kVgtShaderStagesEn_VsEn.place(vs::kVsStageDs);
  }
  v |= pipe::kVgtShaderStagesEn_MaxPrimgrpInWave.place(2);
  v |= pipe::kVgtShaderStagesEn_HsW32En.place(c.tessellation && c.hs_wave32) | pipe::kVgtShaderStagesEn_GsW32En.place(c.gs_wave32) |
       pipe::kVgtShaderStagesEn_VsW32En.place(!c.ngg && c.vs_wave32);
  return v;
}

uint32_t pa_cl_ngg_cntl(bool polygons_as_points_or_lines) {
  return pipe::kPaClNggCntl_VertexReuseDepth.place(kNggVertexReuseDepth) |
         pipe::kPaClNggCntl_IndexBufEdgeFlagEna.place(polygons_as_points_or_lines);
}

uint32_t ge_cntl_ngg(uint32_t max_es_vertices, uint32_t max_gs_primitives, bool break_wave_at_eoi) {
  return pipe::kGeCntl_PrimGrpSize.place(max_gs_primitives) | pipe::kGeCntl_VertGrpSize.place(max_es_vertices) |
         pipe::kGeCntl_BreakWaveAtEoi.place(break_wave_at_eoi);
}

uint32_t ge_cntl_legacy(uint32_t primitive_group_size, bool break_wave_at_eoi) {
  return pipe::kGeCntl_PrimGrpSize.place(primitive_group_size) | pipe::kGeCntl_VertGrpSize.place(256) |
         pipe::kGeCntl_BreakWaveAtEoi.place(break_wave_at_eoi);
}

Optional<NggSubgroup> ngg_subgroup(const NggSubgroupInput& in) {
  const uint32_t vpp = in.vertices_per_primitive;
  const bool gs_shader = in.geometry_shader;
  if (vpp == 0 || vpp > 6 || (in.wave_size != 32 && in.wave_size != 64) || in.scratch_lds_dwords >= kNggLdsDwords) [[unlikely]] return {};
  if (gs_shader && (in.gs_max_out_vertices == 0 || in.gs_invocations == 0 ||
                    in.gs_invocations > (1u << pipe::kVgtGsInstanceCnt_Cnt.bits) - 1u)) [[unlikely]] {
    return {};
  }
  Sizing s;
  s.budget = kNggLdsDwords - in.scratch_lds_dwords;
  s.vpp = vpp;
  s.geometry_shader = gs_shader;
  s.adjacency = in.adjacency;
  bool per_instance = false;
  if (gs_shader) {
    const uint64_t out_per_prim = uint64_t{in.gs_max_out_vertices} * in.gs_invocations;
    uint64_t prim_out = out_per_prim;
    if (out_per_prim <= kNggSubgroupLanes) {
      s.gs_limit = kNggSubgroupLanes / static_cast<uint32_t>(out_per_prim);
    } else {
      per_instance = true;
      s.gs_limit = 1;
      prim_out = in.gs_max_out_vertices;
    }
    s.es_lds = in.esgs_vertex_stride_bytes / 4u;
    uint64_t prim_lds = uint64_t{in.output_vertex_bytes / 4u} * prim_out;
    if (prim_lds > s.budget && !per_instance && !in.tessellation) {
      per_instance = true;
      s.gs_limit = 1;
      prim_lds = uint64_t{in.output_vertex_bytes / 4u} * in.gs_max_out_vertices;
    }
    if (prim_lds > s.budget) [[unlikely]] return {};
    s.prim_lds = static_cast<uint32_t>(prim_lds);
  } else {
    s.es_lds = in.output_vertex_bytes / 4u;
  }
  s.clamp();
  // Step 6: both together over the budget: scale down proportionally and clamp again.
  const uint64_t total = s.lds_total();
  if (total > s.budget) {
    s.es = static_cast<uint32_t>(uint64_t{s.es} * s.budget / total);
    s.gs = static_cast<uint32_t>(uint64_t{s.gs} * s.budget / total);
    s.clamp();
  }
  // Step 7: whole waves, then every clamp again (the minimum ES vertex count included) until nothing changes. The clamps only lower the
  // values and the round-up only raises them to the next wave multiple, so this settles within a few rounds; 32 is a safe bound.
  if (!per_instance) {
    for (uint32_t round = 0; round < 32; ++round) {
      const uint32_t es = s.es, gs = s.gs;
      s.es = min_u(round_up(s.es, in.wave_size), kNggSubgroupLanes);
      s.gs = min_u(round_up(s.gs, in.wave_size), kNggSubgroupLanes);
      s.clamp();
      s.es = max_u(s.es, kNggMinEsVertices);
      if (s.es == es && s.gs == gs) break;
    }
  } else {
    s.es = max_u(s.es, kNggMinEsVertices);
  }
  if (s.gs == 0 || s.es == 0) [[unlikely]] return {};
  NggSubgroup out;
  out.max_es_vertices = s.es;
  out.max_gs_primitives = s.gs;
  out.max_vert_out_per_gs_instance = per_instance;
  const uint64_t max_out = per_instance ? in.gs_max_out_vertices
                           : gs_shader  ? uint64_t{s.gs} * in.gs_invocations * in.gs_max_out_vertices
                                        : s.es;
  if (max_out > kNggSubgroupLanes) [[unlikely]] return {};
  out.max_out_vertices = static_cast<uint32_t>(max_out);
  const uint64_t amp = gs_shader ? (per_instance ? uint64_t{in.gs_max_out_vertices} : uint64_t{in.gs_max_out_vertices} * in.gs_invocations) : 1;
  if (amp > (1u << pipe::kGeNggSubgrpCntl_PrimAmpFactor.bits) - 1u) [[unlikely]] return {};
  out.prim_amp_factor = static_cast<uint32_t>(amp);
  const uint64_t lds = uint64_t{min_u(s.es, s.gs * vpp)} * s.es_lds + uint64_t{s.gs} * s.prim_lds;
  if (lds > s.budget) [[unlikely]] return {};
  out.lds_dwords = static_cast<uint32_t>(lds) + in.scratch_lds_dwords;
  return out;
}

NggRegisters ngg_registers(const NggSubgroup& g, const NggSubgroupInput& in, bool break_wave_at_eoi) {
  const uint32_t invocations = in.geometry_shader ? in.gs_invocations : 1u;
  NggRegisters r;
  r.vgt_gs_onchip_cntl = pipe::kVgtGsOnchipCntl_EsVertsPerSubgrp.place(g.max_es_vertices) |
                         pipe::kVgtGsOnchipCntl_GsPrimsPerSubgrp.place(g.max_gs_primitives) |
                         pipe::kVgtGsOnchipCntl_GsInstPrimsInSubgrp.place(g.max_gs_primitives * invocations);
  r.ge_max_output_per_subgroup = pipe::kGeMaxOutputPerSubgroup_MaxVertsPerSubgroup.place(g.max_out_vertices);
  r.ge_ngg_subgrp_cntl = pipe::kGeNggSubgrpCntl_PrimAmpFactor.place(g.prim_amp_factor) | pipe::kGeNggSubgrpCntl_ThdsPerSubgrp.place(0);
  r.vgt_gs_instance_cnt = pipe::kVgtGsInstanceCnt_Cnt.place(invocations) | pipe::kVgtGsInstanceCnt_Enable.place(invocations > 1) |
                          pipe::kVgtGsInstanceCnt_EnMaxVertOutPerGsInstance.place(g.max_vert_out_per_gs_instance);
  r.ge_cntl = ge_cntl_ngg(g.max_es_vertices, g.max_gs_primitives, break_wave_at_eoi);
  return r;
}

}  // namespace hardware::amd_navi2x
