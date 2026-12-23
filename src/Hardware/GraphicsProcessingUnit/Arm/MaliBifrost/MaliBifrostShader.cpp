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

#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostShader.hpp"
#include "Hardware/Driver/DmaMemory.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostFramebuffer.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliBifrost/MaliBifrostVm.hpp"

namespace hardware::mali_bifrost {

gpu::ShaderError compile_program(const mali_isa::MaliIsaBifrostBackend& backend, ProgramStage stage, StringView tgsi, uint32_t color_targets,
                                 gpu::ShaderBinary& out) {
  const gpu::ShaderBackendStage s = stage == ProgramStage::Vertex ? gpu::ShaderBackendStage::Vertex : gpu::ShaderBackendStage::Fragment;
  if (color_targets == 0 || color_targets > kMaxRenderTargets || !backend.supports(s)) [[unlikely]] {
    out.message = "a stage or target count the Bifrost back end does not take";
    return gpu::ShaderError::BadArgument;
  }
  gpu::ShaderSource source;
  source.stage = s;
  source.text = tgsi;
  gpu::ShaderOptions options;
  options.color_targets = color_targets;
  options.max_code_bytes = static_cast<uint32_t>(vm_layout::kExecMaxBytes);
  return backend.compile(source, options, out);
}

bool ShaderCodeHeap::reset(ByteView memory, uint64_t va) {
  memory_ = ByteView();
  va_ = 0;
  programs_ = 0;
  if (memory.empty() || va == 0 || (va & (kShaderCodeAlignment - 1)) != 0 || memory.size() > vm_layout::kExecMaxBytes ||
      !exec_placement_ok(va, memory.size()) || !ranges_.reset(va, memory.size())) [[unlikely]]
    return false;
  memory_ = memory;
  va_ = va;
  return true;
}

ProgramError ShaderCodeHeap::place(const gpu::ShaderBinary& binary, uint32_t gpu_id, ShaderProgram* out) {
  const uint64_t bytes = binary.code.size();
  if (memory_.empty() || bytes == 0 || bytes != binary.metadata.code_bytes) [[unlikely]] return ProgramError::BadPlacement;
  const uint32_t alignment = binary.metadata.code_alignment > kShaderCodeAlignment ? binary.metadata.code_alignment : kShaderCodeAlignment;
  if ((alignment & (alignment - 1)) != 0) [[unlikely]] return ProgramError::BadMetadata;
  const Optional<uint64_t> at = ranges_.allocate(bytes, alignment);
  if (!at.has_value()) [[unlikely]] return ProgramError::BadPlacement;
  const uint64_t va = at.value();
  ShaderProgram program;
  const ProgramError error = program_from_metadata(gpu_id, binary.metadata, va, &program);
  ByteView to;
  if (error != ProgramError::None || !memory_.try_subview(Slice(va - va_, bytes), &to) || !to.copy_from(binary.code.view())) [[unlikely]] {
    (void)ranges_.release(va);
    return error != ProgramError::None ? error : ProgramError::BadPlacement;
  }
  driver::dma_clean(to);
  ++programs_;
  *out = program;
  return ProgramError::None;
}

bool ShaderCodeHeap::release(uint64_t code_va) {
  if (memory_.empty() || !ranges_.release(code_va)) [[unlikely]] return false;
  --programs_;
  return true;
}

}  // namespace hardware::mali_bifrost
