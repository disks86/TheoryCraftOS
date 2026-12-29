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

// The USC shader compiler of a PowerVR Rogue core (contract docs/Hardware/DriverArchitecture.md 4.4): TGSI vertex and fragment programs
// translated into USC instruction groups (PowerVrRogue.md section 11 "USC instruction groups", PowerVrRogue.UscSemantics.md for what the
// instructions compute, PowerVrRogue.UscIsa.md and PvrRogueUsc for the encoding).
//
// Code generation: every TGSI instruction becomes scalar operations, one instruction group each, of the shapes Mesa's compiler uses for
// the same operation (the group compositions are recorded in the status file):
//   fadd / fmul / fmad / mbyp / rcp / rsq / log / exp / unpck / madd32   one phase-0 instruction, W0 from FT0 through IS4 (the complex
//                                                                         operations write W0 themselves)
//   min / max                                                             p0 and p1 bypass both operands, a test (less / greater), a
//                                                                         conditional move of FT0 (test true) or IS4 = FT1
//   select (CMP, UCMP)                                                    p0 / p1 bypass the two values, the test reads the condition
//                                                                         through IS0 = S1, the move picks FT0 or FT1
//   set on comparison (SLT, FSEQ, ...)                                     p0 / p1 bypass, the test, PCK zero into FT2, the move picks
//                                                                         FTE (IS0 = S1 = the true value) or FT2
//   ceil                                                                  floor + 1 and floor + -0 in p0 / p1, a test for x == floor(x)
//   pack (F2I, F2U)                                                       a phase-2 PCK of IS3 = FTE = IS0 = S2
//   vertex output                                                         a backend UVSW of W0 = IS4 = FTE = S0, the last one with
//                                                                         EMIT and ENDTASK
//   varyings                                                              backend FITR / FITRP from coefficient registers, then WDF
// Operations with no instruction of their own are built from these: SUB, DIV (rcp, mul), LRP, DP2/3/4, XPD, POW (log, mul, exp),
// SQRT (rcp of rsq), FRC and FLR (the floor source modifier), TRUNC, ROUND (to nearest even), SSG, SIN / COS (range reduction to one
// turn with floor, then an odd polynomial of degree 15 in fmad).
//
// Registers. Temporaries: TGSI TEMP[i].c at R(4i + c), then the staged outputs, the iterated fragment inputs, and a scratch pool per
// TGSI instruction. Vertex inputs: IN[i].c at VI(4i + c), loaded by the vertex PDS program. Constants: the shared registers, in the
// order of ShaderBinary::uniforms (CONST rows first, then IMM rows, then the literals the expansions need). Special constants used:
// SC0 = 0, SC1 = 1, SC64 = 1.0f, SC141 = -0.0f, SC143 = 0xFFFFFFFF.
//
// Layout the device programs around the code (ShaderMetadata::target, indices below):
//   vertex   the UVS holds the position at dwords 0..3, varying slot j at 4 + 4j, the point size (when written) after the last slot;
//            ShaderLink::location of an output is its varying slot (kNoLocation for the position and the point size)
//   fragment coefficient set k is CF(4k .. 4k + 3); set 0 is W (for FITRP), varying slot j component c is set 1 + 4j + c;
//            ShaderLink::location of an input is its varying slot. Colour target t is written as four F32 values to pixel output
//            registers 4t .. 4t + 3. The depth output (OUT[POSITION].z, F32) goes back to the ISP through DEPTHF before the colours.
//
// Bitwise operations run in bitwise groups: phase 0 passes S2 to FT2, phase 1 gives FT4 = FT2 op S3 (AND, OR, XOR; NOT is XOR with
// SC143), and for SHL / USHR / ISHR phase 1 is FT2 OR SC0 and phase 2 gives FT5 = FT4 LSL / SHR / ASR_TWB S4, the count first masked
// to its low five bits by an AND group (S4 cannot read the shared bank). W0 takes FT5 when phase 2 is present, else FT4. UMUL_HI is
// UMADD64 with a zero addend (S2 and IS0 = S2 read SC0); the high word leaves through FTE (IS4 = FTE).
//
// Conditional execution (UscSemantics section 9) is predicated, without branches: a program with IF / UIF keeps the instance's mask count
// in one more temporary after the scratch pool, set to 0 first. IF / UIF is a main group whose phase-2 test writes P0 = (x == 0) (F32 for
// IF, U32 for UIF), then a CNDST control group on !P0; ELSE is CNDEF (condition always), ENDIF CNDEND, all with adjust 1, S0 = W0 = the
// mask count and cc ignorepe so that instances outside the block keep counting. Every other group runs only where Pe is set (cc e1_zx).
// Blocks nest up to 64 deep; ELSE / ENDIF without IF, a second ELSE and a block left open are parse errors.
//
// Not translated yet (ShaderError::Unsupported with a message naming the opcode): texture sampling (TEX, TXB, TXL), KILL / KILL_IF,
// the fragment position and face inputs.
//
// Locking: none; compile() keeps no state between calls (reentrant) and allocates from the allocator given at construction.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::pvr_rogue {

// ShaderMetadata::target words of this backend.
namespace usc_target {
inline constexpr uint32_t kTemporaries = 0;         // temporary registers per instance (R0 .. R(n-1))
inline constexpr uint32_t kSharedRegisters = 1;     // shared registers the program reads (= uniform_count)
inline constexpr uint32_t kVertexInputs = 2;        // vertex: VI registers (4 per IN register declared)
inline constexpr uint32_t kVertexOutputs = 3;       // vertex: UVS dwords written
inline constexpr uint32_t kPointSizeOffset = 4;     // vertex: UVS dword of the point size, or 0xFFFFFFFF
inline constexpr uint32_t kVaryingSlots = 5;        // vertex outputs / fragment inputs that are varyings
inline constexpr uint32_t kCoefficients = 6;        // fragment: coefficient registers read (4 per set, W set included)
inline constexpr uint32_t kCoefficientW = 7;        // fragment: the coefficient set of W (0), or 0xFFFFFFFF when no input is perspective
inline constexpr uint32_t kPixelOutputs = 8;        // fragment: pixel output registers written
inline constexpr uint32_t kPixelOutputFormat = 9;   // fragment: 0 = four F32 registers per colour target
inline constexpr uint32_t kGroups = 10;             // instruction groups in the code
inline constexpr uint32_t kDepthFeedback = 11;      // fragment: 1 when the program feeds its depth back (DEPTHF): the device draws it with
                                                    // PASSTYPE DEPTH_FEEDBACK and the ISP vistest bit; 0 otherwise
}  // namespace usc_target

inline constexpr uint32_t kUscTemporaryRegisters = 248;   // UscSemantics section 2
inline constexpr uint32_t kUscSharedRegisters = 4096;
inline constexpr uint32_t kUscVertexOutputs = 256;
inline constexpr uint32_t kUscScratchRegisters = 24;      // per TGSI instruction

class PvrRogueShaderBackend final : public gpu::IShaderBackend {
 public:
  explicit PvrRogueShaderBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}
  const char* name() const override { return "PowerVR Rogue USC"; }
  bool supports(gpu::ShaderBackendStage stage) const override {
    return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
  }
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace hardware::pvr_rogue
