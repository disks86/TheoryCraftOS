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

// GFX10.3 render state (docs/Hardware/AMD/Navi2x.md 11.1 to 11.5): RB+ down-conversion and blend optimisation, the MALL cache-control
// words, shader resource limits, CU masks and late allocation, tessellation off-chip parameters, NGG stage selection and sub-group sizing,
// and the preamble, checked as register values and as the PM4 stream they produce (replayed into a register map), with the refusals.
#include <stdio.h>
#include <map>
#include <vector>
#include "FakeAmdNavi2xPm4.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xPreamble.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRenderTarget.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xShaderState.hpp"

using namespace hardware::amd_navi2x;
using hardware::amd_core::AmdCorePm4Writer;
using hardware::amd_core::CpGeneration;
namespace en = hardware::amd_navi2x::pipe::en;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

// Navi 21: 4 SE x 2 SA, 5 WGPs (10 CUs) per SA, 16 RBs. `harvest_sa3` removes one WGP from SA 3.
GfxTopology navi21_topology(bool harvest_sa3 = false) {
  GfxTopology t;
  t.shader_engines = 4;
  t.arrays_per_se = 2;
  t.rb_per_se = 4;
  t.active_sa_mask = 0xFF;
  t.active_rbs = 16;
  t.active_rb_mask = 0xFFFF;
  for (uint32_t i = 0; i < 8; ++i) t.active_wgp[i] = 0x1F;
  if (harvest_sa3) t.active_wgp[3] = 0x0F;
  t.active_cus = harvest_sa3 ? 78 : 80;
  t.pipes = 16;
  t.compressed_frags = 8;
  return t;
}

ColorTargetState rgba8_target(uint8_t export_format) {
  ColorTargetState t;
  t.bound = true;
  t.format = en::ColorFormat::kColor8888;
  t.swap = en::SurfaceSwap::kSwapStd;
  t.number_type = en::SurfaceNumber::kNumberUnorm;
  t.export_format = export_format;
  return t;
}

void test_downconversion() {
  ColorTargetState t = rgba8_target(en::SpiShaderExFormat::kSpiShaderFp16Abgr);
  Downconversion d = rb_plus_downconversion(t);
  CHECK_EQ(d.format, en::SxDownconvertFormat::kSxRtExport8888);
  CHECK_EQ(d.epsilon, en::SxBlendOptEpsilonMrt0Epsilon::k8bitFormat05);
  t.number_type = en::SurfaceNumber::kNumberSrgb;   // sRGB: exact epsilon
  CHECK_EQ(rb_plus_downconversion(t).epsilon, en::SxBlendOptEpsilonMrt0Epsilon::kExact);
  t = rgba8_target(en::SpiShaderExFormat::kSpiShader32Abgr);   // a 32-bit export never down-converts 8888
  CHECK_EQ(rb_plus_downconversion(t).format, en::SxDownconvertFormat::kSxRtExportNoConversion);
  t.format = en::ColorFormat::kColor32;
  t.export_format = en::SpiShaderExFormat::kSpiShader32R;
  CHECK_EQ(rb_plus_downconversion(t).format, en::SxDownconvertFormat::kSxRtExport32R);
  t.swap = en::SurfaceSwap::kSwapAltRev;
  CHECK_EQ(rb_plus_downconversion(t).format, en::SxDownconvertFormat::kSxRtExportNoConversion);
  t.export_format = en::SpiShaderExFormat::kSpiShader32Ar;
  CHECK_EQ(rb_plus_downconversion(t).format, en::SxDownconvertFormat::kSxRtExport32A);
  t.format = en::ColorFormat::kColor565;
  t.export_format = en::SpiShaderExFormat::kSpiShaderFp16Abgr;
  CHECK_EQ(rb_plus_downconversion(t).format, en::SxDownconvertFormat::kSxRtExport565);
  CHECK_EQ(rb_plus_downconversion(t).epsilon, en::SxBlendOptEpsilonMrt0Epsilon::k6bitFormat05);
  // 9995: only all of RGB or none written (alpha has no channel).
  t.format = en::ColorFormat::kColor5999;
  t.write_mask = kWriteR | kWriteG | kWriteB;
  CHECK_EQ(rb_plus_downconversion(t).format, en::SxDownconvertFormat::kSxRtExport999E5);
  t.write_mask = kWriteR;
  CHECK_EQ(rb_plus_downconversion(t).format, en::SxDownconvertFormat::kSxRtExportNoConversion);
}

