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

// What the renderer's own passes (clears, GMEM restores and resolves) share (docs/Hardware/Qualcomm/AdrenoA2xx.md 11 "Helper buffer used by Mesa",
// "Shaders and program state", "Clears", "GMEM tiling"):
//
//   float bits      IEEE single bit patterns computed with integers only (the AArch64 kernel has no floating-point registers): an exact ratio
//                   rounded to nearest even, and floor(f x scale) of a value in [0, 1]
//   helper buffer   the 72-byte buffer: a RECTLIST covering the viewport, its texture coordinates, the per-tile screen scissor dword and the zero
//                   indices of the A20x dummy draw
//   programs        the solid-colour program (position from the helper buffer, colour from PS C0) and the blit program (position and texture
//                   coordinate from fetch slot 26, colour from texture constant 0), assembled once with isa::ProgramBuilder
//   emit_program    CP_IM_LOAD_IMMEDIATE of both stages and SQ_PROGRAM_CNTL / SQ_CONTEXT_MISC / SQ_INTERPOLATOR_CNTL for them
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxIsa.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/AdrenoA2xx/AdrenoA2xxPackets.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::adreno_a2xx {

// --- IEEE single bit patterns ---
inline constexpr uint32_t kFloatZero = 0, kFloatOne = 0x3F800000u, kFloatMinusOne = 0xBF800000u, kFloat4096 = 0x45800000u;
// num / den rounded to nearest even (den != 0; num 0 gives +0). Every result of 32-bit operands is a normal number.
uint32_t float_bits_of_ratio(uint32_t num, uint32_t den);
inline uint32_t float_bits_of_uint(uint32_t n) { return float_bits_of_ratio(n, 1); }
// floor(f x scale) for the float f in [0, 1] (bit pattern; -0 counts as 0); empty for a negative value, a value above 1 or NaN. Exact, as the
// double-precision product Mesa computes for 24-bit depth.
[[nodiscard]] Optional<uint32_t> unit_float_times(uint32_t float_bits, uint32_t scale);

// --- The helper buffer ---
inline constexpr uint32_t kHelperBufferDwords = 18, kHelperBufferBytes = 72;
inline constexpr uint32_t kHelperPositionsOffset = 0, kHelperTexcoordsOffset = 36, kHelperScissorOffset = 60, kHelperIndicesOffset = 64;
inline constexpr uint32_t kHelperPositionsBytes = 36, kHelperTexcoordsBytes = 24;
// Fills `out` (18 dwords) with the buffer, the screen-scissor dword set to `screen_scissor_br`.
[[nodiscard]] bool helper_buffer_contents(ArrayView<uint32_t> out, uint32_t screen_scissor_br);

// --- Internal programs ---
struct ShaderProgram {
  explicit ShaderProgram(allocators::IAllocator& allocator) : words(allocator) {}
  List<uint32_t> words;
  isa::ProgramInfo info;
};
class InternalPrograms {
 public:
  explicit InternalPrograms(allocators::IAllocator& allocator)
      : solid_vs(allocator), solid_ps(allocator), blit_vs(allocator), blit_ps(allocator), allocator_(allocator) {}
  // Assembles the four programs; an error (out of memory) leaves them unusable.
  [[nodiscard]] isa::ProgramError build();
  bool built() const { return built_; }
  ShaderProgram solid_vs, solid_ps, blit_vs, blit_ps;

 private:
  allocators::IAllocator& allocator_;
  bool built_ = false;
};

struct ProgramState {
  uint32_t vs_parameters = 1;    // parameter exports of the vertex shader (1-16)
  uint32_t ps_inputs = 0;        // interpolated inputs of the pixel shader: SQ_CONTEXT_MISC.PARAM_GEN_POS
};
// SQ_PROGRAM_CNTL register field for a program's highest register: the register number, 0x80 when it uses none.
constexpr uint32_t program_regs_field(int32_t highest_register) { return highest_register < 0 ? 0x80u : static_cast<uint32_t>(highest_register); }
// CP_IM_LOAD_IMMEDIATE (vertex at 0, pixel at 0, each relative to its base in the split), then SQ_PROGRAM_CNTL (VS_REGS, PS_REGS, VS_RESOURCE,
// PS_RESOURCE, VS_EXPORT_COUNT = parameters - 1, VS_EXPORT_MODE 0, PS_EXPORT_MODE 2), SQ_CONTEXT_MISC (SC_SAMPLE_CNTL centres only, PARAM_GEN_POS)
// and SQ_INTERPOLATOR_CNTL = 0xffffffff, as Mesa writes them.
void emit_program(StreamWriter& out, const ShaderProgram& vs, const ShaderProgram& ps, const ProgramState& state = ProgramState());

// The helper buffer as the vertex fetch constant of slot 26: sub-slot 0 the positions (36 bytes); with `texcoords`, sub-slot 1 the six floats at
// `texcoord_address` (24 bytes).
void emit_helper_vertices(StreamWriter& out, uint32_t helper_address, bool texcoords = false, uint32_t texcoord_address = 0);

}  // namespace hardware::adreno_a2xx
