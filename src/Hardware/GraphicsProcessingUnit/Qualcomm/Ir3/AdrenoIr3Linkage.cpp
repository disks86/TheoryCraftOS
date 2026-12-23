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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Linkage.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3StageRegisters.hpp"

namespace hardware::adreno_ir3 {
namespace {

using stage_reg::RegField;
namespace sr = stage_reg;

constexpr uint32_t kFullMask = 0xffffffffu;

constexpr bool is_a6xx(const ChipInfo& chip) { return chip.generation == Generation::A6xx; }
constexpr bool is_a8xx(const ChipInfo& chip) { return chip.generation == Generation::A8xx; }

constexpr uint32_t place(RegField field, uint32_t value) { return static_cast<uint32_t>(field.place(value)); }
constexpr uint32_t mask_of(RegField field) { return static_cast<uint32_t>(field.mask()); }

// A regid that names `components` consecutive GPR components (r0.x-r47.w), or "not used".
constexpr bool gpr_span_ok(uint8_t id, uint32_t components) {
  return id == kRegNotUsed || static_cast<uint32_t>(id) + components <= kRegSharedFirst;
}
constexpr bool used(uint8_t id) { return id != kRegNotUsed; }

// The highest set bit + 1 of a 4-bit component mask (0 for none).
constexpr uint32_t mask_span(uint8_t mask) {
  return (mask & 8) ? 4 : (mask & 4) ? 3 : (mask & 2) ? 2 : (mask & 1) ? 1 : 0;
}

[[nodiscard]] bool write(AdrenoIr3StateSink& sink, uint32_t offset, uint32_t value, uint32_t mask = kFullMask) {
  return sink.write_register(offset, value, mask);
}

}  // namespace

// --- vertex inputs ------------------------------------------------------------------------------------------------------------------------

ProgramStatus write_vertex_attributes(const ChipInfo& chip, ArrayView<const VertexAttribute> attributes, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  if (attributes.size() > sr::kVfdDestCntlInstrCount) [[unlikely]] return ProgramStatus::BadArgument;
  uint32_t index = 0;
  for (const VertexAttribute& a : attributes) {
    if (a.writemask == 0 || a.writemask > 0xf || !gpr_span_ok(a.regid, mask_span(a.writemask)) || a.regid == kRegNotUsed) [[unlikely]] {
      return ProgramStatus::BadArgument;
    }
    const uint32_t value = place(sr::kVfdDestCntlInstr_Writemask, a.writemask) | place(sr::kVfdDestCntlInstr_Regid, a.regid);
    if (!write(sink, sr::kVfdDestCntlInstr + index * sr::kVfdDestCntlInstrStride, value)) [[unlikely]] return ProgramStatus::SinkRefused;
    ++index;
  }
  return ProgramStatus::Ok;
}

ProgramStatus vertex_system_value_registers(const VertexSystemValues& v, uint32_t (&out)[6]) {
  const uint8_t ids[] = {v.vertex_id,  v.instance_id,  v.primitive_id, v.view_id,    v.hs_rel_patch_id, v.invocation_id, v.ds_primitive_id,
                         v.ds_rel_patch_id, v.tess_x, v.tess_y, v.ds_view_id, v.gs_header, v.gs_view_id};
  for (const uint8_t id : ids) {
    if (!gpr_span_ok(id, 1)) [[unlikely]] return ProgramStatus::BadArgument;
  }
  // The byte layout of VFD_CNTL_1-6 (section 11.3.1): four regids per register at bits 7:0, 15:8, 23:16, 31:24.
  const auto pack = [](uint8_t a, uint8_t b, uint8_t c, uint8_t d) {
    return static_cast<uint32_t>(a) | (static_cast<uint32_t>(b) << 8) | (static_cast<uint32_t>(c) << 16) | (static_cast<uint32_t>(d) << 24);
  };
  // The registers hold only the fields named; the remaining bytes are zero.
  out[0] = pack(v.vertex_id, v.instance_id, v.primitive_id, v.view_id);
  out[1] = static_cast<uint32_t>(v.hs_rel_patch_id) | (static_cast<uint32_t>(v.invocation_id) << 8);
  out[2] = pack(v.ds_primitive_id, v.ds_rel_patch_id, v.tess_x, v.tess_y);
  out[3] = v.ds_view_id;
  out[4] = static_cast<uint32_t>(v.gs_header) | (static_cast<uint32_t>(v.gs_view_id) << 8);
  out[5] = v.primitive_id_to_fs ? 1u : 0u;
  return ProgramStatus::Ok;
}

ProgramStatus write_vertex_system_values(const ChipInfo& chip, const VertexSystemValues& values, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  uint32_t regs[6];
  const ProgramStatus status = vertex_system_value_registers(values, regs);
  if (status != ProgramStatus::Ok) [[unlikely]] return status;
  for (uint32_t i = 0; i < 6; ++i) {
    if (!write(sink, kVfdCntl1 + i, regs[i])) [[unlikely]] return ProgramStatus::SinkRefused;
  }
  if (is_a8xx(chip)) {
    const uint32_t sideband = static_cast<uint32_t>(used(values.vertex_id)) + static_cast<uint32_t>(used(values.instance_id)) +
                              static_cast<uint32_t>(used(values.view_id));
    if (!write(sink, sr::kPcVsInputCntl, place(sr::kPcVsInputCntl_SidebandCnt, sideband), mask_of(sr::kPcVsInputCntl_SidebandCnt)))
        [[unlikely]] {
      return ProgramStatus::SinkRefused;
    }
  }
  return ProgramStatus::Ok;
}

// --- fragment inputs ----------------------------------------------------------------------------------------------------------------------

ProgramStatus fragment_input_registers(const ChipInfo& chip, const FragmentInputs& in, FragmentInputRegisters* out) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  const uint8_t singles[] = {in.face, in.sample_id, in.sample_mask, in.center_rhw, in.shading_rate};
  for (const uint8_t id : singles) {
    if (!gpr_span_ok(id, 1)) [[unlikely]] return ProgramStatus::BadArgument;
  }
  for (const uint8_t id : in.ij) {
    if (!gpr_span_ok(id, 2)) [[unlikely]] return ProgramStatus::BadArgument;   // i at the regid, j in the next component
  }
  const bool coord = used(in.frag_coord);
  const bool zw = coord && (in.frag_coord_mask & 0xc) != 0;
  if (in.frag_coord_mask > 0xf || coord != (in.frag_coord_mask != 0) || !gpr_span_ok(in.frag_coord, zw ? 4 : 2)) [[unlikely]] {
    return ProgramStatus::BadArgument;
  }
  // reading_shading_rate_requires_smask_quirk: the shading rate is only delivered with the sample mask enabled.
  if (used(in.shading_rate) && !used(in.sample_mask) && chip.quirk(kQuirkShadingRateNeedsSmask)) [[unlikely]] {
    return ProgramStatus::BadArgument;
  }

