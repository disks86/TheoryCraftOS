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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxState.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA6xx/AdrenoA6xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoCommandStream/AdrenoCsTables.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Linkage.hpp"

namespace hardware::adreno_a6xx {

using namespace reg::gpu;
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

bool A6xxPm4Sink::write_register(uint32_t offset, uint32_t value, uint32_t mask) { return write(offset, value, mask, false); }

bool A6xxPm4Sink::set_base(uint32_t offset, uint32_t value) { return write(offset, value, 0xffffffffu, true); }

bool A6xxPm4Sink::write(uint32_t offset, uint32_t value, uint32_t mask, bool keep) {
  Entry* entry = nullptr;
  for (uint32_t i = 0; i < count_; ++i) {
    if (entries_[i].offset == offset) entry = &entries_[i];
  }
  // A register written whole is remembered only when it is a base or was already masked; others need no entry.
  if (mask != 0xffffffffu || entry != nullptr || keep) {
    if (entry == nullptr) {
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

bool A6xxPm4Sink::load_state(uint8_t opcode, ArrayView<const uint32_t> payload) {
  out_.packet(opcode, payload);
  return out_.ok();
}

namespace {

constexpr uint32_t align4(uint32_t v) { return (v + 3) & ~3u; }

StateStatus writer_status(const adreno_cs::StreamWriter& out) { return out.ok() ? StateStatus::Ok : StateStatus::Writer; }

// An Ir3 helper's refusal: the writer's failure when it was the sink that refused, else the helper's.
StateStatus program_refused(const adreno_cs::StreamWriter& out) { return out.ok() ? StateStatus::ProgramRefused : StateStatus::Writer; }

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

// The input of `fs` that reads what the vertex output `semantic`/`index` writes; -1 when none.
int32_t fragment_input_for(const gpu::ShaderMetadata& fs, gcn::TgsiSemantic semantic, uint8_t index) {
  for (uint32_t i = 0; i < fs.input_count && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    const gpu::ShaderLink& in = fs.inputs[i];
    if (in.semantic == semantic && in.semantic_index == index && in.location != gpu::ShaderLink::kNoLocation) return static_cast<int32_t>(i);
  }
  return -1;
}

int32_t output_of(const gpu::ShaderMetadata& fs, gcn::TgsiSemantic semantic, uint8_t index) {
  for (uint32_t i = 0; i < fs.output_count && i < gpu::ShaderMetadata::kMaxOutputs; ++i) {
    const gpu::ShaderLink& o = fs.outputs[i];
    if (o.semantic == semantic && o.semantic_index == index && o.location != gpu::ShaderLink::kNoLocation) return static_cast<int32_t>(i);
  }
  return -1;
}

// Checks the input of emit_program before anything is written.
StateStatus check_program(const ProgramInput& in) {
  if (in.isa == nullptr || in.vs == nullptr || in.fs == nullptr) [[unlikely]] return StateStatus::BadArgument;
  if (in.isa->generation != ir3::Generation::A6xx) [[unlikely]] return StateStatus::BadArgument;
  if (in.vs->stage != gpu::ShaderBackendStage::Vertex || in.fs->stage != gpu::ShaderBackendStage::Fragment) [[unlikely]]
    return StateStatus::BadArgument;
  if (in.color_targets == 0 || in.color_targets > kMaxColorTargets || in.attributes.size() > kMaxFetches) [[unlikely]]
    return StateStatus::BadArgument;
  if ((in.vs_code & 127) != 0 || (in.fs_code & 127) != 0 || in.vs_code == 0 || in.fs_code == 0) [[unlikely]] return StateStatus::BadArgument;
  // The texture state these emitters write is the fragment stage's alone.
  if (in.vs->samplers_used != 0) [[unlikely]] return StateStatus::Unsupported;
  if (in.vs->target[ir3::kTargetPosition] == ir3::kTargetNoRegister) [[unlikely]] return StateStatus::BadArgument;
  for (const AttributeFetch& a : in.attributes) {
    if (a.input >= in.vs->input_count || a.input >= gpu::ShaderMetadata::kMaxInputs || a.offset > 0xfff || a.buffer >= kMaxVertexBuffers ||
        a.swap > 3 || (a.instanced && a.step_rate == 0)) [[unlikely]]
      return StateStatus::BadArgument;
  }
  return StateStatus::Ok;
}

}  // namespace

StateStatus emit_program(const ProgramInput& in, adreno_cs::StreamWriter& out, ProgramInfo* info) {
  const StateStatus checked = check_program(in);
  if (checked != StateStatus::Ok) [[unlikely]] return checked;
  const gpu::ShaderMetadata& vs = *in.vs;
  const gpu::ShaderMetadata& fs = *in.fs;
  const ir3::ChipInfo& isa = *in.isa;

  A6xxPm4Sink sink(out);
  // The fields the Ir3 helpers set in SP_MODE_CNTL go on top of the base value.
  if (!sink.set_base(kSpModeCntl, kSpModeCntlBase)) [[unlikely]] return StateStatus::Writer;
  // Every graphics stage's state is reloaded with the new program (Ir3ShaderIsa.md 10).
  out.write_register(kSpUpdateCntl, kSpUpdateCntl_VsState.place(1) | kSpUpdateCntl_HsState.place(1) | kSpUpdateCntl_DsState.place(1) |
                                        kSpUpdateCntl_GsState.place(1) | kSpUpdateCntl_FsState.place(1) | kSpUpdateCntl_GfxUav.place(1) |
                                        kSpUpdateCntl_GfxBindless.place(0x1f));
  // The tessellation and geometry stages are off.
  for (uint32_t config : {kSpHsConfig, kSpDsConfig, kSpGsConfig}) out.write_register(config, 0);
  for (uint32_t size : {kSpHsInstrSize, kSpDsInstrSize, kSpGsInstrSize}) out.write_register(size, 0);
  for (uint32_t cc : {kSpHsConstConfig, kSpDsConstConfig, kSpGsConstConfig}) out.write_register(cc, 0);
  for (uint32_t cntl : {kPcHsCntl, kPcDsCntl, kPcGsCntl, kVpcGsCntl, kVpcDsCntl}) out.write_register(cntl, 0);

  // The two stages (Ir3 10 steps 1-4).
  const ir3::StageProgram vsp = stage_program(ir3::Stage::Vertex, vs, in.vs_code);
  const ir3::StageProgram fsp = stage_program(ir3::Stage::Fragment, fs, in.fs_code);
  if (ir3::write_stage_program(isa, vsp, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);
  if (ir3::write_stage_program(isa, fsp, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);
  for (const ir3::StageProgram* p : {&vsp, &fsp}) {
    ir3::ShaderLoad load;
    load.stage = p->stage;
    load.code_address = p->code_address;
    load.instrlen = p->instrlen;
    load.constlen = p->constlen;
    if (ir3::write_shader_load(isa, load, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);
  }
  out.write_register(kSpVsTsize, 0);
  out.write_register(kSpPsTsize, fsp.ntex);

  // Vertex fetch: one fetch and destination per attribute whose input the shader reads.
  ir3::VertexAttribute dests[kMaxFetches];
  uint32_t fetches = 0, vertex_buffers = 0;
  for (const AttributeFetch& a : in.attributes) {
    const gpu::ShaderLink& input = vs.inputs[a.input];
    if (input.location == gpu::ShaderLink::kNoLocation) continue;
    const uint32_t instr = kVfdFetchInstrInstr_Idx.place(a.buffer) | kVfdFetchInstrInstr_Offset.place(a.offset) |
                           kVfdFetchInstrInstr_Instanced.place(a.instanced ? 1 : 0) | kVfdFetchInstrInstr_Format.place(a.format) |
                           kVfdFetchInstrInstr_Swap.place(a.swap) | kVfdFetchInstrInstr_Unk30.place(1) |
                           kVfdFetchInstrInstr_Float.place(a.integer ? 0 : 1);
    const uint32_t pair[2] = {instr, a.instanced ? a.step_rate : 0u};
    out.write_registers(kVfdFetchInstrInstr + fetches * kVfdFetchInstrInstrStride, ArrayView<const uint32_t>(pair, 2));
    vertex_buffers = a.buffer + 1u > vertex_buffers ? a.buffer + 1u : vertex_buffers;
    dests[fetches].regid = static_cast<uint8_t>(input.location);
    dests[fetches].writemask = ir3::target_input_mask(vs.target, a.input);
    ++fetches;
  }
  // FETCH_CNT: the vertex buffers read (VFD_VERTEX_BUFFER 0 .. n-1); DECODE_CNT: the attributes decoded.
  out.write_register(kVfdCntl0, kVfdCntl0_FetchCnt.place(vertex_buffers) | kVfdCntl0_DecodeCnt.place(fetches));
  if (ir3::write_vertex_attributes(isa, ArrayView<const ir3::VertexAttribute>(dests, fetches), sink) != ir3::ProgramStatus::Ok) [[unlikely]]
    return program_refused(out);
  ir3::VertexSystemValues sysvals;
  sysvals.vertex_id = static_cast<uint8_t>(vs.target[ir3::kTargetVertexId]);
  sysvals.instance_id = static_cast<uint8_t>(vs.target[ir3::kTargetInstanceId]);
  if (ir3::write_vertex_system_values(isa, sysvals, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);

  // Varying linkage (Ir3 11.4): each vertex output the fragment shader reads goes to that input's location; the position (and a point
  // size) after the last of them.
  ir3::VaryingOutput map[kMaxOutputMap];
  uint32_t outputs = 0;
  uint32_t end = fs.target[ir3::kTargetVaryingComponents];
  int32_t psize_output = -1;
  for (uint32_t o = 0; o < vs.output_count && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    const gpu::ShaderLink& link = vs.outputs[o];
    if (link.location == gpu::ShaderLink::kNoLocation || link.semantic == gcn::TgsiSemantic::Position) continue;
    if (link.semantic == gcn::TgsiSemantic::PointSize) {
      psize_output = static_cast<int32_t>(o);
      continue;
    }
    const int32_t fi = fragment_input_for(fs, link.semantic, link.semantic_index);
    if (fi < 0) continue;
    // Two slots stay free for the position and the point size.
    if (outputs + 2 >= kMaxOutputMap) [[unlikely]] return StateStatus::Unsupported;
    const uint32_t location = fs.inputs[fi].location;
    map[outputs].regid = static_cast<uint8_t>(link.location);
    map[outputs].compmask = ir3::target_output_mask(vs.target, o);
    map[outputs].location = static_cast<uint8_t>(location);
    ++outputs;
    end = location + 4 > end ? location + 4 : end;
  }
  const uint32_t position_location = align4(end);
  const uint32_t psize_location = psize_output >= 0 ? position_location + 4 : 0xffu;
  const uint32_t stride = position_location + (psize_output >= 0 ? 8u : 4u);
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
  if (ir3::write_output_map(isa, ir3::Stage::Vertex, ArrayView<const ir3::VaryingOutput>(map, outputs), ir3::kRegNotUsed, sink) !=
      ir3::ProgramStatus::Ok) [[unlikely]]
    return program_refused(out);
  out.write_register(kVpcVsCntl, kVpcVsCntl_StrideInVpc.place(stride) | kVpcVsCntl_Positionloc.place(position_location) |
                                     kVpcVsCntl_Psizeloc.place(psize_location));
  out.write_register(kPcVsCntl, kPcVsCntl_StrideInVpc.place(stride) | kPcVsCntl_Psize.place(psize_output >= 0 ? 1 : 0));
  // No layer, view or clip and cull distance outputs: their locations are 0xff.
  out.write_register(kVpcVsSivCntl, kVpcVsSivCntl_Layerloc.place(0xff) | kVpcVsSivCntl_Viewloc.place(0xff));
  out.write_register(kVpcVsSivCntlV2, kVpcVsSivCntlV2_Layerloc.place(0xff) | kVpcVsSivCntlV2_Viewloc.place(0xff));
  out.write_register(kGrasSuVsSivCntl, 0);
  out.write_register(kVpcVsClipCullCntl, kVpcVsClipCullCntl_ClipDist03Loc.place(0xff) | kVpcVsClipCullCntl_ClipDist47Loc.place(0xff));
  out.write_register(kVpcVsClipCullCntlV2, kVpcVsClipCullCntlV2_ClipDist03Loc.place(0xff) | kVpcVsClipCullCntlV2_ClipDist47Loc.place(0xff));
  out.write_register(kGrasClVsClipCullDistance, 0);
  // Filled polygons; the first vertex provokes.
  out.write_register(kVpcRastCntl, kVpcRastCntl_Mode.place(hw::kPolymodeTriangles));
  out.write_register(kVpcPsRastCntl, kVpcPsRastCntl_Mode.place(hw::kPolymodeTriangles));
  out.write_register(kPcDgenRastCntl, kPcDgenRastCntl_Mode.place(hw::kPolymodeTriangles));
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
  if (ir3::write_fragment_varyings(isa, varyings, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);
  // Interpolation is chosen by the instruction (bary.f or flat.b): every component smooth, none replaced.
  static constexpr uint8_t kZeroModes[kVaryingComponents] = {};
  if (ir3::write_varying_modes(isa, ArrayView<const uint8_t>(kZeroModes, kVaryingComponents),
                               ArrayView<const uint8_t>(kZeroModes, kVaryingComponents), sink) != ir3::ProgramStatus::Ok) [[unlikely]]
    return program_refused(out);
  const bool uses_ij = (fs.target[ir3::kTargetFlags] & ir3::kTargetFlagUsesIj) != 0;
  const uint8_t ij = uses_ij ? static_cast<uint8_t>(fs.target[ir3::kTargetIjPerspPixel]) : ir3::kRegNotUsed;
  // SP_PS_WAVE_CNTL: 64-fiber waves (no double wave), VARYINGS when the shader fetches any.
  out.write_register(kSpPsWaveCntl, kSpPsWaveCntl_Varyings.place(varyings.total_components != 0 ? 1 : 0));
  ir3::FragmentInputs inputs;
  inputs.ij[static_cast<uint32_t>(ir3::Barycentric::PerspPixel)] = ij;
  inputs.varyings = varyings.total_components != 0;
  if (ir3::write_fragment_inputs(isa, inputs, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);
  ir3::TexturePrefetchState prefetch;
  prefetch.ij_persp_pixel = ij;
  if (ir3::write_texture_prefetch(isa, prefetch, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);

  // Fragment outputs: target k takes COLOR[k] (or COLOR[0] for all with FS_COLOR0_WRITES_ALL_CBUFS); a target without an output gets none.
  ir3::ColorOutput colors[kMaxColorTargets];
  const int32_t color0 = output_of(fs, gcn::TgsiSemantic::Color, 0);
  for (uint32_t k = 0; k < in.color_targets; ++k) {
    const int32_t o = in.fs_color0_writes_all ? color0 : output_of(fs, gcn::TgsiSemantic::Color, static_cast<uint8_t>(k));
    colors[k].regid = o >= 0 ? static_cast<uint8_t>(fs.outputs[o].location) : ir3::kRegNotUsed;
    colors[k].components = 0xf;
  }
  ir3::FragmentOutputs fo;
  fo.depth = static_cast<uint8_t>(fs.target[ir3::kTargetDepth]);
  fo.colors = ArrayView<const ir3::ColorOutput>(colors, in.color_targets);
  if (ir3::write_fragment_outputs(isa, fo, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);

  if (info != nullptr) {
    info->vs_constlen = vsp.constlen;
    info->fs_constlen = fsp.constlen;
    info->fs_textures = fsp.ntex;
    info->fs_late_z = (fs.target[ir3::kTargetFlags] & ir3::kTargetFlagKill) != 0 || fs.target[ir3::kTargetDepth] != ir3::kTargetNoRegister;
    info->vpc_stride = stride;
    info->position_location = position_location;
    info->fetches = fetches;
    info->vertex_buffers = vertex_buffers;
  }
  return writer_status(out);
}

StateStatus emit_raster(const RasterInput& in, adreno_cs::StreamWriter& out) {
  const StencilFace& f = in.front;
  const StencilFace& b = in.separate_back ? in.back : in.front;
  // Every enum field is 3 bits wide and every value of 0..7 is defined, so one bound covers them.
  const uint8_t widest = static_cast<uint8_t>(in.depth_func | f.func | f.fail | f.zpass | f.zfail | b.func | b.fail | b.zpass | b.zfail);
  if (widest > 7) [[unlikely]] return StateStatus::BadArgument;
  // Clip-space z is 0..1 (ZERO_GB_SCALE_Z); without depth clipping the depth is clamped to the viewport's range instead.
  const uint32_t no_clip = in.depth_clip ? 0u : 1u;
  out.write_register(kGrasClCntl, kGrasClCntl_ZnearClipDisable.place(no_clip) | kGrasClCntl_ZfarClipDisable.place(no_clip) |
                                      kGrasClCntl_ZClampEnable.place(no_clip) | kGrasClCntl_ZeroGbScaleZ.place(1) |
                                      kGrasClCntl_VpClipCodeIgnore.place(1));
  // Lines one pixel wide: LINEHALFWIDTH 0.5 in fixed point with two fraction bits.
  out.write_register(kGrasSuCntl, kGrasSuCntl_CullFront.place(in.cull_front ? 1 : 0) | kGrasSuCntl_CullBack.place(in.cull_back ? 1 : 0) |
                                      kGrasSuCntl_FrontCw.place(in.front_cw ? 1 : 0) | kGrasSuCntl_Linehalfwidth.place(2));
  // Points one pixel: 1.0 with four fraction bits, as the minimum, maximum and size. No polygon offset.
  out.write_register(kGrasSuPointMinmax, kGrasSuPointMinmax_Min.place(16) | kGrasSuPointMinmax_Max.place(16));
  out.write_register(kGrasSuPointSize, kGrasSuPointSize_Value.place(16));
  const uint32_t poly[3] = {0, 0, 0};
  out.write_registers(kGrasSuPolyOffsetScale, ArrayView<const uint32_t>(poly, 3));

  // Depth: a write without a test is a test that always passes.
  const bool test = in.depth_test || in.depth_write;
  const uint32_t func = in.depth_test ? in.depth_func : hw::kFuncAlways;
  out.write_register(kRbDepthCntl, kRbDepthCntl_ZTestEnable.place(test ? 1 : 0) | kRbDepthCntl_ZWriteEnable.place(in.depth_write ? 1 : 0) |
                                       kRbDepthCntl_Zfunc.place(func) | kRbDepthCntl_ZClampEnable.place(no_clip) |
                                       kRbDepthCntl_ZReadEnable.place(test ? 1 : 0));
  out.write_register(kGrasSuDepthCntl, kGrasSuDepthCntl_ZTestEnable.place(test ? 1 : 0));
  // Z mode (11.6 without LRZ): LATE_Z when the pass's depth testing is off (a write alone included: its ALWAYS test is the hardware's, not
  // the pass's) or the shader may discard or writes depth; EARLY_Z otherwise.
  const uint32_t zmode = (!in.depth_test || in.late_z) ? hw::kLateZ : hw::kEarlyZ;
  out.write_register(kRbDepthPlaneCntl, kRbDepthPlaneCntl_ZMode.place(zmode));
  out.write_register(kGrasSuDepthPlaneCntl, kGrasSuDepthPlaneCntl_ZMode.place(zmode));

  const uint32_t stencil = in.stencil ? (kRbStencilCntl_StencilEnable.place(1) | kRbStencilCntl_StencilEnableBf.place(in.separate_back ? 1 : 0) |
                                         kRbStencilCntl_StencilRead.place(1) | kRbStencilCntl_Func.place(f.func) | kRbStencilCntl_Fail.place(f.fail) |
                                         kRbStencilCntl_Zpass.place(f.zpass) | kRbStencilCntl_Zfail.place(f.zfail) |
                                         kRbStencilCntl_FuncBf.place(b.func) | kRbStencilCntl_FailBf.place(b.fail) |
                                         kRbStencilCntl_ZpassBf.place(b.zpass) | kRbStencilCntl_ZfailBf.place(b.zfail))
                                      : 0u;
  out.write_register(kRbStencilCntl, stencil);
  out.write_register(kGrasSuStencilCntl, kGrasSuStencilCntl_StencilEnable.place(in.stencil ? 1 : 0));
  const uint32_t values[3] = {kRbStencilRefCntl_Ref.place(f.ref) | kRbStencilRefCntl_Bfref.place(b.ref),
                              kRbStencilMask_Mask.place(f.mask) | kRbStencilMask_Bfmask.place(b.mask),
                              kRbStencilWriteMask_Wrmask.place(f.write_mask) | kRbStencilWriteMask_Bfwrmask.place(b.write_mask)};
  out.write_registers(kRbStencilRefCntl, ArrayView<const uint32_t>(values, 3));
  return writer_status(out);
}

namespace {

// adreno_rb_blend_factor: 0, 1, 4-16 and 20-23 are defined.
constexpr bool blend_factor_valid(uint8_t f) { return f <= hw::kFactorMax && f != 2 && f != 3 && (f < 17 || f > 19); }

bool blend_target_valid(const BlendTarget& t) {
  return blend_factor_valid(t.src_rgb) && blend_factor_valid(t.dst_rgb) && blend_factor_valid(t.src_alpha) && blend_factor_valid(t.dst_alpha) &&
         t.op_rgb <= hw::kBlendOpMax && t.op_alpha <= hw::kBlendOpMax && t.write_mask <= 0xf;
}

}  // namespace

StateStatus emit_blend(const BlendInput& in, adreno_cs::StreamWriter& out) {
  if (in.targets == 0 || in.targets > kMaxColorTargets) [[unlikely]] return StateStatus::BadArgument;
  for (uint32_t i = 0; i < in.targets; ++i) {
    if (!blend_target_valid(in.target[i])) [[unlikely]] return StateStatus::BadArgument;
  }
  uint32_t reads_dest = 0, enabled = 0;
  for (uint32_t i = 0; i < kMaxColorTargets; ++i) {
    BlendTarget t;
    if (i < in.targets) {
      t = in.target[i];
    } else {
      t.write_mask = 0;   // targets past the pass's write nothing
    }
    // ROP_CODE COPY with the logic operation off.
    const uint32_t control = kRbMrtControl_ColorBlendEn.place(t.enable ? 1 : 0) | kRbMrtControl_AlphaBlendEn.place(t.enable ? 1 : 0) |
                             kRbMrtControl_RopCode.place(hw::kRopCopy) | kRbMrtControl_ComponentEnable.place(t.write_mask);
    const uint32_t blend = kRbMrtBlendControl_RgbSrcFactor.place(t.src_rgb) | kRbMrtBlendControl_RgbBlendOpcode.place(t.op_rgb) |
                           kRbMrtBlendControl_RgbDestFactor.place(t.dst_rgb) | kRbMrtBlendControl_AlphaSrcFactor.place(t.src_alpha) |
                           kRbMrtBlendControl_AlphaBlendOpcode.place(t.op_alpha) | kRbMrtBlendControl_AlphaDestFactor.place(t.dst_alpha);
    const uint32_t pair[2] = {control, blend};
    out.write_registers(kRbMrtControl + i * kRbMrtControlStride, ArrayView<const uint32_t>(pair, 2));
    // A target reads the destination when it blends or keeps some of its components.
    const uint32_t in_pass = i < in.targets ? 1u : 0u;
    reads_dest |= (in_pass & ((t.enable ? 1u : 0u) | (t.write_mask != 0xf ? 1u : 0u))) << i;
    enabled |= (in_pass & (t.enable ? 1u : 0u)) << i;
  }
  out.write_register(kRbBlendCntl, kRbBlendCntl_BlendReadsDest.place(reads_dest) | kRbBlendCntl_IndependentBlend.place(in.independent ? 1 : 0) |
                                       kRbBlendCntl_SampleMask.place(0xffff));
  out.write_register(kSpBlendCntl, kSpBlendCntl_EnableBlend.place(enabled) | kSpBlendCntl_IndependentBlendEn.place(in.independent ? 1 : 0));
  out.write_registers(kRbBlendConstantRedFp32, ArrayView<const uint32_t>(in.constant, 4));
  return writer_status(out);
}

namespace {

inline constexpr uint32_t kMaxCoordinate = 1u << 14;

constexpr uint32_t xy(uint32_t x, uint32_t y) { return (x & 0xffff) | (y & 0xffff) << 16; }

[[nodiscard]] bool rect_registers(const Rect& r, uint32_t* tl, uint32_t* br) {
  if (r.empty) {
    *tl = xy(1, 1);
    *br = xy(0, 0);
    return true;
  }
  if (r.x0 > r.x1 || r.y0 > r.y1 || r.x1 >= kMaxCoordinate || r.y1 >= kMaxCoordinate) [[unlikely]] return false;
  *tl = xy(r.x0, r.y0);
  *br = xy(r.x1, r.y1);
  return true;
}

}  // namespace

StateStatus emit_viewport(const ViewportInput& in, adreno_cs::StreamWriter& out) {
  uint32_t vp_tl = 0, vp_br = 0, sc_tl = 0, sc_br = 0;
  if (!rect_registers(in.viewport, &vp_tl, &vp_br) || !rect_registers(in.scissor, &sc_tl, &sc_br)) [[unlikely]] return StateStatus::BadArgument;
  const uint32_t transform[6] = {in.offset[0], in.scale[0], in.offset[1], in.scale[1], in.offset[2], in.scale[2]};
  out.write_registers(kGrasClViewportXoffset, ArrayView<const uint32_t>(transform, 6));
  const uint32_t clamp[2] = {in.z_min, in.z_max};
  out.write_registers(kGrasClViewportZclampMin, ArrayView<const uint32_t>(clamp, 2));
  out.write_registers(kRbViewportZclampMin, ArrayView<const uint32_t>(clamp, 2));
  const uint32_t vp[2] = {vp_tl, vp_br}, sc[2] = {sc_tl, sc_br};
  out.write_registers(kGrasScViewportScissorTl, ArrayView<const uint32_t>(vp, 2));
  out.write_registers(kGrasScScreenScissorTl, ArrayView<const uint32_t>(sc, 2));
  return writer_status(out);
}

StateStatus emit_vertex_buffers(ArrayView<const VertexBuffer> buffers, adreno_cs::StreamWriter& out) {
  if (buffers.size() > kMaxVertexBuffers) [[unlikely]] return StateStatus::BadArgument;
  for (const VertexBuffer& b : buffers) {
    if (b.address >> 49 != 0 || b.stride > kVfdVertexBufferStride_Value.mask()) [[unlikely]] return StateStatus::BadArgument;
  }
  for (uint32_t i = 0; i < kMaxVertexBuffers; ++i) {
    VertexBuffer b;
    if (i < buffers.size()) b = buffers[i];
    const uint32_t values[4] = {static_cast<uint32_t>(b.address), static_cast<uint32_t>(b.address >> 32), b.size,
                                kVfdVertexBufferStride_Value.place(b.stride)};
    out.write_registers(kVfdVertexBufferBase + i * kVfdVertexBufferBaseStride, ArrayView<const uint32_t>(values, 4));
  }
  return writer_status(out);
}

StateStatus emit_textures(uint64_t textures, uint64_t samplers, uint32_t count, adreno_cs::StreamWriter& out) {
  if (count == 0 || count > kMaxTextures || (textures & 63) != 0 || (samplers & 15) != 0 || textures >> 49 != 0 || samplers >> 49 != 0 ||
      textures == 0 || samplers == 0) [[unlikely]]
    return StateStatus::BadArgument;
  const uint8_t block = ir3::state_block6_texture(ir3::Stage::Fragment);
  const Optional<uint32_t> sampler_dw0 = ir3::load_state6_dword0(0, ir3::StateType6::Shader, ir3::StateSource6::Indirect, block, count);
  const Optional<uint32_t> texture_dw0 = ir3::load_state6_dword0(0, ir3::StateType6::Constants, ir3::StateSource6::Indirect, block, count);
  if (!sampler_dw0.has_value() || !texture_dw0.has_value()) [[unlikely]] return StateStatus::BadArgument;
  out.packet(ir3::kOpLoadState6Frag, {*sampler_dw0, static_cast<uint32_t>(samplers), static_cast<uint32_t>(samplers >> 32)});
  out.packet(ir3::kOpLoadState6Frag, {*texture_dw0, static_cast<uint32_t>(textures), static_cast<uint32_t>(textures >> 32)});
  out.write_register64(kSpPsSamplerBase, samplers);
  out.write_register64(kSpPsTexmemobjBase, textures);
  out.write_register(kSpPsTsize, kSpPsTsize_Value.place(count));
  return writer_status(out);
}

StateStatus emit_constants(const ir3::ChipInfo& isa, ir3::Stage stage, uint32_t constlen, ArrayView<const uint32_t> dwords,
                           adreno_cs::StreamWriter& out) {
  if ((stage != ir3::Stage::Vertex && stage != ir3::Stage::Fragment) || isa.generation != ir3::Generation::A6xx) [[unlikely]]
    return StateStatus::BadArgument;
  if (dwords.size() == 0 || constlen == 0) return writer_status(out);
  A6xxPm4Sink sink(out);
  if (ir3::write_constants(isa, stage, 0, constlen, dwords, sink) != ir3::ProgramStatus::Ok) [[unlikely]] return program_refused(out);
  return writer_status(out);
}

StateStatus emit_draw(const DrawInput& in, adreno_cs::StreamWriter& out) {
  const bool size_ok = in.index_size == hw::kIndexSize16 || in.index_size == hw::kIndexSize32;
  if (in.primitive > 0x3f || (in.indexed && !size_ok) || in.index_address >> 49 != 0) [[unlikely]] return StateStatus::BadArgument;
  if (in.count == 0 || in.instances == 0) return writer_status(out);   // nothing to draw
  if (in.indexed) {
    const uint64_t align_mask = in.index_size == hw::kIndexSize32 ? 3u : 1u;
    if (in.max_indices < in.count || (in.index_address & align_mask) != 0 || in.index_address == 0) [[unlikely]] return StateStatus::BadArgument;
  }
  out.write_register(kVfdIndexOffset, in.indexed ? static_cast<uint32_t>(in.vertex_offset) : in.first_vertex);
  out.write_register(kVfdInstanceStartOffset, in.first_instance);
  // vgt_draw_initiator_a4xx: PRIM_TYPE [5:0], SOURCE_SELECT [7:6], VIS_CULL [9:8], INDEX_SIZE [11:10].
  const uint32_t source = in.indexed ? hw::kSrcSelDma : hw::kSrcSelAutoIndex;
  const uint32_t vis = in.use_visibility ? hw::kUseVisibility : hw::kIgnoreVisibility;
  const uint32_t initiator = uint32_t{in.primitive} | source << 6 | vis << 8 | (in.indexed ? uint32_t{in.index_size} << 10 : 0u);
  if (in.indexed) {
    out.packet(adreno_cs::op::kCpDrawIndxOffset, {initiator, in.instances, in.count, 0u, static_cast<uint32_t>(in.index_address),
                                                  static_cast<uint32_t>(in.index_address >> 32), in.max_indices});
  } else {
    out.packet(adreno_cs::op::kCpDrawIndxOffset, {initiator, in.instances, in.count});
  }
  return writer_status(out);
}

}  // namespace hardware::adreno_a6xx
