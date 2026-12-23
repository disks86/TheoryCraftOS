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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRaster.hpp"
#include "Emulation/SoftFloat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
namespace sf = emulation::softfloat;

namespace {

constexpr uint32_t kFloatHalf = 0x3f000000;     // 0.5
constexpr uint32_t kFloat255 = 0x437f0000;      // 255.0
constexpr uint32_t kPointMax = 4092u << 4;      // 4092.0 in 12.4
constexpr uint32_t kPointMin = 1u << 4;         // 1.0 in 12.4
constexpr uint32_t kStencilTop = 0xffu << 24;   // RB_STENCILREFMASK bits 31:24 (required, 11.7)

bool check(StreamWriter& out, bool condition) {
  if (!condition) [[unlikely]] out.reject(WriterError::BadArgument);
  return condition;
}

uint32_t f_sub(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::sub(sf::Format::F32, a, b, env));
}
uint32_t f_add(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::add(sf::Format::F32, a, b, env));
}
uint32_t f_mul(uint32_t a, uint32_t b) {
  sf::Env env;
  return static_cast<uint32_t>(sf::mul(sf::Format::F32, a, b, env));
}
bool f_less(uint32_t a, uint32_t b) {
  sf::Env env;
  return sf::compare(sf::Format::F32, a, b, false, env) == sf::Order::Less;
}
uint32_t f_abs(uint32_t a) { return a & 0x7fffffffu; }
// Rounded toward -infinity (Down) or +infinity (Up) to a signed 32-bit integer, saturating.
int32_t f_to_int(uint32_t a, sf::Rounding mode) {
  sf::Env env;
  return static_cast<int32_t>(static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, a, mode, 32, false, 0, env)));
}

uint32_t clamp_coordinate(int64_t v) { return v < 0 ? 0u : v > kMaxScissorCoordinate ? kMaxScissorCoordinate : static_cast<uint32_t>(v); }

// Valid adreno_rb_blend_factor values.
bool valid_factor(uint32_t f) { return f <= 1 || (f >= 4 && f <= 0x10) || (f >= 0x14 && f <= 0x17); }

// Logic ops that read the destination: all but CLEAR, COPY_INVERTED, COPY and SET.
bool rop_reads_dest(uint32_t rop) {
  return rop != enums::a3xx_rop_code::kRopClear && rop != enums::a3xx_rop_code::kRopCopyInverted && rop != enums::a3xx_rop_code::kRopCopy &&
         rop != enums::a3xx_rop_code::kRopSet;
}

}  // namespace

// --- float helpers ---

uint32_t float_to_ufixed(uint32_t bits, uint32_t fraction, uint32_t max_value) {
  sf::Env env;
  const uint64_t v = sf::to_integer_saturating(sf::Format::F32, bits, sf::Rounding::NearestEven, 32, true, fraction, env);
  return v > max_value ? max_value : static_cast<uint32_t>(v);
}

uint32_t float_to_sfixed(uint32_t bits, uint32_t fraction, int32_t min_value, int32_t max_value) {
  sf::Env env;
  const int32_t v = static_cast<int32_t>(
      static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, bits, sf::Rounding::NearestEven, 32, false, fraction, env)));
  const int32_t clamped = v < min_value ? min_value : v > max_value ? max_value : v;
  return static_cast<uint32_t>(clamped);
}

uint16_t float_to_half(uint32_t bits) {
  sf::Env env;
  return static_cast<uint16_t>(sf::convert(sf::Format::F32, sf::Format::F16, bits, env));
}

uint32_t float_to_unorm8(uint32_t bits) {
  // Saturating to 8 unsigned bits clamps to [0, 1] after the scale (negative values and NaN give 0).
  sf::Env env;
  return static_cast<uint32_t>(sf::to_integer_saturating(sf::Format::F32, f_mul(bits, kFloat255), sf::Rounding::NearestEven, 8, true, 0, env));
}

// --- viewport ---

void emit_viewport(StreamWriter& out, const Viewport& v) {
  out.wait_for_idle();
  const uint32_t regs[] = {f_sub(v.translate[0], kFloatHalf), v.scale[0], f_sub(v.translate[1], kFloatHalf), v.scale[1], v.translate[2], v.scale[2]};
  out.write_registers(reg::kGrasClVportXoffset, ArrayView<const uint32_t>(regs, 6));
}

// --- rasterizer ---

