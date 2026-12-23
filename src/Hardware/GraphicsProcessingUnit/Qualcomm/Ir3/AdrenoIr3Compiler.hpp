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

// The ir3 shader compiler: TGSI (the parsed form of AMD/Gcn/TgsiParse.hpp) to the Adreno A3xx-A8xx instruction set, behind the common
// IShaderBackend interface (docs/Hardware/DriverArchitecture.md 4.4). One backend object serves one chip, since the code depends on the
// chip's generation, features and quirks (docs/Hardware/Qualcomm/Ir3ShaderIsa.md 1.2, 16).
//
// The pipeline: instruction selection into a scalar intermediate form over virtual registers (each TGSI component a value; IF/ELSE/ENDIF
// merged through copies at the ends of the branches), register allocation (AdrenoIr3RegAlloc, with the fixed registers of 11.3),
// encoding through the typed builders (AdrenoIr3Builder), legalisation (AdrenoIr3Legalize: delays, sync flags, (ei), (eq), (jp), the
// section 16 workarounds) and the shader object of 9.1 (AdrenoIr3Layout::write_object, padded to instrlen).
//
// Conventions the family units program around the code (ShaderMetadata):
// - Vertex shader: input i (a vertex attribute) arrives in the GPRs starting at inputs[i].location (a regid; VFD_DEST_CNTL_INSTR REGID,
//   with the component mask in the input-mask words); VERTEXID and INSTANCEID inputs are the system values of VFD_CNTL_1, their regids
//   also in kTargetVertexId/kTargetInstanceId. Output o is left in the GPRs starting at outputs[o].location (SP_VS_OUTPUT REGID, mask in
//   the output-mask words); the varying locations (SP_VS_VPC_DEST) are the fragment shader's, matched by semantic.
// - Fragment shader: input i is fetched with bary.f/flat.b at varying location inputs[i].location + component (4 components per input,
//   in declaration order, plus 8 on A3xx/A4xx, 11.4), interpolated with the i/j pair IJ_PERSP_PIXEL at r0.x when kTargetFlagUsesIj is
//   set. Colour output k is in the GPRs starting at outputs[o].location (SP_PS_OUTPUT_REG), depth at kTargetDepth. With
//   FS_COLOR0_WRITES_ALL_CBUFS every colour target reads COLOR[0]'s registers.
// - Constants: CONST[i] is c[i] (the user-uniform area at the start of the constant file, 11.6); kTargetConstlen is the constlen to
//   program (5.3). Immediates are moved into registers (cat1 32-bit immediates) or taken from the float table, so the object carries
//   no constant data and needs no preamble.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3Chip.hpp"

namespace hardware::adreno_ir3 {

// --- ShaderMetadata::target words ------------------------------------------------------------------------------------------------------

inline constexpr uint32_t kTargetInstructions = 0;      // instructions after legalisation, before the instrlen padding
inline constexpr uint32_t kTargetInstrlen = 1;          // SP_xS_INSTR_SIZE: the code in units of instruction_align instructions
inline constexpr uint32_t kTargetFullFootprint = 2;     // SP_xS_CNTL_0.FULLREGFOOTPRINT
inline constexpr uint32_t kTargetHalfFootprint = 3;     // SP_xS_CNTL_0.HALFREGFOOTPRINT (0 with merged registers)
inline constexpr uint32_t kTargetConstlen = 4;          // the constlen to program, vec4 (5.3)
inline constexpr uint32_t kTargetBranchStack = 5;       // the deepest IF nesting (SP_xS_CNTL_0.BRANCHSTACK input, 9.5)
inline constexpr uint32_t kTargetFlags = 6;             // kTargetFlag* below
inline constexpr uint32_t kTargetIjPerspPixel = 7;      // fragment: regid of the perspective per-pixel i/j pair, 0xfc when unused
inline constexpr uint32_t kTargetVertexId = 8;          // vertex: VFD_CNTL_1 REGID4VTX, 0xfc when unused
inline constexpr uint32_t kTargetInstanceId = 9;        // vertex: VFD_CNTL_1 REGID4INST, 0xfc when unused
inline constexpr uint32_t kTargetPosition = 10;         // vertex: regid of the position output (x; y, z, w follow), 0xfc when none
inline constexpr uint32_t kTargetPointSize = 11;        // vertex: regid of the point size, 0xfc when none
inline constexpr uint32_t kTargetDepth = 12;            // fragment: SP_PS_OUTPUT_CNTL depth regid, 0xfc when none
inline constexpr uint32_t kTargetVaryingBase = 13;      // the location of the first varying: 8 on A3xx/A4xx, else 0 (11.4)
inline constexpr uint32_t kTargetVaryingComponents = 14;// fragment: the highest varying location read + 1 (0 when none)
inline constexpr uint32_t kTargetGeneration = 15;       // the instruction-set generation the code is for (3-8)
inline constexpr uint32_t kTargetOutputMasks = 16;      // 16-19: 4 bits per output index (bit c: component c written)
inline constexpr uint32_t kTargetInputMasks = 20;       // 20-21: 4 bits per input index (bit c: component c read)

inline constexpr uint32_t kTargetFlagMergedRegs = 1u << 0;   // SP_xS_CNTL_0.MERGEDREGS
inline constexpr uint32_t kTargetFlagEndOfQuad = 1u << 1;    // SP_PS_INITIAL_TEX_LOAD_CNTL.ENDOFQUAD (6.3)
inline constexpr uint32_t kTargetFlagUsesIj = 1u << 2;       // the perspective per-pixel i/j pair is read (GRAS_CL_INTERP_CNTL, RB_INTERP_CNTL)
inline constexpr uint32_t kTargetFlagKill = 1u << 3;         // the fragment shader may discard

inline constexpr uint8_t kTargetNoRegister = 0xfc;

// Output and input component masks from the target words.
constexpr uint8_t target_output_mask(const uint32_t (&target)[32], uint32_t output) {
  return static_cast<uint8_t>((target[kTargetOutputMasks + output / 8] >> ((output % 8) * 4)) & 0xF);
}
constexpr uint8_t target_input_mask(const uint32_t (&target)[32], uint32_t input) {
  return static_cast<uint8_t>((target[kTargetInputMasks + input / 8] >> ((input % 8) * 4)) & 0xF);
}

// Compiles a parsed program for `chip`. On ShaderError::None `out` holds the shader object (ShaderBinary::code) and the metadata.
[[nodiscard]] gpu::ShaderError compile_tgsi(allocators::IAllocator& allocator, const ChipInfo& chip, const gcn::TgsiShader& program,
                                            const gpu::ShaderOptions& options, gpu::ShaderBinary& out);

class AdrenoIr3ShaderBackend final : public gpu::IShaderBackend {
 public:
  AdrenoIr3ShaderBackend(allocators::IAllocator& allocator, const ChipInfo& chip) : allocator_(allocator), chip_(chip) {}

  // "ir3 a3xx" ... "ir3 a8xx".
  const char* name() const override;
  // Vertex and fragment shaders: the parsed TGSI form has no other stages (DriverArchitecture.md 4.4).
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                         gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  ChipInfo chip_;
};

}  // namespace hardware::adreno_ir3
