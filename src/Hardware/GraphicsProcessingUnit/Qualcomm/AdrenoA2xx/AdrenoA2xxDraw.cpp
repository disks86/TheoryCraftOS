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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxDraw.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxInternal.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

namespace {

namespace bf = reg::e::adreno_rb_blend_factor;
constexpr uint32_t kMaxScissor = 0x7FFF;
constexpr uint32_t kStencilMaskHigh = 0xFF000000u;
constexpr uint32_t kViewportOffsetConstant = 65, kViewportScaleConstant = 66;   // VS C65 / C66 (11 "Fixed-function state")
static_assert(kViewportScaleConstant == kViewportOffsetConstant + 1, "C65 and C66 are written in one packet");
constexpr uint32_t kStageConstants = 256;
constexpr uint32_t kMaxDrawCount = 0x80000000u;

// Whether `value` is one of an enumeration's defined values (the generated kValues lists).
template <typename List>
bool in_list(uint32_t value, const List& list) {
  bool found = false;
  for (const uint32_t v : list) found |= v == value;
  return found;
}

bool face_valid(const StencilFace& f) {
  return f.func <= 7 && f.fail <= 7 && f.zpass <= 7 && f.zfail <= 7;
}

bool blend_valid(const BlendState& b) {
  namespace bo = reg::e::a2xx_rb_blend_opcode;
  bool ok = in_list(b.color_src, bf::kValues) && in_list(b.color_dst, bf::kValues) && in_list(b.alpha_src, bf::kValues) &&
            in_list(b.alpha_dst, bf::kValues);
  ok &= in_list(b.color_op, bo::kValues) && in_list(b.alpha_op, bo::kValues);
  ok &= b.color_mask <= 0xF && b.rop <= 15;
  return ok;
}

uint32_t vec4_offset(ShaderStage stage, uint32_t n) { return alu_constant_offset(stage == ShaderStage::Pixel ? kPsConstantBase : kVsConstantBase, n); }

}  // namespace

uint32_t depth_control(const DepthStencilState& ds, bool ps_kills, bool alpha_test) {
  const bool early_z = ds.depth_test && !ps_kills && !alpha_test;
  uint32_t v = reg::kRbDepthcontrol_ZEnable.place(ds.depth_test) | reg::kRbDepthcontrol_ZWriteEnable.place(ds.depth_test && ds.depth_write) |
               reg::kRbDepthcontrol_EarlyZEnable.place(early_z) | reg::kRbDepthcontrol_Zfunc.place(ds.depth_test ? ds.depth_func : 7u);
  if (ds.stencil) {
    const StencilFace& f = ds.front;
    v |= reg::kRbDepthcontrol_StencilEnable.place(1) | reg::kRbDepthcontrol_Stencilfunc.place(f.func) | reg::kRbDepthcontrol_Stencilfail.place(f.fail) |
         reg::kRbDepthcontrol_Stencilzpass.place(f.zpass) | reg::kRbDepthcontrol_Stencilzfail.place(f.zfail);
    if (ds.two_sided) {
      const StencilFace& b = ds.back;
      v |= reg::kRbDepthcontrol_BackfaceEnable.place(1) | reg::kRbDepthcontrol_StencilfuncBf.place(b.func) |
           reg::kRbDepthcontrol_StencilfailBf.place(b.fail) | reg::kRbDepthcontrol_StencilzpassBf.place(b.zpass) |
           reg::kRbDepthcontrol_StencilzfailBf.place(b.zfail);
    }
  }
  return v;
}

uint32_t stencil_ref_mask(const StencilFace& f) {
  return kStencilMaskHigh | reg::kRbStencilrefmask_Stencilref.place(f.ref) | reg::kRbStencilrefmask_Stencilmask.place(f.mask) |
         reg::kRbStencilrefmask_Stencilwritemask.place(f.writemask);
}

uint32_t color_control(const BlendState& b, const AlphaTest& a) {
  namespace dm = reg::e::adreno_rb_dither_mode;
  return reg::kRbColorcontrol_AlphaFunc.place(a.enable ? a.func : 7u) | reg::kRbColorcontrol_AlphaTestEnable.place(a.enable) |
         reg::kRbColorcontrol_BlendDisable.place(!b.enable) | reg::kRbColorcontrol_RopCode.place(b.logic_op ? b.rop : 12u) |
         reg::kRbColorcontrol_DitherMode.place(b.dither ? dm::kDitherAlways : dm::kDitherDisable) |
         reg::kRbColorcontrol_DitherType.place(reg::e::a2xx_rb_dither_type::kDitherPixel);
}