uint32_t clip_control(const RasterState& r, const ShaderInfo& fs) {
  const bool frag_coord = fs.frag_coord_regid != kRegidNone;
  return reg::kGrasClClipCntl_ZeroGbScaleZ.place(r.clip_halfz) | reg::kGrasClClipCntl_ClipDisable.place(!r.depth_clip) |
         reg::kGrasClClipCntl_IjPerspCenter.place(fs.ij_persp_center != kRegidNone || frag_coord) |
         reg::kGrasClClipCntl_ZclipDisable.place(fs.depth_regid != kRegidNone) |
         reg::kGrasClClipCntl_Zcoord.place(frag_coord && (fs.frag_coord_mask & 4)) | reg::kGrasClClipCntl_Wcoord.place(frag_coord && (fs.frag_coord_mask & 8)) |
         reg::kGrasClClipCntl_NumUserClipPlanes.place(r.user_planes);
}

uint32_t su_mode_control(const RasterState& r) {
  // LINEHALFWIDTH: width / 2 with 2 fraction bits = width with 1 fraction bit.
  return reg::kGrasSuModeControl_CullFront.place(r.cull_front) | reg::kGrasSuModeControl_CullBack.place(r.cull_back) |
         reg::kGrasSuModeControl_FrontCw.place(r.front_cw) | reg::kGrasSuModeControl_Linehalfwidth.place(float_to_ufixed(r.line_width, 1, 0xff)) |
         reg::kGrasSuModeControl_PolyOffset.place(r.poly_offset);
}

uint32_t prim_vtx_control(const RasterState& r, const RasterContext& c) {
  const bool polymode = r.front_mode != PolygonMode::Fill || r.back_mode != PolygonMode::Fill;
  const uint32_t stride = c.binning || !c.program ? 0u : c.program->stride_in_vpc;
  return reg::kPcPrimVtxCntl_StrideInVpc.place(stride) | reg::kPcPrimVtxCntl_PolymodeFrontPtype.place(static_cast<uint32_t>(r.front_mode)) |
         reg::kPcPrimVtxCntl_PolymodeBackPtype.place(static_cast<uint32_t>(r.back_mode)) | reg::kPcPrimVtxCntl_PolymodeEnable.place(polymode) |
         reg::kPcPrimVtxCntl_ProvokingVtxLast.place(!r.provoking_first) | reg::kPcPrimVtxCntl_PrimitiveRestart.place(r.restart) |
         reg::kPcPrimVtxCntl_Psize.place(c.program && c.program->writes_point_size);
}

void z_clamp_range(const Viewport& v, bool clip_halfz, uint8_t depth_format, uint32_t* min_out, uint32_t* max_out) {
  const uint32_t t = v.translate[2], s = v.scale[2];
  const uint32_t a = clip_halfz ? t : f_sub(t, s);
  const uint32_t b = f_add(t, s);
  const uint32_t lo = f_less(b, a) ? b : a;
  const uint32_t hi = f_less(b, a) ? a : b;
  // 16-bit: * 0xffff; 24-bit and no depth buffer: * 0xffffff; 32-bit: * 0xffffffff.
  sf::Env env;
  const uint64_t range = depth_format == enums::adreno_rb_depth_format::kDepthx16   ? 0xffffu
                         : depth_format == enums::adreno_rb_depth_format::kDepthx32 ? 0xffffffffu
                                                                                     : 0xffffffu;
  const uint32_t scale = static_cast<uint32_t>(sf::from_integer(sf::Format::F32, range, false, 0, env));
  *min_out = float_to_ufixed(f_mul(lo, scale), 0, 0xffffffffu);
  *max_out = float_to_ufixed(f_mul(hi, scale), 0, 0xffffffffu);
}

