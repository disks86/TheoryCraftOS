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

#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxProgram.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxPackets.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA3xx/AdrenoA3xxRegisters.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a3xx {

using adreno_cs::StreamWriter;
using adreno_cs::WriterError;
using gcn::TgsiSemantic;
namespace pe = pkt_enums;
namespace ir3 = adreno_ir3;

namespace {

constexpr uint32_t kBufferShared = 128;   // FS code offset base in BUFFER mode (11.3)
constexpr uint32_t kSmallStage = 112;
constexpr uint32_t kBothCache = 192;
constexpr uint32_t kFsConstStart = 128;
constexpr uint32_t kHalfPrecVarOffset = 63;
constexpr uint32_t kPrimAllocThreshold = 31;

// Highest set bit + 1 of a 4-bit mask (0 for none).
constexpr uint32_t mask_width(uint32_t mask) { return mask ? 32u - static_cast<uint32_t>(__builtin_clz(mask & 0xfu)) : 0u; }

bool is_varying(TgsiSemantic s) { return s == TgsiSemantic::Color || s == TgsiSemantic::Generic || s == TgsiSemantic::Fog; }

}  // namespace

const char* program_error_name(ProgramError error) {
  static constexpr const char* kNames[] = {"none", "bad shader", "no instruction space", "too many varyings", "too many constants", "bad render target"};
  const uint32_t i = static_cast<uint32_t>(error);
  return i < sizeof(kNames) / sizeof(kNames[0]) ? kNames[i] : "?";
}

// --- 1 ---

ProgramError shader_info_from(const gpu::ShaderMetadata& md, uint32_t address, ShaderInfo* out) {
  *out = ShaderInfo();
  const bool fragment = md.stage == gpu::ShaderBackendStage::Fragment;
  if (md.stage != gpu::ShaderBackendStage::Vertex && !fragment) [[unlikely]] return ProgramError::BadShader;
  if (md.target[ir3::kTargetGeneration] != 3 || (address & 31) != 0 || address == 0) [[unlikely]] return ProgramError::BadShader;
  const uint32_t instrlen = md.target[ir3::kTargetInstrlen];
  if (instrlen == 0 || instrlen >= kInstructionStoreUnits) [[unlikely]] return ProgramError::BadShader;
  out->fragment = fragment;
  out->address = address;
  out->instrlen = instrlen;
  out->full_footprint = md.target[ir3::kTargetFullFootprint];
  out->half_footprint = md.target[ir3::kTargetHalfFootprint];
  out->constlen = md.target[ir3::kTargetConstlen];
  if (out->full_footprint > 63 || out->half_footprint > 63) [[unlikely]] return ProgramError::BadShader;   // 6-bit footprint fields
  if (!fragment) {
    out->position_regid = static_cast<uint8_t>(md.target[ir3::kTargetPosition]);
    out->point_size_regid = static_cast<uint8_t>(md.target[ir3::kTargetPointSize]);
    const uint32_t inputs = md.input_count < gpu::ShaderMetadata::kMaxInputs ? md.input_count : gpu::ShaderMetadata::kMaxInputs;
    for (uint32_t i = 0; i < inputs; ++i)
      if (md.attributes_used >> i & 1) out->input_components += mask_width(ir3::target_input_mask(md.target, i));
    const uint32_t outputs = md.output_count < gpu::ShaderMetadata::kMaxOutputs ? md.output_count : gpu::ShaderMetadata::kMaxOutputs;
    for (uint32_t o = 0; o < outputs; ++o) {
      const gpu::ShaderLink& l = md.outputs[o];
      if (!is_varying(l.semantic) || l.location == gpu::ShaderLink::kNoLocation) continue;
      if (out->varying_count >= kMaxShaderVaryings) [[unlikely]] return ProgramError::BadShader;
      ShaderVarying& v = out->varyings[out->varying_count++];
      v.semantic = l.semantic;
      v.index = l.semantic_index;
      v.mask = ir3::target_output_mask(md.target, o);
      v.location = l.location;
    }
    return ProgramError::None;
  }
  out->varying_end = md.target[ir3::kTargetVaryingComponents];
  out->ij_persp_center = static_cast<uint8_t>(md.target[ir3::kTargetIjPerspPixel]);
  out->depth_regid = static_cast<uint8_t>(md.target[ir3::kTargetDepth]);
  out->discards = md.discards;
  const uint32_t inputs = md.input_count < kMaxFsInputs ? md.input_count : kMaxFsInputs;
  for (uint32_t i = 0; i < inputs; ++i) {
    const gpu::ShaderLink& l = md.inputs[i];
    if (l.location == gpu::ShaderLink::kNoLocation) continue;
    if (!is_varying(l.semantic)) [[unlikely]] return ProgramError::BadShader;   // the compiler refuses position and face inputs
    ShaderVarying& v = out->varyings[out->varying_count++];
    v.semantic = l.semantic;
    v.index = l.semantic_index;
    v.mask = ir3::target_input_mask(md.target, i);
    v.location = l.location;
    v.flat = l.flat;
  }
  const uint32_t outputs = md.output_count < gpu::ShaderMetadata::kMaxOutputs ? md.output_count : gpu::ShaderMetadata::kMaxOutputs;
  for (uint32_t o = 0; o < outputs; ++o) {
    const gpu::ShaderLink& l = md.outputs[o];
    if (l.semantic == TgsiSemantic::Color && l.semantic_index < 4 && l.location != gpu::ShaderLink::kNoLocation)
      out->color_regid[l.semantic_index] = l.location;
  }
  return ProgramError::None;
}

