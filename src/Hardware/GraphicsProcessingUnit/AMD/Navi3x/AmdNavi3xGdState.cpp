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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xGdState.hpp"

#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AmdgpuCore/AmdCorePacketTables.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi3x/AmdNavi3xRenderRegisters.hpp"

namespace hardware::amd_navi3x::gd {

namespace {

namespace r = reg::render;
namespace en = reg::render::enums;
namespace sf = emulation::softfloat;
namespace pk = amd_core::packet::pm4_gfx10;
using state::RegList;

constexpr uint32_t kFloatOne = 0x3F800000u, kFloatHalf = 0x3F000000u;
// FLOAT_MODE of RSRC1 (GcnShaderIsa.md, the MODE register): round to nearest even for f32 and f16/f64 (bits 3:0 = 0), f32 denormals
// flushed (bits 5:4 = 0), f16/f64 denormals kept on input and output (bits 7:6 = 3).
constexpr uint32_t kFloatMode = 0xC0;

bool fits(driver::RegisterField f, uint32_t value) { return f.bits >= 32 || value < (uint32_t{1} << f.bits); }

// --- softfloat on F32 bit patterns ---------------------------------------------------------------------------------------------
uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
uint32_t f_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
uint32_t f_div(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::div(sf::Format::F32, a, b, env));
}
bool f_less(uint32_t a, uint32_t b) {
  sf::Env env;
  return sf::compare(sf::Format::F32, a, b, false, env) == sf::Order::Less;
}
uint32_t f_min(uint32_t a, uint32_t b) { return f_less(b, a) ? b : a; }
uint32_t f_max(uint32_t a, uint32_t b) { return f_less(a, b) ? b : a; }
uint32_t f_abs(uint32_t a) { return a & 0x7FFFFFFFu; }
bool f_finite(uint32_t a) { return (a & 0x7F800000u) != 0x7F800000u; }
uint32_t f_from_int(int64_t v) {
  sf::Env env;
  return static_cast<uint32_t>(sf::from_int(sf::Format::F32, v, env));
}
// floor / ceil to an integer, saturated to [lo, hi] (the value is finite).
int64_t f_round(uint32_t a, sf::Rounding mode, int64_t lo, int64_t hi) {
  sf::Env env;
  const uint32_t limit = 0x4F000000u;   // 2^31
  if (f_abs(a) >= limit) return (a >> 31) != 0 ? lo : hi;
  const uint64_t integral = sf::round_to_integral(sf::Format::F32, a, mode, false, env);
  const int64_t n = sf::to_int(sf::Format::F32, integral, 32, true, env);
  return n < lo ? lo : n > hi ? hi : n;
}
// A float in unsigned 12.4 fixed point after multiplying by `scale` (a float), saturated to 16 bits (NaN and negatives give 0).
uint32_t fixed_12_4(uint32_t value, uint32_t scale) {
  if (sf::is_nan(sf::Format::F32, value) || (value >> 31) != 0) return 0;
  const int64_t n = f_round(f_mul(value, scale), sf::Rounding::TowardZero, 0, 0xFFFF);
  return static_cast<uint32_t>(n);
}

}  // namespace

// ============================================================================================================================ 11.4

