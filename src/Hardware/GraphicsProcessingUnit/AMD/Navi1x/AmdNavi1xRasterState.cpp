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

#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xRasterState.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi1x/AmdNavi1xStateRegisters.hpp"

namespace hardware::amd_navi1x {

namespace {

namespace sf = emulation::softfloat;
using st::Field;
constexpr sf::Format kF32 = sf::Format::F32;
constexpr uint32_t kTwo = 0x40000000, kFour = 0x40800000, kSixteen = 0x41800000;

static_assert(st::kCbBlend0Control == 0x028780 && st::kCbBlendRed == 0x028414 && st::kCbBlendAlpha == 0x028420 &&
                  st::kCbDccControl == 0x028424,
              "11.14 colour registers");

bool finite(uint32_t f) { return ((f >> 23) & 0xFFu) != 0xFFu; }

uint32_t fmul(uint32_t a, uint32_t b, sf::Env& env) { return static_cast<uint32_t>(sf::mul(kF32, a, b, env)); }

constexpr bool fits(Field f, uint64_t value) { return value <= (f.mask() >> f.shift); }
uint32_t put(Field f, uint64_t value, bool& ok) {
  ok &= fits(f, value);
  return f.place(static_cast<uint32_t>(value));
}

}  // namespace

// --- rasteriser -----------------------------------------------------------------------------------------------------------------------

uint32_t half_size_12_4(uint32_t size) {
  sf::Env env;
  // size × 2^3, truncated: the half size with four fraction bits. Saturates at 0xFFFF; negative and NaN give 0.
  return static_cast<uint32_t>(sf::to_integer_saturating(kF32, size, sf::Rounding::TowardZero, 16, true, 3, env));
}

uint32_t edge_rule(bool bottom_left) {
  struct Rule {
    uint32_t tri, point, rect, lr, rl, tb, bt;
  };
  static constexpr Rule kTopLeft{10, 6, 10, 0x19, 0x25, 10, 10};
  static constexpr Rule kBottomLeft{10, 5, 9, 0x2A, 0x2A, 10, 10};
  const Rule& r = bottom_left ? kBottomLeft : kTopLeft;
  return st::kPaScEdgerule_ErTri.place(r.tri) | st::kPaScEdgerule_ErPoint.place(r.point) | st::kPaScEdgerule_ErRect.place(r.rect) |
         st::kPaScEdgerule_ErLineLr.place(r.lr) | st::kPaScEdgerule_ErLineRl.place(r.rl) | st::kPaScEdgerule_ErLineTb.place(r.tb) |
         st::kPaScEdgerule_ErLineBt.place(r.bt);
}

bool raster_registers(const RasterSetup& s, RasterRegisters* out) {
  if (out == nullptr || s.cull > CullMode::kFrontAndBack || s.front_mode > PolygonMode::kFill || s.back_mode > PolygonMode::kFill ||
      s.depth_format > DepthFormat::kFloat32) [[unlikely]] {
    return false;
  }
  if (s.clip_planes > 0x3F || s.stipple_pattern > 0xFFFF || s.stipple_factor == 0 || s.stipple_factor > 256) [[unlikely]] return false;
  const bool any_offset = s.offset_front || s.offset_back || s.offset_points_lines;
  if (any_offset && s.depth_format == DepthFormat::kNone) [[unlikely]] return false;
  const uint32_t floats[] = {s.point_size, s.point_size_min, s.point_size_max, s.line_width, s.offset_clamp, s.offset_slope, s.offset_units};
  for (uint32_t f : floats) {
    if (!finite(f)) [[unlikely]] return false;
  }

  const bool cull_front = s.cull == CullMode::kFront || s.cull == CullMode::kFrontAndBack;
  const bool cull_back = s.cull == CullMode::kBack || s.cull == CullMode::kFrontAndBack;
  // A polygon mode when a face that is drawn is not filled.
  const bool poly = (!cull_front && s.front_mode != PolygonMode::kFill) || (!cull_back && s.back_mode != PolygonMode::kFill);
  RasterRegisters regs;
  uint32_t su = st::kPaSuScModeCntl_CullFront.place(cull_front) | st::kPaSuScModeCntl_CullBack.place(cull_back) |
                st::kPaSuScModeCntl_Face.place(s.front_clockwise) | st::kPaSuScModeCntl_ProvokingVtxLast.place(!s.flat_first_vertex) |
                st::kPaSuScModeCntl_PolyOffsetFrontEnable.place(s.offset_front) |
                st::kPaSuScModeCntl_PolyOffsetBackEnable.place(s.offset_back) |
                st::kPaSuScModeCntl_PolyOffsetParaEnable.place(s.offset_points_lines) |
                st::kPaSuScModeCntl_KeepTogetherEnable.place(poly || s.perpendicular_msaa_lines);
  if (poly) {
    su |= st::kPaSuScModeCntl_PolyMode.place(st::en::PaSuScModeCntlPolyMode::kXDualMode) |
          st::kPaSuScModeCntl_PolymodeFrontPtype.place(static_cast<uint32_t>(s.front_mode)) |
          st::kPaSuScModeCntl_PolymodeBackPtype.place(static_cast<uint32_t>(s.back_mode));
  }
  regs.add(st::kPaSuScModeCntl, su);
  regs.add(st::kPaClClipCntl, s.clip_planes | st::kPaClClipCntl_DxClipSpaceDef.place(s.zero_to_one_depth) |
                                  st::kPaClClipCntl_ZclipNearDisable.place(!s.depth_clip) |
                                  st::kPaClClipCntl_ZclipFarDisable.place(!s.depth_clip) |
                                  st::kPaClClipCntl_DxRasterizationKill.place(s.rasterizer_discard) |
                                  st::kPaClClipCntl_DxLinearAttrClipEna.place(1) | st::kPaClClipCntl_ClipDisable.place(s.window_space));
  const uint32_t point = half_size_12_4(s.point_size);
  regs.add(st::kPaSuPointSize, st::kPaSuPointSize_Height.place(point) | st::kPaSuPointSize_Width.place(point));
  const uint32_t pmin = s.point_size_per_vertex ? half_size_12_4(s.point_size_min) : point;
  const uint32_t pmax = s.point_size_per_vertex ? half_size_12_4(s.point_size_max) : point;
  regs.add(st::kPaSuPointMinmax, st::kPaSuPointMinmax_MinSize.place(pmin) | st::kPaSuPointMinmax_MaxSize.place(pmax));
  regs.add(st::kPaSuLineCntl, st::kPaSuLineCntl_Width.place(half_size_12_4(s.line_width)));
  regs.add(st::kPaScLineStipple, s.line_stipple ? st::kPaScLineStipple_LinePattern.place(s.stipple_pattern) |
                                                      st::kPaScLineStipple_RepeatCount.place(s.stipple_factor - 1)
                                                : 0);
  regs.add(st::kPaScModeCntl0, st::kPaScModeCntl0_MsaaEnable.place(s.msaa) | st::kPaScModeCntl0_VportScissorEnable.place(1) |
                                   st::kPaScModeCntl0_LineStippleEnable.place(s.line_stipple) |
                                   st::kPaScModeCntl0_AlternateRbsPerTile.place(1));
  regs.add(st::kPaScEdgerule, edge_rule(s.bottom_left_rule));

  if (s.depth_format != DepthFormat::kNone) {
    // Offset units by format and the negated number of depth bits (8-bit two's complement).
    struct Format {
      uint32_t units_scale;   // binary32 multiplier
      int32_t neg_bits;
      bool is_float;
    };
    static constexpr Format kFormats[] = {
        {0, 0, false}, {kFour, -16, false}, {kTwo, -24, false}, {0x3F800000, -23, true}};
    const Format& f = kFormats[static_cast<uint32_t>(s.depth_format)];
    sf::Env env;
    const uint32_t scale = fmul(s.offset_slope, kSixteen, env);
    const uint32_t units = fmul(s.offset_units, f.units_scale, env);
    if ((env.flags & sf::kOverflow) != 0) [[unlikely]] return false;
    regs.add(st::kPaSuPolyOffsetDbFmtCntl,
             st::kPaSuPolyOffsetDbFmtCntl_PolyOffsetNegNumDbBits.place(static_cast<uint32_t>(f.neg_bits) & 0xFFu) |
                 st::kPaSuPolyOffsetDbFmtCntl_PolyOffsetDbIsFloatFmt.place(f.is_float));
    regs.add(st::kPaSuPolyOffsetClamp, s.offset_clamp);
    regs.add(st::kPaSuPolyOffsetFrontScale, scale);
    regs.add(st::kPaSuPolyOffsetFrontOffset, units);
    regs.add(st::kPaSuPolyOffsetBackScale, scale);
    regs.add(st::kPaSuPolyOffsetBackOffset, units);
  }
  if (!regs.ok) [[unlikely]] return false;
  *out = regs;
  return true;
}

// --- depth and stencil ----------------------------------------------------------------------------------------------------------------

bool depth_stencil_registers(const DepthStencilSetup& s, DepthStencilRegisters* out) {
  if (out == nullptr || !finite(s.bounds_min) || !finite(s.bounds_max)) [[unlikely]] return false;
  const StencilFace& front = s.front;
  const StencilFace& back = s.two_sided ? s.back : s.front;
  bool ok = true;
  DepthStencilRegisters regs;
  // Depth writes need the depth test enabled.
  regs.add(st::kDbDepthControl,
           put(st::kDbDepthControl_ZEnable, s.depth_test, ok) | put(st::kDbDepthControl_ZWriteEnable, s.depth_test && s.depth_write, ok) |
               put(st::kDbDepthControl_Zfunc, s.depth_func, ok) | put(st::kDbDepthControl_DepthBoundsEnable, s.depth_bounds, ok) |
               put(st::kDbDepthControl_StencilEnable, s.stencil, ok) | put(st::kDbDepthControl_Stencilfunc, front.func, ok) |
               put(st::kDbDepthControl_BackfaceEnable, s.stencil && s.two_sided, ok) |
               put(st::kDbDepthControl_StencilfuncBf, back.func, ok));
  regs.add(st::kDbStencilControl,
           put(st::kDbStencilControl_Stencilfail, front.fail, ok) | put(st::kDbStencilControl_Stencilzpass, front.depth_pass, ok) |
               put(st::kDbStencilControl_Stencilzfail, front.depth_fail, ok) | put(st::kDbStencilControl_StencilfailBf, back.fail, ok) |
               put(st::kDbStencilControl_StencilzpassBf, back.depth_pass, ok) |
               put(st::kDbStencilControl_StencilzfailBf, back.depth_fail, ok));
  regs.add(st::kDbStencilrefmask, put(st::kDbStencilrefmask_Stenciltestval, front.reference, ok) |
                                      put(st::kDbStencilrefmask_Stencilmask, front.test_mask, ok) |
                                      put(st::kDbStencilrefmask_Stencilwritemask, front.write_mask, ok) |
                                      put(st::kDbStencilrefmask_Stencilopval, 1, ok));
  regs.add(st::kDbStencilrefmaskBf, put(st::kDbStencilrefmaskBf_StenciltestvalBf, back.reference, ok) |
                                        put(st::kDbStencilrefmaskBf_StencilmaskBf, back.test_mask, ok) |
                                        put(st::kDbStencilrefmaskBf_StencilwritemaskBf, back.write_mask, ok) |
                                        put(st::kDbStencilrefmaskBf_StencilopvalBf, 1, ok));
  regs.add(st::kDbDepthBoundsMin, s.bounds_min);
  regs.add(st::kDbDepthBoundsMax, s.bounds_max);
  if (!ok || !regs.ok) [[unlikely]] return false;
  *out = regs;
  return true;
}

// --- colour and blend -----------------------------------------------------------------------------------------------------------------

bool blend_registers(const BlendSetup& s, BlendRegisters* out) {
  if (out == nullptr || s.logic_op > 0xF || s.samples_log2 > 4) [[unlikely]] return false;
  constexpr uint32_t kLastBlendOp = st::en::BlendOp::kBlendOneMinusConstantAlpha;
  constexpr uint32_t kLastCombFunc = st::en::CombFunc::kCombDstMinusSrc;
  bool ok = true;
  BlendRegisters regs;
  uint32_t target_mask = 0, shader_mask = 0;
  bool blended_or_logic = false;
  for (uint32_t i = 0; i < kBlendTargets; ++i) {
    const BlendTarget& t = s.targets[i];
    if (t.write_mask > 0xF || t.shader_components > 0xF) [[unlikely]] return false;
    uint32_t control = 0;
    if (t.enable) {
      if (t.color_src > kLastBlendOp || t.color_dst > kLastBlendOp || t.alpha_src > kLastBlendOp || t.alpha_dst > kLastBlendOp ||
          t.color_func > kLastCombFunc || t.alpha_func > kLastCombFunc) [[unlikely]] {
        return false;
      }
      control = st::kCbBlend0Control_Enable.place(1) | st::kCbBlend0Control_ColorSrcblend.place(t.color_src) |
                st::kCbBlend0Control_ColorDestblend.place(t.color_dst) | st::kCbBlend0Control_ColorCombFcn.place(t.color_func);
      const bool separate = t.alpha_src != t.color_src || t.alpha_dst != t.color_dst || t.alpha_func != t.color_func;
      if (separate) {
        control |= st::kCbBlend0Control_SeparateAlphaBlend.place(1) | st::kCbBlend0Control_AlphaSrcblend.place(t.alpha_src) |
                   st::kCbBlend0Control_AlphaDestblend.place(t.alpha_dst) | st::kCbBlend0Control_AlphaCombFcn.place(t.alpha_func);
      }
    }
    regs.add(st::kCbBlend0Control + 4 * i, control);
    target_mask |= t.write_mask << (4 * i);
    shader_mask |= t.shader_components << (4 * i);
    blended_or_logic |= t.write_mask != 0 && (t.enable || s.logic_op_enable);
  }
  for (uint32_t c = 0; c < 4; ++c) regs.add(st::kCbBlendRed + 4 * c, s.constant[c]);
  regs.add(st::kCbTargetMask, target_mask);
  regs.add(st::kCbShaderMask, shader_mask);
  const uint32_t rop3 = s.logic_op_enable ? (s.logic_op << 4 | s.logic_op) : kRop3Copy;
  const uint32_t mode = target_mask != 0 ? st::en::CBMode::kCbNormal : st::en::CBMode::kCbDisable;
  regs.add(st::kCbColorControl, put(st::kCbColorControl_Mode, mode, ok) | put(st::kCbColorControl_Rop3, rop3, ok));
  // Dithered offsets 3, 1, 0, 2 with rounding, or 2, 2, 2, 2 without.
  const bool dither = s.alpha_to_mask_dither;
  regs.add(st::kDbAlphaToMask, st::kDbAlphaToMask_AlphaToMaskEnable.place(s.alpha_to_mask) |
                                   st::kDbAlphaToMask_AlphaToMaskOffset0.place(dither ? 3 : 2) |
                                   st::kDbAlphaToMask_AlphaToMaskOffset1.place(dither ? 1 : 2) |
                                   st::kDbAlphaToMask_AlphaToMaskOffset2.place(dither ? 0 : 2) |
                                   st::kDbAlphaToMask_AlphaToMaskOffset3.place(2) | st::kDbAlphaToMask_OffsetRound.place(dither));
  // The GFX8-GFX10 DCC workaround: no overwrite combiner with 2+ samples and a written target that blends or uses a logic operation.
  regs.add(st::kCbDccControl, st::kCbDccControl_OverwriteCombinerWatermark.place(kDccOverwriteCombinerWatermark) |
                                  st::kCbDccControl_DisableConstantEncodeReg.place(1) |
                                  st::kCbDccControl_OverwriteCombinerDisable.place(s.samples_log2 >= 1 && blended_or_logic));
  if (!ok || !regs.ok) [[unlikely]] return false;
  *out = regs;
  return true;
}

}  // namespace hardware::amd_navi1x
