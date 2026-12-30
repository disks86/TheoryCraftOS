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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xShaderState.hpp"

namespace hardware::amd_navi1x {

namespace {

using st::Field;

constexpr bool fits(Field f, uint32_t value) { return f.bits >= 32 || value <= (f.mask() >> f.shift); }

// Places `value` and clears `ok` if it does not fit.
uint32_t put(Field f, uint32_t value, bool& ok) {
  ok &= fits(f, value);
  return f.place(value);
}

uint32_t div_round_up(uint32_t a, uint32_t b) { return a / b + (a % b != 0); }
uint32_t align_up(uint32_t a, uint32_t b) { return div_round_up(a, b) * b; }
uint32_t min_u(uint32_t a, uint32_t b) { return a < b ? a : b; }
uint32_t max_u(uint32_t a, uint32_t b) { return a > b ? a : b; }

// 11.2 table: program, resource and user-data registers per hardware stage; RSRC3/RSRC4 of 11.2 "per-stage compute-unit masks".
constexpr StageRegisters kStages[] = {
    {st::kSpiShaderPgmLoPs, st::kSpiShaderPgmHiPs, st::kSpiShaderPgmRsrc1Ps, st::kSpiShaderPgmRsrc2Ps, st::kSpiShaderUserDataPs0,
     st::kSpiShaderPgmRsrc3Ps, st::kSpiShaderPgmRsrc4Ps},
    {st::kSpiShaderPgmLoVs, st::kSpiShaderPgmHiVs, st::kSpiShaderPgmRsrc1Vs, st::kSpiShaderPgmRsrc2Vs, st::kSpiShaderUserDataVs0,
     st::kSpiShaderPgmRsrc3Vs, st::kSpiShaderPgmRsrc4Vs},
    {st::kSpiShaderPgmLoEs, st::kSpiShaderPgmHiEs, st::kSpiShaderPgmRsrc1Gs, st::kSpiShaderPgmRsrc2Gs, st::kSpiShaderUserDataGs0,
     st::kSpiShaderPgmRsrc3Gs, st::kSpiShaderPgmRsrc4Gs},
    {st::kSpiShaderPgmLoLs, st::kSpiShaderPgmHiLs, st::kSpiShaderPgmRsrc1Hs, st::kSpiShaderPgmRsrc2Hs, st::kSpiShaderUserDataHs0,
     st::kSpiShaderPgmRsrc3Hs, st::kSpiShaderPgmRsrc4Hs},
    {st::kComputePgmLo, st::kComputePgmHi, st::kComputePgmRsrc1, st::kComputePgmRsrc2, st::kComputeUserData0, st::kComputePgmRsrc3, 0},
};
static_assert(st::kSpiShaderPgmLoPs == 0x0B020 && st::kSpiShaderPgmRsrc1Ps == 0x0B028 && st::kSpiShaderPgmRsrc2Ps == 0x0B02C &&
                  st::kSpiShaderUserDataPs0 == 0x0B030,
              "11.2 PS row");
static_assert(st::kSpiShaderPgmLoVs == 0x0B120 && st::kSpiShaderPgmRsrc1Vs == 0x0B128 && st::kSpiShaderUserDataVs0 == 0x0B130, "11.2 VS row");
static_assert(st::kSpiShaderPgmLoEs == 0x0B320 && st::kSpiShaderPgmRsrc1Gs == 0x0B228 && st::kSpiShaderPgmRsrc2Gs == 0x0B22C &&
                  st::kSpiShaderUserDataGs0 == 0x0B230,
              "11.2 GS row");
static_assert(st::kSpiShaderPgmLoLs == 0x0B520 && st::kSpiShaderPgmRsrc1Hs == 0x0B428 && st::kSpiShaderUserDataHs0 == 0x0B430, "11.2 HS row");
static_assert(st::kComputePgmLo == 0x0B830 && st::kComputePgmRsrc1 == 0x0B848 && st::kComputePgmRsrc2 == 0x0B84C &&
                  st::kComputeUserData0 == 0x0B900 && st::kComputePgmRsrc3 == 0x0B8A0,
              "11.2 compute row");
static_assert(st::kSpiShaderLateAllocVs == 0x0B11C && st::kGePcAlloc == 0x030980, "11.2 late allocation registers");

// The common RSRC1 fields per stage (PS, VS, GS, HS, compute).
struct Rsrc1Fields {
  Field vgprs, sgprs, float_mode, dx10_clamp, ieee_mode, mem_ordered, wgp_mode, input_vgprs;
};
constexpr Field kNone{0, 0};
constexpr Rsrc1Fields kRsrc1[] = {
    {st::kSpiShaderPgmRsrc1Ps_Vgprs, st::kSpiShaderPgmRsrc1Ps_Sgprs, st::kSpiShaderPgmRsrc1Ps_FloatMode, st::kSpiShaderPgmRsrc1Ps_Dx10Clamp,
     st::kSpiShaderPgmRsrc1Ps_IeeeMode, st::kSpiShaderPgmRsrc1Ps_MemOrdered, kNone, kNone},
    {st::kSpiShaderPgmRsrc1Vs_Vgprs, st::kSpiShaderPgmRsrc1Vs_Sgprs, st::kSpiShaderPgmRsrc1Vs_FloatMode, st::kSpiShaderPgmRsrc1Vs_Dx10Clamp,
     st::kSpiShaderPgmRsrc1Vs_IeeeMode, st::kSpiShaderPgmRsrc1Vs_MemOrdered, kNone, st::kSpiShaderPgmRsrc1Vs_VgprCompCnt},
    {st::kSpiShaderPgmRsrc1Gs_Vgprs, st::kSpiShaderPgmRsrc1Gs_Sgprs, st::kSpiShaderPgmRsrc1Gs_FloatMode, st::kSpiShaderPgmRsrc1Gs_Dx10Clamp,
     st::kSpiShaderPgmRsrc1Gs_IeeeMode, st::kSpiShaderPgmRsrc1Gs_MemOrdered, st::kSpiShaderPgmRsrc1Gs_WgpMode,
     st::kSpiShaderPgmRsrc1Gs_GsVgprCompCnt},
    {st::kSpiShaderPgmRsrc1Hs_Vgprs, st::kSpiShaderPgmRsrc1Hs_Sgprs, st::kSpiShaderPgmRsrc1Hs_FloatMode, st::kSpiShaderPgmRsrc1Hs_Dx10Clamp,
     st::kSpiShaderPgmRsrc1Hs_IeeeMode, st::kSpiShaderPgmRsrc1Hs_MemOrdered, st::kSpiShaderPgmRsrc1Hs_WgpMode,
     st::kSpiShaderPgmRsrc1Hs_LsVgprCompCnt},
    {st::kComputePgmRsrc1_Vgprs, st::kComputePgmRsrc1_Sgprs, st::kComputePgmRsrc1_FloatMode, st::kComputePgmRsrc1_Dx10Clamp,
     st::kComputePgmRsrc1_IeeeMode, st::kComputePgmRsrc1_MemOrdered, st::kComputePgmRsrc1_WgpMode, kNone},
};

// RSRC2 of the graphics stages (compute is laid out differently and handled apart).
struct Rsrc2Fields {
  Field scratch, user_sgpr, excp, user_sgpr_msb, shared_vgpr, oc_lds, lds_size, es_vgprs, tg_size;
};
constexpr Rsrc2Fields kRsrc2[] = {
    {st::kSpiShaderPgmRsrc2Ps_ScratchEn, st::kSpiShaderPgmRsrc2Ps_UserSgpr, st::kSpiShaderPgmRsrc2Ps_ExcpEn, st::kSpiShaderPgmRsrc2Ps_UserSgprMsb,
     st::kSpiShaderPgmRsrc2Ps_SharedVgprCnt, kNone, kNone, kNone, kNone},
    {st::kSpiShaderPgmRsrc2Vs_ScratchEn, st::kSpiShaderPgmRsrc2Vs_UserSgpr, st::kSpiShaderPgmRsrc2Vs_ExcpEn, st::kSpiShaderPgmRsrc2Vs_UserSgprMsb,
     st::kSpiShaderPgmRsrc2Vs_SharedVgprCnt, st::kSpiShaderPgmRsrc2Vs_OcLdsEn, kNone, kNone, kNone},
    {st::kSpiShaderPgmRsrc2Gs_ScratchEn, st::kSpiShaderPgmRsrc2Gs_UserSgpr, st::kSpiShaderPgmRsrc2Gs_ExcpEn, st::kSpiShaderPgmRsrc2Gs_UserSgprMsb,
     st::kSpiShaderPgmRsrc2Gs_SharedVgprCnt, st::kSpiShaderPgmRsrc2Gs_OcLdsEn, st::kSpiShaderPgmRsrc2Gs_LdsSize,
     st::kSpiShaderPgmRsrc2Gs_EsVgprCompCnt, kNone},
    {st::kSpiShaderPgmRsrc2Hs_ScratchEn, st::kSpiShaderPgmRsrc2Hs_UserSgpr, st::kSpiShaderPgmRsrc2Hs_ExcpEn, st::kSpiShaderPgmRsrc2Hs_UserSgprMsb,
     st::kSpiShaderPgmRsrc2Hs_SharedVgprCnt, st::kSpiShaderPgmRsrc2Hs_OcLdsEn, st::kSpiShaderPgmRsrc2Hs_LdsSize, kNone,
     st::kSpiShaderPgmRsrc2Hs_TgSizeEn},
};
static_assert(st::kSpiShaderPgmRsrc2Gs_UserSgpr.shift == 1 && st::kSpiShaderPgmRsrc2Gs_UserSgpr.bits == 5 &&
                  st::kSpiShaderPgmRsrc2Gs_UserSgprMsb.shift == 27,
              "11.2: user SGPRs in five bits plus USER_SGPR_MSB");

constexpr uint32_t stage_index(HwStage stage) { return static_cast<uint32_t>(stage); }

}  // namespace

// --- 11.1 ---------------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> shader_stages_en(const StageSetup& s) {
  const bool legacy_gs = !s.ngg && s.geometry_shader;
  if ((s.ngg && s.streamout) || (legacy_gs && s.gs_wave32) || (!s.ngg && (s.ngg_culling || s.ordered_wave_id)) ||
      (s.hs_wave32 && !s.tessellation)) [[unlikely]] {
    return {};
  }
  using namespace st;
  uint32_t v = kVgtShaderStagesEn_MaxPrimgrpInWave.place(2);
  if (s.tessellation) {
    v |= kVgtShaderStagesEn_LsEn.place(1) | kVgtShaderStagesEn_HsEn.place(1) | kVgtShaderStagesEn_DynamicHs.place(1);
    if (s.ngg) {
      v |= kVgtShaderStagesEn_EsEn.place(1) | kVgtShaderStagesEn_PrimgenEn.place(1) | kVgtShaderStagesEn_GsEn.place(s.geometry_shader);
    } else if (s.geometry_shader) {
      v |= kVgtShaderStagesEn_EsEn.place(1) | kVgtShaderStagesEn_GsEn.place(1) | kVgtShaderStagesEn_VsEn.place(2);
    } else {
      v |= kVgtShaderStagesEn_VsEn.place(1);
    }
  } else if (s.ngg) {
    v |= kVgtShaderStagesEn_EsEn.place(2) | kVgtShaderStagesEn_PrimgenEn.place(1) | kVgtShaderStagesEn_GsEn.place(s.geometry_shader);
  } else if (s.geometry_shader) {
    v |= kVgtShaderStagesEn_EsEn.place(2) | kVgtShaderStagesEn_GsEn.place(1) | kVgtShaderStagesEn_VsEn.place(2);
  }
  v |= kVgtShaderStagesEn_HsW32En.place(s.hs_wave32) | kVgtShaderStagesEn_GsW32En.place(s.gs_wave32) |
       kVgtShaderStagesEn_VsW32En.place(s.vs_wave32);
  if (s.ngg) {
    const bool passthrough = !s.ngg_culling && !s.geometry_shader && !s.streamout;
    v |= kVgtShaderStagesEn_PrimgenPassthruEn.place(passthrough) | kVgtShaderStagesEn_NggWaveIdEn.place(s.ordered_wave_id);
  }
  return v;
}

