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

// Shader programs of a Fermi GPU (docs/Hardware/Nvidia/NVC0Fermi.md 11.5; docs/Hardware/Nvidia/ShaderIsa.md 6.2 and 7). The compiler is
// the ShaderIsa unit's NvIsaPreVoltaBackend for the chip's SM 2.x generation (GF100 / GF110 SM 2.0, the others SM 2.1): this file picks
// the generation, places a compiled program in the code segment and turns its metadata into the FERMI_A SET_PIPELINE_* values.
//
//   - nvf_shader_generation: the ShaderIsa generation of the chip, refused for anything that is not Fermi.
//   - nvf_3d_program_of: the SET_PIPELINE_PROGRAM / REGISTER_COUNT / BINDING values of a compiled vertex or pixel program placed at
//     `offset` in the code segment (the SPH's offset: on Fermi the whole program, header included, starts 0x40-aligned, 11.5), with the
//     per-thread local memory and the per-warp CRS the program needs.
//   - nvf_upload_program: places a program with the screen's NvFermiCodeHeap and copies it into the CPU's view of the code segment.
//   - nvf_3d_program_methods / nvf_3d_pipeline_disable_methods: the SET_PIPELINE_* stream on the 3D subchannel.
//   - nvf_programs_local_memory: the local-memory size (11.5 step 5) that serves the largest per-thread and CRS needs of a set of
//     programs, so that a device can grow TEMP_ADDRESS before binding a program the screen's default size does not hold.
//
// Pure functions over caller-owned views; no allocation, no floating point.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiScreen.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVC0Fermi/NvFermiStatus.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_fermi {

// The shader program header every 3D program starts with (11.5: 0x50 bytes, version 3).
inline constexpr uint32_t kNvfShaderHeaderBytes = 0x50;
// The pipelines of SET_PIPELINE_*(j), numbered as their TYPE field (NVC0Fermi.Methods3D.md 0x2000): j 0 is the vertex program that
// runs before the fetch (11.5 step 9 leaves it disabled, SP_SELECT(0) = 0) and j 2 the tessellation-init one (SP_SELECT(2) = 0x20).
enum class NvFermi3dStage : uint8_t { VertexCullBeforeFetch = 0, Vertex = 1, TessellationInit = 2, Tessellation = 3, Geometry = 4, Pixel = 5 };
inline constexpr uint32_t kNvf3dPipelines = 6;
// The constant-buffer bind groups of BIND_GROUP_CONSTANT_BUFFER(j) (0x2410 + j * 0x20): one per shader type from the vertex one.
inline constexpr uint32_t kNvf3dBindGroups = 5;
// SM 2.x has 63 usable GPRs (R63 is RZ): the largest SET_PIPELINE_REGISTER_COUNT a Fermi program can need.
inline constexpr uint32_t kNvfMaxProgramRegisters = 63;
// Methods of nvf_3d_program_methods.
inline constexpr uint32_t kNvf3dProgramMethods = 4;

// The chip's shader generation. Unsupported for a chipset the ShaderIsa tables do not know or that is not Fermi; BadArgument for a null
// `out`.
[[nodiscard]] NvFermiStatus nvf_shader_generation(const NvFermiChip& chip, nv_isa::Generation* out);

struct NvFermi3dProgram {
  NvFermi3dStage stage = NvFermi3dStage::Vertex;
  uint32_t offset = 0;          // SET_PIPELINE_PROGRAM: the SPH's offset in the code segment (0x40-aligned)
  uint32_t bytes = 0;           // the whole program, header included (what the code heap holds)
  uint32_t registers = 0;       // SET_PIPELINE_REGISTER_COUNT (4 .. 63)
  uint32_t binding = 0;         // SET_PIPELINE_BINDING GROUP (0 .. 4)
  uint32_t local_bytes = 0;     // per thread (the lpos of 11.5 step 5)
  uint32_t crs_bytes = 0;       // per warp (the cstack of step 5)
};

// `binary` is a vertex or fragment program of NvIsaPreVoltaBackend; the stage follows its metadata (Vertex for vertex, Pixel for
// fragment). BadArgument for another stage, metadata that does not unpack, a header that is not the 0x50-byte SPH or code shorter than
// it, code of 4 GiB or more, a register count outside 4 .. 63, an offset that is not 0x40-aligned, or a binding of 5 or more.
[[nodiscard]] NvFermiStatus nvf_3d_program_of(const gpu::ShaderBinary& binary, uint32_t offset, uint32_t binding, NvFermi3dProgram* out);

// Places `binary` with `heap` and copies its code to `segment` (the CPU's view of the code segment the heap manages) at the offset the
// heap gives. The errors of nvf_3d_program_of and of NvFermiCodeHeap::allocate (NoSpace); BadArgument when `segment` is shorter than the
// heap's segment needs for the placed program. On failure nothing stays placed and `segment` is unchanged.
[[nodiscard]] NvFermiStatus nvf_upload_program(NvFermiCodeHeap& heap, ByteView segment, const gpu::ShaderBinary& binary, uint32_t binding,
                                               NvFermi3dProgram* out);

// SET_PIPELINE_SHADER(j) = ENABLE | TYPE, SET_PIPELINE_PROGRAM(j), SET_PIPELINE_REGISTER_COUNT(j), SET_PIPELINE_BINDING(j) on the 3D
// subchannel, j the program's stage. BadArgument for a program nvf_3d_program_of would not give; NoSpace when `out` holds fewer than
// kNvf3dProgramMethods.
[[nodiscard]] NvFermiStatus nvf_3d_program_methods(const NvFermi3dProgram& program, ArrayView<NvFermiPushMethod> out, uint32_t* count);
// SET_PIPELINE_SHADER(j) with ENABLE clear and the TYPE of j (one method). BadArgument for the vertex pipeline (j 1, which every draw
// runs) or a stage outside 0 .. 5; NoSpace for an empty `out`.
[[nodiscard]] NvFermiStatus nvf_3d_pipeline_disable_methods(NvFermi3dStage stage, ArrayView<NvFermiPushMethod> out, uint32_t* count);

// The local-memory size of 11.5 step 5 for `sm_count` SMs that holds every program of `programs`: lpos the largest local_bytes (at
// least the screen's default kNvfTlsDefaultLpos), cstack the largest crs_bytes (at least kNvfTlsDefaultCstack), lneg 0. The errors of
// nvf_local_memory_size.
[[nodiscard]] NvFermiStatus nvf_programs_local_memory(ArrayView<const NvFermi3dProgram> programs, uint32_t sm_count, uint64_t* size);

}  // namespace hardware::nv_fermi