Optional<NggSubgroup> ngg_subgroup(uint32_t vpp, uint32_t wave_size, uint32_t lds_per_vertex) {
  if (vpp == 0 || vpp > 3 || (wave_size != 32 && wave_size != 64) || lds_per_vertex > kNggLdsDwords) [[unlikely]] return {};
  const uint32_t min_es = 24 - 1 + vpp;   // step 1 (the GFX10 hardware requirement, kept on GFX11)
  // Step 5 (step 6 has nothing to scale without primitive LDS): the clamps, applied in order.
  const auto clamp = [&](uint32_t& es, uint32_t& prims) {
    if (lds_per_vertex != 0) es = es < kNggLdsDwords / lds_per_vertex ? es : kNggLdsDwords / lds_per_vertex;
    es = es < prims * vpp ? es : prims * vpp;
    prims = prims < es ? prims : es;
    es = es > min_es ? es : min_es;
  };
  uint32_t es = kNggLanes, prims = kNggLanes;   // step 2
  clamp(es, prims);
  // Step 7: rounded up to whole waves and clamped again until nothing changes (a clamp may leave a count that is not a whole number
  // of waves: the hardware takes any count).
  for (uint32_t pass = 0; pass < 8; ++pass) {
    uint32_t e = (es + wave_size - 1) / wave_size * wave_size, p = (prims + wave_size - 1) / wave_size * wave_size;
    e = e < kNggLanes ? e : kNggLanes;
    p = p < kNggLanes ? p : kNggLanes;
    clamp(e, p);
    const bool same = e == es && p == prims;
    es = e;
    prims = p;
    if (same) break;
  }
  NggSubgroup out;
  out.es_verts = es;
  out.gs_prims = prims;
  out.max_out_verts = es;   // step 8 without a geometry shader
  if (out.max_out_verts > kNggLanes) [[unlikely]] return {};
  const uint32_t verts = es < prims * vpp ? es : prims * vpp;
  out.lds_bytes = verts * lds_per_vertex * 4;   // step 9 (no scratch, no primitive LDS)
  if (out.lds_bytes > kNggLdsDwords * 4) [[unlikely]] return {};   // the minimum vertices do not fit the budget
  return out;
}

// ============================================================================================================================ 11.2

LateAlloc late_alloc(uint32_t good_cus, bool scratch, uint32_t pc_lines) {
  LateAlloc out;
  if (good_cus <= 2 || scratch) return out;   // no late allocation, GE_PC_ALLOC off
  const uint32_t waves = good_cus * 4;
  out.waves = waves < 64 ? waves : 64;
  const uint32_t lines = pc_lines / 4;
  out.ge_pc_alloc = lines == 0 ? 0 : (r::GePcAlloc::kOversubEn.place(1) | r::GePcAlloc::kNumPcLines.place(lines - 1));
  return out;
}

// ============================================================================================================================ vertex stage