// --- 11.2 ---------------------------------------------------------------------------------------------------------------------------

const StageRegisters& stage_registers(HwStage stage) { return kStages[stage_index(stage)]; }

bool encode_resources(HwStage stage, const ShaderResources& r, ResourceWords* out) {
  const uint32_t i = stage_index(stage);
  const bool compute = stage == HwStage::kCompute;
  const bool graphics_merged = stage == HwStage::kGs || stage == HwStage::kHs;
  // Counts first: 1..256 VGPRs, 1..108 SGPRs, user SGPRs up to the stage's user-data registers.
  const uint32_t user_limit = compute ? 16 : kUserDataRegisters;
  if (r.vgprs == 0 || r.vgprs > 256 || r.sgprs == 0 || r.sgprs > kSgprsPerWave || r.user_sgprs > user_limit) [[unlikely]] {
    return false;
  }
  if ((r.wgp_mode && kRsrc1[i].wgp_mode.bits == 0) || (r.input_vgprs != 0 && kRsrc1[i].input_vgprs.bits == 0) ||
      (r.es_input_vgprs != 0 && stage != HwStage::kGs) || (r.offchip_lds && (stage == HwStage::kPs || compute)) ||
      (r.lds_bytes != 0 && !(graphics_merged || compute)) || (r.shared_vgprs != 0 && (!r.wave32 || r.shared_vgprs % 8 != 0)) ||
      ((r.tgid_x || r.tgid_y || r.tgid_z || r.tidig_components != 0) && !compute) || (r.tg_size && !(compute || stage == HwStage::kHs)) ||
      r.exceptions > 0x1FF) [[unlikely]] {
    return false;
  }
  bool ok = true;
  const Rsrc1Fields& f1 = kRsrc1[i];
  uint32_t rsrc1 = put(f1.vgprs, (r.vgprs - 1) / (r.wave32 ? kVgprGranuleWave32 : kVgprGranuleWave64), ok) |
                   put(f1.sgprs, (r.sgprs - 1) / 8, ok) | put(f1.float_mode, r.float_mode, ok) | f1.dx10_clamp.place(r.dx10_clamp) |
                   f1.ieee_mode.place(r.ieee_mode) | f1.mem_ordered.place(r.mem_ordered);
  if (f1.wgp_mode.bits != 0) rsrc1 |= f1.wgp_mode.place(r.wgp_mode);
  if (f1.input_vgprs.bits != 0) rsrc1 |= put(f1.input_vgprs, r.input_vgprs, ok);
  const uint32_t lds_units = div_round_up(r.lds_bytes, kLdsGranuleBytes);
  const uint32_t shared_blocks = r.shared_vgprs / 8;
  uint32_t rsrc2 = 0, rsrc3 = 0;
  if (compute) {
    using namespace st;
    rsrc2 = kComputePgmRsrc2_ScratchEn.place(r.scratch) | put(kComputePgmRsrc2_UserSgpr, r.user_sgprs, ok) |
            kComputePgmRsrc2_TgidXEn.place(r.tgid_x) | kComputePgmRsrc2_TgidYEn.place(r.tgid_y) | kComputePgmRsrc2_TgidZEn.place(r.tgid_z) |
            kComputePgmRsrc2_TgSizeEn.place(r.tg_size) | put(kComputePgmRsrc2_TidigCompCnt, r.tidig_components, ok) |
            put(kComputePgmRsrc2_LdsSize, lds_units, ok) | kComputePgmRsrc2_ExcpEn.place(r.exceptions & 0x7F) |
            kComputePgmRsrc2_ExcpEnMsb.place(r.exceptions >> 7);
    ok &= r.tidig_components <= 2;
    rsrc3 = put(kComputePgmRsrc3_SharedVgprCnt, shared_blocks, ok);
  } else {
    const Rsrc2Fields& f2 = kRsrc2[i];
    rsrc2 = f2.scratch.place(r.scratch) | f2.user_sgpr.place(r.user_sgprs & 0x1F) | f2.user_sgpr_msb.place(r.user_sgprs >> 5) |
            put(f2.excp, r.exceptions, ok) | put(f2.shared_vgpr, shared_blocks, ok);
    if (f2.oc_lds.bits != 0) rsrc2 |= f2.oc_lds.place(r.offchip_lds);
    if (f2.lds_size.bits != 0) rsrc2 |= put(f2.lds_size, lds_units, ok);
    if (f2.es_vgprs.bits != 0) rsrc2 |= put(f2.es_vgprs, r.es_input_vgprs, ok);
    if (f2.tg_size.bits != 0) rsrc2 |= f2.tg_size.place(r.tg_size);
  }
  if (!ok) [[unlikely]] return false;
  out->rsrc1 = rsrc1;
  out->rsrc2 = rsrc2;
  out->rsrc3 = rsrc3;
  return true;
}