// --- 2 ---

bool plan_instruction_storage(uint32_t vs_len, uint32_t fs_len, InstructionStorage* out) {
  *out = InstructionStorage();
  if (vs_len == 0 || fs_len == 0 || vs_len >= kInstructionStoreUnits || fs_len >= kInstructionStoreUnits) [[unlikely]] return false;
  InstructionStorage s;
  if (vs_len + fs_len <= kBufferShared) {
    s.vs_mode = s.fs_mode = InstructionMode::Buffer;
    s.vs_size = vs_len;
    s.fs_size = fs_len;
  } else if (fs_len < kSmallStage) {
    s.fs_mode = InstructionMode::Buffer;
    s.vs_mode = InstructionMode::Cache;
    s.fs_size = fs_len;
    s.vs_size = kInstructionStoreUnits - fs_len;
  } else if (vs_len < kSmallStage) {
    s.vs_mode = InstructionMode::Buffer;
    s.fs_mode = InstructionMode::Cache;
    s.vs_size = vs_len;
    s.fs_size = kInstructionStoreUnits - vs_len;
  } else {
    s.vs_mode = s.fs_mode = InstructionMode::Cache;
    s.vs_size = s.fs_size = kBothCache;
  }
  s.fs_offset = (s.fs_mode == InstructionMode::Buffer ? kBufferShared : kInstructionStoreUnits) - s.fs_size;
  // INSTRLENGTH / LENGTH are 8-bit fields and SHADEROBJOFFSET 7 bits: every case above fits, checked all the same.
  if (s.vs_size > 0xff || s.fs_size > 0xff || s.fs_offset > 0x7f) [[unlikely]] return false;
  *out = s;
  return true;
}