void test_blend_opt() {
  BlendState off;
  const uint32_t disabled = sx_mrt_blend_opt(off);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorCombFcn.take(disabled), en::SxOptCombFcn::kOptCombBlendDisabled);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_AlphaCombFcn.take(disabled), en::SxOptCombFcn::kOptCombBlendDisabled);
  // Plain alpha blending: src * SRC_ALPHA + dst * (1 - SRC_ALPHA).
  BlendState b;
  b.enable = true;
  b.color_src = en::BlendOp::kBlendSrcAlpha;
  b.color_dst = en::BlendOp::kBlendOneMinusSrcAlpha;
  b.alpha_src = en::BlendOp::kBlendOne;
  b.alpha_dst = en::BlendOp::kBlendZero;
  const uint32_t v = sx_mrt_blend_opt(b);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorCombFcn.take(v), en::SxOptCombFcn::kOptCombAdd);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorSrcOpt.take(v), en::SxBlendOpt::kBlendOptPreserveA1IgnoreA0);   // SRC_ALPHA: 4
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorDstOpt.take(v), en::SxBlendOpt::kBlendOptPreserveA0IgnoreA1);   // 1-SRC_ALPHA: 5
  // Alpha ONE/ZERO add: the destination is ignored entirely.
  CHECK_EQ(pipe::kSxMrt0BlendOpt_AlphaDstOpt.take(v), en::SxBlendOpt::kBlendOptPreserveNoneIgnoreAll);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_AlphaSrcOpt.take(v), en::SxBlendOpt::kBlendOptPreserveAllIgnoreNone);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_AlphaCombFcn.take(v), en::SxOptCombFcn::kOptCombAdd);
  CHECK_EQ(disabled & ~(pipe::kSxMrt0BlendOpt_ColorCombFcn.mask() | pipe::kSxMrt0BlendOpt_AlphaCombFcn.mask()), 0);
  // MIN: the equation code changes, the factor codes stay.
  b.color_equation = BlendEquation::kMin;
  const uint32_t m = sx_mrt_blend_opt(b);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorCombFcn.take(m), en::SxOptCombFcn::kOptCombMin);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorSrcOpt.take(m), en::SxBlendOpt::kBlendOptPreserveA1IgnoreA0);
  // Step 1: src x DST_COLOR, dst x ZERO becomes src x ZERO, dst x SRC_COLOR (colour code 2), the equation unchanged for add.
  BlendState mul;
  mul.enable = true;
  mul.color_src = en::BlendOp::kBlendDstColor;
  mul.color_dst = en::BlendOp::kBlendZero;
  const uint32_t r = sx_mrt_blend_opt(mul);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorSrcOpt.take(r), en::SxBlendOpt::kBlendOptPreserveNoneIgnoreAll);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorDstOpt.take(r), en::SxBlendOpt::kBlendOptPreserveC1IgnoreC0);
  // Step 3: a source factor that reads the destination makes the destination code 7.
  BlendState reads;
  reads.enable = true;
  reads.color_src = en::BlendOp::kBlendOneMinusDstAlpha;
  reads.color_dst = en::BlendOp::kBlendOne;
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorDstOpt.take(sx_mrt_blend_opt(reads)), en::SxBlendOpt::kBlendOptPreserveNoneIgnoreNone);
  // Step 3: SRC_ALPHA_SATURATE with a ZERO destination: the colour destination code is 6.
  BlendState sat;
  sat.enable = true;
  sat.color_src = en::BlendOp::kBlendSrcAlphaSaturate;
  sat.color_dst = en::BlendOp::kBlendZero;
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorSrcOpt.take(sx_mrt_blend_opt(sat)), en::SxBlendOpt::kBlendOptPreserveNoneIgnoreA0);
  CHECK_EQ(pipe::kSxMrt0BlendOpt_ColorDstOpt.take(sx_mrt_blend_opt(sat)), en::SxBlendOpt::kBlendOptPreserveNoneIgnoreA0);
}