bool cu_mask_words(HwStage stage, uint32_t cu_mask, uint32_t wave_limit, CuMaskWords* out) {
  if (wave_limit > 0x3F || stage == HwStage::kCompute) [[unlikely]] return false;
  using namespace st;
  const uint32_t low = cu_mask & 0xFFFFu, high = cu_mask >> 16;
  CuMaskWords w;
  switch (stage) {
    case HwStage::kPs:
      w.rsrc3 = kSpiShaderPgmRsrc3Ps_CuEn.place(low) | kSpiShaderPgmRsrc3Ps_WaveLimit.place(wave_limit);
      w.rsrc4 = kSpiShaderPgmRsrc4Ps_CuEn.place(high);
      break;
    case HwStage::kVs:   // RSRC3_VS and RSRC4_VS take the PS layouts ("same fields as")
      w.rsrc3 = kSpiShaderPgmRsrc3Ps_CuEn.place(low) | kSpiShaderPgmRsrc3Ps_WaveLimit.place(wave_limit);
      w.rsrc4 = kSpiShaderPgmRsrc4Ps_CuEn.place(high);
      break;
    case HwStage::kGs:
      w.rsrc3 = kSpiShaderPgmRsrc3Gs_CuEn.place(low) | kSpiShaderPgmRsrc3Gs_WaveLimit.place(wave_limit);
      w.rsrc4 = kSpiShaderPgmRsrc4Gs_CuEn.place(high);
      break;
    case HwStage::kHs:   // RSRC3_HS keeps CU_EN in bits 31:16
      w.rsrc3 = kSpiShaderPgmRsrc3Hs_CuEn.place(low) | kSpiShaderPgmRsrc3Hs_WaveLimit.place(wave_limit);
      w.rsrc4 = kSpiShaderPgmRsrc4Ps_CuEn.place(high);
      break;
    case HwStage::kCompute: return false;
  }
  *out = w;
  return true;
}