bool vertex_stage_registers(const VertexStage& s, RegList& out) {
  const bool rdna3 = s.abi == VsAbi::kRdna3;
  const uint32_t user = rdna3 ? kRdna3VsUserSgprs : kTgsiVsUserSgprs;
  if ((s.code_address & 0xFF) != 0 || (s.code_address >> 48) != 0 || s.vgprs == 0 || s.vgprs > 512 || s.sgprs == 0 || s.sgprs > 128 ||
      s.user_sgprs != user || s.vgpr_comp_cnt > 3 || (rdna3 && s.vgpr_comp_cnt != 0) || s.param_exports > 32 ||
      !fits(r::SpiShaderPgmRsrc4Gs::kSpiShaderLateAllocGs, s.late.waves)) [[unlikely]] {
    return false;
  }
  const Optional<NggSubgroup> sub = ngg_subgroup(s.vertices_per_prim, 32, 0);
  if (!sub) [[unlikely]] return false;
  using St = r::VgtShaderStagesEn;
  // 11.1: NGG without tessellation or a geometry shader, a passthrough primitive shader in wave32. The RDNA 3 compiler's code does not
  // send the allocation request (PRIMGEN_PASSTHRU_NO_MSG, GFX10.3 and later); the unit's compiler's code does.
  out.add<St>(St::kEsEn.place(en::VgtStagesEsEn::kEsStageReal) | St::kPrimgenEn.place(1) | St::kMaxPrimgrpInWave.place(2) |
              St::kGsW32En.place(1) | St::kPrimgenPassthruEn.place(1) | St::kPrimgenPassthruNoMsg.place(rdna3 ? 1 : 0));
  // 11.2: the program in the ES slot, the resources in the GS registers.
  out.add<r::SpiShaderPgmLoEs>(static_cast<uint32_t>(s.code_address >> 8));
  out.add<r::SpiShaderPgmHiEs>(r::SpiShaderPgmHiEs::kMemBase.place(static_cast<uint32_t>(s.code_address >> 40)));
  using R1 = r::SpiShaderPgmRsrc1Gs;
  out.add<R1>(R1::kVgprs.place((s.vgprs - 1) / 8) | R1::kSgprs.place((s.sgprs - 1) / 8) | R1::kFloatMode.place(kFloatMode) |
              R1::kDx10Clamp.place(1) | R1::kMemOrdered.place(1));
  using R2 = r::SpiShaderPgmRsrc2Gs;
  out.add<R2>(R2::kUserSgpr.place(user) | R2::kEsVgprCompCnt.place(s.vgpr_comp_cnt) | R2::kLdsSize.place((sub->lds_bytes + 511) / 512));
  out.add<r::SpiShaderPgmRsrc3Gs>(r::SpiShaderPgmRsrc3Gs::kCuEn.place(0xFFFF) | r::SpiShaderPgmRsrc3Gs::kWaveLimit.place(0x3F));
  out.add<r::SpiShaderPgmRsrc4Gs>(r::SpiShaderPgmRsrc4Gs::kCuEn.place(1) | r::SpiShaderPgmRsrc4Gs::kSpiShaderLateAllocGs.place(s.late.waves));
  out.add<r::GePcAlloc>(s.late.ge_pc_alloc);
  // 11.3 / 11.4: the subgroup.
  out.add<r::GeCntl>(r::GeCntl::kPrimsPerSubgrp.place(sub->gs_prims) | r::GeCntl::kVertsPerSubgrp.place(sub->es_verts) |
                     r::GeCntl::kPrimGrpSize.place(sub->gs_prims));
  out.add<r::GeMaxOutputPerSubgroup>(r::GeMaxOutputPerSubgroup::kMaxVertsPerSubgroup.place(sub->max_out_verts));
  out.add<r::GeNggSubgrpCntl>(r::GeNggSubgrpCntl::kPrimAmpFactor.place(1));
  out.add<r::VgtPrimitiveidEn>(0);
  out.add<r::VgtGsInstanceCnt>(r::VgtGsInstanceCnt::kCnt.place(1));
  out.add<r::VgtGsMaxVertOut>(r::VgtGsMaxVertOut::kMaxVertOut.place(1));
  out.add<r::VgtReuseOff>(0);
  // 11.3: the outputs.
  const uint32_t params = s.param_exports;
  out.add<r::SpiVsOutConfig>(r::SpiVsOutConfig::kVsExportCount.place(params > 0 ? params - 1 : 0) |
                             r::SpiVsOutConfig::kNoPcExport.place(params == 0 ? 1 : 0));
  out.add<r::SpiShaderIdxFormat>(r::SpiShaderIdxFormat::kIdx0ExportFormat.place(en::SpiShaderFormat::kSpiShader1comp));
  out.add<r::SpiShaderPosFormat>(r::SpiShaderPosFormat::kPos0ExportFormat.place(en::SpiShaderFormat::kSpiShader4comp));
  out.add<r::PaClVsOutCntl>(0);
  out.add<r::PaClNggCntl>(r::PaClNggCntl::kVertexReuseDepth.place(30));   // 11.3: 30 from GFX10.3 on
  return out.ok();
}

// ============================================================================================================================ pixel stage