uint32_t blend_control(const BlendState& b) {
  // SRC_ALPHA_SATURATE is min(As, 1 - Ad) for the colour channels and 1 for alpha, so ONE is the same alpha factor.
  const auto alpha_factor = [](uint8_t f) -> uint32_t { return f == bf::kFactorSrcAlphaSaturate ? bf::kFactorOne : f; };
  return reg::kRbBlendControl_ColorSrcblend.place(b.color_src) | reg::kRbBlendControl_ColorCombFcn.place(b.color_op) |
         reg::kRbBlendControl_ColorDestblend.place(b.color_dst) | reg::kRbBlendControl_AlphaSrcblend.place(alpha_factor(b.alpha_src)) |
         reg::kRbBlendControl_AlphaCombFcn.place(b.alpha_op) | reg::kRbBlendControl_AlphaDestblend.place(alpha_factor(b.alpha_dst));
}

uint32_t mode_control(const RasterState& r) {
  const bool dual = r.front_fill != FillMode::Triangles || r.back_fill != FillMode::Triangles;
  return reg::kPaSuScModeCntl_CullFront.place(r.cull_front) | reg::kPaSuScModeCntl_CullBack.place(r.cull_back) |
         reg::kPaSuScModeCntl_Face.place(r.front_clockwise) |
         reg::kPaSuScModeCntl_Polymode.place(dual ? reg::e::a2xx_pa_su_sc_polymode::kPolyDualmode : 0u) |
         reg::kPaSuScModeCntl_FrontPtype.place(static_cast<uint32_t>(r.front_fill)) |
         reg::kPaSuScModeCntl_BackPtype.place(static_cast<uint32_t>(r.back_fill)) | reg::kPaSuScModeCntl_PolyOffsetFrontEnable.place(r.offset_front) |
         reg::kPaSuScModeCntl_PolyOffsetBackEnable.place(r.offset_back) | reg::kPaSuScModeCntl_PolyOffsetParaEnable.place(r.offset_para) |
         reg::kPaSuScModeCntl_VtxWindowOffsetEnable.place(1) | reg::kPaSuScModeCntl_LineStippleEnable.place(r.line_stipple) |
         reg::kPaSuScModeCntl_ProvokingVtxLast.place(r.provoking_last);
}

Optional<uint32_t> half_size_field(uint32_t size_16ths) {
  const uint32_t half = size_16ths / 2;
  if (half > 0xFFFF) [[unlikely]] return {};
  return half;
}

uint32_t vtx_cntl(const RasterState& r) {
  namespace pc = reg::e::a2xx_pa_pixcenter;
  return reg::kPaSuVtxCntl_PixCenter.place(r.pixel_center_ogl ? pc::kPixcenterOgl : pc::kPixcenterD3d) |
         reg::kPaSuVtxCntl_QuantMode.place(reg::e::a2xx_pa_quantmode::kOneSixteenth);
}

uint32_t float_bits_times_two(uint32_t bits) {
  const uint32_t sign = bits & 0x80000000u, exponent = bits >> 23 & 0xFFu, mantissa = bits & 0x7FFFFFu;
  if (exponent == 0xFF) return bits;   // infinity, NaN
  if (exponent == 0) {
    // Zero stays; a subnormal doubles its mantissa, carrying into the exponent field when it reaches 2^23 (the smallest normal).
    return sign | mantissa << 1;
  }
  if (exponent == 0xFE) return sign | 0x7F800000u;   // overflow: infinity
  return sign | (exponent + 1) << 23 | mantissa;
}

bool draw_state_valid(const DrawState& s) {
  const RasterState& r = s.raster;
  const DepthStencilState& ds = s.depth_stencil;
  bool ok = s.scissor.x0 <= s.scissor.x1 && s.scissor.y0 <= s.scissor.y1 && s.scissor.x1 <= kMaxScissor && s.scissor.y1 <= kMaxScissor;
  ok &= static_cast<uint32_t>(r.front_fill) <= 2 && static_cast<uint32_t>(r.back_fill) <= 2;
  ok &= half_size_field(r.point_size_16ths).has_value() && half_size_field(r.point_min_16ths).has_value() &&
        half_size_field(r.point_max_16ths).has_value() && half_size_field(r.line_width_16ths).has_value();
  ok &= r.point_min_16ths <= r.point_max_16ths;
  ok &= ds.depth_func <= 7 && face_valid(ds.front) && face_valid(ds.back);
  ok &= s.alpha.func <= 7;
  ok &= blend_valid(s.blend);
  return ok;
}

