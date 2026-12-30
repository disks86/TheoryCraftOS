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

// Host test of the GFX11 draw state (AmdNavi3xGdState): the 11.4 subgroup sizing, the 11.2 late allocation, the primitive shader's
// registers for both shader ABIs (stage enable bits, program address, resource fields, subgroup, outputs), the pixel stage and its
// input links, the 11.14 rasteriser, depth-stencil, blend with the RB+ registers, the viewport with its quantisation, screen offset,
// guard band and scissor (compared with the formulas computed here in host floats), the 11.9 draw packets, and every refusal.
#include <math.h>
#include <stdio.h>
#include <map>
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGdState.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRenderRegisters.hpp"

using namespace hardware::amd_navi3x;
namespace r = hardware::amd_navi3x::reg::render;
namespace en = r::enums;
using state::RegList;
using state::RegWrite;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

uint32_t fb(float f) { return __builtin_bit_cast(uint32_t, f); }
float bf(uint32_t u) { return __builtin_bit_cast(float, u); }

struct List {
  RegWrite storage[128];
  RegList list{ArrayView<RegWrite>(storage, 128)};
  std::map<uint32_t, uint32_t> map() const {
    std::map<uint32_t, uint32_t> m;
    for (const RegWrite& w : list.writes()) m[static_cast<uint32_t>(w.space) << 24 | w.index] = w.value;
    return m;
  }
  template <class R> bool has() const { return map().count(static_cast<uint32_t>(R::kSpace) << 24 | R::kIndex) != 0; }
  template <class R> uint32_t get() const {
    const auto m = map();
    const auto it = m.find(static_cast<uint32_t>(R::kSpace) << 24 | R::kIndex);
    return it == m.end() ? 0xDEADBEEFu : it->second;
  }
  uint32_t at(hardware::amd_core::pm4::RegisterSpace space, uint32_t index) const {
    const auto m = map();
    const auto it = m.find(static_cast<uint32_t>(space) << 24 | index);
    return it == m.end() ? 0xDEADBEEFu : it->second;
  }
};

void test_subgroup() {
  // 11.4 without a geometry shader and without LDS: 256 vertices, 256 primitives, 256 output vertices for every topology.
  for (uint32_t vpp = 1; vpp <= 3; ++vpp) {
    const Optional<gd::NggSubgroup> s = gd::ngg_subgroup(vpp, 32, 0);
    CHECK(s && s->es_verts == 256 && s->gs_prims == 256 && s->max_out_verts == 256 && s->lds_bytes == 0);
  }
  // An LDS budget: 16K dwords / 100 dwords = 163 vertices; the round-up to 192 is clamped back to 163 (step 7 ends there).
  const Optional<gd::NggSubgroup> lds = gd::ngg_subgroup(3, 32, 100);
  CHECK(lds && lds->es_verts == 163 && lds->gs_prims == 163 && lds->max_out_verts == 163);
  CHECK(lds && lds->lds_bytes == lds->es_verts * 100 * 4);
  const Optional<gd::NggSubgroup> wave64 = gd::ngg_subgroup(3, 64, 64);   // 256 vertices of 64 dwords fit 16K exactly
  CHECK(wave64 && wave64->es_verts == 256 && wave64->gs_prims == 256);
  // Refusals.
  CHECK(!gd::ngg_subgroup(0, 32, 0) && !gd::ngg_subgroup(4, 32, 0) && !gd::ngg_subgroup(3, 16, 0) && !gd::ngg_subgroup(3, 32, 16385));
  CHECK(!gd::ngg_subgroup(3, 32, 16384));   // the 25 vertices the hardware needs do not fit the LDS
}

void test_late_alloc() {
  const gd::LateAlloc none = gd::late_alloc(2, false, gd::kPcLines);
  CHECK(none.waves == 0 && none.ge_pc_alloc == 0);
  const gd::LateAlloc scratch = gd::late_alloc(10, true, gd::kPcLines);
  CHECK(scratch.waves == 0 && scratch.ge_pc_alloc == 0);
  const gd::LateAlloc five = gd::late_alloc(5, false, gd::kPcLines);
  CHECK(five.waves == 20 && five.ge_pc_alloc == (1u | (255u << 1)));   // OVERSUB_EN, NUM_PC_LINES = 1024 / 4 - 1
  CHECK(gd::late_alloc(20, false, gd::kPcLines).waves == 64);          // the NGG cap
}