bool pixel_stage_registers(const PixelStage& s, RegList& out) {
  if ((s.code_address & 0xFF) != 0 || (s.code_address >> 48) != 0 || s.vgprs == 0 || s.vgprs > 512 || s.sgprs == 0 || s.sgprs > 128 ||
      s.user_sgprs != kPsUserSgprs || (s.input_ena & 0x7Fu) == 0 || s.inputs.size() > kMaxPixelInputs || !fits(r::SpiShaderZFormat::kZExportFormat, s.z_format))
      [[unlikely]] {
    return false;
  }
  out.add<r::SpiShaderPgmLoPs>(static_cast<uint32_t>(s.code_address >> 8));
  out.add<r::SpiShaderPgmHiPs>(r::SpiShaderPgmHiPs::kMemBase.place(static_cast<uint32_t>(s.code_address >> 40)));
  using R1 = r::SpiShaderPgmRsrc1Ps;
  out.add<R1>(R1::kVgprs.place((s.vgprs - 1) / 8) | R1::kSgprs.place((s.sgprs - 1) / 8) | R1::kFloatMode.place(kFloatMode) |
              R1::kDx10Clamp.place(1) | R1::kMemOrdered.place(1));
  out.add<r::SpiShaderPgmRsrc2Ps>(r::SpiShaderPgmRsrc2Ps::kUserSgpr.place(kPsUserSgprs));
  out.add<r::SpiShaderPgmRsrc4Ps>(r::SpiShaderPgmRsrc4Ps::kCuEn.place(0xFFFF));
  out.add<r::SpiPsInputEna>(s.input_ena);
  out.add<r::SpiPsInputAddr>(s.input_ena);
  out.add<r::SpiPsInControl>(r::SpiPsInControl::kNumInterp.place(static_cast<uint32_t>(s.inputs.size())) | r::SpiPsInControl::kPsW32En.place(1));
  uint32_t n = 0;
  for (const PixelInput& in : s.inputs) {
    if (in.param > kUnlinked) [[unlikely]] return false;
    out.add(r::SpiPsInputCntl0::kSpace, r::SpiPsInputCntl0::kIndex + n,
            r::SpiPsInputCntl0::kOffsetField.place(in.param) | r::SpiPsInputCntl0::kFlatShade.place(in.flat ? 1 : 0));
    ++n;
  }
  out.add<r::SpiBarycCntl>(r::SpiBarycCntl::kFrontFaceAllBits.place(1));
  out.add<r::SpiInterpControl0>(0);
  out.add<r::SpiShaderColFormat>(s.col_format);
  out.add<r::SpiShaderZFormat>(s.z_format);
  out.add<r::CbShaderMask>(s.color_mask);
  return out.ok();
}

// ============================================================================================================================ rasteriser

bool raster_registers(const Raster& ra, RegList& out) {
  if (!f_finite(ra.line_width) || !f_finite(ra.point_size)) [[unlikely]] return false;
  using M = r::PaSuScModeCntl;
  out.add<M>(M::kCullFront.place(ra.cull == Cull::kFront) | M::kCullBack.place(ra.cull == Cull::kBack) | M::kFace.place(ra.front_clockwise) |
             M::kProvokingVtxLast.place(ra.provoking_last));
  using C = r::PaClClipCntl;
  out.add<C>(C::kDxClipSpaceDef.place(1) | C::kDxLinearAttrClipEna.place(1) | C::kZclipNearDisable.place(!ra.depth_clip) |
             C::kZclipFarDisable.place(!ra.depth_clip));
  using V = r::PaClVteCntl;
  out.add<V>(V::kVportXScaleEna.place(1) | V::kVportXOffsetEna.place(1) | V::kVportYScaleEna.place(1) | V::kVportYOffsetEna.place(1) |
             V::kVportZScaleEna.place(1) | V::kVportZOffsetEna.place(1) | V::kVtxW0Fmt.place(1));
  // Sizes in 12.4 of the half size: size x 8.
  const uint32_t eight = 0x41000000u;
  const uint32_t point = fixed_12_4(ra.point_size, eight);
  out.add<r::PaSuPointSize>(r::PaSuPointSize::kWidth.place(point) | r::PaSuPointSize::kHeight.place(point));
  out.add<r::PaSuPointMinmax>(r::PaSuPointMinmax::kMinSize.place(point) | r::PaSuPointMinmax::kMaxSize.place(point));
  out.add<r::PaSuLineCntl>(r::PaSuLineCntl::kWidth.place(fixed_12_4(ra.line_width, eight)));
  out.add<r::PaScLineCntl>(0);
  out.add<r::PaScModeCntl0>(r::PaScModeCntl0::kVportScissorEnable.place(1) | r::PaScModeCntl0::kAlternateRbsPerTile.place(1));
  // The top-left rule (Vulkan's).
  using E = r::PaScEdgerule;
  out.add<E>(E::kErTri.place(10) | E::kErPoint.place(6) | E::kErRect.place(10) | E::kErLineLr.place(0x19) | E::kErLineRl.place(0x25) |
             E::kErLineTb.place(10) | E::kErLineBt.place(10));
  return out.ok();
}