void emit_draw_state(StreamWriter& out, const DrawState& s) {
  if (!draw_state_valid(s)) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  const ViewportState& v = s.viewport;
  const RasterState& r = s.raster;
  const uint32_t viewport[6] = {v.scale[0], v.offset[0], v.scale[1], v.offset[1], v.scale[2], v.offset[2]};
  set_context_registers(out, reg::kPaClVportXscale, ArrayView<const uint32_t>(viewport, 6));
  const uint32_t c65_c66[8] = {v.offset[0], v.offset[1], v.offset[2], 0, v.scale[0], v.scale[1], v.scale[2], 0};
  set_constant(out, ConstantSpace::Alu, alu_constant_offset(kVsConstantBase, kViewportOffsetConstant), ArrayView<const uint32_t>(c65_c66, 8));
  set_context_register(out, reg::kPaClVteCntl,
                       reg::kPaClVteCntl_VtxW0Fmt.place(1) | reg::kPaClVteCntl_VportXScaleEna.place(1) | reg::kPaClVteCntl_VportXOffsetEna.place(1) |
                           reg::kPaClVteCntl_VportYScaleEna.place(1) | reg::kPaClVteCntl_VportYOffsetEna.place(1) |
                           reg::kPaClVteCntl_VportZScaleEna.place(1) | reg::kPaClVteCntl_VportZOffsetEna.place(1));
  set_context_register(out, reg::kPaClClipCntl, reg::kPaClClipCntl_ClipDisable.place(r.clip_disable) | reg::kPaClClipCntl_DxClipSpaceDef.place(r.dx_clip_space));
  const uint32_t guard_band[4] = {kFloatOne, kFloatOne, kFloatOne, kFloatOne};
  set_context_registers(out, reg::kPaClGbVertClipAdj, ArrayView<const uint32_t>(guard_band, 4));
  const uint32_t scissor[2] = {reg::kPaScWindowScissorTl_X.place(s.scissor.x0) | reg::kPaScWindowScissorTl_Y.place(s.scissor.y0),
                               reg::kPaScWindowScissorBr_X.place(s.scissor.x1) | reg::kPaScWindowScissorBr_Y.place(s.scissor.y1)};
  set_context_registers(out, reg::kPaScWindowScissorTl, ArrayView<const uint32_t>(scissor, 2));
  set_context_register(out, reg::kPaSuScModeCntl, mode_control(r));
  const uint32_t slope = float_bits_times_two(r.offset_slope_bits);
  const uint32_t poly_offset[4] = {slope, r.offset_units_bits, slope, r.offset_units_bits};   // FRONT_SCALE, FRONT_OFFSET, BACK_SCALE, BACK_OFFSET
  set_context_registers(out, reg::kPaSuPolyOffsetFrontScale, ArrayView<const uint32_t>(poly_offset, 4));
  const uint32_t point = half_size_field(r.point_size_16ths).value_or(0);
  const uint32_t sizes[3] = {reg::kPaSuPointSize_Width.place(point) | reg::kPaSuPointSize_Height.place(point),
                             reg::kPaSuPointMinmax_Min.place(half_size_field(r.point_min_16ths).value_or(0)) |
                                 reg::kPaSuPointMinmax_Max.place(half_size_field(r.point_max_16ths).value_or(0)),
                             reg::kPaSuLineCntl_Width.place(half_size_field(r.line_width_16ths).value_or(0))};
  set_context_registers(out, reg::kPaSuPointSize, ArrayView<const uint32_t>(sizes, 3));
  set_context_register(out, reg::kPaSuVtxCntl, vtx_cntl(r));
  set_context_register(out, reg::kPaScLineStipple,
                       reg::kPaScLineStipple_LinePattern.place(r.stipple_pattern) | reg::kPaScLineStipple_RepeatCount.place(r.stipple_repeat));
  const DepthStencilState& ds = s.depth_stencil;
  set_context_register(out, reg::kRbDepthcontrol, depth_control(ds, s.ps_kills, s.alpha.enable));
  const StencilFace& back = ds.two_sided ? ds.back : ds.front;
  const uint32_t masks[2] = {stencil_ref_mask(back), stencil_ref_mask(ds.front)};   // RB_STENCILREFMASK_BF, RB_STENCILREFMASK
  set_context_registers(out, reg::kRbStencilrefmaskBf, ArrayView<const uint32_t>(masks, 2));
  set_context_register(out, reg::kRbAlphaRef, s.alpha.ref_bits);
  set_context_register(out, reg::kRbColorcontrol, color_control(s.blend, s.alpha));
  set_context_register(out, reg::kRbBlendControl, blend_control(s.blend));
  const uint32_t constant[4] = {s.blend.constant[0], s.blend.constant[1], s.blend.constant[2], s.blend.constant[3]};
  set_context_registers(out, reg::kRbBlendRed, ArrayView<const uint32_t>(constant, 4));
  set_context_register(out, reg::kRbColorMask, s.blend.color_mask);
}

