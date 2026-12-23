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

// Where a compiled program goes in GPU memory and how much per-thread and per-workgroup memory it asks for (docs/Hardware/Nvidia/ShaderIsa.md
// 7 and 9):
//
//   Fermi              the program start, header included, 0x40-byte aligned
//   Kepler to Volta    the first instruction 0x80-byte aligned (the scheduling words are expected only there), so the 0x50-byte header starts
//                      0x30 bytes into a 0x80-byte block; compute programs (no header) start 0x80-aligned
//   Turing and later   the 0x80-byte header and the code both on 0x80-byte boundaries
//
// plus codegen's way of reaching the same from 0x40-aligned allocations, the constant data NVK appends after the code, the relocation
// entries codegen patches at upload, and the local-memory, CRS and shared-memory sizes the class methods and the QMD take.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaProgramHeader.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::nv_isa {

// --- 7 placement ---------------------------------------------------------------------------------------------------------------------------

struct ProgramPlacement {
  uint32_t header_bytes = 0;        // 0 (compute, NV50), 0x50 (version 3), 0x80 (version 4)
  uint32_t code_alignment = 0;      // of the first instruction
  uint32_t header_alignment = 0;    // of the header (equal to code_alignment when the header is a multiple of it)
};
// The rules of `generation` for a program of `stage`. NV50 has no header and the document gives no alignment beyond the instruction size:
// code_alignment 8 (the long form).
ProgramPlacement program_placement(const Generation& generation, ShaderStage stage);

struct ProgramLayout {
  uint64_t header_offset = 0;   // equal to code_offset when there is no header
  uint64_t code_offset = 0;
  uint64_t end = 0;             // code_offset + code_bytes
};
// Places a program of `code_bytes` at the first position at or after `cursor` (an offset in the code segment, or a virtual address from
// Volta) that the generation allows. False when the arithmetic would overflow.
[[nodiscard]] bool place_program(const Generation& generation, ShaderStage stage, uint64_t cursor, uint64_t code_bytes, ProgramLayout* out);

// Codegen's placement inside a 0x40-aligned allocation (Kepler to Volta): the allocation is 0x70 bytes (graphics) or 0x40 bytes (compute)
// larger than the program, which starts 0x70 bytes in when the address modulo 0x100 is 0x40 or 0xc0 and 0x30 bytes in when it is 0x00 or
// 0x80 (graphics), or 0x40 bytes in when bit 6 of the address is set (compute). False for an address that is not 0x40-aligned.
inline constexpr uint32_t kCodegenGraphicsSlack = 0x70, kCodegenComputeSlack = 0x40;
[[nodiscard]] bool codegen_program_start(bool graphics, uint64_t allocation_address, uint32_t* offset_in_allocation);

// The minimum constant-buffer alignment NVK aligns appended constant data (and a mesh program's geometry header) to: 64 bytes from TURING_A,
// 256 before.
uint32_t constant_data_alignment(const Generation& generation);
// The offset of data appended after code that ends at `code_end`. False on overflow.
[[nodiscard]] bool appended_data_offset(const Generation& generation, uint64_t code_end, uint64_t* out);

// The shader address a 3D-class method takes: before Volta a 32-bit offset from the code segment base, from Volta the full virtual
// address. False when the program lies below the base or more than 4 GiB above it.
[[nodiscard]] bool class_shader_address(const Generation& generation, uint64_t code_segment_base, uint64_t program_address, uint64_t* out);

// Codegen's relocations: `word = (word & ~mask) | (((base + offset) shifted) & mask)` with the code, built-in library or data position as
// base. A positive shift moves left, a negative one right.
enum class RelocationBase : uint8_t { Code, Library, Data };
struct Relocation {
  uint32_t word = 0;      // index of the 32-bit word in the program
  int8_t shift = 0;
  uint32_t mask = 0;
  RelocationBase base = RelocationBase::Code;
  uint32_t offset = 0;
};
struct RelocationBases {
  uint64_t code = 0, library = 0, data = 0;
};
// Applies every entry or none: false (the code unchanged) when an entry names a word beyond the code, a shift of 64 or more, or a base
// beyond RelocationBase::Data.
[[nodiscard]] bool apply_relocations(ArrayView<uint32_t> code, ArrayView<const Relocation> relocations, const RelocationBases& bases);

// --- 9 memory sizes --------------------------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kLocalMemoryLowMax = 0xfffff0;   // 24 bits, 16-byte granularity
inline constexpr uint32_t kLocalMemoryHighSize = 0;        // the negative area is never used (9)
inline constexpr uint32_t kCrsMax = 1u << 20;              // a multiple of 512, at most 1 MiB
inline constexpr uint32_t kSharedMemoryGranularity = 256;  // the QMD field
inline constexpr uint32_t kIsbeLineBytes = 128;            // task and mesh shared memory lives in the ISBE space

// Per-thread local memory (SHADER_LOCAL_MEMORY_LOW_SIZE, the QMD): rounded up to 16 bytes. False beyond 24 bits.
[[nodiscard]] bool local_memory_low_size(uint32_t bytes, uint32_t* out);
// The CRS spill area per warp for a nesting depth (NAK's sizing, 9); 0 from Volta (no CRS stack). False beyond 1 MiB.
[[nodiscard]] bool crs_size(const Generation& generation, uint32_t depth, uint32_t* out);
// Shared memory per workgroup as the QMD takes it: rounded up to 256 bytes. False when the rounded size overflows or exceeds the largest
// configuration of the SM (`resources`).
[[nodiscard]] bool workgroup_shared_memory(const SmResources& resources, uint32_t bytes, uint32_t* out);
// Task and mesh shared memory in the ISBE space: rounded up to 128-byte lines.
[[nodiscard]] bool isbe_shared_memory(uint32_t bytes, uint32_t* out);
// The smallest shared-memory configuration (KiB per SM) of `resources` that holds `bytes` per workgroup; false when none does.
[[nodiscard]] bool select_shared_configuration(const SmResources& resources, uint32_t bytes, uint32_t* kib);

}  // namespace hardware::nv_isa