// ============================================================================================================================ depth, stencil

Optional<uint32_t> stencil_refmask(const StencilFace& f) {
  using S = r::DbStencilrefmask;
  return S::kStenciltestval.place(f.reference) | S::kStencilmask.place(f.test_mask) | S::kStencilwritemask.place(f.write_mask) |
         S::kStencilopval.place(1);
}

bool depth_stencil_registers(const DepthStencil& ds, RegList& out) {
  const StencilFace& back = ds.two_sided ? ds.back : ds.front;
  const auto ops_ok = [](const StencilFace& f) { return f.func <= 7 && f.fail <= 15 && f.depth_fail <= 15 && f.pass <= 15; };
  if (ds.depth_func > 7 || !ops_ok(ds.front) || !ops_ok(back)) [[unlikely]] return false;
  using D = r::DbDepthControl;
  out.add<D>(D::kZEnable.place(ds.depth_test) | D::kZWriteEnable.place(ds.depth_write) | D::kZfunc.place(ds.depth_func) |
             D::kStencilEnable.place(ds.stencil) | D::kStencilfunc.place(ds.stencil ? ds.front.func : 0) |
             D::kBackfaceEnable.place(ds.stencil && ds.two_sided) | D::kStencilfuncBf.place(ds.stencil ? back.func : 0));
  using S = r::DbStencilControl;
  const StencilFace keep{7, 0, 0, 0, 0, 0, 0};
  const StencilFace& f = ds.stencil ? ds.front : keep;
  const StencilFace& b = ds.stencil ? back : keep;
  out.add<S>(S::kStencilfail.place(f.fail) | S::kStencilzfail.place(f.depth_fail) | S::kStencilzpass.place(f.pass) |
             S::kStencilfailBf.place(b.fail) | S::kStencilzfailBf.place(b.depth_fail) | S::kStencilzpassBf.place(b.pass));
  out.add<r::DbStencilrefmask>(stencil_refmask(f).value_or(0));
  out.add<r::DbStencilrefmaskBf>(stencil_refmask(b).value_or(0));
  return out.ok();
}

// ============================================================================================================================ blend