void test_compute_rb_plus_and_emit() {
  ColorTargetState targets[3] = {rgba8_target(en::SpiShaderExFormat::kSpiShaderFp16Abgr), ColorTargetState{},
                                 rgba8_target(en::SpiShaderExFormat::kSpiShaderFp16Abgr)};
  targets[2].write_mask = kWriteR | kWriteG | kWriteB;   // alpha not written
  RbPlusState s;
  CHECK(compute_rb_plus(ArrayView<const ColorTargetState>(targets, 3), false, &s));
  CHECK_EQ(s.sx_ps_downconvert_control, 0xFF);
  CHECK_EQ(s.sx_ps_downconvert & 0xF, en::SxDownconvertFormat::kSxRtExport8888);
  CHECK_EQ(s.sx_ps_downconvert >> 4 & 0xF, en::SxDownconvertFormat::kSxRtExport32R);   // the hole
  CHECK_EQ(s.sx_ps_downconvert >> 8 & 0xF, en::SxDownconvertFormat::kSxRtExport8888);
  CHECK_EQ(s.sx_blend_opt_control >> 8 & 3, 2);   // target 2: ALPHA disabled, RGB kept
  CHECK_EQ(s.sx_blend_opt_control & 0xFF, 0);
  // No target at all: target 0 still exports 32_R.
  RbPlusState empty;
  CHECK(compute_rb_plus(ArrayView<const ColorTargetState>(), false, &empty));
  CHECK_EQ(empty.sx_ps_downconvert, en::SxDownconvertFormat::kSxRtExport32R);
  // Dual-source blending: every MRT blend optimisation off (0).
  RbPlusState dual;
  CHECK(compute_rb_plus(ArrayView<const ColorTargetState>(targets, 1), true, &dual));
  for (uint32_t v : dual.sx_mrt_blend_opt) CHECK_EQ(v, 0);
  // More than 8 targets: refused.
  ColorTargetState nine[9];
  CHECK(!compute_rb_plus(ArrayView<const ColorTargetState>(nine, 9), false, &s));
  CHECK(cb_disable_dual_quad(true, false, false) && cb_disable_dual_quad(false, false, true) && !cb_disable_dual_quad(false, false, false));

  uint32_t words[64] = {};
  AmdCorePm4Writer w(ArrayView<uint32_t>(words, 64), CpGeneration::kGfx10);
  emit_rb_plus(w, s);
  CHECK(w.ok());
  CHECK_EQ(w.written(), 2 + 12);
  std::vector<navi2xtest::Packet> packets;
  CHECK(navi2xtest::split_packets(words, w.written(), &packets));
  std::map<uint32_t, uint32_t> regs;
  CHECK_EQ(navi2xtest::replay_registers(packets, &regs), 12);
  CHECK_EQ(regs[pipe::kSxPsDownconvertControl.offset], 0xFF);
  CHECK_EQ(regs[pipe::kSxPsDownconvert.offset], s.sx_ps_downconvert);
  CHECK_EQ(regs[pipe::kSxBlendOptControl.offset], s.sx_blend_opt_control);
  CHECK_EQ(regs[pipe::kSxMrt7BlendOpt.offset], s.sx_mrt_blend_opt[7]);
  // No room: refused, nothing past the end.
  uint32_t small[8] = {};
  AmdCorePm4Writer tight(ArrayView<uint32_t>(small, 8), CpGeneration::kGfx10);
  emit_rb_plus(tight, s);
  CHECK(!tight.ok());
}