bool late_alloc(const LateAllocInput& in, LateAlloc* out) {
  if (in.good_cus_per_array > 32 || in.pc_lines == 0 || (in.ngg_culling && !in.ngg)) [[unlikely]] return false;
  LateAlloc la;
  const bool off = in.good_cus_per_array <= 2 || in.scratch || (in.ngg && in.chip == Chip::kNavi14);
  uint32_t limit = 0;
  if (!off) {
    limit = in.good_cus_per_array * (in.ngg && in.ngg_culling ? 10u : 4u);
    if (in.ngg) limit = min_u(limit, kNggLateAllocCap);
  }
  uint32_t mask = in.cu_mask;
  if (limit != 0) mask &= ~0xCu;   // compute units 2 and 3 leave the mask with late allocation (GFX10 deadlock)
  using namespace st;
  if (in.ngg) {
    if (!fits(kSpiShaderPgmRsrc4Gs_SpiShaderLateAllocGs, limit)) [[unlikely]] return false;
    la.rsrc3 = kSpiShaderPgmRsrc3Gs_CuEn.place(mask & 0xFFFFu) | kSpiShaderPgmRsrc3Gs_WaveLimit.place(0x3F);
    la.rsrc4 = kSpiShaderPgmRsrc4Gs_CuEn.place(mask >> 16) | kSpiShaderPgmRsrc4Gs_SpiShaderLateAllocGs.place(limit);
  } else {
    if (!fits(kSpiShaderLateAllocVs_Limit, limit)) [[unlikely]] return false;
    la.late_alloc_vs = kSpiShaderLateAllocVs_Limit.place(limit);
    la.rsrc3 = kSpiShaderPgmRsrc3Ps_CuEn.place(mask & 0xFFFFu) | kSpiShaderPgmRsrc3Ps_WaveLimit.place(0x3F);
    la.rsrc4 = kSpiShaderPgmRsrc4Ps_CuEn.place(mask >> 16);
  }
  uint32_t lines = limit != 0 ? in.pc_lines / 4 : 0;
  if (in.ngg && in.ngg_culling) lines *= in.param_exports <= 2 ? 2 : in.param_exports <= 4 ? 3 : 4;
  if (lines != 0) {
    if (!fits(kGePcAlloc_NumPcLines, lines - 1)) [[unlikely]] return false;
    la.ge_pc_alloc = kGePcAlloc_OversubEn.place(1) | kGePcAlloc_NumPcLines.place(lines - 1);
  }
  la.limit = limit;
  la.cu_mask = mask;
  *out = la;
  return true;
}