bool blend_registers(const Blend& b, RegList& out) {
  if (b.write_mask > 0xF || b.color_src > 18 || b.color_dst > 18 || b.alpha_src > 18 || b.alpha_dst > 18 || b.color_func > 4 ||
      b.alpha_func > 4) [[unlikely]] {
    return false;
  }
  const uint32_t mask = b.target_written ? b.write_mask : 0;
  out.add<r::CbColorControl>(r::CbColorControl::kMode.place(mask != 0 ? en::CBMode::kCbNormal : en::CBMode::kCbDisable) |
                             r::CbColorControl::kRop3.place(0xCC));
  out.add<r::CbTargetMask>(r::CbTargetMask::kTarget0Enable.place(mask));
  using B = r::CbBlend0Control;
  const bool blending = b.enable && mask != 0;
  const bool separate = b.alpha_src != b.color_src || b.alpha_dst != b.color_dst || b.alpha_func != b.color_func;
  out.add<B>(blending ? (B::kColorSrcblend.place(b.color_src) | B::kColorDestblend.place(b.color_dst) | B::kColorCombFcn.place(b.color_func) |
                         B::kAlphaSrcblend.place(b.alpha_src) | B::kAlphaDestblend.place(b.alpha_dst) | B::kAlphaCombFcn.place(b.alpha_func) |
                         B::kSeparateAlphaBlend.place(separate) | B::kEnable.place(1))
                      : 0u);
  out.add<r::CbBlendRed>(b.constant[0]);
  out.add<r::CbBlendGreen>(b.constant[1]);
  out.add<r::CbBlendBlue>(b.constant[2]);
  out.add<r::CbBlendAlpha>(b.constant[3]);
  // RB+ (the SX of GFX10.3 and later): target 0 exports 8_8_8_8 with an 8-bit epsilon. Without blending the SX is told so
  // (BLEND_DISABLED); with blending its blend optimisation is turned off for target 0, which is always correct (status file, G-SX).
  out.add<r::SxPsDownconvert>(r::SxPsDownconvert::kMrt0.place(en::SxDownconvertFormat::kSxRtExport8888));
  out.add<r::SxBlendOptEpsilon>(r::SxBlendOptEpsilon::kMrt0Epsilon.place(en::SxBlendOptEpsilonMrt0Epsilon::k8bitFormat05));
  using X = r::SxBlendOptControl;
  out.add<X>(blending ? (X::kMrt0ColorOptDisable.place(1) | X::kMrt0AlphaOptDisable.place(1)) : 0u);
  using O = r::SxMrt0BlendOpt;
  out.add<O>(blending ? 0u
                      : (O::kColorCombFcn.place(en::SxOptCombFcn::kOptCombBlendDisabled) |
                         O::kAlphaCombFcn.place(en::SxOptCombFcn::kOptCombBlendDisabled)));
  return out.ok();
}

// ============================================================================================================================ viewport