void test_cache_control() {
  CacheControlRequest r;
  r.render_backends = 16;
  uint32_t cb = cb_rmi_gl2_cache_control(r);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_ColorWrPolicy.take(cb), en::WritePolicy::kCacheStream);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_ColorRdPolicy.take(cb), en::ReadPolicy::kCacheNoa);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_DccWrPolicy.take(cb), en::WritePolicy::kCacheStream);
  r.render_backends = 4;   // few RBs: metadata stays in L2
  cb = cb_rmi_gl2_cache_control(r);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_DccWrPolicy.take(cb), en::WritePolicy::kCacheLruWr);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_CmaskRdPolicy.take(cb), en::ReadPolicy::kCacheLruRd);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_ColorWrPolicy.take(cb), en::WritePolicy::kCacheStream);
  r.keep_in_gl2 = true;
  r.color_mall_bypass = true;
  r.color_big_page = true;
  cb = cb_rmi_gl2_cache_control(r);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_ColorWrPolicy.take(cb), en::WritePolicy::kCacheLruWr);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_ColorL3Bypass.take(cb), 1);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_ColorBigPage.take(cb), 1);
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_FmaskBigPage.take(cb), 0);
  CacheControlRequest d;
  d.z_mall_bypass = true;
  const uint32_t db = db_rmi_l2_cache_control(d);
  CHECK_EQ(pipe::kDbRmiL2CacheControl_ZWrPolicy.take(db), en::WritePolicy::kCacheStream);
  CHECK_EQ(pipe::kDbRmiL2CacheControl_HtileRdPolicy.take(db), en::ReadPolicy::kCacheNoa);
  CHECK_EQ(pipe::kDbRmiL2CacheControl_ZNoalloc.take(db), 1);
  CHECK_EQ(llc_noalloc(true, false), 2);
  CHECK_EQ(llc_noalloc(false, true), 1);
  CHECK(big_page_allowed(true, 4) && !big_page_allowed(true, 3) && !big_page_allowed(false, 9));
}

void test_shader_limits() {
  CHECK_EQ(*vgpr_allocation(1, false), 8);
  CHECK_EQ(*vgpr_allocation(17, true), 32);
  CHECK(!vgpr_allocation(0, false));
  CHECK(!vgpr_allocation(257, false));
  CHECK_EQ(*rsrc1_vgprs(256, false), 63);   // 256 / 4 - 1
  CHECK_EQ(*rsrc1_vgprs(256, true), 31);    // 256 / 8 - 1
  CHECK_EQ(*rsrc1_vgprs(9, true), 1);       // 16 / 8 - 1
  CHECK_EQ(*rsrc1_sgprs(108), 13);
  CHECK(!rsrc1_sgprs(109));
  CHECK(!rsrc1_sgprs(0));
}

void test_cu_masks_and_late_alloc() {
  CHECK_EQ(min_good_cus_per_sa(navi21_topology()), 10);
  CHECK_EQ(min_good_cus_per_sa(navi21_topology(true)), 8);
  GfxTopology none;
  CHECK_EQ(min_good_cus_per_sa(none), 0);
  const PsCuMasks m = ps_cu_masks(10);
  CHECK_EQ(m.rsrc3_cu_en, 0x3FF);
  CHECK_EQ(m.rsrc4_cu_en, 0);
  const PsCuMasks wide = ps_cu_masks(20);
  CHECK_EQ(wide.rsrc3_cu_en, 0xFFFF);
  CHECK_EQ(wide.rsrc4_cu_en, 0xF);
  CHECK_EQ(pipe::kSpiShaderPgmRsrc3Ps_CuEn.take(spi_shader_pgm_rsrc3_ps(m)), 0x3FF);
  CHECK_EQ(pipe::kSpiShaderPgmRsrc3Ps_WaveLimit.take(spi_shader_pgm_rsrc3_ps(m)), kWaveLimitNone);

  LateAlloc la = late_alloc(10, false, false);
  CHECK_EQ(la.limit, 40);
  CHECK_EQ(la.gs_cu_en, 0xFFFD);
  CHECK_EQ(late_alloc(10, true, false).limit, 100);
  CHECK_EQ(late_alloc(20, true, false).limit, kLateAllocLimitMax);
  CHECK(!late_alloc(2, false, false).enabled());
  CHECK(!late_alloc(10, false, true).enabled());   // scratch: no late allocation
  CHECK_EQ(late_alloc(2, false, false).gs_cu_en, 0xFFFF);
  CHECK_EQ(pipe::kSpiShaderPgmRsrc4Gs_SpiShaderLateAllocGs.take(spi_shader_pgm_rsrc4_gs(la)), 40);
  CHECK_EQ(pipe::kSpiShaderPgmRsrc3Gs_CuEn.take(spi_shader_pgm_rsrc3_gs(la)), 0xFFFD);

  const ChipInfo& chip = *chip_info(Chip::kNavi21);
  const uint32_t base = chip.pc_lines / 4;
  uint32_t pc = ge_pc_alloc(chip, la, false, 0);
  CHECK_EQ(pipe::kGePcAlloc_OversubEn.take(pc), 1);
  CHECK_EQ(pipe::kGePcAlloc_NumPcLines.take(pc), base - 1);
  CHECK_EQ(pipe::kGePcAlloc_NumPcLines.take(ge_pc_alloc(chip, la, true, 2)), base * 2 - 1);
  CHECK_EQ(pipe::kGePcAlloc_NumPcLines.take(ge_pc_alloc(chip, la, true, 4)), base * 3 - 1);
  CHECK_EQ(pipe::kGePcAlloc_NumPcLines.take(ge_pc_alloc(chip, la, true, 9)), base * 4 - 1);
  CHECK_EQ(ge_pc_alloc(chip, LateAlloc{}, false, 0), 0);
}