bool window_scissor(const RasterState& r, const Viewport& v, const RasterContext& c, Rect* out) {
  int64_t x0 = 0, y0 = 0, x1 = int64_t{c.framebuffer_width} - 1, y1 = int64_t{c.framebuffer_height} - 1;
  if (r.scissor) {
    x0 = r.scissor_rect.x0 > x0 ? r.scissor_rect.x0 : x0;
    y0 = r.scissor_rect.y0 > y0 ? r.scissor_rect.y0 : y0;
    x1 = r.scissor_rect.x1 < x1 ? r.scissor_rect.x1 : x1;
    y1 = r.scissor_rect.y1 < y1 ? r.scissor_rect.y1 : y1;
  }
  if (!r.depth_clip) {
    // Clip x/y to the viewport: floor(t - |s|) .. ceil(t + |s|) - 1.
    for (uint32_t axis = 0; axis < 2; ++axis) {
      const uint32_t t = v.translate[axis], s = f_abs(v.scale[axis]);
      const int64_t lo = f_to_int(f_sub(t, s), sf::Rounding::Down);
      const int64_t hi = int64_t{f_to_int(f_add(t, s), sf::Rounding::Up)} - 1;
      int64_t& a = axis ? y0 : x0;
      int64_t& b = axis ? y1 : x1;
      a = lo > a ? lo : a;
      b = hi < b ? hi : b;
    }
  }
  if (x1 < x0 || y1 < y0 || x1 < 0 || y1 < 0) return false;
  out->x0 = clamp_coordinate(x0);
  out->y0 = clamp_coordinate(y0);
  out->x1 = clamp_coordinate(x1);
  out->y1 = clamp_coordinate(y1);
  return true;
}

void emit_rasterizer(StreamWriter& out, const RasterState& r, const Viewport& v, const RasterContext& c) {
  if (!check(out, c.program && c.program->fs && r.user_planes <= kMaxUserClipPlanes && (r.user_planes == 0 || r.depth_clip) &&
                      c.framebuffer_width != 0 && c.framebuffer_height != 0))
    [[unlikely]] return;
  out.write_register(reg::kGrasClClipCntl, clip_control(r, *c.program->fs));
  if (r.user_planes) {
    out.wait_for_idle();
    for (uint32_t p = 0; p < r.user_planes; ++p) out.write_registers(reg::kGrasClUserPlaneX.at(p), ArrayView<const uint32_t>(r.plane[p], 4));
  }
  out.write_register(reg::kGrasSuModeControl, su_mode_control(r));
  // Point size: the VS's (range 1.0 .. 4092.0) or the fixed size.
  const uint32_t fixed = float_to_ufixed(r.point_size, 4, 0xffff);
  const bool vs_size = c.program->writes_point_size;
  out.write_register(reg::kGrasSuPointMinmax, reg::kGrasSuPointMinmax_Min.place(vs_size ? kPointMin : fixed) |
                                                  reg::kGrasSuPointMinmax_Max.place(vs_size ? kPointMax : fixed));
  out.write_register(reg::kGrasSuPointSize, fixed);
  // Polygon offset: scale in 24 bits with 20 fraction bits (-8 .. 8), units * 2 with 6 fraction bits (-512 .. 512).
  const uint32_t scale = r.poly_offset ? float_to_sfixed(r.poly_offset_scale, 20, -(8 << 20), (8 << 20) - 1) & 0xffffffu : 0u;
  const uint32_t units = r.poly_offset ? float_to_sfixed(r.poly_offset_units, 7, -(512 << 6), 512 << 6) : 0u;
  const uint32_t offset[] = {reg::kGrasSuPolyOffsetScale_Val.place(scale), units};
  out.write_registers(reg::kGrasSuPolyOffsetScale, ArrayView<const uint32_t>(offset, 2));
  out.write_register(reg::kPcPrimVtxCntl, prim_vtx_control(r, c));
  Rect w;
  const bool any = window_scissor(r, v, c, &w);
  // An empty scissor: a 1-pixel rectangle at (1, 1)-(0, 0) is inverted and passes nothing.
  const uint32_t tl = any ? reg::kGrasScWindowScissorTl_X.place(w.x0) | reg::kGrasScWindowScissorTl_Y.place(w.y0)
                          : reg::kGrasScWindowScissorTl_X.place(1) | reg::kGrasScWindowScissorTl_Y.place(1);
  const uint32_t br = any ? reg::kGrasScWindowScissorBr_X.place(w.x1) | reg::kGrasScWindowScissorBr_Y.place(w.y1) : 0u;
  const uint32_t scissor[] = {tl, br};
  out.write_registers(reg::kGrasScWindowScissorTl, ArrayView<const uint32_t>(scissor, 2));
  if (!r.depth_clip) {
    uint32_t lo = 0, hi = 0;
    z_clamp_range(v, r.clip_halfz, c.depth_format, &lo, &hi);
    const uint32_t clamp[] = {lo, hi};
    out.write_registers(reg::kRbZClampMin, ArrayView<const uint32_t>(clamp, 2));
  }
}

