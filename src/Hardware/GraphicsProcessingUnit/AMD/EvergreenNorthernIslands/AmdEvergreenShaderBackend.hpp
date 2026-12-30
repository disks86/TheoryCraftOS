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

// The TGSI compiler for Evergreen/BTC/Fusion (VLIW5) and Cayman/Aruba (VLIW4) behind gpu::IShaderBackend (DriverArchitecture.md 4.4),
// on the assembler of AmdEvergreenIsa.hpp (document 11.10). Vertex and fragment programs of the TGSI dialect are compiled; the parsed
// form has no geometry, tessellation or compute declarations, so those stages are not supported.
//
// The program's register layout (what the device programs around it):
//   vertex:   GPR 0 holds the vertex index in x and the instance index in w (R600R700.md 11.10, the convention the fetch shader uses);
//             IN[i] is fetched into GPR 1 + i from VS resource kVertexBufferResource + i (a vertex fetch with the format taken from
//             the buffer resource, USE_CONST_FIELDS); the system values VERTEXID and INSTANCEID are copied from GPR 0 instead.
//             OUT POSITION goes to position export 60, PSIZE to the misc vector (61, x), every other output to the next parameter
//             export (in declaration order; a dummy parameter when there is none, and (0, 0, 0, 1) when no position is written).
//   fragment: GPR 0 receives the perspective barycentrics (i in x, j in y); IN[i] lands in GPR 1 + i: interpolated with
//             INTERP_ZW / INTERP_XY from parameter n (n counting the non-position inputs in declaration order), flat inputs with
//             INTERP_LOAD_P0, POSITION written there by the SPI (POSITION_ADDR) with w turned into 1/w. COLOR[n] goes to pixel export n
//             (COLOR[0] to every target with FS_COLOR0_WRITES_ALL_CBUFS), POSITION.z to the depth export 61.
//   both:     CONST[n] is constant buffer 0 through the kcache; IMM values become literals; TEMP and OUT registers follow the inputs;
//             SAMP[n] is resource n and sampler n of the stage.
// The ShaderLink locations are parameter indices; a parameter's semantic id (SPI_VS_OUT_ID / SPI_PS_INPUT_CNTL.SEMANTIC) is
// semantic_id() of its TGSI semantic, the same on both sides.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::amd_evergreen {

// ShaderMetadata::target words.
namespace shader_target {
inline constexpr uint32_t kPgmResources = 0;       // SQ_PGM_RESOURCES_PS/VS: NUM_GPRS | STACK_SIZE << 8 | DX10_CLAMP
inline constexpr uint32_t kNumGprs = 1;
inline constexpr uint32_t kStackSize = 2;
inline constexpr uint32_t kParamCount = 3;         // vertex: parameters exported; fragment: parameters read (NUM_INTERP)
// Fragment.
inline constexpr uint32_t kSpiPsInControl0 = 4;    // NUM_INTERP, POSITION_ENA/ADDR, PERSP_GRADIENT_ENA
inline constexpr uint32_t kSpiPsInControl1 = 5;    // 0: front face is not supported
inline constexpr uint32_t kSpiBarycCntl = 6;       // PERSP_CENTER_ENA when anything is interpolated
inline constexpr uint32_t kDbShaderControl = 7;    // Z_EXPORT_ENABLE, KILL_ENABLE
inline constexpr uint32_t kCbShaderMask = 8;       // 4 bits per pixel export
inline constexpr uint32_t kSpiPsInputCntl0 = 16;   // 16 words: SPI_PS_INPUT_CNTL_n of parameter n (SEMANTIC, DEFAULT_VAL, FLAT_SHADE)
// Vertex.
inline constexpr uint32_t kSpiVsOutConfig = 4;     // VS_EXPORT_COUNT
inline constexpr uint32_t kPaClVsOutCntl = 5;      // USE_VTX_POINT_SIZE, VS_OUT_MISC_VEC_ENA when PSIZE is written
inline constexpr uint32_t kVertexFetches = 6;      // the number of vertex fetches
inline constexpr uint32_t kSpiVsOutId0 = 16;       // 10 words: SPI_VS_OUT_ID_0..9 (four 8-bit semantic ids each)
}  // namespace shader_target

// The first VS resource of the vertex buffers (the last 16 of the 160-slot VS block of 11.6; sampler views use resources 0..15).
inline constexpr uint32_t kVertexBufferResource = 144;

// The semantic id of a linked value: COLOR[i] 1 + i, FOG 3, GENERIC[i] 4 + i; 0 for anything that is not a parameter.
uint8_t semantic_id(gcn::TgsiSemantic semantic, uint32_t index);

class AmdEvergreenShaderBackend final : public gpu::IShaderBackend {
 public:
  AmdEvergreenShaderBackend(allocators::IAllocator& allocator, const AmdEvergreenChip& chip);
  const char* name() const override;
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                         gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  AmdEvergreenChip chip_;
};

}  // namespace hardware::amd_evergreen
