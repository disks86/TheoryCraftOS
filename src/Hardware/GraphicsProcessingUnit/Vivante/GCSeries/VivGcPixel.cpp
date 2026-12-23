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

#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcPixel.hpp"
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcRegisters.hpp"

namespace hardware::viv_gc {

namespace {

using namespace reg;

constexpr uint32_t kFirstExtFormat = 0x11;           // PE codes from here go in FORMAT_EXT
constexpr uint32_t kLogicOpBase = 0x000E4000;        // bits of unknown meaning the vendor driver sets
constexpr uint32_t kDepthNormalize16 = 0x477FFF00;   // 65535.0
constexpr uint32_t kDepthNormalize24 = 0x4B7FFFFF;   // 16777215.0
constexpr uint32_t kNoDither = 0xFFFFFFFF;
constexpr uint32_t kDepthCodeD24s8 = 0x10;           // the format table's depth code (DEPTH_FORMAT already at bit 4)

// The MSAA tables of section 11.
constexpr uint32_t kMsaa2xE10 = 0x0000AA22;
constexpr uint32_t kMsaa4xE10[3] = {0xEAA26E26, 0xE6AE622A, 0xAAA22A22};
constexpr uint32_t kCentroid2x[4] = {0x66AA2288, 0x88558800, 0x88881100, 0x33888800};
constexpr uint32_t kCentroid4x[12] = {0x4A6E2688, 0x888888A2, 0x888888EA, 0x888888C6, 0x46622A88, 0x888888AE, 0x888888E6, 0x888888CA,
                                      0x262A2288, 0x886688A2, 0x888866AA, 0x668888A6};

bool refuse(VivGcCommandWriter& w) {
  w.fail();
  return false;
}

bool feature_ok(const VivGc3dCaps& caps, const FormatCode& code) { return code.present && (code.needs == kNoFeature || caps.has(code.needs)); }

uint32_t max_render_targets(const VivGc3dCaps& caps) { return caps.halti_at_least(2) ? 8 : caps.halti_at_least(0) ? 4 : 1; }

// Pre-HALTI cores and GC880 have one colour and one depth address; the others one per pipe.
bool per_pipe_addresses(const VivGc3dCaps& caps) { return caps.halti_at_least(0) && caps.model != kModelGc880; }

bool super(Tiling t) { return is_super(t); }

// A split layout needs two pipes; with two pipes and no SINGLE_BUFFER the PE needs one.
bool layout_usable(const VivGc3dCaps& caps, Tiling tiling) {
  const bool split_core = caps.pixel_pipes > 1 && !caps.has(MesaFeature::SingleBuffer);
  return is_split(tiling) ? split_core : !split_core || tiling == Tiling::Linear;
}

uint32_t blend_config(const VivGcBlendTarget& b) {
  // Every field written (all _MASK bits clear).
  return (b.enable ? kPeAlphaConfig_BlendEnableColor.mask() : 0) | kPeAlphaConfig_SrcFuncColor.place(b.src_rgb) |
         kPeAlphaConfig_DstFuncColor.place(b.dst_rgb) | kPeAlphaConfig_EqColor.place(b.eq_rgb) |
         (b.enable ? kPeAlphaConfig_BlendSeparateAlpha.mask() : 0) | kPeAlphaConfig_SrcFuncAlpha.place(b.src_alpha) |
         kPeAlphaConfig_DstFuncAlpha.place(b.dst_alpha) | kPeAlphaConfig_EqAlpha.place(b.eq_alpha);
}

bool blend_valid(const VivGcBlendTarget& b) {
  return b.src_rgb <= kBlendFuncOneMinusConstantColor && b.dst_rgb <= kBlendFuncOneMinusConstantColor && b.eq_rgb <= kBlendEqMax &&
         b.src_alpha <= kBlendFuncOneMinusConstantColor && b.dst_alpha <= kBlendFuncOneMinusConstantColor && b.eq_alpha <= kBlendEqMax;
}

bool stencil_valid(const VivGcStencilFace& f) { return f.fail <= kStencilOpDecrWrap && f.depth_fail <= kStencilOpDecrWrap && f.pass <= kStencilOpDecrWrap; }

}  // namespace

uint32_t pipe_address(const VivGc3dCaps& caps, const VivGcSurfaceDesc& surface, uint32_t pipe) {
  if (caps.has(MesaFeature::SingleBuffer) || caps.pixel_pipes <= 1) return surface.address;
  return surface.address + static_cast<uint32_t>(surface.layer_size() / caps.pixel_pipes * pipe);
}

Optional<uint32_t> pe_format(const VivGc3dCaps& caps, uint32_t format) {
  if (format >= kFormatCount) [[unlikely]] return {};
  uint32_t used = format;
  // RGBA16 integer targets render as R32G32_UINT without the fix.
  if ((format == kFormatR16g16b16a16Uint || format == kFormatR16g16b16a16Sint) && !caps.has(MesaFeature::PeRgba16iFix)) used = kFormatR32g32Uint;
  const FormatCode& code = kFormats[used].pe;
  if (!feature_ok(caps, code)) [[unlikely]] return {};
  return uint32_t(code.code);
}

bool emit_msaa(VivGcCommandWriter& w, const VivGc3dCaps& caps, uint32_t samples) {
  uint32_t config = kGlMultiSampleConfig_MsaaSamples.place(kGlMultiSampleConfig_MsaaSamples_None);
  uint32_t e10[4] = {};
  uint32_t centroid[16] = {};
  if (samples == 2 || samples == 4) {
    if (!caps.has(MesaFeature::Msaa)) [[unlikely]] return refuse(w);
    if (samples == 2) {
      config = kGlMultiSampleConfig_MsaaSamples.place(kGlMultiSampleConfig_MsaaSamples_2x);
      e10[0] = kMsaa2xE10;
      for (uint32_t i = 0; i < 4; ++i) centroid[i] = kCentroid2x[i];
    } else {
      config = kGlMultiSampleConfig_MsaaSamples.place(kGlMultiSampleConfig_MsaaSamples_4x) | kGlMultiSampleConfig_MsaaEnables.place(0xF);
      for (uint32_t i = 0; i < 3; ++i) e10[i] = kMsaa4xE10[i];
      for (uint32_t i = 0; i < 12; ++i) centroid[i] = kCentroid4x[i];
    }
  } else if (samples != 1) [[unlikely]] {
    return refuse(w);
  }
  w.load_state(kGlMultiSampleConfig, config);
  w.load_state(kRaMultisampleUnk00e04, 0);
  w.load_states(kRaMultisampleUnk00e10.at(0), ArrayView<const uint32_t>(e10));
  w.load_states(kRaCentroidTable.at(0), ArrayView<const uint32_t>(centroid));
  return w.ok();
}

bool emit_pixel_state(VivGcCommandWriter& w, const VivGc3dCaps& caps, const VivGcPixelState& s) {
  const uint64_t targets = s.colors.size();
  if (targets > max_render_targets(caps) || (s.samples != 1 && s.samples != 2 && s.samples != 4)) [[unlikely]] return refuse(w);
  if (s.samples > 1 && !caps.has(MesaFeature::Msaa)) [[unlikely]] return refuse(w);
  if (targets == 0 && s.dummy_address == 0) [[unlikely]] return refuse(w);
  if (!stencil_valid(s.zsa.front) || !stencil_valid(s.zsa.back)) [[unlikely]] return refuse(w);
  if (s.logic_op && (!caps.has(MesaFeature::LogicOp) || s.rop > kLogicOpSet)) [[unlikely]] return refuse(w);
  const uint32_t pipes = per_pipe_addresses(caps) ? (caps.pixel_pipes < 2 ? 1 : 2) : 1;
  uint32_t rt_formats[8] = {};
  for (uint32_t i = 0; i < targets; ++i) {
    const VivGcColorTarget& t = s.colors[i];
    const Optional<uint32_t> code = pe_format(caps, t.surface.format);
    if (!code.has_value() || t.surface.samples != s.samples || !layout_usable(caps, t.surface.tiling) || !blend_valid(s.blend[i])) [[unlikely]] {
      return refuse(w);
    }
    if (i > 0 && t.write_mask != 0xF && !caps.halti_at_least(5)) [[unlikely]] return refuse(w);
    if (t.surface.stride > kRtConfigStrideMask && i > 0) [[unlikely]] return refuse(w);
    rt_formats[i] = *code;
  }
  bool depth24 = false, stencil_only = false;
  if (s.depth) {
    if (s.depth->format >= kFormatCount || s.depth->samples != s.samples || !layout_usable(caps, s.depth->tiling)) [[unlikely]] return refuse(w);
    const FormatCode& code = kFormats[s.depth->format].depth;
    if (!feature_ok(caps, code)) [[unlikely]] return refuse(w);
    depth24 = code.code == kDepthCodeD24s8;
    stencil_only = s.depth->format == kFormatS8Uint;
  }

  // --- Colour target 0 (or the "no colour target" form).
  if (targets > 0) {
    const VivGcColorTarget& t = s.colors[0];
    const uint32_t code = rt_formats[0];
    uint32_t format = code < kFirstExtFormat ? kPeColorFormat_Format.place(code)
                                             : (kPeColorFormat_FormatExt.place(code) | kPeColorFormat_FormatMask.mask());
    format |= kPeColorFormat_Components.place(t.write_mask);
    if (super(t.surface.tiling)) {
      format |= kPeColorFormat_SuperTiled.mask();
      if (caps.has(MesaFeature::Cache128b256bperline)) format |= kPeColorFormat_SuperTiledNew.mask();
    }
    // OVERWRITE: nothing reads the destination; never on a compressed target without V4 compression (it breaks v1/v2 compression).
    const bool overwrite = s.samples <= 1 && !t.blend_reads_destination && !(t.compressed && !caps.has(MesaFeature::V4Compression));
    if (overwrite) format |= kPeColorFormat_Overwrite.mask();
    w.load_state(kPeColorFormat, format);
    w.load_state(kPeColorStride, t.surface.stride);
    if (per_pipe_addresses(caps)) {
      for (uint32_t p = 0; p < pipes; ++p) w.load_state(kPePipeColorAddr.at(p), pipe_address(caps, t.surface, p));
    } else {
      w.load_state(kPeColorAddr, t.surface.address);
    }
  } else {
    w.load_state(kPeColorFormat, kPeColorFormat_Overwrite.mask() | kPeColorFormat_Components.place(0));
    w.load_state(kPeColorStride, 0);
    if (per_pipe_addresses(caps)) {
      for (uint32_t p = 0; p < pipes; ++p) w.load_state(kPePipeColorAddr.at(p), s.dummy_address);
    } else {
      w.load_state(kPeColorAddr, s.dummy_address);
    }
  }

  // --- Render targets 1..7.
  for (uint32_t i = 1; i < targets; ++i) {
    const VivGcColorTarget& t = s.colors[i];
    uint32_t config = (t.surface.stride & kRtConfigStrideMask) | ((rt_formats[i] << 20) & kRtConfigFormatMask) | (t.surface.srgb ? kRtConfigSrgb : 0);
    if (super(t.surface.tiling)) {
      config |= kRtConfigSuperTiled;
      if (caps.has(MesaFeature::Cache128b256bperline)) config |= kRtConfigSuperTiledNew;
    }
    for (uint32_t p = 0; p < pipes; ++p) {
      const uint32_t address = pipe_address(caps, t.surface, p);
      w.load_state(caps.halti_at_least(2) ? kPeRtAddr8Pipe.at(i - 1, p) : kPeRtAddr4Pipe.at(i - 1, p), address);
    }
    w.load_state(caps.halti_at_least(2) ? kPeRtConfig8.at(i - 1) : kPeRtConfig4.at(i - 1), config);
  }

  // --- Depth.
  uint32_t depth_config = 0;
  if (s.depth) {
    depth_config = kPeDepthConfig_DepthMode.place(kPeDepthConfig_DepthMode_Z) |
                   kPeDepthConfig_DepthFormat.place(depth24 ? kPeDepthConfig_DepthFormat_D24s8 : kPeDepthConfig_DepthFormat_D16) |
                   (super(s.depth->tiling) ? kPeDepthConfig_SuperTiled.mask() : 0) | kPeDepthConfig_Unk18.mask();
    if (s.zsa.depth_test) depth_config |= kPeDepthConfig_DepthFunc.place(uint32_t(s.zsa.depth_func));
    else depth_config |= kPeDepthConfig_DepthFunc.place(uint32_t(CompareFunc::Always));
    if (s.zsa.depth_write) depth_config |= kPeDepthConfig_WriteEnable.mask();
    if (s.zsa.early_z && !caps.has(MesaFeature::NoEarlyZ)) depth_config |= kPeDepthConfig_EarlyZ.mask();
  } else {
    depth_config = kPeDepthConfig_DepthMode.place(kPeDepthConfig_DepthMode_None) | kPeDepthConfig_DepthFunc.place(uint32_t(CompareFunc::Always));
  }
  w.load_state(kPeDepthConfig, depth_config);
  w.load_state(kPeDepthNormalize, depth24 ? kDepthNormalize24 : kDepthNormalize16);
  w.load_state(kPeDepthStride, s.depth ? s.depth->stride : 0);
  if (s.depth) {
    if (per_pipe_addresses(caps)) {
      for (uint32_t p = 0; p < pipes; ++p) w.load_state(kPePipeDepthAddr.at(p), pipe_address(caps, *s.depth, p));
    } else {
      w.load_state(kPeDepthAddr, s.depth->address);
    }
  }
  w.load_state(kPeHdepthControl, kPeHdepthControl_Format.place(kPeHdepthControl_Format_Disabled));

  // --- Stencil and alpha test.
  const VivGcStencilFace& f = s.zsa.front;
  const VivGcStencilFace& b = s.zsa.two_sided ? s.zsa.back : s.zsa.front;
  w.load_state(kPeStencilOp, kPeStencilOp_FuncFront.place(uint32_t(f.func)) | kPeStencilOp_PassFront.place(f.pass) |
                                 kPeStencilOp_FailFront.place(f.fail) | kPeStencilOp_DepthFailFront.place(f.depth_fail) |
                                 kPeStencilOp_FuncBack.place(uint32_t(b.func)) | kPeStencilOp_PassBack.place(b.pass) |
                                 kPeStencilOp_FailBack.place(b.fail) | kPeStencilOp_DepthFailBack.place(b.depth_fail));
  const uint32_t mode = !s.zsa.stencil ? kPeStencilConfig_Mode_Disabled
                                       : (s.zsa.two_sided ? kPeStencilConfig_Mode_TwoSided : kPeStencilConfig_Mode_OneSided);
  w.load_state(kPeStencilConfig, kPeStencilConfig_Mode.place(mode) | kPeStencilConfig_RefFront.place(f.ref) |
                                     kPeStencilConfig_MaskFront.place(f.value_mask) | kPeStencilConfig_WriteMaskFront.place(f.write_mask));
  w.load_state(kPeStencilConfigExt, kPeStencilConfigExt_RefBack.place(b.ref));
  w.load_state(kPeStencilConfigExt2, kPeStencilConfigExt2_MaskBack.place(b.value_mask) | kPeStencilConfigExt2_WriteMaskBack.place(b.write_mask));
  w.load_state(kPeAlphaOp, (s.zsa.alpha_test ? kPeAlphaOp_AlphaTest.mask() : 0) | kPeAlphaOp_AlphaFunc.place(uint32_t(s.zsa.alpha_func)) |
                               kPeAlphaOp_AlphaRef.place(s.zsa.alpha_ref));

  // --- Blending (target 0 in the legacy states, 1..7 in the HALTI5 per-target states).
  const VivGcBlendColor& c = s.blend_color;
  w.load_state(kPeAlphaConfig, blend_config(s.blend[0]));
  w.load_state(kPeAlphaBlendColor, kPeAlphaBlendColor_B.place(c.b8) | kPeAlphaBlendColor_G.place(c.g8) | kPeAlphaBlendColor_R.place(c.r8) |
                                       kPeAlphaBlendColor_A.place(c.a8));
  const uint32_t ext0 = kPeAlphaColorExt0_B.place(c.b16) | kPeAlphaColorExt0_G.place(c.g16);
  const uint32_t ext1 = kPeAlphaColorExt1_R.place(c.r16) | kPeAlphaColorExt1_A.place(c.a16);
  w.load_state(kPeAlphaColorExt0, ext0);
  w.load_state(kPeAlphaColorExt1, ext1);
  if (caps.halti_at_least(5)) {
    for (uint32_t i = 1; i < targets; ++i) {
      const VivGcColorTarget& t = s.colors[i];
      const bool overwrite = s.samples <= 1 && !t.blend_reads_destination && !(t.compressed && !caps.has(MesaFeature::V4Compression));
      w.load_state(kPeHalti5RtColormask.at(i - 1), kPeHalti5RtColormask_Components.place(t.write_mask) |
                                                       (overwrite ? kPeHalti5RtColormask_Overwrite.mask() : 0));
      w.load_state(kPeHalti5RtAlphaOp.at(i - 1), (s.zsa.alpha_test ? kPeHalti5RtAlphaOp_AlphaTest.mask() : 0) |
                                                     kPeHalti5RtAlphaOp_AlphaFunc.place(uint32_t(s.zsa.alpha_func)) |
                                                     kPeHalti5RtAlphaOp_AlphaRef.place(s.zsa.alpha_ref_half));
      w.load_state(kPeHalti5RtAlphaConfig.at(i - 1), blend_config(s.blend[i]));
      w.load_state(kPeHalti5RtAlphaColorExt0.at(i - 1), ext0);
      w.load_state(kPeHalti5RtAlphaColorExt1.at(i - 1), ext1);
    }
  } else {
    for (uint32_t i = 1; i < targets; ++i) {
      // Before HALTI5 one blend state serves every target.
      if (blend_config(s.blend[i]) != blend_config(s.blend[0])) [[unlikely]] return refuse(w);
    }
  }
  const uint32_t dither[2] = {kNoDither, kNoDither};
  w.load_states(kPeDither.at(0), ArrayView<const uint32_t>(dither));

  // --- PE_LOGIC_OP.
  const uint32_t op = s.logic_op ? s.rop : kLogicOpCopy;
  uint32_t logic = kLogicOpBase | kPeLogicOp_Op.place(op);
  const bool linear = targets > 0 && s.colors[0].surface.tiling == Tiling::Linear;
  if (linear) {
    logic |= kPeLogicOp_SingleBuffer.place(1);
  } else if (caps.has(MesaFeature::SingleBuffer)) {
    const bool narrow = (targets > 0 && s.colors[0].surface.bpp == 2) || stencil_only;
    logic |= kPeLogicOp_SingleBuffer.place(narrow ? 3 : 2);
  }
  if (stencil_only) logic |= kPeLogicOp_Unk20.place(1);
  if (caps.has(MesaFeature::SmallMsaa) && s.samples == 4) logic |= kPeLogicOp_Unk24.place(5);
  w.load_state(kPeLogicOp, logic);
  return w.ok();
}

}  // namespace hardware::viv_gc