  FragmentInputRegisters r;
  const auto& ij = in.ij;
  const auto pair = [&ij](Barycentric b) { return ij[static_cast<uint32_t>(b)]; };
  const uint8_t zw_regid = zw ? static_cast<uint8_t>(in.frag_coord + 2) : kRegNotUsed;
  const uint8_t xy_regid = coord ? in.frag_coord : kRegNotUsed;
  static_assert(sr::kSpRegProgId0A6_Faceregid.shift == sr::kSpRegProgId0A7p_Faceregid.shift &&
                sr::kSpRegProgId2A6_Zwcoordregid.shift == sr::kSpRegProgId2A7p_Zwcoordregid.shift);
  r.prog_id[0] = place(sr::kSpRegProgId0A7p_Faceregid, in.face) | place(sr::kSpRegProgId0A7p_Sampleid, in.sample_id) |
                 place(sr::kSpRegProgId0A7p_Samplemask, in.sample_mask) | place(sr::kSpRegProgId0A7p_Centerrhw, in.center_rhw);
  r.prog_id[1] = place(sr::kSpRegProgId1A7p_IjPerspPixel, pair(Barycentric::PerspPixel)) |
                 place(sr::kSpRegProgId1A7p_IjLinearPixel, pair(Barycentric::LinearPixel)) |
                 place(sr::kSpRegProgId1A7p_IjPerspCentroid, pair(Barycentric::PerspCentroid)) |
                 place(sr::kSpRegProgId1A7p_IjLinearCentroid, pair(Barycentric::LinearCentroid));
  r.prog_id[2] = place(sr::kSpRegProgId2A7p_IjPerspSample, pair(Barycentric::PerspSample)) |
                 place(sr::kSpRegProgId2A7p_IjLinearSample, pair(Barycentric::LinearSample)) |
                 place(sr::kSpRegProgId2A7p_Xycoordregid, xy_regid) | place(sr::kSpRegProgId2A7p_Zwcoordregid, zw_regid);
  // LINELENGTHREGID: always 0xfc (Mesa never asks for the line length).
  r.prog_id[3] = place(sr::kSpRegProgId3A7p_Linelengthregid, kRegNotUsed) |
                 place(sr::kSpRegProgId3A7p_Foveationqualityregid, in.shading_rate);