// --- 11.4 ---------------------------------------------------------------------------------------------------------------------------

namespace {

struct Sizing {
  uint32_t es, gs;
  uint32_t es_base, gs_base;
  uint32_t es_lds, gs_lds;   // dwords per ES vertex, per GS primitive
  uint32_t budget;
  uint32_t vpp;
  bool gs_present, adjacency;
  uint32_t min_es;
};

uint32_t feed(const Sizing& s, uint32_t vertices) {
  if (!s.gs_present) return vertices;
  uint32_t prims = vertices / s.vpp;
  return s.adjacency ? prims / 2 : prims;
}

// Step 5: the LDS clamps (each against the budget left by the other), vertices to what the primitives use, primitives to what the
// vertices feed.
void clamp(Sizing& s, bool keep_min_es) {
  s.es = min_u(s.es, s.es_base);
  s.gs = min_u(s.gs, s.gs_base);
  if (s.es_lds != 0) {
    const uint32_t used = s.gs * s.gs_lds;
    s.es = min_u(s.es, used >= s.budget ? 0 : (s.budget - used) / s.es_lds);
  }
  s.es = min_u(s.es, s.gs * s.vpp);
  if (keep_min_es) s.es = max_u(s.es, s.min_es);
  if (s.gs_lds != 0) {
    const uint32_t used = s.es * s.es_lds;
    s.gs = min_u(s.gs, used >= s.budget ? 0 : (s.budget - used) / s.gs_lds);
  }
  s.gs = min_u(s.gs, feed(s, s.es));
}

}  // namespace

