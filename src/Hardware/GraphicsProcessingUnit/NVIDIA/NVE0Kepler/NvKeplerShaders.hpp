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

// The SM 3.0 / SM 3.5 shader backend of a Kepler GPU and the step from its output to the 3D class (docs/Hardware/Nvidia/NVE0Kepler.md
// 11.9, docs/Hardware/Nvidia/ShaderIsa.md 6.3 and 7). The compiler is the ShaderIsa unit's NvIsaPreVoltaBackend for the chip's generation
// (GK104 / GK106 / GK107 / GK20A: SM 3.0 through the SM 2.x encoder with Kepler scheduling words; GK110 / GK110B / GK208 / GK208B: SM 3.5
// through the SM 3.2 encoder): this file only picks the generation, places a compiled program in the program region and turns its metadata
// into the SET_PIPELINE_* values of NvKepler3dMethods.
//
//   - nvk_shader_generation: the ShaderIsa generation of the chip, refused for anything that is not Kepler A or B.
//   - nvk_place_3d_program: the first offset at or after `cursor` where the program's SPH (0x50 bytes) and code may go (7: the first
//     instruction 0x80-aligned, so the header is at 0x30 in a 0x80 block, as 11.9 says), and where the next program may start.
//   - nvk_3d_program_of: SET_PIPELINE_PROGRAM / REGISTER_COUNT / BINDING of a compiled program placed at `header_offset`, from the
//     ShaderInfo words of its metadata (gpr_count, header_bytes 0x50); the program's local memory per thread is returned for the scratch
//     sizing of nvk_3d_local_memory.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKepler3dMethods.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/NVE0Kepler/NvKeplerChip.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"

namespace hardware::nv_kepler {

// The 3D class addresses programs with a 32-bit offset from the program region (SET_PIPELINE_PROGRAM OFFSET).
inline constexpr uint64_t kNvKeplerProgramRegionMax = uint64_t{1} << 32;

// The chip's shader generation. Unsupported for a chip the ShaderIsa tables do not know or that is not Kepler.
[[nodiscard]] NvKeplerStatus nvk_shader_generation(const NvKeplerChip& chip, nv_isa::Generation* out);

struct NvKeplerProgramPlace {
  uint64_t header_offset = 0;   // SET_PIPELINE_PROGRAM: 0x30 modulo 0x80
  uint64_t end = 0;             // the first byte after the program (the next cursor)
};
// `code_bytes` is the whole compiled program (ShaderBinary::code: the SPH, then the instructions). BadArgument for a generation that is not
// Kepler, a program smaller than its header, or one that would end past the program region's
// 32-bit offset range.
[[nodiscard]] NvKeplerStatus nvk_place_3d_program(const nv_isa::Generation& generation, uint64_t cursor, uint64_t code_bytes,
                                                  NvKeplerProgramPlace* out);

// `binary` is a vertex or fragment program of NvIsaPreVoltaBackend (BadArgument for another stage, metadata that does not unpack, a
// header that is not the 0x50-byte SPH, a register count outside 1 .. 255). `local_bytes` (optional) gets the program's local memory
// per thread.
[[nodiscard]] NvKeplerStatus nvk_3d_program_of(const gpu::ShaderBinary& binary, uint32_t header_offset, uint32_t binding, NvKepler3dProgram* out,
                                               uint32_t* local_bytes = nullptr);

}  // namespace hardware::nv_kepler
