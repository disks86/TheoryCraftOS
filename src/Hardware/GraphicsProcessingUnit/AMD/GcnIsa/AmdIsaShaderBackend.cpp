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

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaShaderBackend.hpp"

#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaDecoder.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaTgsiCompiler.hpp"

// The GFX8 and GFX11 compilers that were in the tree are linked into the x86-64 kernel; another image that links them (RISC-V, LoongArch:
// they build there) defines TCOS_AMD_TGSI_COMPILERS. The AArch64 image cannot (they use floating point): it uses the unit's compiler.
#if defined(__x86_64__) || defined(TCOS_AMD_TGSI_COMPILERS)
#define AMD_ISA_TGSI_COMPILERS 1
#endif

#if defined(AMD_ISA_TGSI_COMPILERS)
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/GcnCompiler.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Rdna3/Rdna3Compiler.hpp"
#endif

namespace hardware::amd_isa {

using gpu::ShaderBackendStage;
using gpu::ShaderError;

namespace {

// Checks the program with the unit's decoder (every instruction a known encoding of the level, operands in its operand space), then
// copies the words into the binary and checks the size limit.
ShaderError emit_code(const IsaTarget& target, ArrayView<const uint32_t> words, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  const CodeCheck check = validate_code(target, words);
  if (check.status != DecodeStatus::Ok) [[unlikely]] {
    out.message = "the compiled program failed the instruction decoder's check";
    return ShaderError::Unsupported;
  }
  if (options.max_code_bytes != 0 && words.size() > options.max_code_bytes / 4) [[unlikely]] {
    out.message = "the program is larger than max_code_bytes";
    return ShaderError::TooLarge;
  }
  out.code.clear();
  if (!gpu::shader_append_words(out.code, words)) [[unlikely]] {
    out.message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  return ShaderError::None;
}

constexpr uint32_t kNoLink = 0xFF;   // the compilers' "no parameter / attribute" marker

// Fills the metadata from the unit's compiler's TgsiProgramInfo.
void fill_unit_metadata(const IsaTarget& target, const gcn::TgsiShader& program, const TgsiProgramInfo& info, uint32_t code_bytes,
                        gpu::ShaderMetadata* m) {
  m->stage = program.fragment ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  m->code_bytes = code_bytes;
  m->code_alignment = kShaderCodeAlignment;
  m->input_count = program.inputs;
  m->output_count = program.outputs;
  for (uint32_t i = 0; i < program.inputs && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    gpu::ShaderLink& link = m->inputs[i];
    link.semantic = program.input_semantic[i];
    link.semantic_index = program.input_semantic_index[i];
    link.flat = program.input_flat[i];
    link.location = gpu::ShaderLink::kNoLocation;
    if (program.fragment) {
      if (info.input_param[i] != kNoLink) link.location = info.input_param[i];
    } else if ((info.attributes_used >> i) & 1u) {
      link.location = static_cast<uint16_t>(i);   // attribute i: the vertex buffer at table offset 16 * i
    }
  }
  for (uint32_t o = 0; o < program.outputs && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    gpu::ShaderLink& link = m->outputs[o];
    link.semantic = program.output_semantic[o];
    link.semantic_index = program.output_semantic_index[o];
    link.location = gpu::ShaderLink::kNoLocation;
    if (program.fragment) {
      if (link.semantic == gcn::TgsiSemantic::Color && link.semantic_index < info.color_outputs) link.location = link.semantic_index;
    } else if (info.output_param[o] != kNoLink) {
      link.location = info.output_param[o];
    }
  }
  m->attributes_used = program.fragment ? 0u : info.attributes_used;
  m->samplers_used = info.samplers_used;
  m->color_outputs = program.fragment ? (info.color_outputs >= 32 ? 0xFFFFFFFFu : (1u << info.color_outputs) - 1u) : 0u;
  m->constant_rows = info.const_rows;
  m->uniform_count = 0;   // the constants are read through the address in the user SGPRs
  m->scalar_registers = info.sgprs;
  m->vector_registers = info.vgprs;
  m->discards = info.kills;
  m->writes_depth = info.writes_depth;
  for (uint32_t& word : m->target) word = 0;
  m->target[kTargetLevel] = static_cast<uint32_t>(target.level);
  m->target[kTargetAbi] = info.abi == TgsiAbi::Legacy ? kAbiTgsiLegacy : kAbiTgsiNgg;
  m->target[kTargetVgprs] = info.vgprs;
  m->target[kTargetSgprs] = info.sgprs;
  m->target[kTargetUserSgprs] = info.user_sgprs;
  m->target[kTargetPsInputEna] = program.fragment ? info.ps_input_ena : 0u;
  m->target[kTargetParamExports] = program.fragment ? 0u : info.param_exports;
  m->target[kTargetPsInputs] = program.fragment ? info.ps_inputs : 0u;
  m->target[kTargetFlags] = (info.kills ? kTargetFlagKills : 0u) | (info.color0_broadcast ? kTargetFlagColor0Broadcast : 0u) |
                            (info.gs_alloc_req ? kTargetFlagGsAllocReq : 0u) | (info.writes_depth ? kTargetFlagWritesDepth : 0u);
  m->target[kTargetCodeDwords] = code_bytes / 4;
  m->target[kTargetWaveSize] = info.wave_size;
  m->target[kTargetColorFormat] = program.fragment ? info.col_format : 0u;
  m->target[kTargetZFormat] = program.fragment ? info.z_format : 0u;
  m->target[kTargetVgprCompCnt] = program.fragment ? 0u : info.vgpr_comp_cnt;
}

ShaderError compile_unit(allocators::IAllocator& allocator, const IsaTarget& target, const gcn::TgsiShader& program,
                         const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  TgsiCompileOptions o;
  o.color_targets = options.color_targets;
  List<uint32_t> code(allocator);
  TgsiProgramInfo info;
  const TgsiCompileResult r = compile_tgsi_program(allocator, target, program, o, code, &info);
  switch (r.status) {
    case TgsiCompileStatus::Ok: break;
    case TgsiCompileStatus::OutOfMemory: [[unlikely]] out.message = r.message; return ShaderError::OutOfMemory;
    case TgsiCompileStatus::BadArgument: [[unlikely]] out.message = r.message; return ShaderError::BadArgument;
    case TgsiCompileStatus::TooLarge: [[unlikely]] out.message = r.message; out.line = r.line; return ShaderError::TooLarge;
    case TgsiCompileStatus::Unsupported: [[unlikely]] out.message = r.message; out.line = r.line; return ShaderError::Unsupported;
  }
  const ShaderError status = emit_code(target, code.view(), options, out);
  if (status != ShaderError::None) [[unlikely]] return status;
  fill_unit_metadata(target, program, info, static_cast<uint32_t>(out.code.size()), &out.metadata);
  return ShaderError::None;
}

#if defined(AMD_ISA_TGSI_COMPILERS)
constexpr uint32_t kNotLinked = kNoLink;

// Fills the metadata from a compiler's ShaderInfo (gcn::ShaderInfo and rdna3::ShaderInfo have the same fields).
template <typename Info>
void fill_metadata(const IsaTarget& target, uint32_t abi, uint32_t wave_size, const gcn::TgsiShader& program, const Info& info,
                   bool color0_broadcast, uint32_t code_bytes, gpu::ShaderMetadata* m) {
  m->stage = program.fragment ? ShaderBackendStage::Fragment : ShaderBackendStage::Vertex;
  m->code_bytes = code_bytes;
  m->code_alignment = kShaderCodeAlignment;
  m->input_count = program.inputs;
  m->output_count = program.outputs;
  for (uint32_t i = 0; i < program.inputs && i < gpu::ShaderMetadata::kMaxInputs; ++i) {
    gpu::ShaderLink& link = m->inputs[i];
    link.semantic = program.input_semantic[i];
    link.semantic_index = program.input_semantic_index[i];
    link.flat = program.input_flat[i];
    link.location = gpu::ShaderLink::kNoLocation;
    if (program.fragment) {
      if (info.input_attribute[i] != kNotLinked) link.location = static_cast<uint16_t>(info.input_attribute[i]);
    } else if ((info.attributes_used >> i) & 1u) {
      link.location = static_cast<uint16_t>(i);   // attribute i: the vertex buffer at table offset 16 * i
    }
  }
  for (uint32_t o = 0; o < program.outputs && o < gpu::ShaderMetadata::kMaxOutputs; ++o) {
    gpu::ShaderLink& link = m->outputs[o];
    link.semantic = program.output_semantic[o];
    link.semantic_index = program.output_semantic_index[o];
    link.location = gpu::ShaderLink::kNoLocation;
    if (program.fragment) {
      // COLOR[n] goes out as mrt n.
      if (link.semantic == gcn::TgsiSemantic::Color && link.semantic_index < info.color_outputs) link.location = link.semantic_index;
    } else if (info.output_param[o] != kNotLinked) {
      link.location = static_cast<uint16_t>(info.output_param[o]);
    }
  }
  m->attributes_used = program.fragment ? 0u : info.attributes_used;
  m->samplers_used = info.samplers_used;
  m->color_outputs = program.fragment ? (info.color_outputs >= 32 ? 0xFFFFFFFFu : (1u << info.color_outputs) - 1u) : 0u;
  m->constant_rows = info.const_rows;
  m->uniform_count = 0;   // the constants are read through the address in the user SGPRs
  m->scalar_registers = info.sgprs;
  m->vector_registers = info.vgprs;
  m->discards = info.kills;
  m->writes_depth = false;
  for (uint32_t& word : m->target) word = 0;
  m->target[kTargetLevel] = static_cast<uint32_t>(target.level);
  m->target[kTargetAbi] = abi;
  m->target[kTargetVgprs] = info.vgprs;
  m->target[kTargetSgprs] = info.sgprs;
  m->target[kTargetUserSgprs] = info.user_sgprs;
  m->target[kTargetPsInputEna] = program.fragment ? info.ps_input_enable : 0u;
  m->target[kTargetParamExports] = program.fragment ? 0u : info.param_exports;
  m->target[kTargetPsInputs] = program.fragment ? info.ps_inputs : 0u;
  m->target[kTargetFlags] = (info.kills ? kTargetFlagKills : 0u) | (color0_broadcast ? kTargetFlagColor0Broadcast : 0u);
  m->target[kTargetCodeDwords] = info.code_dwords;
  m->target[kTargetWaveSize] = wave_size;
}

ShaderError compile_gcn(allocators::IAllocator& allocator, const IsaTarget& target, const gcn::TgsiShader& program,
                        const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  gcn::Code code(allocator);
  gcn::ShaderInfo info;
  const char* error = "";
  if (!gcn::compile_tgsi(program, code, &info, &error)) [[unlikely]] {
    out.message = error;
    return ShaderError::Unsupported;
  }
  if (!code.ok()) [[unlikely]] {
    out.message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  const ShaderError status = emit_code(target, code.words(), options, out);
  if (status != ShaderError::None) [[unlikely]] return status;
  fill_metadata(target, kAbiGcnGfx8, 64, program, info, false, static_cast<uint32_t>(out.code.size()), &out.metadata);
  return ShaderError::None;
}

ShaderError compile_rdna3(allocators::IAllocator& allocator, const IsaTarget& target, const gcn::TgsiShader& program,
                          const gpu::ShaderOptions& options, gpu::ShaderBinary& out) {
  if (options.color_targets == 0 || options.color_targets > rdna3::abi::kMaxColorExports) [[unlikely]] {
    out.message = "color_targets must be 1 to 8";
    return ShaderError::BadArgument;
  }
  rdna3::Code code(allocator);
  rdna3::ShaderInfo info;
  const char* error = "";
  if (!rdna3::compile_tgsi(program, code, &info, &error, options.color_targets)) [[unlikely]] {
    out.message = error;
    return ShaderError::Unsupported;
  }
  if (!code.ok()) [[unlikely]] {
    out.message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  const ShaderError status = emit_code(target, code.words(), options, out);
  if (status != ShaderError::None) [[unlikely]] return status;
  fill_metadata(target, kAbiRdna3Ngg, 32, program, info, info.color0_broadcast, static_cast<uint32_t>(out.code.size()), &out.metadata);
  return ShaderError::None;
}
#endif

}  // namespace

AmdIsaCompiler compiler_for(const IsaTarget& t) {
  if (!tgsi_compiler_serves(t)) return AmdIsaCompiler::None;
#if defined(AMD_ISA_TGSI_COMPILERS)
  if (t.level == GfxLevel::Gfx8) return AmdIsaCompiler::Gcn;
  if (t.level == GfxLevel::Gfx11 || t.level == GfxLevel::Gfx11_5) return AmdIsaCompiler::Rdna3;
#endif
  return AmdIsaCompiler::Unit;
}

const char* AmdIsaShaderBackend::name() const {
  if (compiler_for(target_) != AmdIsaCompiler::None) {
    switch (target_.level) {
      case GfxLevel::Gfx6: return "AMD GCN1 (GFX6)";
      case GfxLevel::Gfx7: return "AMD GCN2 (GFX7)";
      case GfxLevel::Gfx8: return "AMD GCN3 (GFX8)";
      case GfxLevel::Gfx9: return "AMD GCN5 (GFX9)";
      case GfxLevel::Gfx10: return "AMD RDNA1 (GFX10)";
      case GfxLevel::Gfx10_3: return "AMD RDNA2 (GFX10.3)";
      case GfxLevel::Gfx11: return "AMD RDNA3 (GFX11)";
      case GfxLevel::Gfx11_5: return "AMD RDNA3.5 (GFX11.5)";
      case GfxLevel::Gfx11_7: return "AMD GFX11.7";
      case GfxLevel::Gfx12: return "AMD RDNA4 (GFX12)";
      case GfxLevel::Gfx12_5:
      case GfxLevel::Gfx13: break;
    }
  }
  if (target_.cdna != Cdna::None) return "AMD CDNA (no compiler)";
  switch (target_.level) {
    case GfxLevel::Gfx12_5: return "AMD GFX12.5 (no compiler)";
    case GfxLevel::Gfx13: return "AMD GFX13 (no compiler)";
    default: break;
  }
  return "AMD (no compiler)";
}

bool AmdIsaShaderBackend::supports(ShaderBackendStage stage) const {
  if (compiler_for(target_) == AmdIsaCompiler::None) return false;
  return stage == ShaderBackendStage::Vertex || stage == ShaderBackendStage::Fragment;
}

ShaderError AmdIsaShaderBackend::compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const {
  const AmdIsaCompiler compiler = compiler_for(target_);
  if (compiler == AmdIsaCompiler::None) [[unlikely]] {
    out.message = target_.level == GfxLevel::Gfx12_5 ? "GFX12.5 has no graphics stages"
                : target_.level == GfxLevel::Gfx13   ? "the hardware document gives no GFX13 shader launch state"
                                                     : "no shader compiler for this target";
    return ShaderError::Unsupported;
  }
  if (!supports(source.stage)) [[unlikely]] {
    out.message = "only vertex and fragment shaders are compiled from TGSI";
    return ShaderError::BadArgument;
  }
  if (!options.standalone) [[unlikely]] {
    out.message = "the TGSI compilers always end the program with s_endpgm";
    return ShaderError::Unsupported;
  }
  gcn::TgsiShader storage(allocator_);
  ShaderError error = ShaderError::None;
  const gcn::TgsiShader* program = gpu::shader_parsed_source(allocator_, source, storage, out, &error);
  if (program == nullptr) [[unlikely]] return error;
#if defined(AMD_ISA_TGSI_COMPILERS)
  if (compiler == AmdIsaCompiler::Gcn) return compile_gcn(allocator_, target_, *program, options, out);
  if (compiler == AmdIsaCompiler::Rdna3) return compile_rdna3(allocator_, target_, *program, options, out);
#endif
  return compile_unit(allocator_, target_, *program, options, out);
}

}  // namespace hardware::amd_isa
