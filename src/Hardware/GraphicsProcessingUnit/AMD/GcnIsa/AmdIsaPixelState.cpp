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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaPixelState.hpp"

namespace hardware::amd_isa {

namespace {

// The VGPRs of each SPI_PS_INPUT bit (11.2).
constexpr uint8_t kInputVgprs[ps_input::kCount] = {2, 2, 2, 3, 2, 2, 2, 1, 1, 1, 1, 1, 1, 1, 1, 1};

constexpr uint8_t kExportTargetMrt0 = 0, kExportTargetNull = 9;

// The ENA/ADDR field of each input bit, in bit order (the companion names them; the bits are the same on every level).
constexpr RegField kInputFields[ps_input::kCount] = {
    RegField::PerspSampleEna, RegField::PerspCenterEna, RegField::PerspCentroidEna, RegField::PerspPullModelEna,
    RegField::LinearSampleEna, RegField::LinearCenterEna, RegField::LinearCentroidEna, RegField::LineStippleTexEna,
    RegField::PosXFloatEna, RegField::PosYFloatEna, RegField::PosZFloatEna, RegField::PosWFloatEna,
    RegField::FrontFaceEna, RegField::AncillaryEna, RegField::SampleCoverageEna, RegField::PosFixedPtEna,
};

constexpr RegField kColFields[8] = {RegField::Col0ExportFormat, RegField::Col1ExportFormat, RegField::Col2ExportFormat,
                                    RegField::Col3ExportFormat, RegField::Col4ExportFormat, RegField::Col5ExportFormat,
                                    RegField::Col6ExportFormat, RegField::Col7ExportFormat};

// The ps registers bind through the PS layout of the level (none on GFX11.7, GFX12.5, GFX13).
Optional<RegLevel> ps_level(const IsaTarget& t) { return layout_level(t, HwStage::Ps); }

bool is_gfx12(const IsaTarget& t) { return t.level == GfxLevel::Gfx12; }

ProgramStatus register_error(const RegisterBuilder& b, ShaderReg reg, ProgramError* error) {
  if (error) *error = ProgramError{reg, b.failed_field(), b.status()};
  return ProgramStatus::Register;
}

// Builds the ENA or ADDR value bit by bit through the table, so a level whose layout moved a bit is caught.
bool input_value(ShaderReg reg, uint32_t bits, uint32_t coverage_select, RegisterBuilder* b) {
  for (uint32_t i = 0; i < ps_input::kCount; ++i) b->set(kInputFields[i], (bits >> i) & 1u);
  if (reg == ShaderReg::SpiPsInputEna) b->set_if_nonzero(RegField::CoverageToShaderSelect, coverage_select);
  return b->status() == RegStatus::Ok;
}

}  // namespace

uint32_t ps_input_vgprs(uint32_t bit) { return bit < ps_input::kCount ? kInputVgprs[bit] : 0u; }

PsInputLayout ps_input_layout(uint32_t addr) {
  PsInputLayout layout;
  uint8_t next = 0;
  for (uint32_t i = 0; i < ps_input::kCount; ++i) {
    const bool on = ((addr >> i) & 1u) != 0;
    layout.first_vgpr[i] = on ? next : PsInputLayout::kNoVgpr;
    next = static_cast<uint8_t>(next + (on ? kInputVgprs[i] : 0u));
  }
  layout.vgpr_count = next;
  return layout;
}

Optional<PsInputs> ps_inputs_for(const IsaTarget& t, uint32_t used) {
  if (!ps_level(t)) [[unlikely]] return {};
  if ((used & ~ps_input::kAll) != 0) [[unlikely]] return {};
  uint32_t bits = used;
  if ((bits & ps_input::kPosWFloat) != 0 && (bits & ps_input::kPerspective) == 0) bits |= ps_input::kPerspCenter;
  if ((bits & ps_input::kRequiredAny) == 0) bits |= is_gfx12(t) ? ps_input::kPerspCenter : ps_input::kLineStippleTex;
  return PsInputs{bits, bits};
}

ProgramStatus check_ps_inputs(const IsaTarget& t, const PsInputs& in) {
  if (!ps_level(t)) [[unlikely]] return ProgramStatus::NotOnLevel;
  if (((in.ena | in.addr) & ~ps_input::kAll) != 0) [[unlikely]] return ProgramStatus::NotAllowed;
  if ((in.ena & ~in.addr) != 0) [[unlikely]] return ProgramStatus::NotAllowed;   // the layout has no slot for an enabled input
  if ((in.ena & ps_input::kRequiredAny) == 0) [[unlikely]] return ProgramStatus::NotAllowed;
  if ((in.ena & ps_input::kPosWFloat) != 0 && (in.ena & ps_input::kPerspective) == 0) [[unlikely]] return ProgramStatus::NotAllowed;
  return ProgramStatus::Ok;
}

ProgramStatus build_ps_input_registers(const IsaTarget& t, const PsInputs& in, uint32_t coverage_select, PsInputRegisters* out,
                                       ProgramError* error) {
  const ProgramStatus check = check_ps_inputs(t, in);
  if (check != ProgramStatus::Ok) [[unlikely]] return check;
  const RegLevel level = *ps_level(t);
  RegisterBuilder ena(ShaderReg::SpiPsInputEna, level);
  if (!input_value(ShaderReg::SpiPsInputEna, in.ena, coverage_select, &ena)) [[unlikely]]
    return register_error(ena, ShaderReg::SpiPsInputEna, error);
  RegisterBuilder addr(ShaderReg::SpiPsInputAddr, level);
  if (!input_value(ShaderReg::SpiPsInputAddr, in.addr, 0, &addr)) [[unlikely]]
    return register_error(addr, ShaderReg::SpiPsInputAddr, error);
  *out = PsInputRegisters{RegWrite{ena.address(), *ena.value(), ShaderReg::SpiPsInputEna},
                          RegWrite{addr.address(), *addr.value(), ShaderReg::SpiPsInputAddr}};
  return ProgramStatus::Ok;
}

PsAncillary decode_ps_ancillary(const IsaTarget& t, uint32_t v) {
  const uint32_t layer_mask = at_least(t, GfxLevel::Gfx12) ? 0x3FFFu : 0x1FFFu;
  return PsAncillary{static_cast<uint8_t>((v >> 2) & 3u), static_cast<uint8_t>((v >> 4) & 3u), static_cast<uint8_t>((v >> 8) & 0xFu),
                     static_cast<uint16_t>((v >> 16) & layer_mask)};
}

bool ps_front_facing(uint32_t bits) {
  // > 0.0f: sign clear and not +0. NaN is not greater than zero.
  const bool positive = (bits & 0x80000000u) == 0;
  const uint32_t magnitude = bits & 0x7FFFFFFFu;
  const bool nan = magnitude > 0x7F800000u;
  return positive & (magnitude != 0) & !nan;
}

Optional<uint8_t> ps_iter_mask(uint32_t samples) {
  switch (samples) {
    case 1: return uint8_t{0xFF};
    case 2: return uint8_t{0x55};
    case 4: return uint8_t{0x11};
    case 8: return uint8_t{0x01};
    default: return {};
  }
}

const char* spi_export_format_name(SpiExportFormat f) {
  switch (f) {
    case SpiExportFormat::Zero: return "ZERO";
    case SpiExportFormat::R32: return "32_R";
    case SpiExportFormat::GR32: return "32_GR";
    case SpiExportFormat::AR32: return "32_AR";
    case SpiExportFormat::Fp16Abgr: return "FP16_ABGR";
    case SpiExportFormat::Unorm16Abgr: return "UNORM16_ABGR";
    case SpiExportFormat::Snorm16Abgr: return "SNORM16_ABGR";
    case SpiExportFormat::Uint16Abgr: return "UINT16_ABGR";
    case SpiExportFormat::Sint16Abgr: return "SINT16_ABGR";
    case SpiExportFormat::Abgr32: return "32_ABGR";
  }
  return "?";
}

uint32_t cb_shader_mask_nibble(SpiExportFormat f) {
  switch (f) {
    case SpiExportFormat::Zero: return 0x0;
    case SpiExportFormat::R32: return 0x1;
    case SpiExportFormat::GR32: return 0x3;
    case SpiExportFormat::AR32: return 0x9;
    default: return 0xF;
  }
}

uint8_t export_channel_mask(const IsaTarget& t, SpiExportFormat f) {
  uint8_t mask = static_cast<uint8_t>(cb_shader_mask_nibble(f));
  if ((t.quirks & kQuirkExportChannel0) != 0) mask |= 1u;
  return mask;
}

SpiExportFormat z_export_format(const PsDepthOutputs& o) {
  if (o.sample_mask || (o.stencil && o.alpha_to_coverage)) return SpiExportFormat::Abgr32;
  if (o.stencil) return SpiExportFormat::GR32;
  if (o.alpha_to_coverage) return SpiExportFormat::AR32;
  if (o.depth) return SpiExportFormat::R32;
  return SpiExportFormat::Zero;
}

ProgramStatus build_ps_output_registers(const IsaTarget& t, SpiExportFormat z, const SpiExportFormat (&mrt)[8], PsOutputRegisters* out,
                                        ProgramError* error) {
  const Optional<RegLevel> level = ps_level(t);
  if (!level) [[unlikely]] return ProgramStatus::NotOnLevel;
  // MRTZ has only the 32-bit layouts (11.5).
  const bool z_ok = z == SpiExportFormat::Zero || z == SpiExportFormat::R32 || z == SpiExportFormat::GR32 || z == SpiExportFormat::AR32 ||
                    z == SpiExportFormat::Abgr32;
  if (!z_ok) [[unlikely]] return ProgramStatus::NotAllowed;
  RegisterBuilder zb(ShaderReg::SpiShaderZFormat, *level);
  zb.set(RegField::ZExportFormat, static_cast<uint32_t>(z));
  if (!zb.value()) [[unlikely]] return register_error(zb, ShaderReg::SpiShaderZFormat, error);
  RegisterBuilder cb(ShaderReg::SpiShaderColFormat, *level);
  uint32_t mask = 0;
  for (uint32_t i = 0; i < 8; ++i) {
    if (static_cast<uint32_t>(mrt[i]) > static_cast<uint32_t>(SpiExportFormat::Abgr32)) [[unlikely]] return ProgramStatus::NotAllowed;
    cb.set(kColFields[i], static_cast<uint32_t>(mrt[i]));
    mask |= cb_shader_mask_nibble(mrt[i]) << (4 * i);
  }
  if (!cb.value()) [[unlikely]] return register_error(cb, ShaderReg::SpiShaderColFormat, error);
  out->z_format = RegWrite{zb.address(), *zb.value(), ShaderReg::SpiShaderZFormat};
  out->col_format = RegWrite{cb.address(), *cb.value(), ShaderReg::SpiShaderColFormat};
  out->cb_shader_mask = mask;
  return ProgramStatus::Ok;
}

Optional<ExportArgs> empty_ps_export(const IsaTarget& t, const PsExportNeeds& n) {
  if (n.has_color_or_depth) return {};
  bool needed = below(t, GfxLevel::Gfx10);
  needed |= n.discard | n.pops | n.framebuffer_fetch | n.dual_source;
  needed |= n.dcc_decompress & (t.level == GfxLevel::Gfx11);
  if (!needed) return {};
  ExportArgs e;
  e.enable = 0;
  e.done = true;
  e.vm = below(t, GfxLevel::Gfx11);   // vm exists up to GFX10.3 (5.2.10)
  e.target = below(t, GfxLevel::Gfx11) ? kExportTargetNull : kExportTargetMrt0;
  return e;
}

ProgramStatus build_ps_input_control(const IsaTarget& t, uint32_t index, const PsInputControl& c, RegWrite* out, ProgramError* error) {
  const Optional<RegLevel> level = ps_level(t);
  if (!level) [[unlikely]] return ProgramStatus::NotOnLevel;
  if (index >= kPsInputControlCount) [[unlikely]] return ProgramStatus::TooMany;
  if (c.default_val > 3 || (!c.use_default && c.offset >= 0x20)) [[unlikely]] return ProgramStatus::NotAllowed;
  RegisterBuilder b(ShaderReg::SpiPsInputCntl0, *level);
  b.set(RegField::Offset, c.use_default ? 0x20u : c.offset)
      .set(RegField::DefaultVal, c.use_default ? c.default_val : 0u)
      .set(RegField::FlatShade, c.flat_shade)
      .set(RegField::PtSpriteTex, c.pt_sprite_tex)
      .set_if_nonzero(RegField::Fp16InterpMode, c.fp16_interp_mode)
      .set_if_nonzero(RegField::Attr0Valid, c.attr0_valid)
      .set_if_nonzero(RegField::Attr1Valid, c.attr1_valid)
      .set_if_nonzero(RegField::RotatePcPtr, c.rotate_pc_ptr)
      .set_if_nonzero(RegField::PrimAttr, c.prim_attr);
  if (!b.value()) [[unlikely]] return register_error(b, ShaderReg::SpiPsInputCntl0, error);
  *out = RegWrite{b.address() + 4 * index, *b.value(), ShaderReg::SpiPsInputCntl0};
  return ProgramStatus::Ok;
}

ProgramStatus build_ps_in_control(const IsaTarget& t, const PsInControl& c, PsInControlRegisters* out, ProgramError* error) {
  const Optional<RegLevel> level = ps_level(t);
  if (!level) [[unlikely]] return ProgramStatus::NotOnLevel;
  if (c.num_interp > 32 || c.num_prim_interp > 32) [[unlikely]] return ProgramStatus::TooMany;
  if (c.wave32 && below(t, GfxLevel::Gfx10)) [[unlikely]] return ProgramStatus::NotAllowed;
  // GFX11 (and GFX11.5, the same family) need PARAM_GEN when the shader has no inputs but uses LDS (11.5, Mesa's workaround).
  const bool gfx11 = t.level == GfxLevel::Gfx11 || t.level == GfxLevel::Gfx11_5;
  const bool param_gen = c.param_gen || (gfx11 && c.uses_lds && c.num_interp == 0 && c.num_prim_interp == 0);
  RegisterBuilder b(ShaderReg::SpiPsInControl, *level);
  b.set_if_nonzero(RegField::ParamGen, param_gen)
      .set_if_nonzero(RegField::PsW32En, c.wave32)
      .set_if_nonzero(RegField::BcOptimizeDisable, c.bc_optimize_disable);
  PsInControlRegisters r;
  if (is_gfx12(t)) {
    RegisterBuilder g(ShaderReg::SpiShaderGsOutConfigPs, *level);
    g.set(RegField::NumInterp, c.num_interp)
        .set(RegField::NumPrimInterp, c.num_prim_interp)
        .set(RegField::VsExportCount, c.vs_export_count)
        .set(RegField::PrimExportCount, c.prim_export_count)
        .set(RegField::NoPcExport, c.no_pc_export);
    if (!g.value()) [[unlikely]] return register_error(g, ShaderReg::SpiShaderGsOutConfigPs, error);
    r.writes[1] = RegWrite{g.address(), *g.value(), ShaderReg::SpiShaderGsOutConfigPs};
    r.count = 2;
  } else {
    if (c.vs_export_count != 0 || c.prim_export_count != 0 || c.no_pc_export) [[unlikely]] return ProgramStatus::NotAllowed;
    b.set(RegField::NumInterp, c.num_interp).set_if_nonzero(RegField::NumPrimInterp, c.num_prim_interp);
    r.count = 1;
  }
  if (!b.value()) [[unlikely]] return register_error(b, ShaderReg::SpiPsInControl, error);
  r.writes[0] = RegWrite{b.address(), *b.value(), ShaderReg::SpiPsInControl};
  *out = r;
  return ProgramStatus::Ok;
}

}  // namespace hardware::amd_isa