gd::VertexStage vertex_stage(gd::VsAbi abi) {
  gd::VertexStage v;
  v.abi = abi;
  v.code_address = 0x0000123456789A00ull;
  v.vgprs = 17;
  v.sgprs = 20;
  v.user_sgprs = abi == gd::VsAbi::kRdna3 ? gd::kRdna3VsUserSgprs : gd::kTgsiVsUserSgprs;
  v.vgpr_comp_cnt = abi == gd::VsAbi::kRdna3 ? 0 : 1;
  v.param_exports = 2;
  v.late = gd::late_alloc(5, false, gd::kPcLines);
  return v;
}

void test_vertex_stage() {
  using St = r::VgtShaderStagesEn;
  {
    List l;
    CHECK(gd::vertex_stage_registers(vertex_stage(gd::VsAbi::kRdna3), l.list));
    const uint32_t stages = l.get<St>();
    CHECK(St::kEsEn.take(stages) == en::VgtStagesEsEn::kEsStageReal && St::kPrimgenEn.take(stages) == 1 &&
          St::kMaxPrimgrpInWave.take(stages) == 2 && St::kGsW32En.take(stages) == 1 && St::kPrimgenPassthruEn.take(stages) == 1 &&
          St::kPrimgenPassthruNoMsg.take(stages) == 1);
    CHECK(l.get<r::SpiShaderPgmLoEs>() == 0x3456789Au && r::SpiShaderPgmHiEs::kMemBase.take(l.get<r::SpiShaderPgmHiEs>()) == 0x12);
    const uint32_t rsrc1 = l.get<r::SpiShaderPgmRsrc1Gs>();
    CHECK(r::SpiShaderPgmRsrc1Gs::kVgprs.take(rsrc1) == 2 && r::SpiShaderPgmRsrc1Gs::kSgprs.take(rsrc1) == 2 &&
          r::SpiShaderPgmRsrc1Gs::kFloatMode.take(rsrc1) == 0xC0);
    const uint32_t rsrc2 = l.get<r::SpiShaderPgmRsrc2Gs>();
    CHECK(r::SpiShaderPgmRsrc2Gs::kUserSgpr.take(rsrc2) == 6 && r::SpiShaderPgmRsrc2Gs::kEsVgprCompCnt.take(rsrc2) == 0 &&
          r::SpiShaderPgmRsrc2Gs::kLdsSize.take(rsrc2) == 0);
    CHECK(r::SpiShaderPgmRsrc4Gs::kSpiShaderLateAllocGs.take(l.get<r::SpiShaderPgmRsrc4Gs>()) == 20);
    CHECK(l.get<r::GePcAlloc>() == (1u | (255u << 1)));
    const uint32_t ge = l.get<r::GeCntl>();
    CHECK(r::GeCntl::kPrimsPerSubgrp.take(ge) == 256 && r::GeCntl::kVertsPerSubgrp.take(ge) == 256 &&
          r::GeCntl::kPrimGrpSize.take(ge) == 256);
    CHECK(l.get<r::GeMaxOutputPerSubgroup>() == 256 && l.get<r::GeNggSubgrpCntl>() == 1 && l.get<r::VgtGsMaxVertOut>() == 1);
    CHECK(r::SpiVsOutConfig::kVsExportCount.take(l.get<r::SpiVsOutConfig>()) == 1 &&
          r::SpiVsOutConfig::kNoPcExport.take(l.get<r::SpiVsOutConfig>()) == 0);
    CHECK(l.get<r::SpiShaderPosFormat>() == en::SpiShaderFormat::kSpiShader4comp &&
          l.get<r::SpiShaderIdxFormat>() == en::SpiShaderFormat::kSpiShader1comp);
    CHECK(r::PaClNggCntl::kVertexReuseDepth.take(l.get<r::PaClNggCntl>()) == 30);
  }
  {
    // The unit's compiler's ABI: 8 user SGPRs, its VGPR count, the shader's own allocation request; no parameters: NO_PC_EXPORT.
    gd::VertexStage v = vertex_stage(gd::VsAbi::kTgsi);
    v.param_exports = 0;
    List l;
    CHECK(gd::vertex_stage_registers(v, l.list));
    CHECK(St::kPrimgenPassthruNoMsg.take(l.get<St>()) == 0);
    CHECK(r::SpiShaderPgmRsrc2Gs::kUserSgpr.take(l.get<r::SpiShaderPgmRsrc2Gs>()) == 8 &&
          r::SpiShaderPgmRsrc2Gs::kEsVgprCompCnt.take(l.get<r::SpiShaderPgmRsrc2Gs>()) == 1);
    CHECK(l.get<r::SpiVsOutConfig>() == r::SpiVsOutConfig::kNoPcExport.place(1));
  }
  // Refusals: alignment, high address, register counts, user SGPRs not of the ABI, a VGPR count for the RDNA 3 ABI, parameters.
  const auto refused = [](auto change) {
    gd::VertexStage v = vertex_stage(gd::VsAbi::kRdna3);
    change(v);
    List l;
    return !gd::vertex_stage_registers(v, l.list);
  };
  CHECK(refused([](gd::VertexStage& v) { v.code_address += 4; }));
  CHECK(refused([](gd::VertexStage& v) { v.code_address = 1ull << 48; }));
  CHECK(refused([](gd::VertexStage& v) { v.vgprs = 0; }) && refused([](gd::VertexStage& v) { v.vgprs = 513; }));
  CHECK(refused([](gd::VertexStage& v) { v.sgprs = 129; }) && refused([](gd::VertexStage& v) { v.user_sgprs = 8; }));
  CHECK(refused([](gd::VertexStage& v) { v.vgpr_comp_cnt = 1; }) && refused([](gd::VertexStage& v) { v.param_exports = 33; }));
  CHECK(refused([](gd::VertexStage& v) { v.vertices_per_prim = 4; }) && refused([](gd::VertexStage& v) { v.late.waves = 128; }));
  {
    RegWrite small[4];
    RegList l(ArrayView<RegWrite>(small, 4));   // too short a list: refused
    CHECK(!gd::vertex_stage_registers(vertex_stage(gd::VsAbi::kRdna3), l));
  }
}