  // SYSVAL_REGS_COUNT (A7xx+): 2 per i/j pair, 1 each for CENTERRHW, face, sample id, sample mask and shading rate, 2 each for xy, zw.
  uint32_t sysvals = 0;
  for (const uint8_t id : in.ij) sysvals += used(id) ? 2 : 0;
  for (const uint8_t id : singles) sysvals += used(id) ? 1 : 0;   // CENTERRHW, face, sample id, sample mask, shading rate
  sysvals += (coord ? 2 : 0) + (zw ? 2 : 0);
  r.sysval_regs = sysvals;

  // The barycentric enables. Before A7xx gen2 the linear per-pixel pair must also be enabled when the shader reads the front-facing flag
  // or the fragment coordinate (later chips do it implicitly). Reading CENTERRHW needs the linear per-pixel enable, or under sample
  // shading the linear per-sample one.
  const bool implicit = chip.sub >= SubGeneration::A7xxGen2;
  bool linear_pixel = used(pair(Barycentric::LinearPixel)) || (!implicit && (used(in.face) || coord));
  bool linear_sample = used(pair(Barycentric::LinearSample));
  if (used(in.center_rhw)) {
    linear_sample = linear_sample || in.sample_shading;
    linear_pixel = linear_pixel || !in.sample_shading;
  }
  const uint32_t ij_bits = place(sr::kRbInterpCntl_IjPerspPixel, used(pair(Barycentric::PerspPixel))) |
                           place(sr::kRbInterpCntl_IjPerspCentroid, used(pair(Barycentric::PerspCentroid))) |
                           place(sr::kRbInterpCntl_IjPerspSample, used(pair(Barycentric::PerspSample))) |
                           place(sr::kRbInterpCntl_IjLinearPixel, linear_pixel) |
                           place(sr::kRbInterpCntl_IjLinearCentroid, used(pair(Barycentric::LinearCentroid))) |
                           place(sr::kRbInterpCntl_IjLinearSample, linear_sample);
  static_assert(sr::kGrasClInterpCntlA6A7_IjLinearSample.shift == sr::kRbInterpCntl_IjLinearSample.shift &&
                sr::kGrasClInterpCntlA8p_CoordMask.shift == sr::kRbInterpCntl_CoordMask.shift &&
                sr::kGrasClInterpCntlA6A7_IjPerspPixel.shift == sr::kRbInterpCntl_IjPerspPixel.shift);
  const uint32_t ij_mask = 0x3f;   // IJ_PERSP_PIXEL[0] .. IJ_LINEAR_SAMPLE[5] in both registers
  r.interp = ij_bits | place(sr::kGrasClInterpCntlA6A7_CoordMask, in.frag_coord_mask);
  r.interp_mask = ij_mask | mask_of(sr::kGrasClInterpCntlA6A7_CoordMask);
  if (chip.generation >= Generation::A7xx) {
    r.interp |= place(sr::kGrasClInterpCntlA6A7_Faceness, used(in.face)) | place(sr::kGrasClInterpCntlA6A7_Centerrhw, used(in.center_rhw));
    r.interp_mask |= mask_of(sr::kGrasClInterpCntlA6A7_Faceness) | mask_of(sr::kGrasClInterpCntlA6A7_Centerrhw);
  }
  r.rb_interp = ij_bits | place(sr::kRbInterpCntl_CoordMask, in.frag_coord_mask) | place(sr::kRbInterpCntl_InterpEn, in.varyings);
  r.ps_input = place(sr::kRbPsInputCntl_Samplemask, used(in.sample_mask)) |
               place(sr::kRbPsInputCntl_Postdepthcoverage, in.post_depth_coverage) | place(sr::kRbPsInputCntl_Faceness, used(in.face)) |
               place(sr::kRbPsInputCntl_Sampleid, used(in.sample_id)) |
               place(sr::kRbPsInputCntl_Fragcoordsamplemode, in.sample_shading ? sr::kRbPsInputCntl_Fragcoordsamplemode_FragcoordSample
                                                                               : sr::kRbPsInputCntl_Fragcoordsamplemode_FragcoordCenter) |
               place(sr::kRbPsInputCntl_Centerrhw, used(in.center_rhw)) | place(sr::kRbPsInputCntl_Foveation, used(in.shading_rate));
  *out = r;
  return ProgramStatus::Ok;
}