void test_offchip() {
  const Optional<OffchipParam> p = vgt_hs_offchip_param(navi21_topology(), 1);
  CHECK(p);
  // min(4 x 10 x 2, 128) = 80 per SE, x 4 SE = 320.
  CHECK_EQ(p->work_groups, 320);
  CHECK_EQ(pipe::kVgtHsOffchipParam_OffchipBuffering.take(p->value), 319);
  CHECK_EQ(pipe::kVgtHsOffchipParam_OffchipGranularity.take(p->value), 1);
  GfxTopology big = navi21_topology();
  for (uint32_t i = 0; i < 8; ++i) big.active_wgp[i] = 0xFF;   // 16 CUs per SA: clamped to 128 per SE
  CHECK_EQ(vgt_hs_offchip_param(big, 0)->work_groups, 512);
  CHECK(!vgt_hs_offchip_param(navi21_topology(), 4));
  CHECK(!vgt_hs_offchip_param(GfxTopology{}, 0));
  CHECK(ngg_transition_needs_vgt_flush(Chip::kNavi21, true, false));
  CHECK(!ngg_transition_needs_vgt_flush(Chip::kNavi21, true, true));
  CHECK(!ngg_transition_needs_vgt_flush(Chip::kNavi22, false, true));
}

void test_stages() {
  StageConfig c;
  c.ngg = true;
  c.ngg_passthrough = true;
  const Optional<uint32_t> v = vgt_shader_stages_en(Chip::kNavi21, c);
  CHECK(v);
  CHECK_EQ(pipe::kVgtShaderStagesEn_PrimgenEn.take(*v), 1);
  CHECK_EQ(pipe::kVgtShaderStagesEn_PrimgenPassthruEn.take(*v), 1);
  CHECK_EQ(pipe::kVgtShaderStagesEn_PrimgenPassthruNoMsg.take(*v), ngg_passthrough_no_msg(Chip::kNavi21) ? 1 : 0);
  // Passthrough with a geometry shader, and a legacy wave32 GS: refused.
  StageConfig bad = c;
  bad.geometry_shader = true;
  CHECK(!vgt_shader_stages_en(Chip::kNavi21, bad));
  StageConfig legacy;
  legacy.ngg = false;
  legacy.geometry_shader = true;
  legacy.gs_wave32 = true;
  CHECK(!vgt_shader_stages_en(Chip::kNavi22, legacy));
  legacy.gs_wave32 = false;
  const Optional<uint32_t> l = vgt_shader_stages_en(Chip::kNavi22, legacy);
  CHECK(l);
  CHECK_EQ(pipe::kVgtShaderStagesEn_PrimgenEn.take(*l), 0);
  CHECK_EQ(pipe::kPaClNggCntl_VertexReuseDepth.take(pa_cl_ngg_cntl(false)), kNggVertexReuseDepth);
  CHECK_EQ(pipe::kPaClNggCntl_IndexBufEdgeFlagEna.take(pa_cl_ngg_cntl(true)), 1);
  const uint32_t ge = ge_cntl_ngg(128, 128, true);
  CHECK_EQ(pipe::kGeCntl_PrimGrpSize.take(ge), 128);
  CHECK_EQ(pipe::kGeCntl_VertGrpSize.take(ge), 128);
  CHECK_EQ(pipe::kGeCntl_BreakWaveAtEoi.take(ge), 1);
}

