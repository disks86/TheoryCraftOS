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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxEnums.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA8xx/AdrenoA8xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Linkage.hpp"

namespace hardware::adreno_a8xx {

using namespace reg::gpu;
using reg::kPcXsCntl_Psize;
using reg::kPcXsCntl_StrideInVpc;
using reg::kVpcXsCntl_Positionloc;
using reg::kVpcXsCntl_Psizeloc;
using reg::kVpcXsCntl_StrideInVpc;
namespace ir3 = adreno_ir3;

const char* state_status_name(StateStatus status) {
  switch (status) {
    case StateStatus::Ok: return "ok";
    case StateStatus::BadArgument: return "bad argument";
    case StateStatus::Unsupported: return "unsupported";
    case StateStatus::ProgramRefused: return "the Ir3 program helpers refused the shader";
    case StateStatus::Writer: return "stream writer error";
  }
  return "?";
}

bool Pm4StateSink::write_register(uint32_t offset, uint32_t value, uint32_t mask) {
  Entry* entry = nullptr;
  for (uint32_t i = 0; i < count_; ++i)
    if (entries_[i].offset == offset) entry = &entries_[i];
  if (mask != 0xffffffffu || entry) {
    if (!entry) {
      if (count_ == kEntries) [[unlikely]] return false;
      entry = &entries_[count_++];
      entry->offset = offset;
      entry->value = 0;
    }
    entry->value = (entry->value & ~mask) | (value & mask);
    value = entry->value;
  }
  out_.write_register(offset, value);
  return out_.ok();
}

bool Pm4StateSink::set_base(uint32_t offset, uint32_t value) {
  Entry* entry = nullptr;
  for (uint32_t i = 0; i < count_; ++i)
    if (entries_[i].offset == offset) entry = &entries_[i];
  if (!entry) {
    if (count_ == kEntries) [[unlikely]] return false;
    entry = &entries_[count_++];
    entry->offset = offset;
  }
  entry->value = value;
  out_.write_register(offset, value);
  return out_.ok();
}

bool Pm4StateSink::load_state(uint8_t opcode, ArrayView<const uint32_t> payload) {
  out_.packet(opcode, payload);
  return out_.ok();
}

uint32_t start_sp_mode_cntl() {
  return kSpModeCntl_ConstantDemotionEnable.place(1) | kSpModeCntl_Isammode.place(hw::a6xx_isam_mode::kIsammodeGl);
}

namespace {

constexpr uint32_t align4(uint32_t v) { return (v + 3) & ~3u; }

StateStatus writer_status(const adreno_cs::StreamWriter& out) { return out.ok() ? StateStatus::Ok : StateStatus::Writer; }
// An Ir3 helper's refusal: the writer's error when it ran out, else the helper's.
StateStatus refused(const adreno_cs::StreamWriter& out) { return out.ok() ? StateStatus::ProgramRefused : StateStatus::Writer; }

uint32_t samplers_count(uint32_t used) { return used == 0 ? 0 : 32 - static_cast<uint32_t>(__builtin_clz(used)); }

ir3::StageProgram stage_program(ir3::Stage stage, const gpu::ShaderMetadata& m, uint64_t code) {
  ir3::StageProgram p;
  p.stage = stage;
  p.full_footprint = m.target[ir3::kTargetFullFootprint];
  p.half_footprint = m.target[ir3::kTargetHalfFootprint];
  p.branch_depth = m.target[ir3::kTargetBranchStack];
  p.instrlen = m.target[ir3::kTargetInstrlen];
  p.code_address = code;
  p.constlen = m.target[ir3::kTargetConstlen];
  p.ntex = p.nsamp = samplers_count(m.samplers_used);
  return p;
}

int32_t fragment_input_for(const gpu::ShaderMetadata& fs, gcn::TgsiSemantic semantic, uint8_t index) {
  for (uint32_t i = 0; i < fs.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fs.inputs[i];
    if (in.semantic == semantic && in.semantic_index == index && in.location != gpu::ShaderLink::kNoLocation) return static_cast<int32_t>(i);
  }
  return -1;
}

int32_t output_of(const gpu::ShaderMetadata& fs, gcn::TgsiSemantic semantic, uint8_t index) {
  for (uint32_t i = 0; i < fs.output_count && i < gpu::ShaderMetadata::kMaxOutputs; ++i)
    if (fs.outputs[i].semantic == semantic && fs.outputs[i].semantic_index == index && fs.outputs[i].location != gpu::ShaderLink::kNoLocation)
      return static_cast<int32_t>(i);
  return -1;
}

}  // namespace

StateStatus emit_program(const ProgramInput& in, adreno_cs::StreamWriter& out, ProgramInfo* info) {
  if (!in.isa || !in.vs || !in.fs || in.vs->stage != gpu::ShaderBackendStage::Vertex || in.fs->stage != gpu::ShaderBackendStage::Fragment) [[unlikely]]
    return StateStatus::BadArgument;
  if (in.isa->generation != ir3::Generation::A8xx || out.generation() != adreno_cs::Generation::A8xx) [[unlikely]] return StateStatus::BadArgument;
  if (in.color_targets == 0 || in.color_targets > kMaxColorTargets || in.attributes.size() > kMaxFetches) [[unlikely]] return StateStatus::BadArgument;
  if ((in.vs_code & 127) != 0 || (in.fs_code & 127) != 0 || in.vs_code == 0 || in.fs_code == 0) [[unlikely]] return StateStatus::BadArgument;
  const gpu::ShaderMetadata& vs = *in.vs;
  const gpu::ShaderMetadata& fs = *in.fs;
  // The texture state this device emits is the fragment stage's alone.
  if (vs.samplers_used != 0) [[unlikely]] return StateStatus::Unsupported;
  if (vs.target[ir3::kTargetPosition] == ir3::kTargetNoRegister) [[unlikely]] return StateStatus::BadArgument;
  for (const AttributeFetch& a : in.attributes)
    if (a.input >= vs.input_count || a.input >= gpu::ShaderMetadata::kMaxInputs || a.offset > 0xfff || a.buffer >= kMaxVertexBuffers) [[unlikely]]
      return StateStatus::BadArgument;

  Pm4StateSink sink(out);
  if (!sink.set_base(kSpModeCntl, start_sp_mode_cntl())) [[unlikely]] return StateStatus::Writer;
  // The tessellation and geometry stages are off (SP_UPDATE_CNTL belongs to the kernel on A8xx).
  for (uint32_t r : {kSpHsConfig, kSpDsConfig, kSpGsConfig, kSpHsInstrSize, kSpDsInstrSize, kSpGsInstrSize, kSpHsConstConfig, kSpDsConstConfig,
                     kSpGsConstConfig})
    out.write_register(r, 0);

  const ir3::StageProgram vsp = stage_program(ir3::Stage::Vertex, vs, in.vs_code);
  const ir3::StageProgram fsp = stage_program(ir3::Stage::Fragment, fs, in.fs_code);
  if (ir3::write_stage_program(*in.isa, vsp, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);
  if (ir3::write_stage_program(*in.isa, fsp, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);
  for (const ir3::StageProgram* p : {&vsp, &fsp}) {
    ir3::ShaderLoad load;
    load.stage = p->stage;
    load.code_address = p->code_address;
    load.instrlen = p->instrlen;
    load.constlen = p->constlen;
    if (ir3::write_shader_load(*in.isa, load, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);
  }

  // Vertex fetch: one fetch and decode per attribute whose input the shader reads.
  ir3::VertexAttribute dests[kMaxFetches];
  uint32_t fetches = 0, vertex_buffers = 0;
  for (const AttributeFetch& a : in.attributes) {
    const gpu::ShaderLink& input = vs.inputs[a.input];
    if (input.location == gpu::ShaderLink::kNoLocation) continue;
    const uint32_t instr = kVfdFetchInstrInstr_Idx.place(a.buffer) | kVfdFetchInstrInstr_Offset.place(a.offset) |
                           kVfdFetchInstrInstr_Instanced.place(a.instanced ? 1 : 0) | kVfdFetchInstrInstr_Format.place(a.format) |
                           kVfdFetchInstrInstr_Swap.place(a.swap) | kVfdFetchInstrInstr_Unk30.place(1) | kVfdFetchInstrInstr_Float.place(a.integer ? 0 : 1);
    const uint32_t pair[2] = {instr, a.instanced ? a.step_rate : 0};
    out.write_registers(kVfdFetchInstrInstr.at(fetches), ArrayView<const uint32_t>(pair, 2));
    vertex_buffers = a.buffer + 1u > vertex_buffers ? a.buffer + 1u : vertex_buffers;
    dests[fetches].regid = static_cast<uint8_t>(input.location);
    dests[fetches].writemask = ir3::target_input_mask(vs.target, a.input);
    ++fetches;
  }
  out.write_register(kVfdCntl0, kVfdCntl0_FetchCnt.place(vertex_buffers) | kVfdCntl0_DecodeCnt.place(fetches));
  // PC_VS_INPUT_CNTL (A8xx): INSTR_CNT the decoded attributes (Mesa's value, status file); the Ir3 unit adds SIDEBAND_CNT.
  if (!sink.set_base(kPcVsInputCntl, kPcVsInputCntl_InstrCnt.place(fetches))) [[unlikely]] return StateStatus::Writer;
  if (ir3::write_vertex_attributes(*in.isa, ArrayView<const ir3::VertexAttribute>(dests, fetches), sink) != ir3::ProgramStatus::Ok) [[unlikely]]
    return refused(out);
  ir3::VertexSystemValues sysvals;
  sysvals.vertex_id = static_cast<uint8_t>(vs.target[ir3::kTargetVertexId]);
  sysvals.instance_id = static_cast<uint8_t>(vs.target[ir3::kTargetInstanceId]);
  if (ir3::write_vertex_system_values(*in.isa, sysvals, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);

  // Varying linkage: each vertex output the fragment shader reads goes to that input's location; the position (and a point size) after them.
  ir3::VaryingOutput map[kMaxOutputMap];
  uint32_t outputs = 0;
  uint32_t end = fs.target[ir3::kTargetVaryingComponents];
  int32_t psize_output = -1;
  for (uint32_t o = 0; o < vs.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    const gpu::ShaderLink& link = vs.outputs[o];
    if (link.location == gpu::ShaderLink::kNoLocation) continue;
    if (link.semantic == gcn::TgsiSemantic::PointSize) {
      psize_output = static_cast<int32_t>(o);
      continue;
    }
    if (link.semantic == gcn::TgsiSemantic::Position) continue;
    const int32_t fi = fragment_input_for(fs, link.semantic, link.semantic_index);
    if (fi < 0) continue;
    if (outputs + 2 >= kMaxOutputMap) [[unlikely]] return StateStatus::Unsupported;
    const uint32_t location = fs.inputs[fi].location;
    map[outputs].regid = static_cast<uint8_t>(link.location);
    map[outputs].compmask = ir3::target_output_mask(vs.target, o);
    map[outputs].location = static_cast<uint8_t>(location);
    ++outputs;
    end = location + 4 > end ? location + 4 : end;
  }
  const uint32_t position_location = align4(end);
  const uint32_t psize_location = psize_output >= 0 ? position_location + 4 : 0xff;
  const uint32_t stride = position_location + (psize_output >= 0 ? 8 : 4);
  if (stride > kVaryingComponents) [[unlikely]] return StateStatus::Unsupported;
  map[outputs].regid = static_cast<uint8_t>(vs.target[ir3::kTargetPosition]);
  map[outputs].compmask = 0xf;
  map[outputs].location = static_cast<uint8_t>(position_location);
  ++outputs;
  if (psize_output >= 0) {
    map[outputs].regid = static_cast<uint8_t>(vs.outputs[psize_output].location);
    map[outputs].compmask = 0x1;
    map[outputs].location = static_cast<uint8_t>(psize_location);
    ++outputs;
  }
  if (ir3::write_output_map(*in.isa, ir3::Stage::Vertex, ArrayView<const ir3::VaryingOutput>(map, outputs), ir3::kRegNotUsed, sink) !=
      ir3::ProgramStatus::Ok) [[unlikely]]
    return refused(out);
  out.write_register(kVpcVsCntl, kVpcXsCntl_StrideInVpc.place(stride) | kVpcXsCntl_Positionloc.place(position_location) |
                                     kVpcXsCntl_Psizeloc.place(psize_location));
  out.write_register(kPcVsCntl, kPcXsCntl_StrideInVpc.place(stride) | kPcXsCntl_Psize.place(psize_output >= 0 ? 1 : 0));
  // No layer, view or shading-rate output (0xff: no location), no clip or cull distances.
  out.write_register(kVpcVsSivCntl, kVpcVsSivCntl_Layerloc.place(0xff) | kVpcVsSivCntl_Viewloc.place(0xff) | kVpcVsSivCntl_Shadingrateloc.place(0xff));
  out.write_register(kGrasSuVsSivCntl, 0);
  out.write_register(kVpcVsClipCullCntl, kVpcVsClipCullCntl_ClipDist03Loc.place(0xff) | kVpcVsClipCullCntl_ClipDist47Loc.place(0xff));
  out.write_register(kGrasClVsClipCullDistance, 0);
  // Filled polygons; the first vertex provokes.
  const uint32_t triangles = hw::a6xx_polygon_mode::kPolymode6Triangles;
  out.write_register(kVpcRastCntl, kVpcRastCntl_Mode.place(triangles));
  out.write_register(kVpcPsRastCntl, kVpcPsRastCntl_Mode.place(triangles));
  out.write_register(kPcDgenRastCntl, kPcDgenRastCntl_Mode.place(triangles));
  out.write_register(kVpcPcCntl, 0);
  out.write_register(kPcCntl, 0);

  // Fragment varyings and inputs.
  ir3::FragmentVaryings varyings;
  varyings.total_components = fs.target[ir3::kTargetVaryingComponents];
  for (uint32_t i = 0; i < fs.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& link = fs.inputs[i];
    if (link.location == gpu::ShaderLink::kNoLocation) continue;
    const uint8_t mask = ir3::target_input_mask(fs.target, i);
    for (uint32_t c = 0; c < 4; ++c) {
      const uint32_t bit = link.location + c;
      if ((mask >> c & 1) != 0 && bit < kVaryingComponents) varyings.read_mask[bit / 32] |= 1u << (bit % 32);
    }
  }
  if (ir3::write_fragment_varyings(*in.isa, varyings, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);
  static constexpr uint8_t kZeroModes[kVaryingComponents] = {};
  if (ir3::write_varying_modes(*in.isa, ArrayView<const uint8_t>(kZeroModes, kVaryingComponents), ArrayView<const uint8_t>(kZeroModes, kVaryingComponents),
                               sink) != ir3::ProgramStatus::Ok) [[unlikely]]
    return refused(out);
  const bool uses_ij = (fs.target[ir3::kTargetFlags] & ir3::kTargetFlagUsesIj) != 0;
  const uint8_t ij = uses_ij ? static_cast<uint8_t>(fs.target[ir3::kTargetIjPerspPixel]) : ir3::kRegNotUsed;
  // SP_PS_WAVE_CNTL: VARYINGS when the shader fetches any. SP_PS_CNTL_1: wave pairs on (section 11: FS wave-pair mode, A8XX_WAVE_PAIR_ENABLE).
  if (!sink.set_base(kSpPsWaveCntl, kSpPsWaveCntl_Varyings.place(varyings.total_components != 0 ? 1 : 0)) ||
      !sink.set_base(kSpPsCntl1, kSpPsCntl1_WavePairMode.place(hw::a8xx_wave_pair_mode::kA8xxWavePairEnable))) [[unlikely]]
    return StateStatus::Writer;
  ir3::FragmentInputs inputs;
  inputs.ij[static_cast<uint32_t>(ir3::Barycentric::PerspPixel)] = ij;
  inputs.varyings = varyings.total_components != 0;
  if (ir3::write_fragment_inputs(*in.isa, inputs, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);
  ir3::TexturePrefetchState prefetch;
  prefetch.ij_persp_pixel = ij;
  if (ir3::write_texture_prefetch(*in.isa, prefetch, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);

  // Fragment outputs: target k takes COLOR[k].
  ir3::ColorOutput colors[kMaxColorTargets];
  for (uint32_t k = 0; k < in.color_targets; ++k) {
    const int32_t o = output_of(fs, gcn::TgsiSemantic::Color, static_cast<uint8_t>(k));
    colors[k].regid = o >= 0 ? static_cast<uint8_t>(fs.outputs[o].location) : ir3::kRegNotUsed;
    colors[k].components = 0xf;
  }
  ir3::FragmentOutputs fo;
  fo.depth = static_cast<uint8_t>(fs.target[ir3::kTargetDepth]);
  fo.colors = ArrayView<const ir3::ColorOutput>(colors, in.color_targets);
  if (ir3::write_fragment_outputs(*in.isa, fo, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);
  // The fragment shader runs; no alpha test (SP_ALPHA_TEST_CNTL is new on A8xx, section 11); the texture table size.
  out.write_register(kRbRenderCntl, 0);
  out.write_register(kGrasSuRenderCntl, 0);
  out.write_register(kSpRenderCntl, 0);
  out.write_register(kRbAlphaTestCntl, 0);
  out.write_register(kSpAlphaTestCntl, 0);
  out.write_register(kSpPsTsize, fsp.ntex);

  if (info) {
    info->vs_constlen = vsp.constlen;
    info->fs_constlen = fsp.constlen;
    info->fs_textures = fsp.ntex;
    info->fs_late_z = (fs.target[ir3::kTargetFlags] & ir3::kTargetFlagKill) != 0 || fs.target[ir3::kTargetDepth] != ir3::kTargetNoRegister;
    info->vpc_stride = stride;
    info->position_location = position_location;
    info->fetches = fetches;
  }
  return writer_status(out);
}

StateStatus emit_raster(const RasterInput& in, adreno_cs::StreamWriter& out) {
  if (in.depth_func > 7 || in.front.func > 7 || in.back.func > 7 || in.front.fail > 7 || in.front.zpass > 7 || in.front.zfail > 7 ||
      in.back.fail > 7 || in.back.zpass > 7 || in.back.zfail > 7) [[unlikely]]
    return StateStatus::BadArgument;
  // Clip-space z is 0..1 (ZERO_GB_SCALE_Z); without depth clipping the depth is clamped to the viewport's range instead.
  const uint32_t no_clip = in.depth_clip ? 0 : 1;
  out.write_register(kGrasClCntl, kGrasClCntl_ZnearClipDisable.place(no_clip) | kGrasClCntl_ZfarClipDisable.place(no_clip) |
                                      kGrasClCntl_ZClampEnable.place(no_clip) | kGrasClCntl_ZeroGbScaleZ.place(1) | kGrasClCntl_VpClipCodeIgnore.place(1));
  // Lines one pixel wide (half width 0.5 with two fraction bits).
  out.write_register(kGrasSuCntl, kGrasSuCntl_CullFront.place(in.cull_front ? 1 : 0) | kGrasSuCntl_CullBack.place(in.cull_back ? 1 : 0) |
                                      kGrasSuCntl_FrontCw.place(in.front_cw ? 1 : 0) | kGrasSuCntl_Linehalfwidth.place(2));
  // Points one pixel (1.0 with four fraction bits), no polygon offset.
  out.write_register(kGrasSuPointMinmax, kGrasSuPointMinmax_Min.place(16) | kGrasSuPointMinmax_Max.place(16));
  out.write_register(kGrasSuPointSize, 16);
  const uint32_t poly[3] = {0, 0, 0};
  out.write_registers(kGrasSuPolyOffsetScale, ArrayView<const uint32_t>(poly, 3));

  // Depth: a write without a test is a test that always passes.
  const bool test = in.depth_test || in.depth_write;
  const uint32_t func = in.depth_test ? in.depth_func : hw::adreno_compare_func::kFuncAlways;
  out.write_register(kRbDepthCntl, kRbDepthCntl_ZTestEnable.place(test ? 1 : 0) | kRbDepthCntl_ZWriteEnable.place(in.depth_write ? 1 : 0) |
                                       kRbDepthCntl_Zfunc.place(func) | kRbDepthCntl_ZClampEnable.place(no_clip) |
                                       kRbDepthCntl_ZReadEnable.place(test ? 1 : 0));
  out.write_register(kGrasSuDepthCntl, kGrasSuDepthCntl_ZTestEnable.place(test ? 1 : 0));
  // Z mode without LRZ (A6xx 11.6): LATE_Z when the pass's depth test is off or the shader may discard or writes depth, else EARLY_Z.
  const uint32_t zmode = (!in.depth_test || in.late_z) ? hw::a6xx_ztest_mode::kA6xxLateZ : hw::a6xx_ztest_mode::kA6xxEarlyZ;
  out.write_register(kRbDepthPlaneCntl, zmode);
  out.write_register(kGrasSuDepthPlaneCntl, zmode);

  const StencilFace& f = in.front;
  const StencilFace& b = in.separate_back ? in.back : in.front;
  const uint32_t stencil = in.stencil ? (kRbStencilCntl_StencilEnable.place(1) | kRbStencilCntl_StencilEnableBf.place(in.separate_back ? 1 : 0) |
                                         kRbStencilCntl_StencilRead.place(1) | kRbStencilCntl_Func.place(f.func) | kRbStencilCntl_Fail.place(f.fail) |
                                         kRbStencilCntl_Zpass.place(f.zpass) | kRbStencilCntl_Zfail.place(f.zfail) | kRbStencilCntl_FuncBf.place(b.func) |
                                         kRbStencilCntl_FailBf.place(b.fail) | kRbStencilCntl_ZpassBf.place(b.zpass) | kRbStencilCntl_ZfailBf.place(b.zfail))
                                    : 0u;
  out.write_register(kRbStencilCntl, stencil);
  out.write_register(kGrasSuStencilCntl, kGrasSuStencilCntl_StencilEnable.place(in.stencil ? 1 : 0));
  const uint32_t stencil_values[3] = {kRbStencilRefCntl_Ref.place(f.ref) | kRbStencilRefCntl_Bfref.place(b.ref),
                                      kRbStencilMask_Mask.place(f.mask) | kRbStencilMask_Bfmask.place(b.mask),
                                      kRbStencilWriteMask_Wrmask.place(f.write_mask) | kRbStencilWriteMask_Bfwrmask.place(b.write_mask)};
  static_assert(kRbStencilMask == kRbStencilRefCntl + 1 && kRbStencilWriteMask == kRbStencilRefCntl + 2);
  out.write_registers(kRbStencilRefCntl, ArrayView<const uint32_t>(stencil_values, 3));
  return writer_status(out);
}

namespace {
// The largest adreno_rb_blend_factor value (ONE_MINUS_SRC1_ALPHA) and a3xx_rb_blend_opcode value (MAX_DST_SRC).
constexpr uint32_t kMaxBlendFactor = hw::adreno_rb_blend_factor::kFactorOneMinusSrc1Alpha;
constexpr uint32_t kMaxBlendOp = hw::a3xx_rb_blend_opcode::kBlendMaxDstSrc;
constexpr uint32_t kRopCopy = 12;   // a3xx_rop_code ROP_COPY: the logic operation is off
}  // namespace

StateStatus emit_blend(const BlendInput& in, adreno_cs::StreamWriter& out) {
  if (in.targets == 0 || in.targets > kMaxColorTargets) [[unlikely]] return StateStatus::BadArgument;
  uint32_t reads_dest = 0, enabled = 0;
  for (uint32_t i = 0; i < kMaxColorTargets; ++i) {
    BlendTarget t;
    if (i < in.targets) t = in.target[i];
    else t.write_mask = 0;   // targets past the pass's write nothing
    if (t.src_rgb > kMaxBlendFactor || t.dst_rgb > kMaxBlendFactor || t.src_alpha > kMaxBlendFactor || t.dst_alpha > kMaxBlendFactor ||
        t.op_rgb > kMaxBlendOp || t.op_alpha > kMaxBlendOp || t.write_mask > 0xf) [[unlikely]]
      return StateStatus::BadArgument;
    const uint32_t control = kRbMrtControl_ColorBlendEn.place(t.enable ? 1 : 0) | kRbMrtControl_AlphaBlendEn.place(t.enable ? 1 : 0) |
                             kRbMrtControl_RopCode.place(kRopCopy) | kRbMrtControl_ComponentEnable.place(t.write_mask);
    const uint32_t blend = kRbMrtBlendControl_RgbSrcFactor.place(t.src_rgb) | kRbMrtBlendControl_RgbBlendOpcode.place(t.op_rgb) |
                           kRbMrtBlendControl_RgbDestFactor.place(t.dst_rgb) | kRbMrtBlendControl_AlphaSrcFactor.place(t.src_alpha) |
                           kRbMrtBlendControl_AlphaBlendOpcode.place(t.op_alpha) | kRbMrtBlendControl_AlphaDestFactor.place(t.dst_alpha);
    const uint32_t pair[2] = {control, blend};
    static_assert(kRbMrtBlendControl.first == kRbMrtControl.first + 1);
    out.write_registers(kRbMrtControl.at(i), ArrayView<const uint32_t>(pair, 2));
    reads_dest |= (i < in.targets && (t.enable || t.write_mask != 0xf)) ? 1u << i : 0u;
    enabled |= (i < in.targets && t.enable) ? 1u << i : 0u;
  }
  out.write_register(kRbBlendCntl, kRbBlendCntl_BlendReadsDest.place(reads_dest) | kRbBlendCntl_IndependentBlend.place(in.independent ? 1 : 0) |
                                       kRbBlendCntl_SampleMask.place(0xffff));
  out.write_register(kSpBlendCntl, kSpBlendCntl_EnableBlend.place(enabled) | kSpBlendCntl_IndependentBlendEn.place(in.independent ? 1 : 0));
  static_assert(kRbBlendConstantAlphaFp32 == kRbBlendConstantRedFp32 + 3);
  out.write_registers(kRbBlendConstantRedFp32, ArrayView<const uint32_t>(in.constant, 4));
  return writer_status(out);
}

namespace {

// GRAS_SC_*_SCISSOR TL/BR: X in 15:0, Y in 31:16 (the companion's fields).
constexpr uint32_t xy(uint32_t x, uint32_t y) { return (x & 0xffff) | (y & 0xffff) << 16; }

bool rect_registers(const Rect& r, uint32_t* tl, uint32_t* br) {
  if (r.empty) {
    *tl = xy(1, 1);
    *br = xy(0, 0);
    return true;
  }
  if (r.x0 > r.x1 || r.y0 > r.y1 || r.x1 > 0x7fff || r.y1 > 0x7fff) [[unlikely]] return false;
  *tl = xy(r.x0, r.y0);
  *br = xy(r.x1, r.y1);
  return true;
}

}  // namespace

StateStatus emit_viewport(const ViewportInput& in, adreno_cs::StreamWriter& out) {
  uint32_t vp_tl = 0, vp_br = 0, sc_tl = 0, sc_br = 0;
  if (!rect_registers(in.viewport, &vp_tl, &vp_br) || !rect_registers(in.scissor, &sc_tl, &sc_br)) [[unlikely]] return StateStatus::BadArgument;
  static_assert(kGrasClViewportZscale.first == kGrasClViewportXoffset.first + 5 && kGrasClViewportZclampMax.first == kGrasClViewportZclampMin.first + 1);
  static_assert(kGrasScViewportScissorBr.first == kGrasScViewportScissorTl.first + 1 && kGrasScScreenScissorBr.first == kGrasScScreenScissorTl.first + 1);
  const uint32_t transform[6] = {in.offset[0], in.scale[0], in.offset[1], in.scale[1], in.offset[2], in.scale[2]};
  out.write_registers(kGrasClViewportXoffset.at(0), ArrayView<const uint32_t>(transform, 6));
  const uint32_t clamp[2] = {in.z_min, in.z_max};
  out.write_registers(kGrasClViewportZclampMin.at(0), ArrayView<const uint32_t>(clamp, 2));
  const uint32_t vp[2] = {vp_tl, vp_br}, sc[2] = {sc_tl, sc_br};
  out.write_registers(kGrasScViewportScissorTl.at(0), ArrayView<const uint32_t>(vp, 2));
  out.write_registers(kGrasScScreenScissorTl.at(0), ArrayView<const uint32_t>(sc, 2));
  return writer_status(out);
}

StateStatus emit_vertex_buffers(ArrayView<const VertexBuffer> buffers, adreno_cs::StreamWriter& out) {
  if (buffers.size() > kMaxVertexBuffers) [[unlikely]] return StateStatus::BadArgument;
  static_assert(kVfdVertexBufferSize.first == kVfdVertexBufferBase.first + 2 && kVfdVertexBufferStride.first == kVfdVertexBufferBase.first + 3);
  for (uint32_t i = 0; i < kMaxVertexBuffers; ++i) {
    VertexBuffer b;
    if (i < buffers.size()) b = buffers[i];
    if (b.address >> 49 != 0) [[unlikely]] return StateStatus::BadArgument;
    const uint32_t values[4] = {static_cast<uint32_t>(b.address), static_cast<uint32_t>(b.address >> 32), b.size, b.stride};
    out.write_registers(kVfdVertexBufferBase.at(i), ArrayView<const uint32_t>(values, 4));
  }
  return writer_status(out);
}

StateStatus emit_textures(uint64_t textures, uint64_t samplers, uint32_t count, adreno_cs::StreamWriter& out) {
  if (count == 0 || count > 16 || (textures & 63) != 0 || (samplers & 15) != 0 || textures >> 49 != 0 || samplers >> 49 != 0) [[unlikely]]
    return StateStatus::BadArgument;
  const uint8_t block = ir3::state_block6_texture(ir3::Stage::Fragment);
  const Optional<uint32_t> sampler_dw0 = ir3::load_state6_dword0(0, ir3::StateType6::Shader, ir3::StateSource6::Indirect, block, count);
  const Optional<uint32_t> texture_dw0 = ir3::load_state6_dword0(0, ir3::StateType6::Constants, ir3::StateSource6::Indirect, block, count);
  if (!sampler_dw0.has_value() || !texture_dw0.has_value()) [[unlikely]] return StateStatus::BadArgument;
  out.packet(ir3::kOpLoadState6Frag, {*sampler_dw0, static_cast<uint32_t>(samplers), static_cast<uint32_t>(samplers >> 32)});
  out.packet(ir3::kOpLoadState6Frag, {*texture_dw0, static_cast<uint32_t>(textures), static_cast<uint32_t>(textures >> 32)});
  out.write_register64(kSpPsSamplerBase, samplers);
  out.write_register64(kSpPsTexmemobjBase, textures);
  out.write_register(kSpPsTsize, count);
  return writer_status(out);
}

StateStatus emit_constants(const ir3::ChipInfo& isa, ir3::Stage stage, uint32_t constlen, ArrayView<const uint32_t> dwords,
                           adreno_cs::StreamWriter& out) {
  if (stage != ir3::Stage::Vertex && stage != ir3::Stage::Fragment) [[unlikely]] return StateStatus::BadArgument;
  if (dwords.size() == 0 || constlen == 0) return writer_status(out);
  Pm4StateSink sink(out);
  if (ir3::write_constants(isa, stage, 0, constlen, dwords, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return refused(out);
  return writer_status(out);
}

StateStatus emit_draw(const DrawInput& in, adreno_cs::StreamWriter& out) {
  const bool size_ok = in.index_size == hw::a4xx_index_size::kIndex4Size_16Bit || in.index_size == hw::a4xx_index_size::kIndex4Size_32Bit;
  if (in.primitive > 0x3f || (in.indexed && !size_ok) || in.index_address >> 49 != 0) [[unlikely]] return StateStatus::BadArgument;
  if (in.count == 0 || in.instances == 0) return writer_status(out);   // nothing to draw
  const uint64_t index_align = in.index_size == hw::a4xx_index_size::kIndex4Size_32Bit ? 3 : 1;
  if (in.indexed && (in.max_indices < in.count || (in.index_address & index_align) != 0)) [[unlikely]] return StateStatus::BadArgument;
  adreno_cs::DrawInitiator init;
  init.prim_type = in.primitive;
  init.source = in.indexed ? hw::pc_di_src_sel::kDiSrcSelDma : hw::pc_di_src_sel::kDiSrcSelAutoIndex;
  init.vis_cull = hw::pc_di_vis_cull_mode::kIgnoreVisibility;
  init.index_size = in.indexed ? in.index_size : 0;
  const Optional<uint32_t> initiator = adreno_cs::draw_initiator(adreno_cs::Generation::A8xx, init);
  if (!initiator.has_value()) [[unlikely]] return StateStatus::BadArgument;
  out.write_register(kVfdIndexOffset, in.indexed ? static_cast<uint32_t>(in.vertex_offset) : in.first_vertex);
  out.write_register(kVfdInstanceStartOffset, in.first_instance);
  if (in.indexed) {
    out.packet(hw::adreno_pm4_type3_packets::kCpDrawIndxOffset, {*initiator, in.instances, in.count, 0u, static_cast<uint32_t>(in.index_address),
                                                                  static_cast<uint32_t>(in.index_address >> 32), in.max_indices});
  } else {
    out.packet(hw::adreno_pm4_type3_packets::kCpDrawIndxOffset, {*initiator, in.instances, in.count});
  }
  return writer_status(out);
}

}  // namespace hardware::adreno_a8xx
