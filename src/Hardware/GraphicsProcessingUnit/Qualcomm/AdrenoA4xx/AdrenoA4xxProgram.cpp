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

// The A4xx program state; see AdrenoA4xxProgram.hpp and docs/Hardware/Qualcomm/AdrenoA4xx.md 11 "Shaders and program state".
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxFormat.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a4xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
using gcn::TgsiSemantic;
namespace ir3 = hardware::adreno_ir3;

namespace {

constexpr uint32_t kPrimAllocThreshold = 63;
constexpr uint32_t kMaxMemsizePerItem = 0xff;          // 8 bits of 512 bytes
constexpr uint32_t kMaxHwStackOffset = 0xffff;         // 16 bits of 512 bytes
constexpr uint32_t kTotalPvtLimit = 1u << 18;          // 18 bits of 1 KiB

void reject(StreamWriter& out) { out.reject(WriterError::BadArgument); }

uint32_t bit(bool b) { return b ? 1u : 0u; }

uint32_t highest_bit(uint32_t v) { return 31u - static_cast<uint32_t>(__builtin_clz(v)); }

// The components of the vertex attributes the VS reads (system values are not fetched).
uint32_t vertex_shader_input_components(const AdrenoA4xxShader& vs) {
  const gpu::ShaderMetadata& md = vs.binary.metadata;
  uint32_t n = 0;
  for (uint32_t i = 0; i < md.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const TgsiSemantic sem = md.inputs[i].semantic;
    if (sem == TgsiSemantic::VertexId || sem == TgsiSemantic::Instance) continue;
    n += static_cast<uint32_t>(__builtin_popcount(ir3::target_input_mask(md.target, i)));
  }
  return n;
}

// The register of the output of this semantic, or empty when the shader does not write it.
Optional<uint8_t> linked_location(const gpu::ShaderMetadata& md, TgsiSemantic semantic, uint8_t index) {
  for (uint32_t o = 0; o < md.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    const gpu::ShaderLink& l = md.outputs[o];
    if (l.semantic == semantic && l.semantic_index == index && l.location != gpu::ShaderLink::kNoLocation) {
      return static_cast<uint8_t>(l.location);
    }
  }
  return {};
}

bool shader_ok(const ProgramStage& stage, Stage expected) {
  return stage.shader != nullptr && stage.shader->stage == expected && stage.shader->units != 0 && stage.address != 0 &&
         (stage.address & (kShaderUnitBytes - 1)) == 0;
}

bool private_ok(const ProgramState& s) {
  const PrivateMemory& p = s.private_memory;
  if (p.per_fiber == 0) return p.per_sp == 0 && p.total == 0;
  return s.private_address != 0 && (p.per_fiber % kPrivateUnitBytes) == 0 && p.per_fiber / kPrivateUnitBytes <= kMaxMemsizePerItem &&
         (p.per_sp % 1024) == 0 && p.per_sp / kPrivateUnitBytes <= kMaxHwStackOffset && p.per_sp / 1024 < kTotalPvtLimit &&
         p.total >= p.per_sp;
}

// SP_xS_PVT_MEM_PARAM, _ADDR, _SIZE (the VS and FS fields have the same layout).
void private_registers(const ProgramState& s, uint32_t (&out)[3]) {
  const PrivateMemory& p = s.private_memory;
  out[0] = reg::kSpVsPvtMemParam_Memsizeperitem.place(p.per_fiber >> reg::kSpVsPvtMemParam_MemsizeperitemShift) |
           reg::kSpVsPvtMemParam_Hwstackoffset.place(p.per_sp >> reg::kSpVsPvtMemParam_HwstackoffsetShift);
  out[1] = p.per_fiber != 0 ? s.private_address : 0;
  out[2] = reg::kSpVsPvtMemSize_Totalpvtmemsize.place(p.per_sp >> reg::kSpVsPvtMemSize_TotalpvtmemsizeShift);
}

// The SP_FS_MRT_REG colour flags of a bound target.
uint32_t mrt_format_bits(const ProgramTarget& t, const ColorFormat& color) {
  const formats::FormatEntry& e = format_entry(t.format.value());
  const StringView name(e.name);
  const bool sint = e.pure_integer && name.ends_with("_SINT");
  const bool uint = e.pure_integer && !sint;
  return reg::kSpFsMrt_Mrtformat.place(color.format) | reg::kSpFsMrt_ColorSrgb.place(bit(color.srgb && t.srgb)) |
         reg::kSpFsMrt_ColorUint.place(bit(uint)) | reg::kSpFsMrt_ColorSint.place(bit(sint));
}

}  // namespace