bool viewport_registers(const Viewport& v, RegList& out) {
  const uint32_t in[] = {v.x, v.y, v.width, v.height, v.min_depth, v.max_depth, v.max_point_or_line};
  for (const uint32_t f : in) {
    if (!f_finite(f) || sf::is_nan(sf::Format::F32, f)) [[unlikely]] return false;
  }
  // 1: scale and translate, zero-to-one depth.
  const uint32_t xscale = f_mul(v.width, kFloatHalf), yscale = f_mul(v.height, kFloatHalf);
  const uint32_t cx = f_add(v.x, xscale), cy = f_add(v.y, yscale);
  out.add<r::PaClVportXscale>(xscale);
  out.add<r::PaClVportXoffset>(cx);
  out.add<r::PaClVportYscale>(yscale);
  out.add<r::PaClVportYoffset>(cy);
  out.add<r::PaClVportZscale>(f_sub(v.max_depth, v.min_depth));
  out.add<r::PaClVportZoffset>(v.min_depth);
  out.add<r::PaScVportZmin0>(f_min(v.min_depth, v.max_depth));
  out.add<r::PaScVportZmax0>(f_max(v.min_depth, v.max_depth));
  // The viewport rectangle (a negative height flips it).
  const uint32_t x1 = f_add(v.x, v.width), y1 = f_add(v.y, v.height);
  const uint32_t min_x = f_min(v.x, x1), max_x = f_max(v.x, x1), min_y = f_min(v.y, y1), max_y = f_max(v.y, y1);
  // 2: quantisation from the largest absolute coordinate.
  const uint32_t m = f_max(f_max(f_abs(min_x), f_abs(max_x)), f_max(f_abs(min_y), f_abs(max_y)));
  const uint32_t quant = !f_less(0x44800000u /* 1024 */, m) ? en::QuantMode::kX1212FixedPoint14096th
                         : !f_less(0x45800000u /* 4096 */, m) ? en::QuantMode::kX1410FixedPoint11024th
                                                               : en::QuantMode::kX168FixedPoint1256th;
  out.add<r::PaSuVtxCntl>(r::PaSuVtxCntl::kPixCenter.place(1) | r::PaSuVtxCntl::kRoundMode.place(en::PaSuVtxCntlRoundMode::kXRoundToEven) |
                          r::PaSuVtxCntl::kQuantMode.place(quant));
  // 3: the screen offset, the centre clamped to [0, 8176] and rounded down to a multiple of 16.
  const int64_t off_x = f_round(cx, sf::Rounding::Down, 0, 8176) & ~int64_t{15};
  const int64_t off_y = f_round(cy, sf::Rounding::Down, 0, 8176) & ~int64_t{15};
  out.add<r::PaSuHardwareScreenOffset>(r::PaSuHardwareScreenOffset::kHwScreenOffsetX.place(static_cast<uint32_t>(off_x / 16)) |
                                       r::PaSuHardwareScreenOffset::kHwScreenOffsetY.place(static_cast<uint32_t>(off_y / 16)));
  // 4: the guard band around the shifted rectangle.
  const uint32_t range = quant == en::QuantMode::kX1212FixedPoint14096th   ? 0x45000000u   // 4096 / 2
                         : quant == en::QuantMode::kX1410FixedPoint11024th ? 0x46000000u   // 16384 / 2
                                                                            : 0x47000000u; // 65536 / 2
  const uint32_t range_1 = f_sub(range, kFloatOne);
  const auto guard = [&](uint32_t lo, uint32_t hi, int64_t offset, uint32_t* clip, uint32_t* discard) {
    const uint32_t off = f_from_int(offset);
    const uint32_t t = f_sub(f_mul(f_add(lo, hi), kFloatHalf), off);
    uint32_t s = f_mul(f_sub(hi, lo), kFloatHalf);
    if (f_abs(s) == 0) s = kFloatHalf;   // an empty axis
    const uint32_t c = f_max(f_min(f_div(f_add(range_1, t), s), f_div(f_sub(range_1, t), s)), kFloatOne);
    const uint32_t d = f_add(kFloatOne, f_div(v.max_point_or_line, f_mul(s, 0x40000000u /* 2 */)));
    *clip = c;
    *discard = f_min(d, c);
  };
  uint32_t clip_x = 0, disc_x = 0, clip_y = 0, disc_y = 0;
  guard(min_x, max_x, off_x, &clip_x, &disc_x);
  guard(min_y, max_y, off_y, &clip_y, &disc_y);
  out.add<r::PaClGbVertClipAdj>(clip_y);
  out.add<r::PaClGbVertDiscAdj>(disc_y);
  out.add<r::PaClGbHorzClipAdj>(clip_x);
  out.add<r::PaClGbHorzDiscAdj>(disc_x);
  // The viewport scissor: the viewport rectangle (clamped to [0, 16384]) and the API scissor, top-left inclusive, bottom-right exclusive.
  constexpr int64_t kMax = 16384;
  int64_t tl_x = f_round(min_x, sf::Rounding::Down, 0, kMax), tl_y = f_round(min_y, sf::Rounding::Down, 0, kMax);
  int64_t br_x = f_round(max_x, sf::Rounding::Up, 0, kMax), br_y = f_round(max_y, sf::Rounding::Up, 0, kMax);
  const int64_t sx0 = v.scissor_x, sy0 = v.scissor_y;
  const int64_t sx1 = sx0 + int64_t{v.scissor_width}, sy1 = sy0 + int64_t{v.scissor_height};
  tl_x = tl_x > sx0 ? tl_x : sx0;
  tl_y = tl_y > sy0 ? tl_y : sy0;
  br_x = br_x < sx1 ? br_x : sx1;
  br_y = br_y < sy1 ? br_y : sy1;
  tl_x = tl_x < 0 ? 0 : tl_x;
  tl_y = tl_y < 0 ? 0 : tl_y;
  br_x = br_x > kMax ? kMax : br_x;
  br_y = br_y > kMax ? kMax : br_y;
  if (br_x <= tl_x || br_y <= tl_y) tl_x = tl_y = br_x = br_y = 0;   // nothing drawn
  // Every corner less 16 x the screen offset must fit a signed 16-bit value (11.14 step 3): it does for corners in [0, 16384] and an
  // offset of at most 8176.
  using TL = r::PaScVportScissor0Tl;
  using BR = r::PaScVportScissor0Br;
  out.add<TL>(TL::kTlX.place(static_cast<uint32_t>(tl_x)) | TL::kTlY.place(static_cast<uint32_t>(tl_y)) | TL::kWindowOffsetDisable.place(1));
  out.add<BR>(BR::kBrX.place(static_cast<uint32_t>(br_x)) | BR::kBrY.place(static_cast<uint32_t>(br_y)));
  return out.ok();
}

