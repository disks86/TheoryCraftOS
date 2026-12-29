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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi2x/AmdNavi2xRenderTarget.hpp"

namespace hardware::amd_navi2x {
namespace {

namespace cf = pipe::en::ColorFormat;
namespace ex = pipe::en::SpiShaderExFormat;
namespace dc = pipe::en::SxDownconvertFormat;
namespace eps = pipe::en::SxBlendOptEpsilonMrt0Epsilon;
namespace bo = pipe::en::BlendOp;
namespace sw = pipe::en::SurfaceSwap;
namespace opt = pipe::en::SxBlendOpt;
namespace comb = pipe::en::SxOptCombFcn;
namespace wp = pipe::en::WritePolicy;
namespace rp = pipe::en::ReadPolicy;

constexpr bool export_fp16(uint8_t e) { return e == ex::kSpiShaderFp16Abgr; }
constexpr bool export_int16(uint8_t e) { return e == ex::kSpiShaderUint16Abgr || e == ex::kSpiShaderSint16Abgr; }
constexpr bool export_norm16(uint8_t e) { return e == ex::kSpiShaderUnorm16Abgr || e == ex::kSpiShaderSnorm16Abgr; }
constexpr bool one_channel(uint8_t format) { return format == cf::kColor8 || format == cf::kColor16 || format == cf::kColor32; }

// 11.4.1 step 2: SX_BLEND_OPT of a factor, for the colour and the alpha combiner. Indexed by the hardware BlendOp value (0..20); every
// factor not listed is 7 (preserve none, ignore none).
struct FactorOpt {
  uint8_t color, alpha;
};
constexpr FactorOpt kFactorOpt[] = {
    {opt::kBlendOptPreserveNoneIgnoreAll, opt::kBlendOptPreserveNoneIgnoreAll},     // ZERO
    {opt::kBlendOptPreserveAllIgnoreNone, opt::kBlendOptPreserveAllIgnoreNone},     // ONE
    {opt::kBlendOptPreserveC1IgnoreC0, opt::kBlendOptPreserveA1IgnoreA0},           // SRC_COLOR
    {opt::kBlendOptPreserveC0IgnoreC1, opt::kBlendOptPreserveA0IgnoreA1},           // ONE_MINUS_SRC_COLOR
    {opt::kBlendOptPreserveA1IgnoreA0, opt::kBlendOptPreserveA1IgnoreA0},           // SRC_ALPHA
    {opt::kBlendOptPreserveA0IgnoreA1, opt::kBlendOptPreserveA0IgnoreA1},           // ONE_MINUS_SRC_ALPHA
    {opt::kBlendOptPreserveNoneIgnoreNone, opt::kBlendOptPreserveNoneIgnoreNone},   // DST_ALPHA
    {opt::kBlendOptPreserveNoneIgnoreNone, opt::kBlendOptPreserveNoneIgnoreNone},   // ONE_MINUS_DST_ALPHA
    {opt::kBlendOptPreserveNoneIgnoreNone, opt::kBlendOptPreserveNoneIgnoreNone},   // DST_COLOR
    {opt::kBlendOptPreserveNoneIgnoreNone, opt::kBlendOptPreserveNoneIgnoreNone},   // ONE_MINUS_DST_COLOR
    {opt::kBlendOptPreserveNoneIgnoreA0, opt::kBlendOptPreserveAllIgnoreNone},      // SRC_ALPHA_SATURATE
};
static_assert(sizeof(kFactorOpt) / sizeof(kFactorOpt[0]) == bo::kBlendSrcAlphaSaturate + 1);

uint32_t factor_opt(uint8_t factor, bool alpha) {
  const FactorOpt* entry = ArrayView<const FactorOpt>(kFactorOpt).try_at(factor);
  if (!entry) return opt::kBlendOptPreserveNoneIgnoreNone;
  return alpha ? entry->alpha : entry->color;
}

// Factors that read the destination (11.4.1 step 3).
constexpr bool reads_destination(uint8_t factor) {
  return factor == bo::kBlendDstAlpha || factor == bo::kBlendOneMinusDstAlpha || factor == bo::kBlendDstColor ||
         factor == bo::kBlendOneMinusDstColor;
}

constexpr BlendEquation swapped(BlendEquation e) {
  return e == BlendEquation::kSubtract ? BlendEquation::kReverseSubtract
                                       : e == BlendEquation::kReverseSubtract ? BlendEquation::kSubtract : e;
}

// Step 1: src x D, dst x 0 becomes src x 0, dst x S (subtract and reverse-subtract swap).
void remove_destination(uint8_t* src, uint8_t* dst, BlendEquation* equation, uint8_t expected, uint8_t replacement) {
  if (*src == expected && *dst == bo::kBlendZero) {
    *src = bo::kBlendZero;
    *dst = replacement;
    *equation = swapped(*equation);
  }
}

constexpr uint32_t comb_function(BlendEquation e) {
  switch (e) {
    case BlendEquation::kAdd: return comb::kOptCombAdd;
    case BlendEquation::kSubtract: return comb::kOptCombSubtract;
    case BlendEquation::kMin: return comb::kOptCombMin;
    case BlendEquation::kMax: return comb::kOptCombMax;
    case BlendEquation::kReverseSubtract: return comb::kOptCombRevsubtract;
  }
  return comb::kOptCombBlendDisabled;
}

void combiner(uint8_t src, uint8_t dst, BlendEquation equation, bool alpha, uint32_t* src_opt, uint32_t* dst_opt, uint32_t* function) {
  *src_opt = factor_opt(src, alpha);
  *dst_opt = factor_opt(dst, alpha);
  if (reads_destination(src)) {
    *dst_opt = opt::kBlendOptPreserveNoneIgnoreNone;
  } else if (!alpha && src == bo::kBlendSrcAlphaSaturate &&
             (dst == bo::kBlendZero || dst == bo::kBlendSrcAlpha || dst == bo::kBlendSrcAlphaSaturate)) {
    *dst_opt = opt::kBlendOptPreserveNoneIgnoreA0;
  }
  *function = comb_function(equation);
}

constexpr uint32_t kBlendDisabledOpt = pipe::kSxMrt0BlendOpt_ColorCombFcn.place(comb::kOptCombBlendDisabled) |
                                       pipe::kSxMrt0BlendOpt_AlphaCombFcn.place(comb::kOptCombBlendDisabled);

}  // namespace

uint8_t rb_plus_9995_write_mask(uint8_t write_mask) {
  const uint8_t m = write_mask & kWriteRgba;
  if (m == (kWriteR | kWriteG | kWriteB)) return kWriteRgba;
  if (m == kWriteA) return 0;
  return m;
}

Downconversion rb_plus_downconversion(const ColorTargetState& t) {
  const uint8_t e = t.export_format;
  switch (t.format) {
    case cf::kColor8:
    case cf::kColor88:
    case cf::kColor8888:
      if (export_fp16(e) || export_int16(e)) {
        return {dc::kSxRtExport8888,
                static_cast<uint8_t>(t.number_type == pipe::en::SurfaceNumber::kNumberSrgb ? eps::kExact : eps::k8bitFormat05)};
      }
      break;
    case cf::kColor16:
    case cf::kColor1616:
      if (export_fp16(e) || export_int16(e) || export_norm16(e)) {
        const bool gr = t.swap == sw::kSwapStd || t.swap == sw::kSwapStdRev;
        return {static_cast<uint8_t>(gr ? dc::kSxRtExport1616Gr : dc::kSxRtExport1616Ar), eps::kExact};
      }
      break;
    case cf::kColor32:
      if (e == ex::kSpiShader32R && t.swap == sw::kSwapStd) return {dc::kSxRtExport32R, eps::kExact};
      if (e == ex::kSpiShader32Ar && t.swap == sw::kSwapAltRev) return {dc::kSxRtExport32A, eps::kExact};
      break;
    case cf::kColor565:
      if (export_fp16(e)) return {dc::kSxRtExport565, eps::k6bitFormat05};
      break;
    case cf::kColor1555:
    case cf::kColor5551:
      if (export_fp16(e)) return {dc::kSxRtExport1555, eps::k5bitFormat05};
      break;
    case cf::kColor4444:
      if (export_fp16(e)) return {dc::kSxRtExport4444, eps::k4bitFormat05};
      break;
    case cf::kColor101111:
    case cf::kColor111110:
      if (export_fp16(e)) return {dc::kSxRtExport101111, eps::kExact};
      break;
    case cf::kColor2101010:
    case cf::kColor1010102:
      if (export_fp16(e) || export_int16(e)) return {dc::kSxRtExport2101010, eps::k10bitFormat05};
      break;
    case cf::kColor5999: {
      const uint8_t m = rb_plus_9995_write_mask(t.write_mask);
      if (export_fp16(e) && (m == kWriteRgba || m == 0)) return {dc::kSxRtExport999E5, eps::kExact};
      break;
    }
    default:
      break;
  }
  return {};
}

uint32_t sx_mrt_blend_opt(const BlendState& b) {
  if (!b.enable) return kBlendDisabledOpt;
  uint8_t csrc = b.color_src, cdst = b.color_dst, asrc = b.alpha_src, adst = b.alpha_dst;
  BlendEquation ceq = b.color_equation, aeq = b.alpha_equation;
  remove_destination(&csrc, &cdst, &ceq, bo::kBlendDstColor, bo::kBlendSrcColor);
  remove_destination(&asrc, &adst, &aeq, bo::kBlendDstColor, bo::kBlendSrcColor);
  remove_destination(&asrc, &adst, &aeq, bo::kBlendDstAlpha, bo::kBlendSrcAlpha);
  uint32_t cs, cd, cfn, as, ad, afn;
  combiner(csrc, cdst, ceq, false, &cs, &cd, &cfn);
  combiner(asrc, adst, aeq, true, &as, &ad, &afn);
  return pipe::kSxMrt0BlendOpt_ColorSrcOpt.place(cs) | pipe::kSxMrt0BlendOpt_ColorDstOpt.place(cd) |
         pipe::kSxMrt0BlendOpt_ColorCombFcn.place(cfn) | pipe::kSxMrt0BlendOpt_AlphaSrcOpt.place(as) |
         pipe::kSxMrt0BlendOpt_AlphaDstOpt.place(ad) | pipe::kSxMrt0BlendOpt_AlphaCombFcn.place(afn);
}

bool compute_rb_plus(ArrayView<const ColorTargetState> targets, bool dual_source_blend, RbPlusState* out) {
  if (targets.size() > kColorTargets) [[unlikely]] return false;
  RbPlusState s;
  for (uint32_t& v : s.sx_mrt_blend_opt) v = kBlendDisabledOpt;
  for (uint32_t n = 0; n < targets.size(); ++n) {
    const ColorTargetState& t = targets[n];
    const uint32_t shift = 4 * n;
    if (!t.bound) {
      s.sx_ps_downconvert |= dc::kSxRtExport32R << shift;   // a hole: the driver exports 32_R there
      continue;
    }
    // Step 1: the channels the target really has and writes.
    const uint8_t mask = t.format == cf::kColor5999 ? rb_plus_9995_write_mask(t.write_mask) : static_cast<uint8_t>(t.write_mask & kWriteRgba);
    bool alpha = !t.force_dst_alpha_1;
    bool rgb = !one_channel(t.format) || !alpha;
    rgb = rgb && (mask & (kWriteR | kWriteG | kWriteB)) != 0;
    alpha = alpha && (mask & kWriteA) != 0;
    if (t.export_format == ex::kSpiShaderZero) rgb = alpha = false;
    s.sx_blend_opt_control |= uint32_t{!rgb} << shift | uint32_t{!alpha} << (shift + 1);
    // Step 2: down-conversion and epsilon.
    const Downconversion d = rb_plus_downconversion(t);
    s.sx_ps_downconvert |= uint32_t{d.format} << shift;
    s.sx_blend_opt_epsilon |= uint32_t{d.epsilon} << shift;
    s.sx_mrt_blend_opt[n] = sx_mrt_blend_opt(t.blend);
  }
  // Step 3: the first colour export is always enabled.
  if (s.sx_ps_downconvert == 0) s.sx_ps_downconvert = dc::kSxRtExport32R;
  if (dual_source_blend) {
    for (uint32_t& v : s.sx_mrt_blend_opt) v = 0;   // COLOR_COMB_FCN = ALPHA_COMB_FCN = none
  }
  *out = s;
  return true;
}

void emit_rb_plus(AmdCorePm4Writer& w, const RbPlusState& s) {
  const uint32_t values[4 + kColorTargets] = {
      s.sx_ps_downconvert_control, s.sx_ps_downconvert, s.sx_blend_opt_epsilon, s.sx_blend_opt_control,
      s.sx_mrt_blend_opt[0],       s.sx_mrt_blend_opt[1], s.sx_mrt_blend_opt[2],  s.sx_mrt_blend_opt[3],
      s.sx_mrt_blend_opt[4],       s.sx_mrt_blend_opt[5], s.sx_mrt_blend_opt[6],  s.sx_mrt_blend_opt[7]};
  static_assert(pipe::kSxPsDownconvert.offset == pipe::kSxPsDownconvertControl.offset + 4 &&
                pipe::kSxBlendOptControl.offset == pipe::kSxPsDownconvertControl.offset + 12 &&
                pipe::kSxMrt0BlendOpt.offset == pipe::kSxPsDownconvertControl.offset + 16 &&
                pipe::kSxMrt7BlendOpt.offset == pipe::kSxMrt0BlendOpt.offset + 28);
  set_pipe_regs(w, pipe::kSxPsDownconvertControl, values);
}

uint32_t cb_rmi_gl2_cache_control(const CacheControlRequest& r) {
  const uint32_t data_wr = r.keep_in_gl2 ? wp::kCacheLruWr : wp::kCacheStream;
  const uint32_t data_rd = r.keep_in_gl2 ? rp::kCacheLruRd : rp::kCacheNoa;
  const bool meta_lru = r.keep_in_gl2 || r.render_backends <= 4;
  const uint32_t meta_wr = meta_lru ? wp::kCacheLruWr : wp::kCacheStream;
  const uint32_t meta_rd = meta_lru ? rp::kCacheLruRd : rp::kCacheNoa;
  return pipe::kCbRmiGl2CacheControl_CmaskWrPolicy.place(meta_wr) | pipe::kCbRmiGl2CacheControl_FmaskWrPolicy.place(data_wr) |
         pipe::kCbRmiGl2CacheControl_DccWrPolicy.place(meta_wr) | pipe::kCbRmiGl2CacheControl_ColorWrPolicy.place(data_wr) |
         pipe::kCbRmiGl2CacheControl_CmaskRdPolicy.place(meta_rd) | pipe::kCbRmiGl2CacheControl_FmaskRdPolicy.place(data_rd) |
         pipe::kCbRmiGl2CacheControl_DccRdPolicy.place(meta_rd) | pipe::kCbRmiGl2CacheControl_ColorRdPolicy.place(data_rd) |
         pipe::kCbRmiGl2CacheControl_CmaskL3Bypass.place(r.cmask_mall_bypass) |
         pipe::kCbRmiGl2CacheControl_FmaskL3Bypass.place(r.fmask_mall_bypass) |
         pipe::kCbRmiGl2CacheControl_DccL3Bypass.place(r.dcc_mall_bypass) |
         pipe::kCbRmiGl2CacheControl_ColorL3Bypass.place(r.color_mall_bypass) |
         pipe::kCbRmiGl2CacheControl_FmaskBigPage.place(r.fmask_big_page) | pipe::kCbRmiGl2CacheControl_ColorBigPage.place(r.color_big_page);
}

uint32_t db_rmi_l2_cache_control(const CacheControlRequest& r) {
  const uint32_t wr = r.keep_in_gl2 ? wp::kCacheLruWr : wp::kCacheStream;
  const uint32_t rd = r.keep_in_gl2 ? rp::kCacheLruRd : rp::kCacheNoa;
  return pipe::kDbRmiL2CacheControl_ZWrPolicy.place(wr) | pipe::kDbRmiL2CacheControl_SWrPolicy.place(wr) |
         pipe::kDbRmiL2CacheControl_HtileWrPolicy.place(wr) | pipe::kDbRmiL2CacheControl_ZRdPolicy.place(rd) |
         pipe::kDbRmiL2CacheControl_SRdPolicy.place(rd) | pipe::kDbRmiL2CacheControl_HtileRdPolicy.place(rd) |
         pipe::kDbRmiL2CacheControl_ZBigPage.place(r.z_big_page) | pipe::kDbRmiL2CacheControl_SBigPage.place(r.s_big_page) |
         pipe::kDbRmiL2CacheControl_ZNoalloc.place(r.z_mall_bypass) | pipe::kDbRmiL2CacheControl_SNoalloc.place(r.s_mall_bypass) |
         pipe::kDbRmiL2CacheControl_HtileNoalloc.place(r.htile_mall_bypass) |
         pipe::kDbRmiL2CacheControl_ZpcpsdNoalloc.place(r.zpcpsd_mall_bypass);
}

}  // namespace hardware::amd_navi2x