void test_pixel_stage() {
  const gd::PixelInput inputs[2] = {{3, false}, {gd::kUnlinked, true}};
  gd::PixelStage p;
  p.code_address = 0x0000004000001000ull;
  p.vgprs = 8;
  p.sgprs = 9;
  p.user_sgprs = gd::kPsUserSgprs;
  p.input_ena = 2;   // PERSP_CENTER
  p.inputs = ArrayView<const gd::PixelInput>(inputs, 2);
  p.col_format = en::SpiShaderExFormat::kSpiShaderFp16Abgr;
  p.color_mask = 0xF;
  List l;
  CHECK(gd::pixel_stage_registers(p, l.list));
  CHECK(l.get<r::SpiShaderPgmLoPs>() == 0x40000010u && l.get<r::SpiShaderPgmHiPs>() == 0);
  CHECK(r::SpiShaderPgmRsrc1Ps::kVgprs.take(l.get<r::SpiShaderPgmRsrc1Ps>()) == 0 &&
        r::SpiShaderPgmRsrc1Ps::kSgprs.take(l.get<r::SpiShaderPgmRsrc1Ps>()) == 1);
  CHECK(r::SpiShaderPgmRsrc2Ps::kUserSgpr.take(l.get<r::SpiShaderPgmRsrc2Ps>()) == 4);
  CHECK(l.get<r::SpiPsInputEna>() == 2 && l.get<r::SpiPsInputAddr>() == 2);
  CHECK(l.get<r::SpiPsInControl>() == (2u | 1u << 15));
  CHECK(l.at(r::SpiPsInputCntl0::kSpace, r::SpiPsInputCntl0::kIndex) == 3);
  CHECK(l.at(r::SpiPsInputCntl0::kSpace, r::SpiPsInputCntl0::kIndex + 1) ==
        (r::SpiPsInputCntl0::kOffsetField.place(gd::kUnlinked) | r::SpiPsInputCntl0::kFlatShade.place(1)));
  CHECK(l.get<r::SpiShaderColFormat>() == 4 && l.get<r::SpiShaderZFormat>() == 0 && l.get<r::CbShaderMask>() == 0xF);
  const auto refused = [&](auto change) {
    gd::PixelStage q = p;
    change(q);
    List o;
    return !gd::pixel_stage_registers(q, o.list);
  };
  CHECK(refused([](gd::PixelStage& q) { q.code_address |= 0x80; }) && refused([](gd::PixelStage& q) { q.user_sgprs = 2; }));
  CHECK(refused([](gd::PixelStage& q) { q.input_ena = 0; }) && refused([](gd::PixelStage& q) { q.z_format = 16; }));
  const gd::PixelInput bad[1] = {{0x21, false}};
  CHECK(refused([&](gd::PixelStage& q) { q.inputs = ArrayView<const gd::PixelInput>(bad, 1); }));
}