ProgramStatus write_fragment_inputs(const ChipInfo& chip, const FragmentInputs& inputs, AdrenoIr3StateSink& sink) {
  FragmentInputRegisters r;
  const ProgramStatus status = fragment_input_registers(chip, inputs, &r);
  if (status != ProgramStatus::Ok) [[unlikely]] return status;
  const uint32_t prog_id = is_a6xx(chip) ? sr::kSpRegProgId0A6 : sr::kSpRegProgId0A7p;
  static_assert(sr::kSpRegProgId3A6 == sr::kSpRegProgId0A6 + 3 && sr::kSpRegProgId3A7p == sr::kSpRegProgId0A7p + 3);
  bool ok = true;
  for (uint32_t i = 0; i < 4; ++i) ok = ok && write(sink, prog_id + i, r.prog_id[i]);
  if (chip.generation >= Generation::A7xx) {
    static_assert(sr::kSpPsCntl1A7 == sr::kSpPsCntl1A8p && sr::kSpPsCntl1A7_SysvalRegsCount.shift == sr::kSpPsCntl1A8p_SysvalRegsCount.shift);
    if (!sr::kSpPsCntl1A7_SysvalRegsCount.fits(r.sysval_regs)) [[unlikely]] return ProgramStatus::FieldOverflow;
    ok = ok && write(sink, sr::kSpPsCntl1A7, place(sr::kSpPsCntl1A7_SysvalRegsCount, r.sysval_regs), mask_of(sr::kSpPsCntl1A7_SysvalRegsCount));
  }
  const uint32_t interp = is_a8xx(chip) ? sr::kGrasClInterpCntlA8p : sr::kGrasClInterpCntlA6A7;
  ok = ok && write(sink, interp, r.interp, r.interp_mask) && write(sink, sr::kRbInterpCntl, r.rb_interp) &&
       write(sink, sr::kRbPsInputCntl, r.ps_input);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

// --- texture prefetch --------------------------------------------------------------------------------------------------------------------

ProgramStatus write_texture_prefetch(const ChipInfo& chip, const TexturePrefetchState& state, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  const uint64_t count = state.prefetches.size();
  if (count > 4) [[unlikely]] return ProgramStatus::BadArgument;
  if (count != 0 && !chip.has(kFeatureTexturePrefetch)) [[unlikely]] return ProgramStatus::NotSupported;
  // The prefetch interpolates with the i/j pair the hardware places at r0.x/r0.y: the shader's own use of that pair must be there.
  if (count != 0 && used(state.ij_persp_pixel) && state.ij_persp_pixel != 0) [[unlikely]] return ProgramStatus::BadArgument;
  if (!gpr_span_ok(state.ij_persp_pixel, 2)) [[unlikely]] return ProgramStatus::BadArgument;

  const bool a6 = is_a6xx(chip);
  uint32_t cmds[4] = {};
  uint32_t indices[4] = {};
  uint32_t i = 0;
  for (const TexturePrefetch& p : state.prefetches) {
    const uint8_t command = static_cast<uint8_t>(p.command);
    if (command < 1 || command > 5 || p.wrmask == 0 || p.wrmask > 0xf) [[unlikely]] return ProgramStatus::BadArgument;
    // The destination field is 6 bits: r0.x-r15.w, and the components written must stay inside the GPR file.
    if (p.dst + mask_span(p.wrmask) > 64u) [[unlikely]] return ProgramStatus::FieldOverflow;
    if (!p.bindless && (p.bindless_samp != 0 || p.bindless_tex != 0)) [[unlikely]] return ProgramStatus::BadArgument;
    const RegField src = a6 ? sr::kSpPsInitialTexLoadCmdA6_Src : sr::kSpPsInitialTexLoadCmdA7p_Src;
    const RegField samp = a6 ? sr::kSpPsInitialTexLoadCmdA6_SampId : sr::kSpPsInitialTexLoadCmdA7p_SampId;
    const RegField tex = a6 ? sr::kSpPsInitialTexLoadCmdA6_TexId : sr::kSpPsInitialTexLoadCmdA7p_TexId;
    if (!src.fits(p.src_location) || !samp.fits(p.samp) || !tex.fits(p.tex)) [[unlikely]] return ProgramStatus::FieldOverflow;
    if (a6) {
      cmds[i] = place(src, p.src_location) | place(samp, p.samp) | place(tex, p.tex) | place(sr::kSpPsInitialTexLoadCmdA6_Dst, p.dst) |
                place(sr::kSpPsInitialTexLoadCmdA6_Wrmask, p.wrmask) | place(sr::kSpPsInitialTexLoadCmdA6_Half, p.half) |
                place(sr::kSpPsInitialTexLoadCmdA6_Bindless, p.bindless) | place(sr::kSpPsInitialTexLoadCmdA6_Cmd, command);
    } else {
      cmds[i] = place(src, p.src_location) | place(samp, p.samp) | place(tex, p.tex) | place(sr::kSpPsInitialTexLoadCmdA7p_Dst, p.dst) |
                place(sr::kSpPsInitialTexLoadCmdA7p_Wrmask, p.wrmask) | place(sr::kSpPsInitialTexLoadCmdA7p_Half, p.half) |
                place(sr::kSpPsInitialTexLoadCmdA7p_Bindless, p.bindless) | place(sr::kSpPsInitialTexLoadCmdA7p_Cmd, command);
    }
    indices[i] = place(sr::kSpPsInitialTexIndexCmd_SampId, p.bindless_samp) | place(sr::kSpPsInitialTexIndexCmd_TexId, p.bindless_tex);
    ++i;
  }

  uint32_t cntl = place(sr::kSpPsInitialTexLoadCntl_Count, static_cast<uint32_t>(count)) |
                  place(sr::kSpPsInitialTexLoadCntl_IjWriteDisable, !used(state.ij_persp_pixel)) |
                  place(sr::kSpPsInitialTexLoadCntl_Endofquad, !state.helpers_needed_after);
  uint32_t cntl_mask = mask_of(sr::kSpPsInitialTexLoadCntl_Count) | mask_of(sr::kSpPsInitialTexLoadCntl_IjWriteDisable) |
                       mask_of(sr::kSpPsInitialTexLoadCntl_Endofquad);
  if (!a6) {
    cntl |= place(sr::kSpPsInitialTexLoadCntl_Constslotid, 0x1ff) | place(sr::kSpPsInitialTexLoadCntl_Constslotid4coord, 0x1ff);
    cntl_mask |= mask_of(sr::kSpPsInitialTexLoadCntl_Constslotid) | mask_of(sr::kSpPsInitialTexLoadCntl_Constslotid4coord);
  }
  bool ok = write(sink, sr::kSpPsInitialTexLoadCntl, cntl, cntl_mask);
  for (uint32_t k = 0; k < count; ++k) ok = ok && write(sink, sr::kSpPsInitialTexLoadCmdA6 + k, cmds[k]);
  for (uint32_t k = 0; k < count; ++k) ok = ok && write(sink, sr::kSpPsInitialTexIndexCmd + k, indices[k]);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

// --- fragment outputs ---------------------------------------------------------------------------------------------------------------------

ProgramStatus write_fragment_outputs(const ChipInfo& chip, const FragmentOutputs& out, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  const uint64_t count = out.colors.size();
  if (count > sr::kSpPsOutputRegCount) [[unlikely]] return ProgramStatus::BadArgument;
  if (!gpr_span_ok(out.depth, 1) || !gpr_span_ok(out.sample_mask, 1) || !gpr_span_ok(out.stencil_ref, 1)) [[unlikely]] {
    return ProgramStatus::BadArgument;
  }
  if (out.dual_source && count < 2) [[unlikely]] return ProgramStatus::BadArgument;
  uint32_t regs[8] = {};
  uint32_t sp_mask = 0;
  uint32_t i = 0;
  for (const ColorOutput& c : out.colors) {
    if (c.components > 0xf || !gpr_span_ok(c.regid, used(c.regid) ? mask_span(c.components) : 1)) [[unlikely]] return ProgramStatus::BadArgument;
    regs[i] = place(sr::kSpPsOutputReg_Regid, c.regid) | place(sr::kSpPsOutputReg_HalfPrecision, c.half);
    sp_mask |= static_cast<uint32_t>(used(c.regid) ? c.components : 0) << (4 * i);
    ++i;
  }
  const uint32_t cntl = place(sr::kSpPsOutputCntl_DualColorInEnable, out.dual_source) | place(sr::kSpPsOutputCntl_DepthRegid, out.depth) |
                        place(sr::kSpPsOutputCntl_SampmaskRegid, out.sample_mask) | place(sr::kSpPsOutputCntl_StencilrefRegid, out.stencil_ref);
  const uint32_t rb_cntl = place(sr::kRbPsOutputCntl_DualColorInEnable, out.dual_source) |
                           place(sr::kRbPsOutputCntl_FragWritesZ, used(out.depth)) |
                           place(sr::kRbPsOutputCntl_FragWritesSampmask, used(out.sample_mask)) |
                           place(sr::kRbPsOutputCntl_FragWritesStencilref, used(out.stencil_ref));
  bool ok = write(sink, sr::kSpPsOutputCntl, cntl) && write(sink, sr::kSpPsMrtCntl, static_cast<uint32_t>(count));
  for (uint32_t k = 0; k < count; ++k) ok = ok && write(sink, sr::kSpPsOutputReg + k * sr::kSpPsOutputRegStride, regs[k]);
  ok = ok && write(sink, sr::kSpPsOutputMask, sp_mask) && write(sink, sr::kRbPsOutputCntl, rb_cntl) &&
       write(sink, sr::kRbPsMrtCntl, static_cast<uint32_t>(count)) && write(sink, sr::kRbPsOutputMask, sp_mask);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

// --- varying linkage --------------------------------------------------------------------------------------------------------------------------

ProgramStatus write_output_map(const ChipInfo& chip, Stage stage, ArrayView<const VaryingOutput> outputs, uint8_t gs_flags_regid,
                               AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  uint32_t cntl_reg = 0, output_reg = 0, dest_reg = 0;
  switch (stage) {
    case Stage::Vertex: cntl_reg = sr::kSpVsOutputCntl; output_reg = sr::kSpVsOutputReg; dest_reg = sr::kSpVsVpcDestReg; break;
    case Stage::Domain: cntl_reg = sr::kSpDsOutputCntl; output_reg = sr::kSpDsOutputReg; dest_reg = sr::kSpDsVpcDestReg; break;
    case Stage::Geometry: cntl_reg = sr::kSpGsOutputCntl; output_reg = sr::kSpGsOutputReg; dest_reg = sr::kSpGsVpcDestReg; break;
    default: return ProgramStatus::BadArgument;   // HS has no outputs to the VPC; FS and CS none at all
  }
  static_assert(sr::kSpDsOutputReg == sr::kSpDsOutputCntl + 1 && sr::kSpGsOutputReg == sr::kSpGsOutputCntl + 1 &&
                sr::kSpVsOutputRegCount * 2 == sr::kSpVsVpcDestRegCount * 4);
  const uint64_t count = outputs.size();
  if (count > sr::kSpVsOutputRegCount * 2) [[unlikely]] return ProgramStatus::BadArgument;
  if (stage != Stage::Geometry && gs_flags_regid != kRegNotUsed) [[unlikely]] return ProgramStatus::BadArgument;
  if (!gpr_span_ok(gs_flags_regid, 1)) [[unlikely]] return ProgramStatus::BadArgument;

  uint32_t out_regs[16] = {};
  uint32_t dest_regs[8] = {};
  uint32_t i = 0;
  for (const VaryingOutput& o : outputs) {
    if (o.compmask == 0 || o.compmask > 0xf || o.regid == kRegNotUsed || !gpr_span_ok(o.regid, mask_span(o.compmask))) [[unlikely]] {
      return ProgramStatus::BadArgument;
    }
    // Two outputs per SP_xS_OUTPUT register (A in the low half, B in the high half), four locations per SP_xS_VPC_DEST register.
    const uint32_t half = (i & 1) * 16;
    out_regs[i / 2] |= (place(sr::kSpVsOutputReg_ARegid, o.regid) | place(sr::kSpVsOutputReg_ACompmask, o.compmask)) << half;
    dest_regs[i / 4] |= static_cast<uint32_t>(o.location) << ((i & 3) * 8);
    ++i;
  }
  static_assert(sr::kSpVsOutputReg_BRegid.shift == sr::kSpVsOutputReg_ARegid.shift + 16 &&
                sr::kSpVsOutputReg_BCompmask.shift == sr::kSpVsOutputReg_ACompmask.shift + 16);
  uint32_t cntl = place(sr::kSpVsOutputCntl_Out, static_cast<uint32_t>(count));
  if (stage == Stage::Geometry) cntl |= place(sr::kSpGsOutputCntl_FlagsRegid, gs_flags_regid);
  bool ok = write(sink, cntl_reg, cntl);
  for (uint32_t k = 0; k < (count + 1) / 2; ++k) ok = ok && write(sink, output_reg + k, out_regs[k]);
  for (uint32_t k = 0; k < (count + 3) / 4; ++k) ok = ok && write(sink, dest_reg + k, dest_regs[k]);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

ProgramStatus write_fragment_varyings(const ChipInfo& chip, const FragmentVaryings& v, AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  uint32_t num = v.total_components;
  // QCTDD08049535: an odd number of varying vec4 slots needs 4 more components, or loaded varyings can be garbage.
  if (chip.quirk(kQuirkOddVaryingPad) && (((num + 3) / 4) & 1) != 0) num += 4;
  if (!sr::kVpcPsCntlA6A7_Numnonposvar.fits(num)) [[unlikely]] return ProgramStatus::FieldOverflow;
  static_assert(sr::kVpcPsCntlA6A7_Viewidloc.shift == sr::kVpcPsCntlA8p_Viewidloc.shift &&
                sr::kVpcPsCntlA6A7_Varying.shift == sr::kVpcPsCntlA8p_Varying.shift);
  const uint32_t cntl = place(sr::kVpcPsCntlA6A7_Numnonposvar, num) | place(sr::kVpcPsCntlA6A7_Primidloc, v.primitive_id_location) |
                        place(sr::kVpcPsCntlA6A7_Varying, v.total_components != 0) |
                        place(sr::kVpcPsCntlA6A7_Viewidloc, v.view_id_location);
  const bool a8 = is_a8xx(chip);
  bool ok = write(sink, a8 ? sr::kVpcPsCntlA8p : sr::kVpcPsCntlA6A7, cntl);
  const uint32_t disable = a8 ? sr::kVpcVaryingLmTransferCntlDisableA8p : sr::kVpcVaryingLmTransferCntlDisableA6A7;
  for (uint32_t k = 0; k < 4; ++k) ok = ok && write(sink, disable + k, ~v.read_mask[k]);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

ProgramStatus write_varying_modes(const ChipInfo& chip, ArrayView<const uint8_t> interp, ArrayView<const uint8_t> replace,
                                  AdrenoIr3StateSink& sink) {
  if (chip.generation < Generation::A6xx) [[unlikely]] return ProgramStatus::WrongGeneration;
  if (interp.size() > 128 || replace.size() > 128) [[unlikely]] return ProgramStatus::BadArgument;
  uint32_t interp_regs[8] = {};
  uint32_t replace_regs[8] = {};
  uint32_t i = 0;
  for (const uint8_t code : interp) {
    if (code > 3) [[unlikely]] return ProgramStatus::BadArgument;
    interp_regs[i / 16] |= static_cast<uint32_t>(code) << ((i % 16) * 2);
    ++i;
  }
  i = 0;
  for (const uint8_t code : replace) {
    if (code > 3) [[unlikely]] return ProgramStatus::BadArgument;
    replace_regs[i / 16] |= static_cast<uint32_t>(code) << ((i % 16) * 2);
    ++i;
  }
  const bool a8 = is_a8xx(chip);
  const uint32_t interp_base = a8 ? sr::kVpcVaryingInterpModeModeA8p : sr::kVpcVaryingInterpModeModeA6A7;
  const uint32_t replace_base = a8 ? sr::kVpcVaryingReplaceModeModeA8p : sr::kVpcVaryingReplaceModeModeA6A7;
  bool ok = true;
  for (uint32_t k = 0; k < 8; ++k) ok = ok && write(sink, interp_base + k, interp_regs[k]);
  for (uint32_t k = 0; k < 8; ++k) ok = ok && write(sink, replace_base + k, replace_regs[k]);
  return ok ? ProgramStatus::Ok : ProgramStatus::SinkRefused;
}

bool complete_legacy_output_map(const ChipInfo& chip, ArrayView<const VaryingOutput> outputs, const uint32_t (&fs_read_mask)[4],
                                bool has_position, ArrayView<VaryingOutput> out, LegacyMapCompletion* result) {
  LegacyMapCompletion r;
  if (!chip.quirk(kQuirkMapEveryFsInput)) {
    *result = r;
    return true;
  }
  // The component locations the outputs cover.
  uint32_t covered[4] = {};
  for (const VaryingOutput& o : outputs) {
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t loc = static_cast<uint32_t>(o.location) + c;
      if ((o.compmask >> c & 1) != 0 && loc < 128) covered[loc / 32] |= 1u << (loc % 32);
    }
  }
  for (uint32_t loc = 0; loc < 128; ++loc) {
    const bool missing = ((fs_read_mask[loc / 32] & ~covered[loc / 32]) >> (loc % 32) & 1) != 0;
    if (!missing) continue;
    if (r.added >= out.size()) [[unlikely]] return false;
    VaryingOutput entry;
    entry.regid = 0;   // r0.x: any defined register; 0xfc would hang the GPU
    entry.compmask = 1;
    entry.location = static_cast<uint8_t>(loc);
    out[r.added++] = entry;
  }
  r.position_at_r0 = chip.generation == Generation::A3xx && !has_position;
  *result = r;
  return true;
}

}  // namespace hardware::adreno_ir3
