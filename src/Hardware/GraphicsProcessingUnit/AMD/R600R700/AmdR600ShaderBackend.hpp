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

#pragma once

// The TGSI compiler of an R600/R700 (hardware::gpu::IShaderBackend, docs/Hardware/DriverArchitecture.md 4.4): the parsed program
// (gcn::TgsiShader) translated into the bytecode of docs/Hardware/AMD/R600R700.md 11.10 through the unit's assembler (AmdR600Isa),
// which applies the slot, literal, constant-read, bank-swizzle, kcache, clause and stack rules. Vertex and fragment programs.
//
// Register conventions (what the device programs around the code):
//
//   - Vertex program: it starts with CALL_FS; the fetch shader (AmdR600FetchShader) leaves the vertex index in R0.x, the instance
//     index in R0.w and attribute i (IN[i]) in R(i + 1). IN of semantic VERTEXID reads R0.x, INSTANCEID R0.w. POSITION goes to
//     position export 60, PSIZE (.x) to the misc vector (61, .x), every other output to the next parameter export, in OUT order;
//     a program without parameter outputs exports one dummy parameter (semantic id kAmdR600NoSemantic).
//   - Fragment program: the SPI writes interpolated parameter p into Rp (p in the order of the inputs that are not system values);
//     POSITION is read from the GPR after the parameters (POSITION_ENA, its .w replaced by 1/w at the start: the SPI gives w), FACE
//     from the one after that (FRONT_FACE_ENA with FRONT_FACE_ALL_BITS: a mask the program turns into +1.0 front / -1.0 back).
//     COLOR[n] goes to colour export n (COLOR[0] to every target with FS_COLOR0_WRITES_ALL_CBUFS), POSITION (.z) to the depth export 61.
//   - CONST[n] is constant n of constant buffer 0 of the stage (11.7, through the kcache). IMM values are literals (or the inline
//     constants 0, 1, 0.5, integer 1 and -1). SAMP[n] is resource n and sampler n of the stage.
//
// Semantic ids (SPI_VS_OUT_ID_n / SPI_PS_INPUT_CNTL_n.SEMANTIC): amd_r600_semantic_id(). The device pairs a fragment input with the
// vertex output of the same id; an input with none gets DEFAULT_VAL.
//
// No floating point is computed: immediates are carried as their bits.
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Chip.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Isa.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::amd_r600 {

// ShaderMetadata::target words of this backend.
inline constexpr uint32_t kR600TargetResources = 0;     // SQ_PGM_RESOURCES_VS / _PS (NUM_GPRS, STACK_SIZE, DX10_CLAMP, UNCACHED_FIRST_INST)
inline constexpr uint32_t kR600TargetGprs = 1;          // NUM_GPRS
inline constexpr uint32_t kR600TargetStack = 2;         // STACK_SIZE
inline constexpr uint32_t kR600TargetParameters = 3;    // vertex: parameter exports (VS_EXPORT_COUNT + 1); fragment: NUM_INTERP
inline constexpr uint32_t kR600TargetPositionGpr = 4;   // fragment: POSITION_ADDR, kR600TargetNone without POSITION input
inline constexpr uint32_t kR600TargetFaceGpr = 5;       // fragment: FRONT_FACE_ADDR (FRONT_FACE_ALL_BITS), kR600TargetNone without FACE
inline constexpr uint32_t kR600TargetMisc = 6;          // vertex: kR600MiscPointSize when PSIZE goes to the misc vector
inline constexpr uint32_t kR600TargetSemantics = 7;     // 8 words: the id of parameter p in byte p % 4 of word 7 + p / 4
inline constexpr uint32_t kR600TargetFlat = 15;         // fragment: bit p when parameter p is flat (FLAT_SHADE)
inline constexpr uint32_t kR600TargetPixelExports = 16; // fragment: colour targets exported (EXPORT_COLORS)
inline constexpr uint32_t kR600TargetVertexGprs = 17;   // vertex: GPRs the fetch shader fills: 1 + IN count
inline constexpr uint32_t kR600TargetGeneration = 18;   // 0 R6xx, 1 R7xx: the encoding of the code
inline constexpr uint32_t kR600TargetNone = 0xFFFFFFFFu;
inline constexpr uint32_t kR600MiscPointSize = 1u << 0;
inline constexpr uint32_t kR600MaxParameters = 32;      // SPI_VS_OUT_ID_0..9 hold 40, SPI_PS_INPUT_CNTL_0..31 32
inline constexpr uint8_t kAmdR600NoSemantic = 0xFF;     // the dummy parameter of a vertex program without parameter outputs
inline constexpr uint32_t kR600CodeAlignment = 256;     // 11.6: SQ_PGM_START_x holds address >> 8

// The id of a linked value: GENERIC[n] 1 + n, COLOR[n] 0x40 + n, FOG 0x50; kAmdR600NoSemantic for anything that is not a parameter.
uint8_t amd_r600_semantic_id(gcn::TgsiSemantic semantic, uint32_t index);
// The semantic id of parameter p as the metadata records it.
uint8_t amd_r600_parameter_semantic(const gpu::ShaderMetadata& metadata, uint32_t parameter);
// The AmdR600ProgramInfo the command stream's shader()/pixel_inputs() take, from a compiled program's metadata.
AmdR600ProgramInfo amd_r600_program_info(const gpu::ShaderMetadata& metadata);

class AmdR600ShaderBackend final : public gpu::IShaderBackend {
 public:
  AmdR600ShaderBackend(const AmdR600Chip& chip, allocators::IAllocator& allocator) : chip_(chip), allocator_(allocator) {}

  const char* name() const override { return chip_.r7xx() ? "R700 (R7xx) shader bytecode" : "R600 (R6xx) shader bytecode"; }
  bool supports(gpu::ShaderBackendStage stage) const override {
    return stage == gpu::ShaderBackendStage::Vertex || stage == gpu::ShaderBackendStage::Fragment;
  }
  // ShaderOptions: color_targets (COLOR[0] with FS_COLOR0_WRITES_ALL_CBUFS goes to that many targets), max_code_bytes. write_depth,
  // standalone and target_revision change nothing here (the depth export follows the program; every program ends in END_OF_PROGRAM;
  // the generation is the chip's).
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                         gpu::ShaderBinary& out) const override;

 private:
  const AmdR600Chip& chip_;
  allocators::IAllocator& allocator_;
};

}  // namespace hardware::amd_r600