void test_raster() {
  gd::Raster ra;
  ra.cull = gd::Cull::kBack;
  ra.front_clockwise = true;
  ra.provoking_last = true;
  ra.line_width = fb(2.0f);
  ra.point_size = fb(3.0f);
  List l;
  CHECK(gd::raster_registers(ra, l.list));
  using M = r::PaSuScModeCntl;
  const uint32_t mode = l.get<M>();
  CHECK(M::kCullBack.take(mode) == 1 && M::kCullFront.take(mode) == 0 && M::kFace.take(mode) == 1 && M::kProvokingVtxLast.take(mode) == 1);
  const uint32_t clip = l.get<r::PaClClipCntl>();
  CHECK(r::PaClClipCntl::kDxClipSpaceDef.take(clip) == 1 && r::PaClClipCntl::kZclipNearDisable.take(clip) == 0);
  CHECK(l.get<r::PaSuPointSize>() == (24u | 24u << 16));        // 3.0 / 2 in 12.4
  CHECK(r::PaSuLineCntl::kWidth.take(l.get<r::PaSuLineCntl>()) == 16);   // 2.0 / 2 in 12.4
  CHECK(l.get<r::PaScModeCntl0>() == (r::PaScModeCntl0::kVportScissorEnable.place(1) | r::PaScModeCntl0::kAlternateRbsPerTile.place(1)));
  CHECK(l.get<r::PaScEdgerule>() != 0xDEADBEEFu && l.get<r::PaClVteCntl>() != 0xDEADBEEFu);
  ra.depth_clip = false;
  List off;
  CHECK(gd::raster_registers(ra, off.list) && r::PaClClipCntl::kZclipFarDisable.take(off.get<r::PaClClipCntl>()) == 1);
  ra.line_width = 0x7F800000u;   // infinity
  List inf;
  CHECK(!gd::raster_registers(ra, inf.list));
}

void test_depth_stencil() {
  gd::DepthStencil ds;
  ds.depth_test = ds.depth_write = true;
  ds.depth_func = en::CompareFrag::kFragLess;
  ds.stencil = true;
  ds.front.func = en::CompareFrag::kFragEqual;
  ds.front.fail = en::StencilOp::kStencilZero;
  ds.front.depth_fail = en::StencilOp::kStencilKeep;
  ds.front.pass = en::StencilOp::kStencilReplaceTest;
  ds.front.reference = 0x5A;
  ds.front.test_mask = 0x0F;
  ds.front.write_mask = 0xF0;
  List l;
  CHECK(gd::depth_stencil_registers(ds, l.list));
  using D = r::DbDepthControl;
  const uint32_t dc = l.get<D>();
  CHECK(D::kZEnable.take(dc) == 1 && D::kZWriteEnable.take(dc) == 1 && D::kZfunc.take(dc) == en::CompareFrag::kFragLess &&
        D::kStencilEnable.take(dc) == 1 && D::kStencilfunc.take(dc) == en::CompareFrag::kFragEqual &&
        D::kStencilfuncBf.take(dc) == en::CompareFrag::kFragEqual && D::kBackfaceEnable.take(dc) == 0);
  using S = r::DbStencilControl;
  const uint32_t sc = l.get<S>();
  CHECK(S::kStencilfail.take(sc) == en::StencilOp::kStencilZero && S::kStencilzpass.take(sc) == en::StencilOp::kStencilReplaceTest &&
        S::kStencilzpassBf.take(sc) == en::StencilOp::kStencilReplaceTest);
  using RM = r::DbStencilrefmask;
  CHECK(l.get<RM>() == (RM::kStenciltestval.place(0x5A) | RM::kStencilmask.place(0x0F) | RM::kStencilwritemask.place(0xF0) | RM::kStencilopval.place(1)));
  CHECK(l.get<r::DbStencilrefmaskBf>() == l.get<RM>());
  // Stencil off: the stencil fields are zero (KEEP), the depth test alone.
  ds.stencil = false;
  List off;
  CHECK(gd::depth_stencil_registers(ds, off.list) && D::kStencilEnable.take(off.get<D>()) == 0 && off.get<S>() == 0);
  ds.depth_func = 8;
  List bad;
  CHECK(!gd::depth_stencil_registers(ds, bad.list));
  ds.depth_func = 1;
  ds.stencil = true;
  ds.front.pass = 16;
  CHECK(!gd::depth_stencil_registers(ds, bad.list));
}

