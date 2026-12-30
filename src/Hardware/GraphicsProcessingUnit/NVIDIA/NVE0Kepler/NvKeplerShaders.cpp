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

#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerShaders.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaPlacement.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaShaderInfo.hpp"

namespace hardware::nv_kepler {

using S = NvKeplerStatus;

namespace {

bool kepler(const nv_isa::Generation& g) { return g.family == nv_isa::Family::KeplerA || g.family == nv_isa::Family::KeplerB; }

}  // namespace

NvKeplerStatus nvk_shader_generation(const NvKeplerChip& chip, nv_isa::Generation* out) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  nv_isa::Generation g;
  if (!nv_isa::generation_for_chipset(chip.chipset, &g) || !kepler(g)) [[unlikely]] return S::Unsupported;
  *out = g;
  return S::Ok;
}

NvKeplerStatus nvk_place_3d_program(const nv_isa::Generation& generation, uint64_t cursor, uint64_t code_bytes, NvKeplerProgramPlace* out) {
  if (out == nullptr || !kepler(generation) || code_bytes < kNvKepler3dHeaderBytes) [[unlikely]] return S::BadArgument;
  nv_isa::ProgramLayout layout;
  if (!nv_isa::place_program(generation, nv_isa::ShaderStage::Vertex, cursor, code_bytes - kNvKepler3dHeaderBytes, &layout)) [[unlikely]] return S::BadArgument;
  if (layout.end > kNvKeplerProgramRegionMax ||
      layout.header_offset % kNvKepler3dProgramAlignment != kNvKepler3dProgramAlignment - kNvKepler3dHeaderBytes) [[unlikely]] {
    return S::BadArgument;
  }
  out->header_offset = layout.header_offset;
  out->end = layout.end;
  return S::Ok;
}

NvKeplerStatus nvk_3d_program_of(const gpu::ShaderBinary& binary, uint32_t header_offset, uint32_t binding, NvKepler3dProgram* out,
                                 uint32_t* local_bytes) {
  if (out == nullptr) [[unlikely]] return S::BadArgument;
  const gpu::ShaderMetadata& m = binary.metadata;
  NvKepler3dStage stage;
  if (m.stage == gpu::ShaderBackendStage::Vertex) {
    stage = NvKepler3dStage::Vertex;
  } else if (m.stage == gpu::ShaderBackendStage::Fragment) {
    stage = NvKepler3dStage::Pixel;
  } else [[unlikely]] {
    return S::BadArgument;
  }
  nv_isa::ShaderInfo info;
  if (!nv_isa::unpack_shader_info(ArrayView<const uint32_t>(m.target, gpu::ShaderMetadata::kTargetWords), &info)) [[unlikely]] return S::BadArgument;
  if (info.header_bytes != kNvKepler3dHeaderBytes || binary.code.size() < kNvKepler3dHeaderBytes || info.gpr_count == 0 ||
      info.gpr_count > 0xff) [[unlikely]] {
    return S::BadArgument;
  }
  NvKepler3dProgram p;
  p.stage = stage;
  p.offset = header_offset;
  p.registers = info.gpr_count;
  p.binding = binding;
  if ((header_offset % kNvKepler3dProgramAlignment) != kNvKepler3dProgramAlignment - kNvKepler3dHeaderBytes || binding >= kNvKepler3dBindGroups) [[unlikely]] {
    return S::BadArgument;
  }
  *out = p;
  if (local_bytes != nullptr) *local_bytes = info.local_memory_bytes;
  return S::Ok;
}

}  // namespace hardware::nv_kepler