ProgramError link_program(const ShaderInfo& vs, const ShaderInfo& fs, const ProgramOptions& options, ProgramState* out) {
  *out = ProgramState();
  if (vs.fragment || !fs.fragment) [[unlikely]] return ProgramError::BadShader;
  if (vs.constlen > kStageConstantVec4 || fs.constlen > kStageConstantVec4) [[unlikely]] return ProgramError::TooManyConstants;
  if (options.target_count > kMaxColourTargets || (options.dual_source && options.target_count != 1)) [[unlikely]] return ProgramError::BadTarget;
  for (uint32_t t = 0; t < options.target_count; ++t) {
    const Format f = options.targets[t].format;
    if (f != Format::Count && !render_format_supported(f)) [[unlikely]] return ProgramError::BadTarget;
  }
  ProgramState s;
  s.vs = &vs;
  s.fs = &fs;
  if (!plan_instruction_storage(vs.instrlen, fs.instrlen, &s.storage)) [[unlikely]] return ProgramError::NoInstructionSpace;
  s.constmode = vs.constlen + fs.constlen > kStageConstantVec4;
  s.writes_point_size = vs.point_size_regid != kRegidNone;

  // Varyings: each FS input linked to the VS output of the same semantic.
  if (fs.varying_end > kVaryingLocationBase + kMaxVaryingComponents) [[unlikely]] return ProgramError::TooManyVaryings;
  s.varying_components = fs.varying_end > kVaryingLocationBase ? fs.varying_end - kVaryingLocationBase : 0;
  for (uint32_t i = 0; i < fs.varying_count; ++i) {
    const ShaderVarying& in = fs.varyings[i];
    if (in.location < kVaryingLocationBase || in.mask == 0) [[unlikely]] return ProgramError::BadShader;
    const bool sprite = in.semantic == TgsiSemantic::Generic && in.index < 32 && (options.sprite_coord_enable >> in.index & 1);
    const uint32_t width = sprite ? 4u : mask_width(in.mask);
    const uint32_t slot0 = in.location - kVaryingLocationBase;
    if (slot0 + width > kMaxVaryingComponents) [[unlikely]] return ProgramError::TooManyVaryings;
    const bool flat = in.flat || (options.flat_shade_colors && in.semantic == TgsiSemantic::Color);
    const ShaderVarying* src = nullptr;
    for (uint32_t o = 0; o < vs.varying_count && !src; ++o)
      if (vs.varyings[o].semantic == in.semantic && vs.varyings[o].index == in.index) src = &vs.varyings[o];
    for (uint32_t c = 0; c < width; ++c) {
      const uint32_t slot = slot0 + c;
      uint32_t mode = flat ? enums::a3xx_intp_mode::kFlat : enums::a3xx_intp_mode::kSmooth;
      uint32_t repl = 0;
      if (sprite) {
        // S and T (or 1 - T) replace x and y; z and w are the constants 0.0 and 1.0.
        mode = c == 2 ? enums::a3xx_intp_mode::kZero : c == 3 ? enums::a3xx_intp_mode::kOne : enums::a3xx_intp_mode::kSmooth;
        repl = c == 0 ? enums::a3xx_repl_mode::kS
               : c == 1 ? (options.sprite_origin_lower_left ? enums::a3xx_repl_mode::kOneT : enums::a3xx_repl_mode::kT)
                        : 0u;
      } else if (!src) {
        mode = enums::a3xx_intp_mode::kZero;   // nothing writes it: read as 0.0 rather than whatever the VPC holds
      }
      s.interp[slot / 16] |= mode << (2 * (slot % 16));
      s.ps_repl[slot / 16] |= repl << (2 * (slot % 16));
      if (flat && !sprite) s.flat_shade[slot / 32] |= 1u << (slot % 32);
    }
    if (!src || sprite) continue;
    if (s.linked >= kMaxLinkedVaryings) [[unlikely]] return ProgramError::TooManyVaryings;
    const uint32_t n = s.linked++;
    const uint32_t entry = reg::kSpVsOut_ARegid.place(src->location & 0xff) | reg::kSpVsOut_AHalf.place(0) |
                           reg::kSpVsOut_ACompmask.place((1u << width) - 1u);
    s.vs_out[n / 2] |= (n & 1) ? entry << 16 : entry;   // B occupies bits 31:16 with the same layout
    s.vs_vpc_dst[n / 4] |= (in.location & 0x7fu) << (8 * (n % 4));
  }

  // Colour outputs per render target.
  s.output_count = options.target_count + (options.dual_source ? 1u : 0u);
  for (uint32_t& m : s.fs_mrt) m = reg::kSpFsMrt_Regid.place(kRegidNone);   // outputs not programmed below read no register
  for (uint32_t t = 0; t < s.output_count; ++t) {
    const bool extra = options.dual_source && t == 1;
    const Format f = options.targets[extra ? 0 : t].format;
    const uint16_t colour = fs.color_regid[t];
    if (f == Format::Count || colour == kRegidNone) {
      s.fs_mrt[t] = reg::kSpFsMrt_Regid.place(kRegidNone);
      continue;
    }
    const fmt::FormatRow* row = format_row(f);
    const uint32_t r = (colour & 0xff) + output_component(f);
    if (r > 0xff) [[unlikely]] return ProgramError::BadShader;
    s.fs_mrt[t] = reg::kSpFsMrt_Regid.place(r) | reg::kSpFsMrt_HalfPrecision.place((colour >> 8) & 1) |
                  reg::kSpFsMrt_Uint.place(row->kind == fmt::Kind::Uint) | reg::kSpFsMrt_Sint.place(row->kind == fmt::Kind::Sint);
    s.fs_image_output[t] = reg::kSpFsImageOutput_Mrtformat.place(fs_output_format(f));
  }

  // HLSQ.
  const bool frag_coord = fs.frag_coord_regid != kRegidNone;
  s.hlsq_control[0] = reg::kHlsqControl0Reg_Fsthreadsize.place(enums::a3xx_threadsize::kFourQuads) | reg::kHlsqControl0Reg_Fssuperthreadenable.place(1) |
                      reg::kHlsqControl0Reg_Constmode.place(s.constmode) | reg::kHlsqControl0Reg_Spshaderrestart.place(1) |
                      reg::kHlsqControl0Reg_Spconstfullupdate.place(1);
  s.hlsq_control[1] = reg::kHlsqControl1Reg_Vsthreadsize.place(enums::a3xx_threadsize::kTwoQuads) | reg::kHlsqControl1Reg_Vssuperthreadenable.place(1) |
                      reg::kHlsqControl1Reg_Fragcoordxyregid.place(fs.frag_coord_regid) |
                      reg::kHlsqControl1Reg_Fragcoordzwregid.place(frag_coord ? fs.frag_coord_regid + 2u : kRegidNone);
  s.hlsq_control[2] = reg::kHlsqControl2Reg_Primallocthreshold.place(kPrimAllocThreshold) | reg::kHlsqControl2Reg_Facenessregid.place(fs.face_regid);
  s.hlsq_control[3] = reg::kHlsqControl3Reg_Ijperspcenterregid.place(fs.ij_persp_center) | reg::kHlsqControl3Reg_Ijnonperspcenterregid.place(kRegidNone) |
                      reg::kHlsqControl3Reg_Ijperspcentroidregid.place(kRegidNone) | reg::kHlsqControl3Reg_Ijnonperspcentroidregid.place(kRegidNone);
  s.hlsq_vs_control = reg::kHlsqVsControlReg_Constlength.place(vs.constlen) | reg::kHlsqVsControlReg_Conststartoffset.place(0) |
                      reg::kHlsqVsControlReg_Instrlength.place(s.storage.vs_size);
  s.hlsq_fs_control = reg::kHlsqFsControlReg_Constlength.place(fs.constlen) | reg::kHlsqFsControlReg_Conststartoffset.place(kFsConstStart) |
                      reg::kHlsqFsControlReg_Instrlength.place(s.storage.fs_size);
  s.sp_ctrl = reg::kSpSpCtrlReg_Constmode.place(s.constmode) | reg::kSpSpCtrlReg_Sleepmode.place(1) | reg::kSpSpCtrlReg_L0mode.place(0);

  // VS.
  if (vs.input_components > 0x7f) [[unlikely]] return ProgramError::BadShader;
  const bool vs_cache = s.storage.vs_mode == InstructionMode::Cache;
  s.vs_ctrl0 = reg::kSpVsCtrlReg0_Threadmode.place(enums::a3xx_threadmode::kMulti) |
               reg::kSpVsCtrlReg0_Instrbuffermode.place(static_cast<uint32_t>(s.storage.vs_mode)) | reg::kSpVsCtrlReg0_Cacheinvalid.place(vs_cache) |
               reg::kSpVsCtrlReg0_Halfregfootprint.place(vs.half_footprint) | reg::kSpVsCtrlReg0_Fullregfootprint.place(vs.full_footprint) |
               reg::kSpVsCtrlReg0_Threadsize.place(enums::a3xx_threadsize::kTwoQuads) | reg::kSpVsCtrlReg0_Superthreadmode.place(1) |
               reg::kSpVsCtrlReg0_Length.place(s.storage.vs_size);
  s.vs_ctrl1 = reg::kSpVsCtrlReg1_Constlength.place(vs.constlen) | reg::kSpVsCtrlReg1_Initialoutstanding.place(vs.input_components) |
               reg::kSpVsCtrlReg1_Constmaxid.place(vs.constlen ? vs.constlen - 1 : 0);
  // 16: without a position output point POSREGID at r0.x anyway.
  const uint8_t position = vs.position_regid != kRegidNone ? vs.position_regid : regid(0, 0);
  if (s.varying_components > 0x1f) [[unlikely]] return ProgramError::TooManyVaryings;   // TOTALVSOUTVAR: 5 bits
  s.vs_param = reg::kSpVsParamReg_Posregid.place(position) | reg::kSpVsParamReg_Psizeregid.place(vs.point_size_regid) |
               reg::kSpVsParamReg_Totalvsoutvar.place(s.varying_components);

  // FS.
  const bool fs_cache = s.storage.fs_mode == InstructionMode::Cache;
  s.fs_ctrl0 = reg::kSpFsCtrlReg0_Threadmode.place(enums::a3xx_threadmode::kMulti) |
               reg::kSpFsCtrlReg0_Instrbuffermode.place(static_cast<uint32_t>(s.storage.fs_mode)) | reg::kSpFsCtrlReg0_Cacheinvalid.place(fs_cache) |
               reg::kSpFsCtrlReg0_Halfregfootprint.place(fs.half_footprint) | reg::kSpFsCtrlReg0_Fullregfootprint.place(fs.full_footprint) |
               reg::kSpFsCtrlReg0_Inoutregoverlap.place(1) | reg::kSpFsCtrlReg0_Threadsize.place(enums::a3xx_threadsize::kFourQuads) |
               reg::kSpFsCtrlReg0_Superthreadmode.place(1) | reg::kSpFsCtrlReg0_Pixlodenable.place(fs.uses_lod_derivatives) |
               reg::kSpFsCtrlReg0_Length.place(s.storage.fs_size);
  // INITIALOUTSTANDING: the system-value inputs the HLSQ fills (the i/j pair, gl_FragCoord, the facing flag).
  const uint32_t system_values = (fs.ij_persp_center != kRegidNone) + frag_coord + (fs.face_regid != kRegidNone);
  s.fs_ctrl1 = reg::kSpFsCtrlReg1_Constlength.place(fs.constlen) | reg::kSpFsCtrlReg1_Initialoutstanding.place(system_values) |
               reg::kSpFsCtrlReg1_Constmaxid.place(fs.constlen ? fs.constlen - 1 : 0) | reg::kSpFsCtrlReg1_Halfprecvaroffset.place(kHalfPrecVarOffset);
  const uint32_t const_offset = vs.constlen > kFsConstStart ? vs.constlen : kFsConstStart;
  s.fs_obj_offset = reg::kSpFsObjOffsetReg_Constobjectoffset.place(const_offset) | reg::kSpFsObjOffsetReg_Shaderobjoffset.place(s.storage.fs_offset);
  const bool depth = fs.depth_regid != kRegidNone;
  s.fs_output = reg::kSpFsOutputReg_DepthEnable.place(depth) | reg::kSpFsOutputReg_DepthRegid.place(depth ? fs.depth_regid : 0u) |
                reg::kSpFsOutputReg_Mrt.place(s.output_count ? s.output_count - 1 : 0);

  // VPC.
  s.vpc_attr = reg::kVpcAttr_Totalattr.place(s.varying_components) | reg::kVpcAttr_Thrdassign.place(1) | reg::kVpcAttr_Lmsize.place(1) |
               reg::kVpcAttr_Psize.place(s.writes_point_size);
  s.vpc_pack = reg::kVpcPack_Numfpnonposvar.place(s.varying_components) | reg::kVpcPack_Numnonposvsvar.place(s.varying_components);
  const uint32_t stride = (s.varying_components + 3) / 4;
  s.stride_in_vpc = stride == 1 ? 2u : stride;   // at least 2 when non-zero
  *out = s;
  return ProgramError::None;
}