void test_ngg_subgroup() {
  NggSubgroupInput in;
  in.output_vertex_bytes = 16;
  const Optional<NggSubgroup> s = ngg_subgroup(in);
  CHECK(s);
  CHECK(s->max_es_vertices >= kNggMinEsVertices && s->max_es_vertices <= kNggSubgroupLanes);
  CHECK(s->max_gs_primitives >= 1 && s->max_gs_primitives <= kNggSubgroupLanes);
  CHECK(s->lds_dwords <= kNggLdsDwords);
  const NggRegisters r = ngg_registers(*s, in, false);
  CHECK_EQ(pipe::kGeMaxOutputPerSubgroup_MaxVertsPerSubgroup.take(r.ge_max_output_per_subgroup), s->max_out_vertices);
  CHECK_EQ(pipe::kGeNggSubgrpCntl_PrimAmpFactor.take(r.ge_ngg_subgrp_cntl), s->prim_amp_factor);
  // A geometry shader that amplifies: the subgroup fits the LDS and the output limit.
  NggSubgroupInput gs;
  gs.geometry_shader = true;
  gs.gs_max_out_vertices = 16;
  gs.gs_invocations = 2;
  gs.esgs_vertex_stride_bytes = 64;
  gs.output_vertex_bytes = 64;
  const Optional<NggSubgroup> g = ngg_subgroup(gs);
  CHECK(g);
  CHECK(g->max_out_vertices <= kNggSubgroupLanes);
  CHECK(g->lds_dwords <= kNggLdsDwords);
  // Refusals: no output vertices from a GS, a wave size that is not 32 or 64, scratch that fills the LDS.
  NggSubgroupInput bad = gs;
  bad.gs_max_out_vertices = 0;
  CHECK(!ngg_subgroup(bad));
  bad = in;
  bad.wave_size = 48;
  CHECK(!ngg_subgroup(bad));
  bad = in;
  bad.scratch_lds_dwords = kNggLdsDwords;
  CHECK(!ngg_subgroup(bad));
}