void test_blend() {
  gd::Blend b;
  b.enable = true;
  b.color_src = en::BlendOp::kBlendSrcAlpha;
  b.color_dst = en::BlendOp::kBlendOneMinusSrcAlpha;
  b.alpha_src = en::BlendOp::kBlendOne;
  b.alpha_dst = en::BlendOp::kBlendZero;
  b.constant[0] = fb(0.25f);
  List l;
  CHECK(gd::blend_registers(b, l.list));
  using B = r::CbBlend0Control;
  const uint32_t bc = l.get<B>();
  CHECK(B::kEnable.take(bc) == 1 && B::kColorSrcblend.take(bc) == en::BlendOp::kBlendSrcAlpha &&
        B::kColorDestblend.take(bc) == en::BlendOp::kBlendOneMinusSrcAlpha && B::kSeparateAlphaBlend.take(bc) == 1);
  CHECK(l.get<r::CbBlendRed>() == fb(0.25f) && l.get<r::CbTargetMask>() == 0xF);
  CHECK(r::CbColorControl::kMode.take(l.get<r::CbColorControl>()) == en::CBMode::kCbNormal &&
        r::CbColorControl::kRop3.take(l.get<r::CbColorControl>()) == 0xCC);
  CHECK(l.get<r::SxBlendOptControl>() == (r::SxBlendOptControl::kMrt0ColorOptDisable.place(1) | r::SxBlendOptControl::kMrt0AlphaOptDisable.place(1)));
  CHECK(l.get<r::SxMrt0BlendOpt>() == 0 && l.get<r::SxPsDownconvert>() == en::SxDownconvertFormat::kSxRtExport8888);
  // Without blending: BLEND_DISABLED to the SX, CB blend off.
  b.enable = false;
  List off;
  CHECK(gd::blend_registers(b, off.list) && off.get<B>() == 0 && off.get<r::SxBlendOptControl>() == 0);
  CHECK(r::SxMrt0BlendOpt::kColorCombFcn.take(off.get<r::SxMrt0BlendOpt>()) == en::SxOptCombFcn::kOptCombBlendDisabled);
  // Nothing written: the colour block is off.
  b.target_written = false;
  List none;
  CHECK(gd::blend_registers(b, none.list) && none.get<r::CbTargetMask>() == 0 &&
        r::CbColorControl::kMode.take(none.get<r::CbColorControl>()) == en::CBMode::kCbDisable);
  b.color_func = 5;
  List bad;
  CHECK(!gd::blend_registers(b, bad.list));
  b.color_func = 0;
  b.write_mask = 0x10;
  CHECK(!gd::blend_registers(b, bad.list));
}

// The guard-band formula of 11.14 in host floats.
void guard(float lo, float hi, float offset, float range, float max_size, float* clip, float* discard) {
  const float t = (lo + hi) * 0.5f - offset;
  float s = (hi - lo) * 0.5f;
  if (s == 0) s = 0.5f;
  const float c = fmaxf(fminf((range - 1 + t) / s, (range - 1 - t) / s), 1.0f);
  *clip = c;
  *discard = fminf(1.0f + max_size / (2 * s), c);
}