ProgramLayout layout_program(uint32_t vs_units, uint32_t fs_units) {
  bool vs_in = true, fs_in = true;
  if (uint64_t{vs_units} + fs_units > kInstructionMemoryUnits) {
    // They do not fit together: the FS stays inside if it fits alone, else the VS, else neither.
    fs_in = fs_units <= kInstructionMemoryUnits;
    vs_in = !fs_in && vs_units <= kInstructionMemoryUnits;
  }
  ProgramLayout l;
  l.vs.internal = vs_in;
  l.vs.instr_offset = 0;
  l.vs.instr_length = vs_in ? vs_units : 0;
  l.vs.const_offset = 0;
  l.vs.const_length = kVsConstantUnits;
  l.fs.internal = fs_in;
  l.fs.instr_length = fs_in ? fs_units : 0;
  l.fs.instr_offset = kInstructionMemoryUnits - l.fs.instr_length;
  l.fs.const_offset = kVsConstantUnits;
  l.fs.const_length = kFsConstantUnits;
  l.instr_cache_ctrl = kInstrCacheCtrlBase | reg::kSpInstrCacheCtrl_VsBuffer.place(bit(vs_in)) |
                       reg::kSpInstrCacheCtrl_FsBuffer.place(bit(fs_in)) | reg::kSpInstrCacheCtrl_InstrBuffer.place(bit(vs_in && fs_in));
  return l;
}

Optional<PrivateMemory> private_memory_layout(uint32_t per_fiber_bytes, uint32_t sp_count, bool compute_two_quads_alone) {
  PrivateMemory p;
  if (per_fiber_bytes == 0) return p;
  if (sp_count == 0 || per_fiber_bytes > UINT32_MAX - (kPrivateUnitBytes - 1)) [[unlikely]] return {};
  p.per_fiber = (per_fiber_bytes + kPrivateUnitBytes - 1) & ~(kPrivateUnitBytes - 1);
  const uint32_t fibers = compute_two_quads_alone ? kFibersPerSpComputeTwoQuads : kFibersPerSp;
  if (__builtin_mul_overflow(p.per_fiber, fibers, &p.per_sp) || __builtin_mul_overflow(p.per_sp, sp_count, &p.total)) [[unlikely]] return {};
  if (p.per_fiber / kPrivateUnitBytes > kMaxMemsizePerItem || p.per_sp / kPrivateUnitBytes > kMaxHwStackOffset ||
      p.per_sp / 1024 >= kTotalPvtLimit) [[unlikely]]
    return {};
  return p;
}

bool link_varyings(const AdrenoA4xxShader& vs, const AdrenoA4xxShader& fs, bool flat_shading, const PointSprite& sprite, VaryingLink* out) {
  VaryingLink l;
  const gpu::ShaderMetadata& v = vs.binary.metadata;
  const gpu::ShaderMetadata& f = fs.binary.metadata;
  for (uint32_t i = 0; i < f.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = f.inputs[i];
    const uint8_t mask = ir3::target_input_mask(f.target, i);
    if (mask == 0 || in.location == gpu::ShaderLink::kNoLocation) continue;
    if (in.location < kVaryingBase || l.count >= kMaxLinkEntries) [[unlikely]] return false;
    const uint32_t comps = highest_bit(mask) + 1;
    const uint32_t packed = in.location - kVaryingBase;
    if (packed + 4 > kVaryingComponents) [[unlikely]] return false;
    // An input the VS does not write is read from r0.x: the output map must cover every location the FS reads.
    const Optional<uint8_t> source = linked_location(v, in.semantic, in.semantic_index);
    const uint8_t regid = source.has_value() ? source.value() : 0;
    if (regid + comps - 1 >= kRegidNone) [[unlikely]] return false;
    LinkEntry& e = l.entries[l.count++];
    e.regid = regid;
    e.compmask = static_cast<uint8_t>((1u << comps) - 1);
    e.outloc = static_cast<uint8_t>(in.location);
    ++l.varying_inputs;
    if (packed + comps > l.components) l.components = packed + comps;
    const bool flat = in.flat || (flat_shading && in.semantic == TgsiSemantic::Color);
    for (uint32_t c = 0; c < comps; ++c) l.interp[packed + c] = flat ? kInterpFlat : kInterpSmooth;
    const bool replaced = in.semantic == TgsiSemantic::Generic && in.semantic_index < 32 && ((sprite.generic_mask >> in.semantic_index) & 1) != 0;
    if (replaced) {
      l.replace[packed] = kReplaceS;
      l.replace[packed + 1] = sprite.lower_left_origin ? kReplaceOneMinusT : kReplaceT;
      l.interp[packed] = l.interp[packed + 1] = kInterpSmooth;
      l.interp[packed + 2] = kInterpZero;
      l.interp[packed + 3] = kInterpOne;
    }
  }
  *out = l;
  return true;
}

