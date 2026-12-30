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

// The shader stage registers of the GFX12 3D device (H7c-3): what goes around the code GcnIsa's TGSI compiler makes for its NGG ABI
// (AmdIsaTgsiCompiler.hpp, kAbiTgsiNgg). GFX12 has only the NGG geometry pipeline (Navi3x.md 11.1, Navi4x.md 11.1): the vertex shader
// runs as a passthrough primitive shader in the GS hardware stage, wave32, writes its parameters to the attribute ring (Navi4x.md 11.2)
// and sends GS_ALLOC_REQ itself, so PRIMGEN_PASSTHRU_NO_MSG stays clear. The registers follow the GFX10 model (Navi1x.md 11.1 stage
// enables, 11.2 program registers through amd_isa::build_program_registers, 11.3 NGG registers, 11.4 subgroup sizing, 11.5 shader
// interface) with the GFX12 field layout of Navi4x.Registers.md (AmdNavi4xGfxRegisters.hpp). The values the documents leave open are
// listed in the status file (H7c-3 facts).
//
// The viewport encoder here takes the floats of the interface as bit patterns and computes with emulation::softfloat, so nothing in
// this file uses floating point and it builds for every kernel image.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Navi4x/AmdNavi4xGdState.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Utility/Optional.hpp"

namespace hardware::amd_navi4x::gd {

// Navi1x.md 11.4 for an NGG passthrough vertex shader without LDS: one primitive per input vertex, 256 of each per subgroup (the
// minimum ES vertex rule is GFX10's alone); the primitive group size and GE_CNTL fields as Navi4x.Registers.md lays them out.
inline constexpr uint32_t kNggMaxPrimitives = 256, kNggMaxVertices = 256, kPrimitiveGroupSize = 256;
inline constexpr uint32_t kVertexReuseDepth = 30;   // PA_CL_NGG_CNTL.VERTEX_REUSE_DEPTH (status file, H7c-3 facts)
inline constexpr uint32_t kMaxParameters = 32;      // attribute-ring parameters (and SPI_PS_INPUT_CNTL_0..31)
inline constexpr uint32_t kParamDefault = 0x20;     // SPI_PS_INPUT_CNTL.OFFSET bit 5: the input reads DEFAULT_VAL, not a parameter
inline constexpr uint32_t kVsUserSgprs = 8;         // GS user data 0..7 = s8..s15: constants, descriptor table, attribute-ring V#
inline constexpr uint32_t kPsUserSgprs = 4;         // PS user data 0..3 = s0..s3: constants, descriptor table

enum class StageStatus : uint8_t {
  kOk,
  kWrongAbi,        // not the NGG ABI of the unit's compiler, not wave32, or the vertex code does not send GS_ALLOC_REQ
  kWrongStage,      // a fragment program given as the vertex stage or the other way round
  kTooMany,         // more parameters, inputs or colour targets than the stage takes
  kFormat,          // an export format the device's targets cannot take (one FP16_ABGR colour, a 32_R depth)
  kProgram,         // build_program_registers refused the program (registers, address)
  kNoMemory,        // the register list ran out of memory
};

// The vertex stage (GS hardware stage, NGG passthrough) at `code` (256-byte aligned, in the shader window whose high bits the preamble
// wrote to PGM_HI_ES): the program registers, the stage enable, the export formats and the subgroup sizing.
[[nodiscard]] StageStatus vertex_stage_registers(const amd_isa::IsaTarget& target, uint64_t code, const gpu::ShaderMetadata& vs, uint32_t cu_mask,
                                                 RegList& out);
// The pixel stage at `code`: the program registers, SPI_PS_INPUT_ENA/ADDR, SPI_PS_IN_CONTROL, the barycentric control, the Z and colour
// export formats with CB_SHADER_MASK, and DB_SHADER_CONTROL (written after raster_registers' value, which it replaces).
[[nodiscard]] StageStatus pixel_stage_registers(const amd_isa::IsaTarget& target, uint64_t code, const gpu::ShaderMetadata& ps, uint32_t cu_mask,
                                                RegList& out);
// The link between the stages: SPI_SHADER_GS_OUT_CONFIG_PS (the vertex stage's parameter count and the pixel stage's interpolants) and
// SPI_PS_INPUT_CNTL_n for each interpolated input n, pointing at the parameter of the vertex output of the same semantic and index (or at
// DEFAULT_VAL 0 when the vertex shader writes none), flat where the input is.
[[nodiscard]] StageStatus link_registers(const gpu::ShaderMetadata& vs, const gpu::ShaderMetadata& ps, RegList& out);
// The parameter count the vertex code stores to the attribute ring (the record stride is 16 bytes per parameter).
uint32_t vertex_parameters(const gpu::ShaderMetadata& vs);

// Points and lines of one pixel (Navi1x.md 11.14: sizes as half sizes in 12.4 fixed point; PA_SC_LINE_CNTL with Direct3D's diamond test).
inline constexpr uint32_t kOnePixelHalf12_4 = 8;
void point_line_registers(RegList& out);

// A viewport as the float bit patterns of graphics::Viewport (x, y, width, height, min and max depth). The scale and offset are
// width / 2 and x + width / 2 (and the same in y), ZSCALE max - min and ZOFFSET min (Direct3D's 0..1 clip depth), PA_SC_VPORT_ZMIN/ZMAX
// the smaller and the larger depth; computed in single precision with round to nearest even, as the CPU would.
struct ViewportBits {
  uint32_t x = 0, y = 0, width = 0, height = 0;
  uint32_t min_depth = 0, max_depth = 0x3F800000u;
};
// The six PA_CL_VPORT words and the two depth clamps; empty when a value is not finite, a coordinate or size is beyond +-32768 or a
// depth is outside 0..1.
struct ViewportWords {
  uint32_t vport[6] = {};   // XSCALE, XOFFSET, YSCALE, YOFFSET, ZSCALE, ZOFFSET
  uint32_t zmin = 0, zmax = 0;
};
[[nodiscard]] Optional<ViewportWords> viewport_words(const ViewportBits& v);
// The registers of viewport_registers with the scissor rectangle, then the viewport words above in place of its integer viewport.
[[nodiscard]] bool viewport_float_registers(const ViewportBits& v, const Rect& scissor, RegList& out);

}  // namespace hardware::amd_navi4x::gd
