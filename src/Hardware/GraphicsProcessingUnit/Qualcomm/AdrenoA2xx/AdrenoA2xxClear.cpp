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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxClear.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxRegisters.hpp"

namespace hardware::adreno_a2xx {

namespace {

namespace cf = reg::e::adreno_compare_func;
constexpr uint32_t kMaxScissor = 0x7FFF;
constexpr uint32_t kLrzVscClear = 0x84, kReuseClear = 0x28F, kReuseDefault = 0x3B;
constexpr uint32_t kStencilMaskHigh = 0xFF000000u;
constexpr uint32_t kFastClearLineBytes = 1024, kFastClearSurfaceInfo = 0x8000 | 32;   // MSAA_SAMPLES 2 (4x), pitch 32
constexpr uint32_t kFastClearMsaaSamples = 3;

uint32_t scissor(uint32_t x, uint32_t y) { return reg::kPaScWindowScissorBr_X.place(x) | reg::kPaScWindowScissorBr_Y.place(y); }
uint32_t stencil_ref_mask(uint32_t ref) {
  return kStencilMaskHigh | reg::kRbStencilrefmask_Stencilwritemask.place(0xFF) | reg::kRbStencilrefmask_Stencilref.place(ref);
}

// The common clear state (11 "Clears") after the solid-colour program and the helper vertices.
void emit_common(StreamWriter& out, const InternalPrograms& programs, uint32_t helper_address, bool color, bool depth, bool stencil, bool msaa,
                 uint32_t scissor_w, uint32_t scissor_h, uint32_t viewport_x, uint32_t viewport_y) {
  emit_program(out, programs.solid_vs, programs.solid_ps);
  emit_helper_vertices(out, helper_address);
  set_context_register(out, reg::kVgtIndxOffset, 0);
  out.write_register(reg::kTcCntlStatus, reg::kTcCntlStatus_L2Invalidate.place(1));
  set_context_register(out, reg::kRbDepthcontrol, clear_depth_control(depth, stencil));
  set_context_register(out, reg::kRbColorcontrol, clear_color_control());
  set_context_register(out, reg::kPaClClipCntl, 0);
  set_context_register(out, reg::kPaSuScModeCntl, clear_mode_control(msaa));
  set_context_register(out, reg::kPaScAaMask, 0xFFFF);
  set_context_register(out, reg::kRbColorMask, color ? 0xFu : 0u);
  set_context_register(out, reg::kRbBlendControl, 0);
  const uint32_t window[2] = {scissor(0, 0), scissor(scissor_w, scissor_h)};
  set_context_registers(out, reg::kPaScWindowScissorTl, ArrayView<const uint32_t>(window, 2));
  const uint32_t viewport[4] = {viewport_x, viewport_x, viewport_y, viewport_y};   // XSCALE, XOFFSET, YSCALE, YOFFSET
  set_context_registers(out, reg::kPaClVportXscale, ArrayView<const uint32_t>(viewport, 4));
}

void draw_rect_a20x(StreamWriter& out) {
  draw_a20x(out, a20x_initiator(Primitive::RectList, IndexSource::AutoIndex, IndexSize::Bits16, 3));
  out.wait_for_idle();   // A20x: after every draw (11 "Draw packets")
}

// PS C0 = the four bytes of `value` / 255 (byte i in component i).
void emit_byte_color(StreamWriter& out, uint32_t value) {
  uint32_t c[4];
  for (uint32_t i = 0; i < 4; ++i) c[i] = float_bits_of_ratio((value >> (8 * i)) & 0xFFu, 255);
  set_constant(out, ConstantSpace::Alu, alu_constant_offset(kPsConstantBase, 0), ArrayView<const uint32_t>(c, 4));
}

bool request_valid(const ClearRequest& r) {
  bool ok = (r.color | r.depth | r.stencil) && r.width >= 1 && r.width <= kMaxScissor && r.height >= 1 && r.height <= kMaxScissor;
  ok &= !r.depth || unit_float_times(r.depth_bits, 1).has_value();
  ok &= !(r.stencil && r.depth_format == DepthFormat::D16);   // a 16-bit depth buffer has no stencil
  return ok;
}

}  // namespace

uint32_t clear_depth_control(bool depth, bool stencil) {
  namespace so = reg::e::adreno_stencil_op;
  uint32_t v = 0;
  if (depth) {
    v |= reg::kRbDepthcontrol_Zfunc.place(cf::kFuncAlways) | reg::kRbDepthcontrol_ZEnable.place(1) | reg::kRbDepthcontrol_ZWriteEnable.place(1) |
         reg::kRbDepthcontrol_EarlyZEnable.place(1);
  }
  if (stencil) {
    v |= reg::kRbDepthcontrol_Stencilfunc.place(cf::kFuncAlways) | reg::kRbDepthcontrol_StencilEnable.place(1) |
         reg::kRbDepthcontrol_Stencilzpass.place(so::kStencilReplace);
  }
  return v;
}

uint32_t clear_color_control() {
  return reg::kRbColorcontrol_AlphaFunc.place(cf::kFuncAlways) | reg::kRbColorcontrol_BlendDisable.place(1) | reg::kRbColorcontrol_RopCode.place(12) |
         reg::kRbColorcontrol_DitherMode.place(reg::e::adreno_rb_dither_mode::kDitherDisable) |
         reg::kRbColorcontrol_DitherType.place(reg::e::a2xx_rb_dither_type::kDitherPixel);
}

uint32_t clear_mode_control(bool msaa) {
  namespace d = reg::e::adreno_pa_su_sc_draw;
  return reg::kPaSuScModeCntl_ProvokingVtxLast.place(1) | reg::kPaSuScModeCntl_FrontPtype.place(d::kPcDrawTriangles) |
         reg::kPaSuScModeCntl_BackPtype.place(d::kPcDrawTriangles) | reg::kPaSuScModeCntl_MsaaEnable.place(msaa);
}

uint32_t a22x_clear_mask(DepthFormat format, bool depth, bool stencil) {
  if (format == DepthFormat::D16) return depth ? 0xFu : 0u;
  return (depth ? 0xEu : 0u) | (stencil ? 0x1u : 0u);
}

Optional<uint32_t> a22x_depth_clear_value(DepthFormat format, uint32_t depth_bits, uint8_t stencil) {
  const Optional<uint32_t> scaled = unit_float_times(depth_bits, format == DepthFormat::D16 ? 0xFFFFFFFFu : 0xFFFFFFu);
  if (!scaled) [[unlikely]] return {};
  return format == DepthFormat::D16 ? scaled.value() : scaled.value() << 8 | stencil;
}

void emit_clear(StreamWriter& out, const ChipInfo& chip, const ClearRequest& r, const InternalPrograms& programs, uint32_t helper_address) {
  if (!request_valid(r) || !programs.built() || (helper_address & 3u) != 0) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  const uint32_t vx = float_bits_of_ratio(r.width, 2), vy = float_bits_of_ratio(r.height, 2);
  emit_common(out, programs, helper_address, r.color, r.depth, r.stencil, false, r.width, r.height, vx, vy);
  if (chip.a22x()) {
    set_context_register(out, reg::kClearColor, r.color_rgba8);
    if (r.depth | r.stencil) {
      set_context_register(out, reg::kRbCopyControl,
                           reg::kRbCopyControl_DepthClearEnable.place(1) | reg::kRbCopyControl_ClearMask.place(a22x_clear_mask(r.depth_format, r.depth, r.stencil)));
      // The depth is checked above; without a depth clear the stencil-only value keeps depth 0 (its mask leaves depth alone).
      set_context_register(out, reg::kRbDepthClear, a22x_depth_clear_value(r.depth_format, r.depth ? r.depth_bits : 0, r.stencil_value).value_or(0));
    }
    const uint32_t bounds[2] = {3, 0};   // VGT_MAX_VTX_INDX, VGT_MIN_VTX_INDX
    set_context_registers(out, reg::kVgtMaxVtxIndx, ArrayView<const uint32_t>(bounds, 2));
    const uint32_t masks[2] = {stencil_ref_mask(0), stencil_ref_mask(0)};   // RB_STENCILREFMASK_BF, RB_STENCILREFMASK
    set_context_registers(out, reg::kRbStencilrefmaskBf, ArrayView<const uint32_t>(masks, 2));
    set_context_register(out, reg::kA220RbLrzVscControl, kLrzVscClear);
    set_context_register(out, reg::kVgtVertexReuseBlockCntl, kReuseClear);
    draw_a22x(out, a22x_initiator(Primitive::RectList, IndexSource::AutoIndex, IndexSize::Bits16), 3);
    set_context_register(out, reg::kRbCopyControl, 0);
    set_context_register(out, reg::kA220RbLrzVscControl, 0);
    set_context_register(out, reg::kVgtVertexReuseBlockCntl, kReuseDefault);
    return;
  }
  set_constant(out, ConstantSpace::Alu, alu_constant_offset(kPsConstantBase, 0), ArrayView<const uint32_t>(r.color_floats, 4));
  const uint32_t z[2] = {kFloatZero, r.depth ? r.depth_bits : kFloatZero};   // PA_CL_VPORT_ZSCALE, ZOFFSET
  set_context_registers(out, reg::kPaClVportZscale, ArrayView<const uint32_t>(z, 2));
  const uint32_t masks[2] = {stencil_ref_mask(r.stencil_value), stencil_ref_mask(r.stencil_value)};
  set_context_registers(out, reg::kRbStencilrefmaskBf, ArrayView<const uint32_t>(masks, 2));
  draw_rect_a20x(out);
}

// --- The A20x fast clear ---
bool fast_clear_usable(const ChipInfo& chip, const ClearRequest& r, const FastClearTile& tile) {
  if (!chip.a20x || !request_valid(r)) return false;
  const bool depth_stencil = r.depth | r.stencil;
  // Not for one of depth and stencil of a 24/8 buffer.
  if (depth_stencil && r.depth_format == DepthFormat::D24S8 && !(r.depth && r.stencil)) return false;
  const bool cpp_ok = (!r.color || tile.color_cpp == 2 || tile.color_cpp == 4) && (!depth_stencil || tile.depth_cpp == 2 || tile.depth_cpp == 4);
  const uint32_t depth_cpp = r.depth_format == DepthFormat::D16 ? 2u : 4u;
  return cpp_ok && (!depth_stencil || tile.depth_cpp == depth_cpp) && tile.bin_w >= 1 && tile.bin_h >= 1 && tile.bin_w <= kMaxBinWidth;
}

Optional<uint32_t> fast_clear_depth_value(DepthFormat format, uint32_t depth_bits, uint8_t stencil) {
  if (format == DepthFormat::D16) {
    const Optional<uint32_t> d = unit_float_times(depth_bits, 0xFFFF);
    if (!d) [[unlikely]] return {};
    return d.value() * 0x10001u;
  }
  const Optional<uint32_t> d = unit_float_times(depth_bits, 0xFFFFFF);
  if (!d) [[unlikely]] return {};
  return d.value() << 8 | stencil;
}

uint32_t fast_clear_passes(const ClearRequest& r, const FastClearTile& tile, uint32_t packed_color, FastClearPass (&passes)[2]) {
  const bool depth_stencil = r.depth | r.stencil;
  const uint32_t color = r.color ? fast_clear_color_value(packed_color, tile.color_cpp) : 0;
  const Optional<uint32_t> depth = depth_stencil ? fast_clear_depth_value(r.depth_format, r.depth ? r.depth_bits : 0, r.stencil_value) : Optional<uint32_t>(0u);
  if (!depth) [[unlikely]] return 0;
  const uint32_t pixels = tile.bin_w * tile.bin_h;   // at most 512 x 0x7fff
  uint32_t count = 0;
  if (r.color && depth_stencil && tile.color_cpp == tile.depth_cpp) {
    const uint32_t size = align_up(pixels * tile.color_cpp * 2, kGmemAlignFastClearBytes);
    passes[count++] = {size / kFastClearLineBytes, tile.gmem.color_base, tile.gmem.depth_base, color, depth.value()};
    return count;
  }
  if (r.color) {
    const uint32_t size = align_up(pixels * tile.color_cpp, kGmemAlignFastClearBytes);
    passes[count++] = {size / kFastClearLineBytes, tile.gmem.color_base, tile.gmem.color_base + size / 2, color, color};
  }
  if (depth_stencil) {
    const uint32_t size = align_up(pixels * tile.depth_cpp, kGmemAlignFastClearBytes);
    passes[count++] = {size / kFastClearLineBytes, tile.gmem.depth_base, tile.gmem.depth_base + size / 2, depth.value(), depth.value()};
  }
  return count;
}

void emit_fast_clear_a20x(StreamWriter& out, const ChipInfo& chip, const ClearRequest& r, const FastClearTile& tile, uint32_t packed_color,
                          const InternalPrograms& programs, uint32_t helper_address) {
  FastClearPass passes[2];
  const uint32_t count = fast_clear_usable(chip, r, tile) ? fast_clear_passes(r, tile, packed_color, passes) : 0;
  bool ok = count > 0 && programs.built() && (helper_address & 3u) == 0;
  for (uint32_t i = 0; i < count; ++i) {
    ok &= passes[i].lines <= kMaxScissor && passes[i].color_base % kLevelAlignBytes == 0 && passes[i].depth_base % kLevelAlignBytes == 0;
  }
  if (!ok) [[unlikely]] {
    out.reject(adreno_cs::WriterError::BadArgument);
    return;
  }
  // Both halves of every line are written, so depth and stencil writes and all colour channels are on.
  emit_common(out, programs, helper_address, true, true, true, true, kMaxScissor, kMaxScissor, kFloat4096, kFloat4096);
  set_context_register(out, reg::kPaScAaConfig, reg::kPaScAaConfig_MsaaNumSamples.place(kFastClearMsaaSamples));
  for (uint32_t i = 0; i < count; ++i) {
    const FastClearPass& p = passes[i];
    set_context_register(out, reg::kPaScScreenScissorBr, scissor(32, p.lines));
    const uint32_t surface[3] = {kFastClearSurfaceInfo,
                                 reg::kRbColorInfo_Base.place(p.color_base >> 12) | reg::kRbColorInfo_Format.place(reg::e::a2xx_colorformatx::kColorx8_8_8_8),
                                 reg::kRbDepthInfo_DepthBase.place(p.depth_base >> 12) |
                                     reg::kRbDepthInfo_DepthFormat.place(reg::e::adreno_rb_depth_format::kDepthx24_8)};
    set_context_registers(out, reg::kRbSurfaceInfo, ArrayView<const uint32_t>(surface, 3));
    emit_byte_color(out, p.color_value);
    const uint32_t z[2] = {kFloatZero, float_bits_of_ratio(p.depth_value >> 8, 0xFFFFFF)};
    set_context_registers(out, reg::kPaClVportZscale, ArrayView<const uint32_t>(z, 2));
    const uint32_t masks[2] = {stencil_ref_mask(p.depth_value & 0xFFu), stencil_ref_mask(p.depth_value & 0xFFu)};
    set_context_registers(out, reg::kRbStencilrefmaskBf, ArrayView<const uint32_t>(masks, 2));
    draw_rect_a20x(out);
  }
  set_context_register(out, reg::kPaScAaConfig, 0);
  // The tile's screen scissor from byte 60 of the helper buffer (written per tile by CP_MEM_WRITE), then the tile's surface registers.
  load_constant_context(out, helper_address, ConstantSpace::Register, reg::kPaScScreenScissorBr - kContextRegisterFirst, 1);
  const uint32_t surface[3] = {tile.surface_info, tile.color_info, tile.depth_info};
  set_context_registers(out, reg::kRbSurfaceInfo, ArrayView<const uint32_t>(surface, 3));
}

}  // namespace hardware::adreno_a2xx