void check_viewport(float x, float y, float w, float h, uint32_t quant, uint32_t range) {
  gd::Viewport v;
  v.x = fb(x);
  v.y = fb(y);
  v.width = fb(w);
  v.height = fb(h);
  v.scissor_width = v.scissor_height = 16384;
  List l;
  CHECK(gd::viewport_registers(v, l.list));
  CHECK(l.get<r::PaClVportXscale>() == fb(w * 0.5f) && l.get<r::PaClVportXoffset>() == fb(x + w * 0.5f));
  CHECK(l.get<r::PaClVportYscale>() == fb(h * 0.5f) && l.get<r::PaClVportYoffset>() == fb(y + h * 0.5f));
  CHECK(l.get<r::PaClVportZscale>() == fb(1.0f) && l.get<r::PaClVportZoffset>() == 0 && l.get<r::PaScVportZmax0>() == fb(1.0f));
  CHECK(r::PaSuVtxCntl::kQuantMode.take(l.get<r::PaSuVtxCntl>()) == quant && r::PaSuVtxCntl::kPixCenter.take(l.get<r::PaSuVtxCntl>()) == 1 &&
        r::PaSuVtxCntl::kRoundMode.take(l.get<r::PaSuVtxCntl>()) == 2);
  const float cx = x + w * 0.5f, cy = y + h * 0.5f;
  const int32_t ox = static_cast<int32_t>(fminf(fmaxf(floorf(cx), 0), 8176)) & ~15, oy = static_cast<int32_t>(fminf(fmaxf(floorf(cy), 0), 8176)) & ~15;
  const uint32_t off = l.get<r::PaSuHardwareScreenOffset>();
  CHECK(r::PaSuHardwareScreenOffset::kHwScreenOffsetX.take(off) == uint32_t(ox / 16) &&
        r::PaSuHardwareScreenOffset::kHwScreenOffsetY.take(off) == uint32_t(oy / 16));
  float clip_x, disc_x, clip_y, disc_y;
  guard(fminf(x, x + w), fmaxf(x, x + w), float(ox), float(range) / 2, 1.0f, &clip_x, &disc_x);
  guard(fminf(y, y + h), fmaxf(y, y + h), float(oy), float(range) / 2, 1.0f, &clip_y, &disc_y);
  const auto near = [](uint32_t got, float want) { return fabsf(bf(got) - want) <= want * 1e-6f; };
  CHECK(near(l.get<r::PaClGbHorzClipAdj>(), clip_x) && near(l.get<r::PaClGbHorzDiscAdj>(), disc_x));
  CHECK(near(l.get<r::PaClGbVertClipAdj>(), clip_y) && near(l.get<r::PaClGbVertDiscAdj>(), disc_y));
  CHECK(bf(l.get<r::PaClGbHorzClipAdj>()) >= 1.0f && bf(l.get<r::PaClGbHorzDiscAdj>()) <= bf(l.get<r::PaClGbHorzClipAdj>()));
}

void test_viewport() {
  check_viewport(0, 0, 800, 600, en::QuantMode::kX1212FixedPoint14096th, 4096);
  check_viewport(0, 0, 1920, 1080, en::QuantMode::kX1410FixedPoint11024th, 16384);
  check_viewport(0, 0, 7680, 4320, en::QuantMode::kX168FixedPoint1256th, 65536);
  check_viewport(100, 50, 640, -480, en::QuantMode::kX1212FixedPoint14096th, 4096);   // a flipped viewport
  // The scissor: the viewport rectangle and the API scissor intersected, WINDOW_OFFSET_DISABLE.
  gd::Viewport v;
  v.x = fb(10.5f);
  v.y = fb(-20.0f);
  v.width = fb(100.0f);
  v.height = fb(100.0f);
  v.scissor_x = 50;
  v.scissor_y = 0;
  v.scissor_width = 200;
  v.scissor_height = 30;
  List l;
  CHECK(gd::viewport_registers(v, l.list));
  using TL = r::PaScVportScissor0Tl;
  using BR = r::PaScVportScissor0Br;
  CHECK(l.get<TL>() == (TL::kTlX.place(50) | TL::kTlY.place(0) | TL::kWindowOffsetDisable.place(1)));
  CHECK(l.get<BR>() == (BR::kBrX.place(111) | BR::kBrY.place(30)));
  // An empty intersection draws nothing.
  v.scissor_x = 500;
  List empty;
  CHECK(gd::viewport_registers(v, empty.list) && empty.get<BR>() == 0 && empty.get<TL>() == TL::kWindowOffsetDisable.place(1));
  // Refusals: NaN and infinity.
  v.width = 0x7FC00000u;
  List bad;
  CHECK(!gd::viewport_registers(v, bad.list));
  v.width = fb(100.0f);
  v.min_depth = 0xFF800000u;
  CHECK(!gd::viewport_registers(v, bad.list));
}