void emit_screen_scissor(StreamWriter& out, const Rect& rect) {
  if (!check(out, rect.x0 <= rect.x1 && rect.y0 <= rect.y1 && rect.x1 <= kMaxScissorCoordinate && rect.y1 <= kMaxScissorCoordinate)) [[unlikely]]
    return;
  const uint32_t regs[] = {reg::kGrasScScreenScissorTl_X.place(rect.x0) | reg::kGrasScScreenScissorTl_Y.place(rect.y0),
                           reg::kGrasScScreenScissorBr_X.place(rect.x1) | reg::kGrasScScreenScissorBr_Y.place(rect.y1)};
  out.write_registers(reg::kGrasScScreenScissorTl, ArrayView<const uint32_t>(regs, 2));
}

// --- depth, stencil, alpha ---

uint32_t depth_control(const DepthStencilState& d, const RasterState& r, const ShaderInfo& fs) {
  const bool writes_z = fs.depth_regid != kRegidNone;
  const bool early_z_off = writes_z || fs.discards || d.alpha_test;
  return reg::kRbDepthControl_Zfunc.place(d.depth_func) | reg::kRbDepthControl_ZTestEnable.place(d.depth_test) |
         reg::kRbDepthControl_ZReadEnable.place(d.depth_test) | reg::kRbDepthControl_ZWriteEnable.place(d.depth_test && d.depth_write) |
         reg::kRbDepthControl_FragWritesZ.place(writes_z) | reg::kRbDepthControl_EarlyZDisable.place(early_z_off) |
         reg::kRbDepthControl_ZClampEnable.place(!r.depth_clip);
}

uint32_t stencil_control(const DepthStencilState& d) {
  uint32_t v = 0;
  if (d.front.enabled) {
    v |= reg::kRbStencilControl_StencilEnable.place(1) | reg::kRbStencilControl_StencilRead.place(1) | reg::kRbStencilControl_Func.place(d.front.func) |
         reg::kRbStencilControl_Fail.place(d.front.fail) | reg::kRbStencilControl_Zpass.place(d.front.zpass) | reg::kRbStencilControl_Zfail.place(d.front.zfail);
  }
  if (d.back.enabled) {
    v |= reg::kRbStencilControl_StencilEnableBf.place(1) | reg::kRbStencilControl_FuncBf.place(d.back.func) | reg::kRbStencilControl_FailBf.place(d.back.fail) |
         reg::kRbStencilControl_ZpassBf.place(d.back.zpass) | reg::kRbStencilControl_ZfailBf.place(d.back.zfail);
  }
  return v;
}

uint32_t stencil_refmask(const StencilFace& f) {
  return kStencilTop | reg::kRbStencilrefmask_Stencilref.place(f.ref) | reg::kRbStencilrefmask_Stencilmask.place(f.mask) |
         reg::kRbStencilrefmask_Stencilwritemask.place(f.write_mask);
}

uint32_t alpha_ref(uint32_t ref_bits) {
  return reg::kRbAlphaRef_Uint.place(float_to_unorm8(ref_bits)) | reg::kRbAlphaRef_Float.place(float_to_half(ref_bits));
}

void emit_depth_stencil_alpha(StreamWriter& out, const DepthStencilState& d, const RasterState& r, const ShaderInfo& fs) {
  const StencilFace* faces[] = {&d.front, &d.back};
  bool ok = d.depth_func <= 7 && d.alpha_func <= 7;
  for (const StencilFace* f : faces) ok = ok && f->func <= 7 && f->fail <= 7 && f->zpass <= 7 && f->zfail <= 7;
  if (!check(out, ok)) [[unlikely]] return;
  out.write_register(reg::kRbDepthControl, depth_control(d, r, fs));
  out.write_register(reg::kRbStencilControl, stencil_control(d));
  const uint32_t refmask[] = {stencil_refmask(d.front), stencil_refmask(d.back.enabled ? d.back : d.front)};
  out.write_registers(reg::kRbStencilrefmask, ArrayView<const uint32_t>(refmask, 2));
  out.write_register(reg::kRbAlphaRef, alpha_ref(d.alpha_ref));
}

// --- render control ---

uint32_t render_control(const RenderControlInputs& in, const DepthStencilState& d, const ShaderInfo& fs) {
  return reg::kRbRenderControl_EnableGmem.place(in.gmem) | reg::kRbRenderControl_DisableColorPipe.place(in.disable_color) |
         reg::kRbRenderControl_Faceness.place(fs.face_regid != kRegidNone) |
         reg::kRbRenderControl_CoordMask.place(fs.frag_coord_regid != kRegidNone ? fs.frag_coord_mask : 0u) |
         reg::kRbRenderControl_AlphaTest.place(d.alpha_test) | reg::kRbRenderControl_AlphaTestFunc.place(d.alpha_func) |
         reg::kRbRenderControl_DualColorInEnable.place(in.dual_source);
}