bool size_ngg_subgroup(const NggSizingInput& in, NggSubgroup* out) {
  const uint32_t vpp = in.vertices_per_primitive;
  if (vpp == 0 || vpp > 3 || (in.wave_size != 32 && in.wave_size != 64) || in.esgs_vertex_stride_bytes % 4 != 0 ||
      in.output_vertex_bytes % 4 != 0 || in.output_vertex_bytes > kNggLdsDwords * 4 || in.esgs_vertex_stride_bytes > kNggLdsDwords * 4 ||
      (in.geometry_shader && (in.gs_max_out_vertices == 0 || in.gs_max_out_vertices > 1024 || in.gs_invocations == 0 ||
                              in.gs_invocations > 32)) ||
      (!in.geometry_shader && in.adjacency) ||
      in.scratch_lds_dwords > kNggLdsDwords || in.lds_padding_dwords > kNggLdsDwords - in.scratch_lds_dwords) [[unlikely]] {
    return false;
  }
  Sizing s{};
  s.budget = kNggLdsDwords - in.scratch_lds_dwords - in.lds_padding_dwords;
  s.vpp = vpp;
  s.gs_present = in.geometry_shader;
  s.adjacency = in.adjacency;
  s.min_es = 24 - 1 + vpp;                              // step 1
  s.es = s.gs = kNggLanes;                              // step 2
  bool per_instance = false;
  if (in.geometry_shader) {                             // step 3
    uint32_t out_per_prim = in.gs_max_out_vertices * in.gs_invocations;
    if (out_per_prim <= kNggLanes) {
      s.gs = kNggLanes / out_per_prim;
    } else {
      per_instance = true;
      s.gs = 1;
      out_per_prim = in.gs_max_out_vertices;
    }
    s.es_lds = in.esgs_vertex_stride_bytes / 4;
    s.gs_lds = in.output_vertex_bytes / 4 * out_per_prim;
    if (s.gs_lds > s.budget && !in.tessellation && !per_instance) {
      per_instance = true;
      s.gs = 1;
      out_per_prim = in.gs_max_out_vertices;
      s.gs_lds = in.output_vertex_bytes / 4 * out_per_prim;
    }
  } else {                                              // step 4
    s.es_lds = in.output_vertex_bytes / 4;
    s.gs_lds = 0;
  }
  s.es_base = s.es;
  s.gs_base = s.gs;
  if (s.es_lds != 0) s.es = min_u(s.es, s.budget / s.es_lds);   // step 5
  if (s.gs_lds != 0) s.gs = min_u(s.gs, s.budget / s.gs_lds);
  s.es = min_u(s.es, s.gs * vpp);
  s.gs = min_u(s.gs, feed(s, s.es));
  const uint64_t total = uint64_t{s.es} * s.es_lds + uint64_t{s.gs} * s.gs_lds;   // step 6
  if (total > s.budget) {
    s.es = static_cast<uint32_t>(uint64_t{s.es} * s.budget / total);
    s.gs = static_cast<uint32_t>(uint64_t{s.gs} * s.budget / total);
    clamp(s, false);
  }
  if (!per_instance) {                                  // step 7
    bool settled = false;
    for (uint32_t round = 0; round < 32 && !settled; ++round) {
      const uint32_t es = s.es, gs = s.gs;
      s.es = align_up(s.es, in.wave_size);
      s.gs = align_up(s.gs, in.wave_size);
      clamp(s, true);
      settled = s.es == es && s.gs == gs;
    }
    if (!settled) [[unlikely]] return false;
  } else {
    s.es = max_u(s.es, s.min_es);
  }
  if (s.es == 0 || s.gs == 0) [[unlikely]] return false;
  uint32_t max_out;                                      // step 8
  if (per_instance) {
    max_out = in.gs_max_out_vertices;
  } else if (in.geometry_shader) {
    max_out = s.gs * in.gs_invocations * in.gs_max_out_vertices;
  } else {
    max_out = s.es;
  }
  if (max_out > kNggLanes) [[unlikely]] return false;
  const uint64_t lds = uint64_t{min_u(s.es, s.gs * vpp)} * s.es_lds + uint64_t{s.gs} * s.gs_lds + in.scratch_lds_dwords;   // step 9
  if (lds > kNggLdsDwords) [[unlikely]] return false;
  out->max_es_vertices = s.es;
  out->max_gs_primitives = s.gs;
  out->max_out_vertices = max_out;
  out->per_instance = per_instance;
  out->lds_dwords = static_cast<uint32_t>(lds);
  return true;
}

// --- 11.3 ---------------------------------------------------------------------------------------------------------------------------

Optional<uint32_t> GeometryRegisters::find(uint32_t offset) const {
  for (uint32_t i = 0; i < count; ++i) {
    if (values[i].offset == offset) return values[i].value;
  }
  return {};
}

namespace {

bool add(GeometryRegisters& r, uint32_t offset, uint32_t value) {
  if (r.count >= kMaxGeometryRegisters) [[unlikely]] return false;
  r.values[r.count++] = {offset, value};
  return true;
}

}  // namespace

uint32_t vs_out_cntl(const VertexOutputs& o) {
  using namespace st;
  const bool misc = o.point_size || o.layer || o.viewport_index;
  const uint32_t ccdist = static_cast<uint32_t>(o.clip_distances) | o.cull_distances;
  return uint32_t{o.clip_distances} | uint32_t{o.cull_distances} << 8 | kPaClVsOutCntl_UseVtxPointSize.place(o.point_size) |
         kPaClVsOutCntl_UseVtxRenderTargetIndx.place(o.layer) | kPaClVsOutCntl_UseVtxViewportIndx.place(o.viewport_index) |
         kPaClVsOutCntl_VsOutMiscVecEna.place(misc) | kPaClVsOutCntl_VsOutMiscSideBusEna.place(misc) |
         kPaClVsOutCntl_VsOutCcdist0VecEna.place((ccdist & 0x0F) != 0) | kPaClVsOutCntl_VsOutCcdist1VecEna.place((ccdist & 0xF0) != 0);
}
static_assert(st::kPaClVsOutCntl_ClipDistEna0.shift == 0 && st::kPaClVsOutCntl_CullDistEna0.shift == 8, "clip mask 7:0, cull mask 15:8");

