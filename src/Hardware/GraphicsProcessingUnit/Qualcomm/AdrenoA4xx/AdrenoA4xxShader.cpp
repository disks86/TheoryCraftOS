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

// A4xx shader compilation through the ir3 unit; see AdrenoA4xxShader.hpp and docs/Hardware/Qualcomm/AdrenoA4xx.md 11 and 16.
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA4xx/AdrenoA4xxShader.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Compiler.hpp"

namespace hardware::adreno_a4xx {

using gcn::TgsiFile;
using gcn::TgsiInst;
using gcn::TgsiOp;
using gcn::TgsiShader;
using gpu::ShaderError;

namespace {

constexpr uint32_t kA420GpuId = 420;

bool is_sample(TgsiOp op) { return op == TgsiOp::Tex || op == TgsiOp::Txb || op == TgsiOp::Txl; }

// Copies everything but the instruction list.
[[nodiscard]] bool copy_header(const TgsiShader& in, TgsiShader& out) {
  out.fragment = in.fragment;
  out.color0_writes_all_cbufs = in.color0_writes_all_cbufs;
  out.inputs = in.inputs;
  out.outputs = in.outputs;
  out.consts = in.consts;
  out.temps = in.temps;
  out.samplers = in.samplers;
  for (uint32_t i = 0; i < TgsiShader::kMaxInputs; ++i) {
    out.input_semantic[i] = in.input_semantic[i];
    out.input_semantic_index[i] = in.input_semantic_index[i];
    out.input_flat[i] = in.input_flat[i];
  }
  for (uint32_t i = 0; i < TgsiShader::kMaxOutputs; ++i) {
    out.output_semantic[i] = in.output_semantic[i];
    out.output_semantic_index[i] = in.output_semantic_index[i];
  }
  for (uint32_t i = 0; i < TgsiShader::kMaxSamplers; ++i) out.sampler_target[i] = in.sampler_target[i];
  if (!out.immediates.reserve(in.immediates.count())) [[unlikely]] return false;
  for (const gcn::TgsiImmediate& imm : in.immediates)
    if (!out.immediates.push_back(imm)) [[unlikely]] return false;
  return true;
}

ShaderError fail(AdrenoA4xxShader& out, ShaderError error, const char* message) {
  out.binary.message = message;
  return error;
}

}  // namespace

Optional<adreno_ir3::ChipInfo> shader_chip(const ChipInfo& chip) {
  // A418 is not a row of the ir3 device table; it is an A4xx of the A420/A430 line with the same instruction set and parameters.
  const Optional<adreno_ir3::ChipInfo> info =
      chip.part == Part::A418 ? adreno_ir3::identify_gpu_id(kA420GpuId) : adreno_ir3::identify_chip(chip.chip_id);
  if (!info.has_value()) [[unlikely]] return {};
  const adreno_ir3::ChipInfo& i = info.value();
  if (i.generation != adreno_ir3::Generation::A4xx || i.instruction_align != kInstructionsPerUnit || i.const_upload_unit != kConstantUnitVec4)
      [[unlikely]]
    return {};
  return info;
}

uint32_t constant_area_vec4(Stage stage) {
  if (stage == Stage::Compute) return 0;
  return (stage == Stage::Vertex ? kVsConstantUnits : kFsConstantUnits) * kConstantUnitVec4;
}

ShaderError rewrite_astc_srgb(const TgsiShader& program, uint16_t astc_samplers, TgsiShader& out,
                              uint8_t (&extra_source)[TgsiShader::kMaxSamplers], uint8_t* extra_count, const char** message) {
  *extra_count = 0;
  *message = "";
  if (!copy_header(program, out)) [[unlikely]] {
    *message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  uint8_t slot_of[TgsiShader::kMaxSamplers];
  for (uint8_t& s : slot_of) s = 0xff;
  uint32_t samplers = program.samplers;
  bool need_temp = false;
  const uint32_t temp = program.temps;
  // The worst case is three instructions for each one.
  if (!out.instructions.reserve(program.instructions.count() * 3)) [[unlikely]] {
    *message = "out of memory";
    return ShaderError::OutOfMemory;
  }
  for (const TgsiInst& in : program.instructions) {
    const bool split = is_sample(in.op) && in.sampler < TgsiShader::kMaxSamplers && ((astc_samplers >> in.sampler) & 1) != 0 &&
                       (in.dst.mask & 8) != 0;
    if (!split) {
      if (!out.instructions.push_back(in)) [[unlikely]] {
        *message = "out of memory";
        return ShaderError::OutOfMemory;
      }
      continue;
    }
    if (slot_of[in.sampler] == 0xff) {
      if (samplers >= TgsiShader::kMaxSamplers) [[unlikely]] {
        *message = "the ASTC sRGB workaround needs more than 16 texture slots";
        return ShaderError::Unsupported;
      }
      slot_of[in.sampler] = static_cast<uint8_t>(samplers);
      extra_source[*extra_count] = in.sampler;
      ++*extra_count;
      out.sampler_target[samplers] = program.sampler_target[in.sampler];
      ++samplers;
    }
    if (temp >= TgsiShader::kMaxTemps) [[unlikely]] {
      *message = "the ASTC sRGB workaround needs a temporary the program has no room for";
      return ShaderError::Unsupported;
    }
    need_temp = true;
    // 1. The alpha from the extra slot into the new temporary (before the RGB sample, which may overwrite the coordinates).
    TgsiInst alpha = in;
    alpha.dst.file = TgsiFile::Temp;
    alpha.dst.index = static_cast<uint16_t>(temp);
    alpha.dst.mask = 8;
    alpha.dst.saturate = false;
    alpha.sampler = slot_of[in.sampler];
    bool ok = out.instructions.push_back(alpha);
    // 2. RGB from the sRGB descriptor.
    if ((in.dst.mask & 7) != 0) {
      TgsiInst rgb = in;
      rgb.dst.mask = static_cast<uint8_t>(in.dst.mask & 7);
      ok &= out.instructions.push_back(rgb);
    }
    // 3. The alpha into the destination, with the original saturation.
    TgsiInst move;
    move.op = TgsiOp::Mov;
    move.dst = in.dst;
    move.dst.mask = 8;
    move.src_count = 1;
    move.src[0].file = TgsiFile::Temp;
    move.src[0].index = static_cast<uint16_t>(temp);
    for (uint8_t& c : move.src[0].swizzle) c = 3;
    move.line = in.line;
    ok &= out.instructions.push_back(move);
    if (!ok) [[unlikely]] {
      *message = "out of memory";
      return ShaderError::OutOfMemory;
    }
  }
  out.samplers = samplers;
  if (need_temp) out.temps = temp + 1;
  return ShaderError::None;
}

ShaderError compile_shader(allocators::IAllocator& allocator, const ChipInfo& chip, const gpu::ShaderSource& source,
                           const ShaderCompileOptions& options, AdrenoA4xxShader& out) {
  out.binary.code.clear();
  out.binary.message = "";
  out.binary.line = 0;
  out.extra_count = 0;
  if (source.stage != gpu::ShaderBackendStage::Vertex && source.stage != gpu::ShaderBackendStage::Fragment) [[unlikely]] {
    return fail(out, ShaderError::BadArgument, "the A4xx 3D pipeline compiles vertex and fragment shaders only");
  }
  const Optional<adreno_ir3::ChipInfo> ir3 = shader_chip(chip);
  if (!ir3.has_value()) [[unlikely]] return fail(out, ShaderError::Unsupported, "the ir3 table has no A4xx row for this part");
  out.chip = ir3.value();
  out.stage = source.stage == gpu::ShaderBackendStage::Vertex ? Stage::Vertex : Stage::Fragment;

  TgsiShader storage(allocator);
  ShaderError error = ShaderError::None;
  const TgsiShader* program = gpu::shader_parsed_source(allocator, source, storage, out.binary, &error);
  if (!program) [[unlikely]] return error;

  // Section 16, A420: ASTC sRGB samples take their alpha from an extra descriptor.
  TgsiShader rewritten(allocator);
  const uint16_t astc = chip.part == Part::A420 ? options.astc_srgb_samplers : 0;
  if (astc != 0) {
    const char* message = "";
    error = rewrite_astc_srgb(*program, astc, rewritten, out.extra_source, &out.extra_count, &message);
    if (error != ShaderError::None) [[unlikely]] {
      out.extra_count = 0;
      return fail(out, error, message);
    }
    program = &rewritten;
  }
  bool implicit_lod = false;
  for (const TgsiInst& in : program->instructions) implicit_lod |= in.op == TgsiOp::Tex || in.op == TgsiOp::Txb;

  gpu::ShaderOptions ir3_options;
  ir3_options.color_targets = options.color_targets;
  ir3_options.max_code_bytes = options.max_code_bytes;
  error = adreno_ir3::compile_tgsi(allocator, out.chip, *program, ir3_options, out.binary);
  if (error != ShaderError::None) [[unlikely]] {
    out.extra_count = 0;
    return error;
  }

  // The A4xx rules on the result.
  const gpu::ShaderMetadata& md = out.binary.metadata;
  // The length programmed is the whole object: ir3's instrlen counts the instructions, but the object also carries the nops that must
  // follow the last one (Ir3ShaderIsa.md 9.1), and those must be in the instruction memory too.
  const uint32_t instrlen = md.target[adreno_ir3::kTargetInstrlen];
  const uint32_t units = md.code_bytes / kShaderUnitBytes;
  if (md.target[adreno_ir3::kTargetGeneration] != 4 || instrlen == 0 || md.code_bytes % kShaderUnitBytes != 0 || units < instrlen ||
      out.binary.code.size() != md.code_bytes) [[unlikely]] {
    out.extra_count = 0;
    return fail(out, ShaderError::Unsupported, "the compiled object is not whole 16-instruction units of A4xx code");
  }
  const uint32_t raw_constlen = md.target[adreno_ir3::kTargetConstlen];
  const uint32_t constlen = (raw_constlen + kConstantUnitVec4 - 1) / kConstantUnitVec4 * kConstantUnitVec4;
  if (constlen > constant_area_vec4(out.stage)) [[unlikely]] {
    out.extra_count = 0;
    return fail(out, ShaderError::TooLarge, "more constants than the stage's area of the constant memory");
  }
  const uint32_t half = md.target[adreno_ir3::kTargetHalfFootprint], full = md.target[adreno_ir3::kTargetFullFootprint];
  if (half > kMaxFootprint || full > kMaxFootprint) [[unlikely]] {
    out.extra_count = 0;
    return fail(out, ShaderError::TooLarge, "more registers than the footprint fields hold");
  }
  out.units = units;
  out.constlen = constlen;
  out.half_footprint = static_cast<uint8_t>(half);
  out.full_footprint = static_cast<uint8_t>(full);
  out.four_quads = false;
  out.pixel_lod = out.stage == Stage::Fragment && implicit_lod;
  const uint32_t used = md.samplers_used;
  out.texture_slots = static_cast<uint8_t>(used == 0 ? 0 : 32 - __builtin_clz(used));
  return ShaderError::None;
}

}  // namespace hardware::adreno_a4xx