// ============================================================================================================================ 11.9

bool emit_primitive_type(amd_core::AmdCorePm4Writer& w, uint32_t prim) {
  uint32_t out_prim = 0;
  switch (prim) {
    case en::VgtDiPrimType::kDiPtPointlist: out_prim = en::VgtGsOutprimType::kPointlist; break;
    case en::VgtDiPrimType::kDiPtLinelist:
    case en::VgtDiPrimType::kDiPtLinestrip: out_prim = en::VgtGsOutprimType::kLinestrip; break;
    case en::VgtDiPrimType::kDiPtTrilist:
    case en::VgtDiPrimType::kDiPtTristrip:
    case en::VgtDiPrimType::kDiPtTrifan: out_prim = en::VgtGsOutprimType::kTristrip; break;
    default: [[unlikely]] w.refuse(); return false;
  }
  state::RegWrite storage[2];
  RegList list(ArrayView<state::RegWrite>(storage, 2));
  list.add<r::VgtPrimitiveType>(r::VgtPrimitiveType::kPrimType.place(prim));
  list.add<r::VgtGsOutPrimType>(r::VgtGsOutPrimType::kOutprimType.place(out_prim));
  return list.ok() && state::emit_register_writes(w, list.writes());
}

bool emit_index_type(amd_core::AmdCorePm4Writer& w, uint32_t index_type) {
  if (index_type > en::VgtIndexTypeMode::kVgtIndex8) [[unlikely]] {
    w.refuse();
    return false;
  }
  // SET_UCONFIG_REG_INDEX: the register's offset in the user-config space with the index in bits 31:28 (2: index_type).
  w.word(amd_core::pm4::type3_header(pk::set_uconfig_reg_index::kOpcode, 1));
  w.word(r::VgtIndexType::kIndex | 2u << 28);
  w.word(r::VgtIndexType::kIndexType.place(index_type));
  return w.ok();
}

bool emit_num_instances(amd_core::AmdCorePm4Writer& w, uint32_t instances) {
  if (instances == 0) [[unlikely]] {
    w.refuse();
    return false;
  }
  w.word(amd_core::pm4::type3_header(pk::num_instances::kOpcode, 0));
  w.word(instances);
  return w.ok();
}

bool emit_draw_index_auto(amd_core::AmdCorePm4Writer& w, uint32_t vertices) {
  w.word(amd_core::pm4::type3_header(pk::draw_index_auto::kOpcode, 1));
  w.word(vertices);
  w.word(r::VgtDrawInitiator::kSourceSelect.place(en::VgtDiSourceSelect::kDiSrcSelAutoIndex));
  return w.ok();
}

bool emit_draw_index_2(amd_core::AmdCorePm4Writer& w, uint32_t max_indices, uint64_t address, uint32_t count) {
  if ((address & 1) != 0 || (address >> 48) != 0) [[unlikely]] {
    w.refuse();
    return false;
  }
  w.word(amd_core::pm4::type3_header(pk::draw_index_2::kOpcode, 4));
  w.word(max_indices);
  w.word(static_cast<uint32_t>(address));
  w.word(static_cast<uint32_t>(address >> 32));
  w.word(count);
  w.word(r::VgtDrawInitiator::kSourceSelect.place(en::VgtDiSourceSelect::kDiSrcSelDma));
  return w.ok();
}

}  // namespace hardware::amd_navi3x::gd