uint32_t ngg_cntl(bool polygons_as_points_or_lines) { return st::kPaClNggCntl_IndexBufEdgeFlagEna.place(polygons_as_points_or_lines); }

bool ngg_registers(const NggGeometry& g, const NggSubgroup& sg, GeometryRegisters* out) {
  const VertexOutputs& o = g.outputs;
  const bool gs = g.stages.geometry_shader;
  const uint32_t inv = gs ? g.gs_invocations : 1;
  if (!g.stages.ngg || o.position_exports == 0 || o.position_exports > 4 || o.prim_param_exports != 0 || o.param_exports > 32 ||
      sg.max_es_vertices == 0 || sg.max_gs_primitives == 0 || sg.max_out_vertices > kNggLanes || inv == 0 || inv > 32 ||
      (gs && (g.gs_max_out_vertices == 0 || g.esgs_vertex_stride_bytes % 4 != 0)) || (sg.per_instance && !gs)) [[unlikely]] {
    return false;
  }
  using namespace st;
  bool ok = true;
  GeometryRegisters r;
  const uint32_t params = o.param_exports;
  ok &= add(r, kSpiVsOutConfig, kSpiVsOutConfig_VsExportCount.place((params == 0 ? 1 : params) - 1) | kSpiVsOutConfig_NoPcExport.place(params == 0));
  const uint32_t idx = o.per_primitive_layer_viewport_rate ? en::SpiShaderFormat::kSpiShader2comp : en::SpiShaderFormat::kSpiShader1comp;
  ok &= add(r, kSpiShaderIdxFormat, kSpiShaderIdxFormat_Idx0ExportFormat.place(idx));
  const uint32_t four = en::SpiShaderFormat::kSpiShader4comp;
  ok &= add(r, kSpiShaderPosFormat,
            kSpiShaderPosFormat_Pos0ExportFormat.place(four) | kSpiShaderPosFormat_Pos1ExportFormat.place(o.position_exports >= 2 ? four : 0) |
                kSpiShaderPosFormat_Pos2ExportFormat.place(o.position_exports >= 3 ? four : 0) |
                kSpiShaderPosFormat_Pos3ExportFormat.place(o.position_exports >= 4 ? four : 0));
  ok &= add(r, kPaClVsOutCntl, vs_out_cntl(o));
  ok &= add(r, kVgtPrimitiveidEn, kVgtPrimitiveidEn_PrimitiveidEn.place(o.next_stage_reads_primitive_id) |
                                      kVgtPrimitiveidEn_NggDisableProvokReuse.place(o.exports_primitive_id && !g.stages.tessellation && !gs));
  ok &= add(r, kGeMaxOutputPerSubgroup, put(kGeMaxOutputPerSubgroup_MaxVertsPerSubgroup, sg.max_out_vertices, ok));
  ok &= add(r, kGeNggSubgrpCntl, put(kGeNggSubgrpCntl_PrimAmpFactor, gs ? g.gs_max_out_vertices : 1, ok));
  ok &= add(r, kVgtGsInstanceCnt, put(kVgtGsInstanceCnt_Cnt, inv, ok) | kVgtGsInstanceCnt_Enable.place(inv > 1) |
                                      kVgtGsInstanceCnt_EnMaxVertOutPerGsInstance.place(sg.per_instance));
  ok &= add(r, kVgtGsOnchipCntl, put(kVgtGsOnchipCntl_EsVertsPerSubgrp, sg.max_es_vertices, ok) |
                                     put(kVgtGsOnchipCntl_GsPrimsPerSubgrp, sg.max_gs_primitives, ok) |
                                     put(kVgtGsOnchipCntl_GsInstPrimsInSubgrp, sg.max_gs_primitives * inv, ok));
  ok &= add(r, kVgtGsMaxVertOut, put(kVgtGsMaxVertOut_MaxVertOut, gs ? g.gs_max_out_vertices : 0, ok));
  // GE_CNTL with the GFX10 hang workaround: without tessellation and unless max ES vertices is 256, VERT_GRP_SIZE = max ES vertices - 5.
  uint32_t vert_grp = sg.max_es_vertices;
  if (!g.stages.tessellation && sg.max_es_vertices != kNggLanes) vert_grp = sg.max_es_vertices > 5 ? sg.max_es_vertices - 5 : 0;
  ok &= add(r, kGeCntl, put(kGeCntl_PrimGrpSize, sg.max_gs_primitives, ok) | put(kGeCntl_VertGrpSize, vert_grp, ok) |
                            kGeCntl_BreakWaveAtEoi.place(g.tess_or_next_uses_primitive_id));
  ok &= add(r, kVgtEsgsRingItemsize, put(kVgtEsgsRingItemsize_Itemsize, gs ? g.esgs_vertex_stride_bytes / 4 : 1, ok));
  if (!ok) [[unlikely]] return false;
  *out = r;
  return true;
}