bool patch_bin_width(uint32_t* value, uint32_t bin_width) {
  if (bin_width == 0 || (bin_width & 31) != 0 || (bin_width >> reg::kRbRenderControl_BinWidthShift) > 0xff) [[unlikely]] return false;
  *value |= reg::kRbRenderControl_BinWidth.place(bin_width >> reg::kRbRenderControl_BinWidthShift);
  return true;
}

// --- blending ---

uint32_t mrt_control(const BlendState& b, uint32_t target, Format format) {
  if (target >= kMaxColourTargets || !render_format_supported(format)) return 0;   // unbound: COMPONENT_ENABLE 0
  const BlendTarget& t = b.target[target];
  const uint32_t dither = b.dither ? enums::adreno_rb_dither_mode::kDitherAlways : enums::adreno_rb_dither_mode::kDitherDisable;
  const uint32_t base = reg::kRbMrtControl_ComponentEnable.place(t.write_mask & 0xfu) | reg::kRbMrtControl_DitherMode.place(dither);
  if (is_integer(format)) return base | reg::kRbMrtControl_RopCode.place(enums::a3xx_rop_code::kRopCopy);   // 16: no blending, no READ_DEST
  const uint32_t rop = b.logic_op ? b.rop : enums::a3xx_rop_code::kRopCopy;
  const bool read_dest = t.blend || (b.logic_op && rop_reads_dest(rop)) || partial_write_reads_dest(format, t.write_mask);
  return base | reg::kRbMrtControl_RopCode.place(rop) | reg::kRbMrtControl_Blend.place(t.blend) |
         reg::kRbMrtControl_Blend2.place(t.blend && blend2_allowed(format)) | reg::kRbMrtControl_ReadDestEnable.place(read_dest);
}

uint32_t mrt_blend_control(const BlendState& b, uint32_t target, Format format) {
  if (target >= kMaxColourTargets || !render_format_supported(format)) return 0;
  const BlendTarget& t = b.target[target];
  const bool blend = t.blend && !is_integer(format);
  const uint32_t one = enums::adreno_rb_blend_factor::kFactorOne, zero = enums::adreno_rb_blend_factor::kFactorZero;
  return reg::kRbMrtBlendControl_RgbSrcFactor.place(blend ? t.rgb_src : one) | reg::kRbMrtBlendControl_RgbDestFactor.place(blend ? t.rgb_dst : zero) |
         reg::kRbMrtBlendControl_RgbBlendOpcode.place(blend ? t.rgb_op : 0u) | reg::kRbMrtBlendControl_AlphaSrcFactor.place(blend ? t.alpha_src : one) |
         reg::kRbMrtBlendControl_AlphaDestFactor.place(blend ? t.alpha_dst : zero) |
         reg::kRbMrtBlendControl_AlphaBlendOpcode.place(blend ? t.alpha_op : 0u) | reg::kRbMrtBlendControl_ClampEnable.place(blend_needs_clamp(format));
}

void emit_blend(StreamWriter& out, const BlendState& b, const RenderTargetFormat (&targets)[kMaxColourTargets]) {
  bool ok = b.rop <= 15;
  for (const BlendTarget& t : b.target)
    ok = ok && valid_factor(t.rgb_src) && valid_factor(t.rgb_dst) && valid_factor(t.alpha_src) && valid_factor(t.alpha_dst) && t.rgb_op <= 4 && t.alpha_op <= 4;
  if (!check(out, ok)) [[unlikely]] return;
  for (uint32_t n = 0; n < kMaxColourTargets; ++n) {
    out.write_register(reg::kRbMrtControl.at(n), mrt_control(b, n, targets[n].format));
    out.write_register(reg::kRbMrtBlendControl.at(n), mrt_blend_control(b, n, targets[n].format));
  }
  uint32_t colour[4];
  for (uint32_t c = 0; c < 4; ++c) colour[c] = reg::kRbBlendRed_Uint.place(float_to_unorm8(b.color[c])) | reg::kRbBlendRed_Float.place(float_to_half(b.color[c]));
  out.write_registers(reg::kRbBlendRed, ArrayView<const uint32_t>(colour, 4));
}

}  // namespace hardware::adreno_a3xx