// --- 3 ---

void emit_shader_load(StreamWriter& out, ShaderStage stage, uint32_t address, uint32_t instrlen) {
  if ((address & 31) != 0 || address == 0 || instrlen == 0 || instrlen >= kInstructionStoreUnits) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  const uint32_t block = stage == ShaderStage::Vertex ? pe::adreno_state_block::kSbVertShader : pe::adreno_state_block::kSbFragShader;
  out.packet(pkt::kOpLoadState, {pkt::kLoadState_0_DstOff.place(0) | pkt::kLoadState_0_StateSrc.place(pe::adreno_state_src::kSsIndirect) |
                                     pkt::kLoadState_0_StateBlock.place(block) | pkt::kLoadState_0_NumUnit.place(instrlen),
                                 address | pkt::kLoadState_1_StateType.place(pe::adreno_state_type::kStShader)});
  out.write_register(reg::kVfdPerfcounter0Select, 0);
}

void emit_program(StreamWriter& out, const ProgramState& s, bool binning) {
  if (!s.vs || !s.fs) [[unlikely]] {
    out.reject(WriterError::BadArgument);
    return;
  }
  const ShaderInfo& vs = *s.vs;
  const ShaderInfo& fs = *s.fs;
  const uint32_t hlsq[] = {s.hlsq_control[0], s.hlsq_control[1], s.hlsq_control[2], s.hlsq_control[3], s.hlsq_vs_control, s.hlsq_fs_control};
  out.write_registers(reg::kHlsqControl0Reg, ArrayView<const uint32_t>(hlsq, 6));
  out.write_register(reg::kSpSpCtrlReg, s.sp_ctrl | reg::kSpSpCtrlReg_Binning.place(binning));
  // VS.
  const uint32_t vs_regs[] = {s.vs_ctrl0, s.vs_ctrl1, s.vs_param};
  out.write_registers(reg::kSpVsCtrlReg0, ArrayView<const uint32_t>(vs_regs, 3));
  out.write_registers(reg::kSpVsOut.at(0), ArrayView<const uint32_t>(s.vs_out, 8));
  out.write_registers(reg::kSpVsVpcDst.at(0), ArrayView<const uint32_t>(s.vs_vpc_dst, 4));
  const uint32_t vs_obj[] = {reg::kSpVsObjOffsetReg_Constobjectoffset.place(0) | reg::kSpVsObjOffsetReg_Shaderobjoffset.place(0), vs.address};
  out.write_registers(reg::kSpVsObjOffsetReg, ArrayView<const uint32_t>(vs_obj, 2));
  out.write_register(reg::kSpVsLengthReg, vs.instrlen);
  // FS.
  if (binning) {
    out.write_register(reg::kSpFsLengthReg, 0);
    const uint32_t fs_regs[] = {reg::kSpFsCtrlReg0_Threadmode.place(enums::a3xx_threadmode::kMulti) |
                                    reg::kSpFsCtrlReg0_Instrbuffermode.place(enums::a3xx_instrbuffermode::kBuffer),
                                0, reg::kSpFsObjOffsetReg_Constobjectoffset.place(kFsConstStart)};
    out.write_registers(reg::kSpFsCtrlReg0, ArrayView<const uint32_t>(fs_regs, 3));
    out.write_register(reg::kVpcAttr, reg::kVpcAttr_Thrdassign.place(1) | reg::kVpcAttr_Lmsize.place(1) | reg::kVpcAttr_Psize.place(s.writes_point_size));
    out.write_register(reg::kVpcPack, 0);
  } else {
    const uint32_t fs_regs[] = {s.fs_ctrl0, s.fs_ctrl1, s.fs_obj_offset, fs.address};
    out.write_registers(reg::kSpFsCtrlReg0, ArrayView<const uint32_t>(fs_regs, 4));
    out.write_register(reg::kSpFsLengthReg, fs.instrlen);
    out.write_registers(reg::kSpFsFlatShadModeReg0, ArrayView<const uint32_t>(s.flat_shade, 2));
    out.write_register(reg::kSpFsOutputReg, s.fs_output);
    out.write_registers(reg::kSpFsMrt.at(0), ArrayView<const uint32_t>(s.fs_mrt, 4));
    out.write_registers(reg::kSpFsImageOutput.at(0), ArrayView<const uint32_t>(s.fs_image_output, 4));
    const uint32_t vpc[] = {s.vpc_attr, s.vpc_pack};
    out.write_registers(reg::kVpcAttr, ArrayView<const uint32_t>(vpc, 2));
    out.write_registers(reg::kVpcVaryingInterpMode.at(0), ArrayView<const uint32_t>(s.interp, 4));
    out.write_registers(reg::kVpcVaryingPsReplMode.at(0), ArrayView<const uint32_t>(s.ps_repl, 4));
  }
  // Code: BUFFER mode loads it into the instruction store; CACHE mode fetches it from SP_xS_OBJ_START_REG.
  if (s.storage.vs_mode == InstructionMode::Buffer) emit_shader_load(out, ShaderStage::Vertex, vs.address, vs.instrlen);
  if (!binning && s.storage.fs_mode == InstructionMode::Buffer) emit_shader_load(out, ShaderStage::Fragment, fs.address, fs.instrlen);
}

}  // namespace hardware::adreno_a3xx