void emit_vertex_buffers(StreamWriter& out, ArrayView<const VertexBuffer> buffers) {
  if (buffers.empty() || buffers.size() > kMaxVertexStreams) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  uint32_t words[kMaxVertexStreams * kVertexConstantDwords] = {};
  uint32_t i = 0;
  for (const VertexBuffer& b : buffers) {
    if (!vertex_constant(b.address, b.size_bytes, ArrayView<uint32_t>(words + i * kVertexConstantDwords, kVertexConstantDwords))) [[unlikely]] {
      out.reject(adreno_cs::WriterError::BadArgument);
      return;
    }
    ++i;
  }
  // The streams are consecutive in the fetch space (slot 20 sub-slot 0 onward), so one packet holds them all.
  set_constant(out, ConstantSpace::Fetch, vertex_constant_offset(kFirstVertexStreamSlot, 0),
               ArrayView<const uint32_t>(words, static_cast<uint64_t>(i) * kVertexConstantDwords));
}

void emit_texture_constants(StreamWriter& out, uint32_t first, ArrayView<const uint32_t> constants) {
  const uint64_t count = constants.size() / kTextureConstantDwords;
  if (constants.empty() || constants.size() % kTextureConstantDwords != 0 || first >= kMaxTextures || count > kMaxTextures - first) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  set_constant(out, ConstantSpace::Fetch, texture_constant_offset(first), constants);
}

void emit_shader_constants(StreamWriter& out, ShaderStage stage, uint32_t first, ArrayView<const uint32_t> vec4s) {
  const uint64_t count = vec4s.size() / 4;
  if (stage == ShaderStage::Shared || vec4s.empty() || vec4s.size() % 4 != 0 || first >= kStageConstants || count > kStageConstants - first)
      [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  set_constant(out, ConstantSpace::Alu, vec4_offset(stage, first), vec4s);
}

bool draw_call_valid(const ChipInfo& chip, const DrawCall& d) {
  const uint32_t prim = static_cast<uint32_t>(d.prim);
  bool ok = prim >= 1 && prim <= 13 && d.count >= 1 && d.count <= kMaxDrawCount;
  ok &= !(chip.a20x && d.prim == Primitive::LineLoop);   // LINELOOP is A22x only
  ok &= d.source == IndexSource::AutoIndex || d.source == IndexSource::Dma;
  ok &= static_cast<uint32_t>(d.index_size) <= 2 && static_cast<uint32_t>(d.face_cull) <= 3 && d.num_instances <= 0xFF;
  ok &= !(chip.a20x && d.num_instances != 0);   // the A20x initiator has no instance field
  ok &= !d.bounds_known || d.min_index <= d.max_index;
  DrawSplitter split(d.prim, 0, d.count);
  ok &= split.valid();
  if (d.source == IndexSource::AutoIndex) {
    ok &= d.first <= 0xFFFFFFFFu - (d.count - 1);   // VGT_INDX_OFFSET of every chunk fits
  } else {
    const uint64_t bytes = index_bytes(d.index_size);
    const uint64_t end = d.index_address + (uint64_t{d.first} + d.count) * bytes;
    ok &= d.index_address != 0 && d.index_address % bytes == 0 && end <= 0x100000000ull;
    ok &= !chip.a20x || (d.dummy_indices_address != 0 && (d.dummy_indices_address & 3u) == 0);
  }
  return ok;
}

void emit_draw(StreamWriter& out, const ChipInfo& chip, const DrawCall& d) {
  if (!draw_call_valid(chip, d)) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  const bool dma = d.source == IndexSource::Dma;
  const uint32_t bytes = index_bytes(d.index_size);
  DrawSplitter split(d.prim, 0, d.count);
  DrawChunk chunk;
  while (split.next(chunk)) {
    set_context_register(out, reg::kVgtIndxOffset, dma ? 0u : d.first + chunk.first);
    out.write_register(reg::kTcCntlStatus, reg::kTcCntlStatus_L2Invalidate.place(1));
    const uint32_t address = dma ? d.index_address + (d.first + chunk.first) * bytes : 0u;
    const uint32_t buffer_bytes = dma ? chunk.count * bytes : 0u;
    if (chip.a22x()) {
      out.wait_for_idle();
      const uint32_t bounds[2] = {d.bounds_known ? d.max_index : 0xFFFFFFFFu, d.bounds_known ? d.min_index : 0u};   // VGT_MAX_VTX_INDX, VGT_MIN_VTX_INDX
      set_context_registers(out, reg::kVgtMaxVtxIndx, ArrayView<const uint32_t>(bounds, 2));
      draw_a22x(out, a22x_initiator(d.prim, d.source, d.index_size, false, d.num_instances), chunk.count, address, buffer_bytes);
      set_context_register(out, reg::kUnknown2010, 0);
      continue;
    }
    if (dma) a20x_dma_workaround(out, d.dummy_indices_address);
    draw_a20x(out, a20x_initiator(d.prim, d.source, d.index_size, chunk.count, d.face_cull), address, buffer_bytes);
    out.wait_for_idle();
  }
}

}  // namespace hardware::adreno_a2xx