bool legacy_geometry_registers(const LegacyGeometry& g, GeometryRegisters* out) {
  using namespace st;
  bool ok = true;
  GeometryRegisters r;
  uint32_t prim_grp = 128;
  if (g.geometry_shader) {
    prim_grp = g.gs_prims_per_subgroup;
  } else if (g.tessellation) {
    prim_grp = g.patches_per_group;
  }
  if (prim_grp == 0 || (g.geometry_shader && (g.gs_max_out_vertices == 0 || g.gs_invocations == 0 || g.es_verts_per_subgroup == 0))) [[unlikely]] {
    return false;
  }
  ok &= add(r, kGeCntl, put(kGeCntl_PrimGrpSize, prim_grp, ok) | kGeCntl_VertGrpSize.place(256) |
                            kGeCntl_BreakWaveAtEoi.place(g.tessellation || g.next_uses_primitive_id));
  if (g.geometry_shader) {
    ok &= add(r, kVgtGsOnchipCntl, put(kVgtGsOnchipCntl_EsVertsPerSubgrp, g.es_verts_per_subgroup, ok) |
                                       put(kVgtGsOnchipCntl_GsPrimsPerSubgrp, g.gs_prims_per_subgroup, ok) |
                                       put(kVgtGsOnchipCntl_GsInstPrimsInSubgrp, g.gs_prims_per_subgroup * g.gs_invocations, ok));
    const uint32_t v = g.gs_max_out_vertices;
    uint64_t sum = 0;
    const uint32_t offsets[3] = {kVgtGsvsRingOffset1, kVgtGsvsRingOffset2, kVgtGsvsRingOffset3};
    for (uint32_t s = 0; s < 3; ++s) {
      sum += uint64_t{g.stream_components[s]} * v;
      ok &= sum <= 0x7FFF;
      ok &= add(r, offsets[s], kVgtGsvsRingOffset1_Offset.place(static_cast<uint32_t>(sum)));
    }
    sum += uint64_t{g.stream_components[3]} * v;
    ok &= sum <= 0x7FFF && sum != 0;
    ok &= add(r, kVgtGsvsRingItemsize, kVgtEsgsRingItemsize_Itemsize.place(static_cast<uint32_t>(sum)));
    const uint32_t items[4] = {kVgtGsVertItemsize, kVgtGsVertItemsize1, kVgtGsVertItemsize2, kVgtGsVertItemsize3};
    for (uint32_t s = 0; s < 4; ++s) ok &= add(r, items[s], put(kVgtEsgsRingItemsize_Itemsize, g.stream_components[s], ok));
    ok &= add(r, kVgtGsMaxVertOut, put(kVgtGsMaxVertOut_MaxVertOut, v, ok));
    ok &= add(r, kVgtGsInstanceCnt, put(kVgtGsInstanceCnt_Cnt, g.gs_invocations, ok) | kVgtGsInstanceCnt_Enable.place(g.gs_invocations > 1));
    ok &= add(r, kVgtEsgsRingItemsize, put(kVgtEsgsRingItemsize_Itemsize, g.esgs_vertex_stride_dwords, ok));
  } else if (g.tessellation) {
    ok &= add(r, kVgtGsOnchipCntl, kVgtGsOnchipCntl_EsVertsPerSubgrp.place(250) | kVgtGsOnchipCntl_GsPrimsPerSubgrp.place(126) |
                                       kVgtGsOnchipCntl_GsInstPrimsInSubgrp.place(126));
  }
  if (!ok) [[unlikely]] return false;
  *out = r;
  return true;
}

// --- 11.5 ---------------------------------------------------------------------------------------------------------------------------

GroupInfo decode_group_info(uint32_t w) { return {w & 0xFFFu, (w >> 12) & 0x1FFu, (w >> 22) & 0x1FFu}; }

MergedWaveInfo decode_merged_wave_info(uint32_t w) {
  return {w & 0xFFu, (w >> 8) & 0xFFu, (w >> 16) & 0xFFu, (w >> 24) & 0xFu, (w >> 28) & 0xFu};
}

Optional<uint32_t> passthrough_primitive(const uint32_t indices[3], const bool edge_flags[3], bool culled) {
  uint32_t w = uint32_t{culled} << 31;
  for (uint32_t i = 0; i < 3; ++i) {
    if (indices[i] > 0x1FF) [[unlikely]] return {};
    w |= indices[i] << (10 * i) | uint32_t{edge_flags[i]} << (10 * i + 9);
  }
  return w;
}

Optional<uint32_t> gs_alloc_request(uint32_t vertices, uint32_t primitives) {
  if (vertices > 0x7FF || primitives > 0x7FF) [[unlikely]] return {};
  return vertices | primitives << 12;
}

Optional<uint32_t> gs_emit_message(uint32_t op) {
  if (op < kGsOpCut || op > kGsOpEmitCut) [[unlikely]] return {};
  return kMsgGs | op << 4;
}

}  // namespace hardware::amd_navi1x