void test_packets() {
  uint32_t words[64] = {};
  hardware::amd_core::AmdCorePm4Writer w(ArrayView<uint32_t>(words, 64), hardware::amd_core::CpGeneration::kGfx11);
  CHECK(gd::emit_primitive_type(w, en::VgtDiPrimType::kDiPtTrilist));
  // SET_UCONFIG_REG of VGT_PRIMITIVE_TYPE and VGT_GS_OUT_PRIM_TYPE (not consecutive: two packets).
  CHECK(((words[0] >> 8) & 0xFF) == 0x79 && words[1] == r::VgtPrimitiveType::kIndex && words[2] == en::VgtDiPrimType::kDiPtTrilist);
  CHECK(((words[3] >> 8) & 0xFF) == 0x79 && words[4] == r::VgtGsOutPrimType::kIndex && words[5] == en::VgtGsOutprimType::kTristrip);
  uint32_t at = w.written();
  CHECK(gd::emit_index_type(w, en::VgtIndexTypeMode::kVgtIndex32));
  CHECK(((words[at] >> 8) & 0xFF) == 0x7A && words[at + 1] == (r::VgtIndexType::kIndex | 2u << 28) && words[at + 2] == 1);
  at = w.written();
  CHECK(gd::emit_num_instances(w, 3) && ((words[at] >> 8) & 0xFF) == 0x2F && words[at + 1] == 3);
  at = w.written();
  CHECK(gd::emit_draw_index_auto(w, 36) && ((words[at] >> 8) & 0xFF) == 0x2D && words[at + 1] == 36 && words[at + 2] == 2);
  at = w.written();
  CHECK(gd::emit_draw_index_2(w, 100, 0x0000123400000010ull, 60));
  CHECK(((words[at] >> 8) & 0xFF) == 0x27 && words[at + 1] == 100 && words[at + 2] == 0x10 && words[at + 3] == 0x1234 && words[at + 4] == 60 &&
        words[at + 5] == 0);
  CHECK(w.ok());
  // Refusals leave the writer failed.
  uint32_t more[16] = {};
  hardware::amd_core::AmdCorePm4Writer a(ArrayView<uint32_t>(more, 16), hardware::amd_core::CpGeneration::kGfx11);
  CHECK(!gd::emit_primitive_type(a, 0x3F) && !a.ok());
  hardware::amd_core::AmdCorePm4Writer b(ArrayView<uint32_t>(more, 16), hardware::amd_core::CpGeneration::kGfx11);
  CHECK(!gd::emit_index_type(b, 3) && !b.ok());
  hardware::amd_core::AmdCorePm4Writer c(ArrayView<uint32_t>(more, 16), hardware::amd_core::CpGeneration::kGfx11);
  CHECK(!gd::emit_num_instances(c, 0));
  hardware::amd_core::AmdCorePm4Writer d(ArrayView<uint32_t>(more, 16), hardware::amd_core::CpGeneration::kGfx11);
  CHECK(!gd::emit_draw_index_2(d, 1, 0x11, 1));
  // A writer too short for the packet.
  uint32_t tiny[2] = {};
  hardware::amd_core::AmdCorePm4Writer e(ArrayView<uint32_t>(tiny, 2), hardware::amd_core::CpGeneration::kGfx11);
  CHECK(!gd::emit_draw_index_2(e, 1, 0x10, 1));
}

}  // namespace

int main() {
  test_subgroup();
  test_late_alloc();
  test_vertex_stage();
  test_pixel_stage();
  test_raster();
  test_depth_stencil();
  test_blend();
  test_viewport();
  test_packets();
  if (g_failed == 0) printf("AmdNavi3xGdStateTest: all passed\n");
  return g_failed == 0 ? 0 : 1;
}