FragmentSystemValues fragment_system_values(const AdrenoA4xxShader& fs) {
  FragmentSystemValues v;
  const uint32_t ij = fs.binary.metadata.target[ir3::kTargetIjPerspPixel];
  v.ij_persp_pixel = ij < kRegidNone ? static_cast<uint8_t>(ij) : kRegidNone;
  return v;
}

void emit_program(StreamWriter& out, const ProgramState& s) {
  if (!out.ok()) [[unlikely]] return;
  if (!shader_ok(s.vs, Stage::Vertex) || !shader_ok(s.fs, Stage::Fragment) || !private_ok(s)) [[unlikely]] return reject(out);
  VaryingLink link;
  if (!link_varyings(*s.vs.shader, *s.fs.shader, s.flat_shading, s.sprite, &link)) [[unlikely]] return reject(out);
  ColorFormat colors[kMaxRenderTargets];
  for (uint32_t i = 0; i < kMaxRenderTargets; ++i) {
    if (!s.targets[i].format.has_value()) continue;
    const Optional<ColorFormat> c = color_format(s.targets[i].format.value());
    if (!c.has_value()) [[unlikely]] return reject(out);
    colors[i] = c.value();
  }
  const AdrenoA4xxShader& vs = *s.vs.shader;
  const AdrenoA4xxShader& fs = *s.fs.shader;
  const gpu::ShaderMetadata& vmd = vs.binary.metadata;
  const gpu::ShaderMetadata& fmd = fs.binary.metadata;
  const ProgramLayout layout = layout_program(vs.units, fs.units);
  const FragmentSystemValues sv = fragment_system_values(fs);
  const bool binning = s.binning_pass;
  const bool varyings = link.varying_inputs != 0;
  namespace ts = enums::a3xx_threadsize;
  namespace tm = enums::a3xx_threadmode;

  // 1.
  out.write_register(reg::kHlsqUpdateControl, 3);
  // 2. HLSQ_CONTROL_0-4.
  const uint32_t zw = sv.frag_coord == kRegidNone ? kRegidNone : sv.frag_coord + 2u;
  const uint32_t control[5] = {
      reg::kHlsqControl0Reg_Fsthreadsize.place(fs.four_quads ? ts::kFourQuads : ts::kTwoQuads) | reg::kHlsqControl0Reg_Constmode.place(1) |
          reg::kHlsqControl0Reg_Fssuperthreadenable.place(1) | reg::kHlsqControl0Reg_Spshaderrestart.place(1) |
          reg::kHlsqControl0Reg_Spconstfullupdate.place(1),
      reg::kHlsqControl1Reg_Vsthreadsize.place(ts::kTwoQuads) | reg::kHlsqControl1Reg_Vssuperthreadenable.place(1) |
          reg::kHlsqControl1Reg_Coordregid.place(sv.frag_coord) | reg::kHlsqControl1Reg_Zwcoordregid.place(zw),
      reg::kHlsqControl2Reg_Primallocthreshold.place(kPrimAllocThreshold) | reg::kHlsqControl2Reg_SampleidRegid.place(sv.sample_id) |
          reg::kHlsqControl2Reg_SamplemaskRegid.place(sv.sample_mask) | reg::kHlsqControl2Reg_Faceregid.place(sv.face),
      reg::kHlsqControl3Reg_IjPerspPixel.place(sv.ij_persp_pixel) | reg::kHlsqControl3Reg_IjLinearPixel.place(sv.ij_linear_pixel) |
          reg::kHlsqControl3Reg_IjPerspCentroid.place(sv.ij_persp_centroid) | reg::kHlsqControl3Reg_IjLinearCentroid.place(sv.ij_linear_centroid),
      kHlsqControl4,
  };
  out.write_registers(reg::kHlsqControl0Reg, ArrayView<const uint32_t>(control, 5));
  // 3. HLSQ_VS/FS/HS/DS/GS_CONTROL_REG.
  const uint32_t other = reg::kHlsqHsControlReg_Constobjectoffset.place(layout.fs.const_offset) |
                         reg::kHlsqHsControlReg_Shaderobjoffset.place(layout.fs.instr_offset);
  const uint32_t stages[5] = {
      reg::kHlsqVsControlReg_Constlength.place(layout.vs.const_length) | reg::kHlsqVsControlReg_Constobjectoffset.place(layout.vs.const_offset) |
          reg::kHlsqVsControlReg_SsboEnable.place(bit(s.vs.uses_storage)) | reg::kHlsqVsControlReg_Enabled.place(1) |
          reg::kHlsqVsControlReg_Shaderobjoffset.place(layout.vs.instr_offset) | reg::kHlsqVsControlReg_Instrlength.place(layout.vs.instr_length),
      reg::kHlsqFsControlReg_Constlength.place(layout.fs.const_length) | reg::kHlsqFsControlReg_Constobjectoffset.place(layout.fs.const_offset) |
          reg::kHlsqFsControlReg_SsboEnable.place(bit(s.fs.uses_storage)) | reg::kHlsqFsControlReg_Enabled.place(1) |
          reg::kHlsqFsControlReg_Shaderobjoffset.place(layout.fs.instr_offset) | reg::kHlsqFsControlReg_Instrlength.place(layout.fs.instr_length),
      other, other, other,
  };
  out.write_registers(reg::kHlsqVsControlReg, ArrayView<const uint32_t>(stages, 5));
  // 4, 5, 6.
  out.write_register(reg::kSpSpCtrlReg, kSpSpCtrl | reg::kSpSpCtrlReg_BinningPass.place(bit(binning)));
  out.write_register(reg::kSpInstrCacheCtrl, layout.instr_cache_ctrl);
  out.write_register(reg::kSpVsLengthReg, vs.units);
  // 7. SP_VS_CTRL_REG0, _REG1, SP_VS_PARAM_REG.
  const uint32_t position = vmd.target[ir3::kTargetPosition];
  const uint32_t psize = vmd.target[ir3::kTargetPointSize];
  const bool writes_psize = psize < kRegidNone;
  const uint32_t vs_ctrl[3] = {
      reg::kSpVsCtrlReg0_Threadmode.place(tm::kMulti) | reg::kSpVsCtrlReg0_Halfregfootprint.place(vs.half_footprint) |
          reg::kSpVsCtrlReg0_Fullregfootprint.place(vs.full_footprint) | reg::kSpVsCtrlReg0_Inoutregoverlap.place(0) |
          reg::kSpVsCtrlReg0_Threadsize.place(ts::kTwoQuads) | reg::kSpVsCtrlReg0_Superthreadmode.place(1),
      reg::kSpVsCtrlReg1_Constlength.place(layout.vs.const_length) |
          reg::kSpVsCtrlReg1_Initialoutstanding.place(vertex_shader_input_components(vs)),
      // Without a position output the hardware misbehaves: point POSREGID at r0.x.
      reg::kSpVsParamReg_Posregid.place(position < kRegidNone ? position : 0) |
          reg::kSpVsParamReg_Psizeregid.place(writes_psize ? psize : kRegidNone) | reg::kSpVsParamReg_Totalvsoutvar.place(link.varying_inputs),
  };
  out.write_registers(reg::kSpVsCtrlReg0, ArrayView<const uint32_t>(vs_ctrl, 3));
  // 8. SP_VS_OUT (two entries per register) and SP_VS_VPC_DST (four per register), as many as the linkage needs.
  if (link.count != 0) {
    uint32_t outs[reg::kSpVsOutCount] = {};
    uint32_t dsts[reg::kSpVsVpcDstCount] = {};
    for (uint32_t j = 0; j < link.count; ++j) {
      const LinkEntry& e = link.entries[j];
      const uint32_t half = (j & 1) * 16;
      outs[j / 2] |= (reg::kSpVsOut_ARegid.place(e.regid) | reg::kSpVsOut_ACompmask.place(e.compmask)) << half;
      dsts[j / 4] |= reg::kSpVsVpcDst_Outloc0.place(e.outloc) << ((j & 3) * 8);
    }
    out.write_registers(reg::kSpVsOut(0), ArrayView<const uint32_t>(outs, (link.count + 1) / 2));
    out.write_registers(reg::kSpVsVpcDst(0), ArrayView<const uint32_t>(dsts, (link.count + 3) / 4));
  }
  // 9. SP_VS_OBJ_OFFSET_REG, SP_VS_OBJ_START, private memory.
  const uint32_t vs_obj[2] = {
      reg::kSpVsObjOffsetReg_Constobjectoffset.place(layout.vs.const_offset) | reg::kSpVsObjOffsetReg_Shaderobjoffset.place(layout.vs.instr_offset),
      s.vs.address,
  };
  out.write_registers(reg::kSpVsObjOffsetReg, ArrayView<const uint32_t>(vs_obj, 2));
  uint32_t pvt[3];
  private_registers(s, pvt);
  out.write_registers(reg::kSpVsPvtMemParam, ArrayView<const uint32_t>(pvt, 3));
  // 10. The fragment shader (not run in the binning pass).
  out.write_register(reg::kSpFsLengthReg, binning ? 0 : fs.units);
  const uint32_t fs_ctrl[2] = {
      reg::kSpFsCtrlReg0_Threadmode.place(tm::kMulti) | reg::kSpFsCtrlReg0_Varying.place(bit(varyings)) |
          reg::kSpFsCtrlReg0_Halfregfootprint.place(binning ? 0 : fs.half_footprint) |
          reg::kSpFsCtrlReg0_Fullregfootprint.place(binning ? 0 : fs.full_footprint) | reg::kSpFsCtrlReg0_Inoutregoverlap.place(1) |
          reg::kSpFsCtrlReg0_Threadsize.place(fs.four_quads ? ts::kFourQuads : ts::kTwoQuads) | reg::kSpFsCtrlReg0_Superthreadmode.place(1) |
          reg::kSpFsCtrlReg0_Pixlodenable.place(bit(!binning && fs.pixel_lod)),
      reg::kSpFsCtrlReg1_Constlength.place(layout.fs.const_length) | kSpFsCtrlReg1Bit31 |
          (binning ? 0u
                   : reg::kSpFsCtrlReg1_Faceness.place(bit(sv.face != kRegidNone)) | reg::kSpFsCtrlReg1_Varying.place(bit(varyings)) |
                         reg::kSpFsCtrlReg1_Fragcoord.place(bit(sv.frag_coord != kRegidNone))),
  };
  out.write_registers(reg::kSpFsCtrlReg0, ArrayView<const uint32_t>(fs_ctrl, 2));
  const uint32_t fs_obj[2] = {
      reg::kSpFsObjOffsetReg_Constobjectoffset.place(layout.fs.const_offset) | reg::kSpFsObjOffsetReg_Shaderobjoffset.place(layout.fs.instr_offset),
      binning ? 0 : s.fs.address,
  };
  out.write_registers(reg::kSpFsObjOffsetReg, ArrayView<const uint32_t>(fs_obj, 2));
  if (!binning) out.write_registers(reg::kSpFsPvtMemParam, ArrayView<const uint32_t>(pvt, 3));
  // 11. HS, DS and GS take the FS offsets.
  const uint32_t obj_other = reg::kSpHsObjOffsetReg_Constobjectoffset.place(layout.fs.const_offset) |
                             reg::kSpHsObjOffsetReg_Shaderobjoffset.place(layout.fs.instr_offset);
  out.write_register(reg::kSpHsObjOffsetReg, obj_other);
  out.write_register(reg::kSpDsObjOffsetReg, obj_other);
  out.write_register(reg::kSpGsObjOffsetReg, obj_other);
  // 12. GRAS_CNTL.
  const bool persp = sv.face != kRegidNone || (sv.frag_coord_mask & 0xc) != 0 || sv.ij_persp_pixel != kRegidNone ||
                     sv.ij_persp_centroid != kRegidNone;
  out.write_register(reg::kGrasCntl, reg::kGrasCntl_IjPersp.place(bit(persp)) | reg::kGrasCntl_IjLinear.place(bit(sv.ij_linear_pixel != kRegidNone)));
  // 13. RB_RENDER_CONTROL2.
  out.write_register(reg::kRbRenderControl2,
                     reg::kRbRenderControl2_MsaaSamples.place(0) | reg::kRbRenderControl2_IjPerspPixel.place(bit(sv.ij_persp_pixel != kRegidNone)) |
                         reg::kRbRenderControl2_IjPerspCentroid.place(bit(sv.ij_persp_centroid != kRegidNone)) |
                         reg::kRbRenderControl2_Size.place(bit(sv.ij_linear_pixel != kRegidNone)) |
                         reg::kRbRenderControl2_Sampleid.place(bit(sv.sample_id != kRegidNone)) |
                         reg::kRbRenderControl2_Faceness.place(bit(sv.face != kRegidNone)) |
                         reg::kRbRenderControl2_Samplemask.place(bit(sv.sample_mask != kRegidNone)) |
                         reg::kRbRenderControl2_CoordMask.place(sv.frag_coord_mask));
  // 14. RB_FS_OUTPUT_REG, SP_FS_OUTPUT_REG, SP_FS_MRT_REG[0..7].
  const uint32_t written = fmd.color_outputs & ((1u << kMaxRenderTargets) - 1);
  uint32_t mrt = written == 0 ? 0 : highest_bit(written) + 1;
  if (mrt == 0 && s.depth_stencil_bound) mrt = 1;
  if (binning) mrt = 0;
  const uint32_t depth = fmd.target[ir3::kTargetDepth];
  const bool writes_z = depth < kRegidNone;
  out.write_register(reg::kRbFsOutputReg, reg::kRbFsOutputReg_Mrt.place(mrt) | reg::kRbFsOutputReg_FragWritesZ.place(bit(writes_z)));
  const Optional<uint8_t> color0 = linked_location(fmd, TgsiSemantic::Color, 0);
  uint32_t fs_out[1 + kMaxRenderTargets];
  fs_out[0] = reg::kSpFsOutputReg_Mrt.place(mrt) | reg::kSpFsOutputReg_DepthEnable.place(bit(writes_z)) |
              reg::kSpFsOutputReg_DepthRegid.place(writes_z ? depth : kRegidNone);
  for (uint32_t i = 0; i < kMaxRenderTargets; ++i) {
    // A target the shader writes through its own output, or through COLOR[0] broadcast to every target.
    Optional<uint8_t> r = linked_location(fmd, TgsiSemantic::Color, static_cast<uint8_t>(i));
    if (!r.has_value() && ((written >> i) & 1) != 0) r = color0;
    uint32_t v = reg::kSpFsMrt_Regid.place(r.has_value() ? r.value() : kRegidNone) | reg::kSpFsMrt_HalfPrecision.place(0);
    if (s.targets[i].format.has_value()) v |= mrt_format_bits(s.targets[i], colors[i]);
    fs_out[1 + i] = v;
  }
  out.write_registers(reg::kSpFsOutputReg, ArrayView<const uint32_t>(fs_out, 1 + kMaxRenderTargets));
  // 15. VPC_ATTR, VPC_PACK and the varying modes.
  if (binning) {
    const uint32_t vpc[2] = {reg::kVpcAttr_Thrdassign.place(1) | kVpcAttrBit30 | reg::kVpcAttr_Psize.place(bit(writes_psize)), 0};
    out.write_registers(reg::kVpcAttr, ArrayView<const uint32_t>(vpc, 2));
  } else {
    uint32_t vpc[2 + reg::kVpcVaryingInterpModeCount + reg::kVpcVaryingPsReplModeCount] = {};
    vpc[0] = reg::kVpcAttr_Totalattr.place(link.components) | reg::kVpcAttr_Thrdassign.place(1) | reg::kVpcAttr_Enable.place(bit(varyings)) |
             kVpcAttrBit30 | reg::kVpcAttr_Psize.place(bit(writes_psize));
    vpc[1] = reg::kVpcPack_Numfpnonposvar.place(link.components) | reg::kVpcPack_Numnonposvsvar.place(link.components);
    for (uint32_t p = 0; p < kVaryingComponents; ++p) {
      vpc[2 + p / 16] |= static_cast<uint32_t>(link.interp[p]) << ((p % 16) * 2);
      vpc[2 + reg::kVpcVaryingInterpModeCount + p / 16] |= static_cast<uint32_t>(link.replace[p]) << ((p % 16) * 2);
    }
    static_assert(reg::kVpcVaryingInterpMode(0) == reg::kVpcPack + 1 && reg::kVpcVaryingPsReplMode(0) == reg::kVpcVaryingInterpMode(8),
                  "VPC_ATTR to VPC_VARYING_PS_REPL_MODE are consecutive");
    out.write_registers(reg::kVpcAttr, ArrayView<const uint32_t>(vpc, sizeof(vpc) / sizeof(vpc[0])));
  }
  // 16. The code of the stages in the instruction memory.
  if (layout.vs.internal) emit_shader_load(out, Stage::Vertex, s.vs.address, vs.units);
  if (layout.fs.internal && !binning) emit_shader_load(out, Stage::Fragment, s.fs.address, fs.units);
}

}  // namespace hardware::adreno_a4xx
