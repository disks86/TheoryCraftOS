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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiClasses.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"

namespace hardware::nv_fermi {

using S = NvFermiStatus;
namespace f3d = cls::fermi_a;

namespace {

constexpr uint32_t kHardwareMinRegisters = 4;   // hardware_register_count never gives fewer

bool program_ok(const NvFermi3dProgram& p) {
  const bool stage_ok = static_cast<uint32_t>(p.stage) < kNvf3dPipelines;
  return stage_ok & (p.offset % kNvfProgramAlign == 0) & (p.bytes >= kNvfShaderHeaderBytes) & (p.registers >= kHardwareMinRegisters) &
         (p.registers <= kNvfMaxProgramRegisters) & (p.binding < kNvf3dBindGroups);
}

uint32_t pipeline_method(uint32_t base, NvFermi3dStage stage) {
  return cls::method_at(base, f3d::kSetPipelineShaderStride, static_cast<uint32_t>(stage));
}

}  // namespace

NvFermiStatus nvf_shader_generation(const NvFermiChip& chip, nv_isa::Generation* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  nv_isa::Generation g;
  if (!nv_isa::generation_for_chipset(chip.chipset, &g) || g.family != nv_isa::Family::Fermi) [[unlikely]] return S::Unsupported;
  *out = g;
  return S::Ok;
}

NvFermiStatus nvf_3d_program_of(const gpu::ShaderBinary& binary, uint32_t offset, uint32_t binding, NvFermi3dProgram* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  const gpu::ShaderMetadata& m = binary.metadata;
  NvFermi3dStage stage;
  if (m.stage == gpu::ShaderBackendStage::Vertex) {
    stage = NvFermi3dStage::Vertex;
  } else if (m.stage == gpu::ShaderBackendStage::Fragment) {
    stage = NvFermi3dStage::Pixel;
  } else [[unlikely]] {
    return S::BadArgument;
  }
  nv_isa::ShaderInfo info;
  if (!nv_isa::unpack_shader_info(ArrayView<const uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords), &info)) [[unlikely]] {
    return S::BadArgument;
  }
  const uint64_t bytes = binary.code.size();
  if (info.header_bytes != kNvfShaderHeaderBytes || bytes < kNvfShaderHeaderBytes || bytes > UINT32_MAX) [[unlikely]] return S::BadArgument;
  NvFermi3dProgram p;
  p.stage = stage;
  p.offset = offset;
  p.bytes = static_cast<uint32_t>(bytes);
  p.registers = info.gpr_count;
  p.binding = binding;
  p.local_bytes = info.local_memory_bytes;
  p.crs_bytes = info.crs_bytes;
  if (!program_ok(p)) [[unlikely]] return S::BadArgument;
  *out = p;
  return S::Ok;
}

NvFermiStatus nvf_upload_program(NvFermiCodeHeap& heap, ByteView segment, const gpu::ShaderBinary& binary, uint32_t binding,
                                 NvFermi3dProgram* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  NvFermi3dProgram p;
  // Checked at offset 0 first, so that a program that would be refused is never placed.
  if (const S s = nvf_3d_program_of(binary, 0, binding, &p); s != S::Ok) [[unlikely]] return s;
  uint32_t offset = 0;
  if (const S s = heap.allocate(p.bytes, &offset); s != S::Ok) [[unlikely]] return s;
  // ShaderIsa 7 gives the same start for a Fermi program (the header and the code 0x40-aligned together).
  nv_isa::Generation fermi;
  nv_isa::ProgramLayout layout;
  ByteView target;
  const bool placed = nv_isa::generation_for_chipset(0xc0, &fermi) &&
                      nv_isa::place_program(fermi, nv_isa::ShaderStage::Vertex, offset, p.bytes - kNvfShaderHeaderBytes, &layout) &&
                      layout.header_offset == offset && segment.try_subview(offset, p.bytes, &target) &&
                      target.copy_from(binary.code.view());
  if (!placed) [[unlikely]] {
    // The offset was just handed out, so giving it back cannot fail; the refusal is the segment's (or the placement's).
    const S released = heap.release(offset);
    return released == S::Ok ? S::BadArgument : released;
  }
  p.offset = offset;
  *out = p;
  return S::Ok;
}

NvFermiStatus nvf_3d_program_methods(const NvFermi3dProgram& program, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  if (count == nullptr || !program_ok(program)) [[unlikely]] return S::BadArgument;
  if (out.size() < kNvf3dProgramMethods) [[unlikely]] return S::NoSpace;
  const uint32_t type = static_cast<uint32_t>(program.stage);
  out[0] = {pipeline_method(f3d::kSetPipelineShader, program.stage),
            f3d::kSetPipelineShader_Enable.place(f3d::kSetPipelineShader_Enable_TRUE) | f3d::kSetPipelineShader_Type.place(type),
            kNvfSubc3d};
  out[1] = {pipeline_method(f3d::kSetPipelineProgram, program.stage), program.offset, kNvfSubc3d};
  out[2] = {pipeline_method(f3d::kSetPipelineRegisterCount, program.stage), f3d::kSetPipelineRegisterCount_V.place(program.registers),
            kNvfSubc3d};
  out[3] = {pipeline_method(f3d::kSetPipelineBinding, program.stage), f3d::kSetPipelineBinding_Group.place(program.binding), kNvfSubc3d};
  *count = kNvf3dProgramMethods;
  return S::Ok;
}

NvFermiStatus nvf_3d_pipeline_disable_methods(NvFermi3dStage stage, ArrayView<NvFermiPushMethod> out, uint32_t* count) {
  const uint32_t type = static_cast<uint32_t>(stage);
  if (count == nullptr || type >= kNvf3dPipelines || stage == NvFermi3dStage::Vertex) [[unlikely]] return S::BadArgument;
  if (out.empty()) [[unlikely]] return S::NoSpace;
  out[0] = {pipeline_method(f3d::kSetPipelineShader, stage),
            f3d::kSetPipelineShader_Enable.place(f3d::kSetPipelineShader_Enable_FALSE) | f3d::kSetPipelineShader_Type.place(type),
            kNvfSubc3d};
  *count = 1;
  return S::Ok;
}

NvFermiStatus nvf_programs_local_memory(ArrayView<const NvFermi3dProgram> programs, uint32_t sm_count, uint64_t* size) {
  if (size == nullptr) [[unlikely]] return S::BadArgument;
  uint32_t lpos = kNvfTlsDefaultLpos;
  uint32_t cstack = kNvfTlsDefaultCstack;
  for (const NvFermi3dProgram& p : programs) {
    lpos = p.local_bytes > lpos ? p.local_bytes : lpos;
    cstack = p.crs_bytes > cstack ? p.crs_bytes : cstack;
  }
  return nvf_local_memory_size(lpos, 0, cstack, sm_count, size);
}

}  // namespace hardware::nv_fermi