void test_preamble() {
  const GfxTopology t = navi21_topology(true);
  PreambleInput in;
  in.chip = chip_info(Chip::kNavi21);
  in.topology = &t;
  in.shader_region = 0x0000AB0000000000ull;
  in.border_color_table = 0x0000123456789A00ull;
  PreambleEntry entries[kPreambleEntries];
  CHECK_EQ(preamble_registers(in, ArrayView<PreambleEntry>(entries, kPreambleEntries)), kPreambleEntries);
  uint32_t words[512] = {};
  AmdCorePm4Writer w(ArrayView<uint32_t>(words, 512), CpGeneration::kGfx10);
  CHECK(emit_preamble(w, in));
  std::vector<navi2xtest::Packet> packets;
  CHECK(navi2xtest::split_packets(words, w.written(), &packets));
  std::map<uint32_t, uint32_t> regs;
  CHECK_EQ(navi2xtest::replay_registers(packets, &regs), kPreambleEntries);
  CHECK_EQ(regs.size(), kPreambleEntries);   // every register once
  CHECK_EQ(regs[pipe::kTaBcBaseAddr.offset], 0x123456789Aull & 0xFFFFFFFF);
  CHECK_EQ(pipe::kTaBcBaseAddrHi_Address.take(regs[pipe::kTaBcBaseAddrHi.offset]), 0x12);
  CHECK_EQ(regs[pipe::kTaCsBcBaseAddr.offset], regs[pipe::kTaBcBaseAddr.offset]);
  CHECK_EQ(pipe::kComputePgmHi_Data.take(regs[pipe::kComputePgmHi.offset]), 0xAB);
  CHECK_EQ(pipe::kSpiShaderPgmHiEs_MemBase.take(regs[pipe::kSpiShaderPgmHiEs.offset]), 0xAB);
  CHECK_EQ(pipe::kSpiShaderPgmRsrc3Ps_CuEn.take(regs[pipe::kSpiShaderPgmRsrc3Ps.offset]), 0xFF);   // 8 CUs in the weakest SA
  CHECK_EQ(regs[pipe::kVgtHosMaxTessLevel.offset], kHosMaxTessLevel);
  CHECK_EQ(regs[pipe::kSxPsDownconvertControl.offset], 0xFF);
  CHECK_EQ(pipe::kVgtDrawPayloadCntl_EnVrsRate.take(regs[pipe::kVgtDrawPayloadCntl.offset]), 1);
  CHECK_EQ(regs[pipe::kGeMaxVtxIndx.offset], 0xFFFFFFFF);
  CHECK_EQ(pipe::kDbDfsmControl_PunchoutMode.take(regs[pipe::kDbDfsmControl.offset]), en::DbDfsmControlPunchoutMode::kForceOff);
  CHECK_EQ(pipe::kPaScBinnerCntl1_MaxAllocCount.take(regs[pipe::kPaScBinnerCntl1.offset]), in.chip->pc_lines / 3 - 1);
  CHECK_EQ(pipe::kPaScBinnerCntl1_MaxPrimPerBatch.take(regs[pipe::kPaScBinnerCntl1.offset]), kPreambleMaxPrimPerBatch);
  // The RB count came from the topology (16 > 4: CMASK streams).
  CHECK_EQ(pipe::kCbRmiGl2CacheControl_CmaskWrPolicy.take(regs[pipe::kCbRmiGl2CacheControl.offset]), en::WritePolicy::kCacheStream);

  // Refusals.
  PreambleInput bad = in;
  bad.border_color_table = 0x1080;   // not 256-byte aligned
  CHECK_EQ(preamble_registers(bad, ArrayView<PreambleEntry>(entries, kPreambleEntries)), 0);
  bad = in;
  bad.shader_region = 1ull << 48;
  CHECK_EQ(preamble_registers(bad, ArrayView<PreambleEntry>(entries, kPreambleEntries)), 0);
  bad = in;
  bad.topology = nullptr;
  CHECK_EQ(preamble_registers(bad, ArrayView<PreambleEntry>(entries, kPreambleEntries)), 0);
  GfxTopology empty;
  bad = in;
  bad.topology = &empty;
  CHECK_EQ(preamble_registers(bad, ArrayView<PreambleEntry>(entries, kPreambleEntries)), 0);
  CHECK_EQ(preamble_registers(in, ArrayView<PreambleEntry>(entries, kPreambleEntries - 1)), 0);   // too small
  uint32_t few[40] = {};
  AmdCorePm4Writer tight(ArrayView<uint32_t>(few, 40), CpGeneration::kGfx10);
  CHECK(!emit_preamble(tight, in));
  AmdCorePm4Writer refused(ArrayView<uint32_t>(words, 512), CpGeneration::kGfx10);
  CHECK(!emit_preamble(refused, bad));
}

}  // namespace

int main() {
  test_downconversion();
  test_blend_opt();
  test_compute_rb_plus_and_emit();
  test_cache_control();
  test_shader_limits();
  test_cu_masks_and_late_alloc();
  test_offchip();
  test_stages();
  test_ngg_subgroup();
  test_preamble();
  if (g_failed) {
    printf("AmdNavi2xRenderStateTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdNavi2xRenderStateTest: all passed\n");
  return 0;
}
