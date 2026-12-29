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

// TGSI to the R300-R500 vertex engine (docs/Hardware/AMD/R300.md 11.8) behind gpu::IShaderBackend (contract section 4.4).
//
// Vertex programs become PVS code (AmdR300Pvs):
//   inputs      IN[i] is PVS input vector i (the element destinations of 11.2).
//   outputs     numbered as 11.8 orders them: POSITION first, then PSIZE, then the colour slots up to the highest COLOR used, then the
//               texture-coordinate sets: GENERIC by index, then FOG. ShaderMetadata::outputs[n].location is that vector; the target words
//               give VAP_OUTPUT_VTX_FMT_0/1 for the RS block (11.9).
//   constants   CONST[n] is PVS constant n, the immediates follow, then the compiler's own rows (range reduction and the R300 sine
//               polynomial). ShaderBinary::uniforms is the whole constant image, one entry per word (Constant or Literal), for
//               append_pvs_constants from constant 0.
//   operations  every float operation of the parsed form: the vector and math opcodes directly, the rest built from them (SUB, SLE,
//               DP2/DP3, FLR, CEIL, TRUNC, ROUND, SSG, SQRT, DIV, LRP, XPD, CMP, ABS, NEG); SIN/COS with the range reduction of 11.8 on
//               the R400 and R500 groups and a polynomial on the R300 group, where the sine opcode is not used. A second input or
//               constant register in one instruction goes through a temporary (the read-port rule), as does a three-temporary MAD (the
//               macro form).
//   refused     (ShaderError::Unsupported) texture sampling and KILL in a vertex program (the PVS has no texture unit), the integer and
//               mask operations and UIF (the R300-R500 vertex engine computes in float only), reading an output.
//   branches    IF / ELSE / ENDIF: the PVS has no conditional branch (11.8), so both sides run and every write inside is selected by
//               a predicate row (1 where the level runs; nested levels multiply); outputs are then built in shadow temporaries
//               and moved out at the end (an output cannot be read back). A chip without a vertex engine (RS4xx-RS7xx) refuses every vertex program: its
//               vertices are transformed on the CPU and sent through the TCL bypass (11.2). More than 32 temporaries, 256 constant rows
//               or the chip's instruction limit: TooLarge.
// Fragment programs go to the fragment compiler (AmdR300FragmentCompiler.hpp), on every chip of the range.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Pvs.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::amd_r300 {

// ShaderMetadata::target words of a vertex program.
inline constexpr uint32_t kTargetCodeCntl0 = 0;       // VAP_PVS_CODE_CNTL_0
inline constexpr uint32_t kTargetCodeCntl1 = 1;       // VAP_PVS_CODE_CNTL_1
inline constexpr uint32_t kTargetVapCntl = 2;         // VAP_CNTL for the chip the backend was made for
inline constexpr uint32_t kTargetInstructions = 3;    // PVS instructions (after padding)
inline constexpr uint32_t kTargetOutputVtxFmt0 = 4;   // VAP_OUTPUT_VTX_FMT_0
inline constexpr uint32_t kTargetOutputVtxFmt1 = 5;   // VAP_OUTPUT_VTX_FMT_1
inline constexpr uint32_t kTargetInputVectors = 6;    // the i, o and t of the VAP_CNTL computation
inline constexpr uint32_t kTargetOutputVectors = 7;
inline constexpr uint32_t kTargetTemporaries = 8;
inline constexpr uint32_t kTargetColorSlots = 9;      // colour outputs (slots 0-3) present
inline constexpr uint32_t kTargetTexcoordSets = 10;   // texture-coordinate sets output

class AmdR300ShaderBackend final : public gpu::IShaderBackend {
 public:
  AmdR300ShaderBackend(allocators::IAllocator& allocator, const AmdR300Chip& chip) : allocator_(allocator), chip_(chip) {}
  const char* name() const override;
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                         gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  AmdR300Chip chip_;
};

// The vertex compiler itself (what compile() calls for a vertex program).
[[nodiscard]] gpu::ShaderError compile_vertex_tgsi(allocators::IAllocator& allocator, const AmdR300Chip& chip,
                                                   const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                                                   gpu::ShaderBinary& out);

}  // namespace hardware::amd_r300
