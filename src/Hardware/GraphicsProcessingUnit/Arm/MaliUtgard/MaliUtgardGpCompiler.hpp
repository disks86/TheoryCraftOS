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

// The vertex-shader compiler of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 11.1-11.3): TGSI (gcn::TgsiShader, AMD/Gcn/TgsiParse.hpp) to GP
// instructions (MaliUtgardGpIsa.hpp).
//
// How a program is built. The GP is a scalar machine with six units per instruction (two accumulators, two multipliers, the pass unit and the
// complex unit), so every TGSI instruction is broken into scalar operations, a graph whose values are other operations, attribute components,
// uniform components and the compiler's literal constants. IF / ELSE / ENDIF are flattened: both sides run and every write inside is a select on
// the condition (the GP has no side effects a skipped write could avoid; TGSI here has no loops). The graph is then scheduled instruction by
// instruction (list scheduling, longest path first) under the rules of 11.3:
//   - a result is read by the next instruction through the one-back sources (16-20) and by the one after through the two-back sources (23-27);
//     every result that has a reader is also stored to a register component, which register loads see from three instructions later;
//   - one register-load-0 vec4 (a register or an attribute) and one register-load-1 vec4 per instruction, the previous instruction's load 0
//     through sources 28-31 (a free load 0 of the previous instruction is used for that when the current one is taken), one uniform vec4 through
//     the memory load (an operation reads at most one uniform row and at most two attributes; more are moved into a register first);
//   - the two accumulators share acc_op and the two multipliers mul_op; store0 writes x and y of one register or varying, store1 z and w;
//   - exp2, log2, rsqrt and rcp run the transcendental sequence: instruction N the complex op and complex2 on both multipliers, N+1 complex1,
//     N+3 the move (or postlog2) that takes the complex1 result through the two-back mul0 source (exp2 has preexp2 before it);
//   - no register store in the last two instructions.
// Registers: the 16 vec4 registers as 64 scalar components, a component free again once every reader of its value is scheduled. A program
// needing more than 64 live values is refused with TooLarge: temporaries in memory are not used (their encodings are known only from the
// limadriver wiki and Mesa does not emit them, 11.3).
//
// Inputs: IN[i] is attribute stream i (register-load-0 with register0_attribute). Uniforms (11.2): CONST rows first (the application's), then the
// viewport scale and translate vec4s, then the compiler's literal constants (TGSI immediates and its own), given in ShaderBinary::uniforms as
// ShaderUniform::Kind::Literal words in row order (four per row). Outputs (11.1, the descriptor order of MaliUtgardDescriptors.hpp
// write_varying_descriptors): POSITION is varying 0, stored as (x/w x scale + translate, y/w ..., z/w ..., 1/w), the viewport transform the GP
// does itself; GENERIC, COLOR and FOG outputs are varyings 1..n in declaration order, all four components as fp32 (ShaderLink::location: the
// descriptor index); PSIZE is the descriptor after them (its x). Unwritten components are stored as 0.
// Refused with Unsupported and a message: integer and mask operations, texture loads (the GP has no texture unit), KILL, system-value inputs
// (INSTANCEID, VERTEXID: nothing in the document gives the GP a source for them) and other output semantics.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::mali_utgard {

// ShaderMetadata::target words of a vertex program.
namespace gp_target {
inline constexpr uint32_t kInstructionCount = 0;   // SHADER_INFO instructions, SHADER_ADDRESS size / 16
inline constexpr uint32_t kPrefetch = 1;           // SHADER_INFO prefetch: the last instruction that loads an attribute, 0 if none (10.3)
inline constexpr uint32_t kAttributeCount = 2;     // attribute descriptors the program reads: streams 0 .. n-1
inline constexpr uint32_t kVaryingCount = 3;       // varyings between gl_Position and gl_PointSize (descriptors 1 .. n)
inline constexpr uint32_t kPointSize = 4;          // 1 when gl_PointSize is stored (descriptor n + 1)
inline constexpr uint32_t kApplicationVec4 = 5;    // CONST rows at the start of the uniform buffer (GpUniformLayout::application_vec4)
inline constexpr uint32_t kViewportVec4 = 6;       // the row of the viewport scale (translate is the next)
inline constexpr uint32_t kConstantVec4 = 7;       // literal rows after the viewport (GpUniformLayout::constants_vec4)
inline constexpr uint32_t kUniformVec4 = 8;        // all rows
inline constexpr uint32_t kRegistersUsed = 9;      // vec4 registers written
}  // namespace gp_target

inline constexpr uint32_t kGpCompilerRegisters = 16;

// Compiles a parsed vertex program. `out.code` gets the GP instructions (four little-endian words each), `out.uniforms` the literal constants,
// `out.metadata` the linkage and the target words.
[[nodiscard]] gpu::ShaderError compile_gp_tgsi(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                                               gpu::ShaderBinary& out);

}  // namespace hardware::mali_utgard
