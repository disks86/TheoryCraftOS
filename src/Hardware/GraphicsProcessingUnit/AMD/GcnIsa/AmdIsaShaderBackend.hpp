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

// The unit's shader compiler interface (docs/Hardware/DriverArchitecture.md 4.4, Common/ShaderBackend.hpp): one AmdIsaShaderBackend per
// target. Vertex and fragment programs (the stages of the parsed TGSI form) are compiled for GFX6 to GFX12:
//   - on the x86-64 kernel, GFX8 and GFX11/GFX11.5 go through the two compilers that were in the tree before the unit (gcn::compile_tgsi,
//     the GFX8 VS/PS compiler, and rdna3::compile_tgsi, the GFX11 NGG VS/PS compiler), unchanged, with their ABIs (AMD/Gcn/GcnCompiler.hpp,
//     AMD/Rdna3/Rdna3Compiler.hpp). Those handle TGSI immediates as floats, so the other images do not link them;
//   - every other served level, and GFX8/GFX11/GFX11.5 on the other images, go through the unit's own compiler (AmdIsaTgsiCompiler.hpp,
//     its ABIs described there), which uses no floating point and so builds for every architecture.
// GFX12.5 has no graphics stages and the document gives no GFX13 shader launch state: those targets, and the CDNA cores, support no stage.
// The facts a device-family unit needs to program the registers around the code are in ShaderMetadata and in the target words below.
// Every compiled program goes through the unit's decoder (validate_code) before it is returned, so code the level cannot run is refused
// here rather than on the GPU.
#pragma once

#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/GcnIsa/AmdIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::amd_isa {

// ---------------------------------------------------------------- ShaderMetadata::target words

inline constexpr uint32_t kTargetLevel = 0;          // the GfxLevel the code is for (its numeric value)
inline constexpr uint32_t kTargetAbi = 1;            // kAbi* below: which register ABI the code follows
inline constexpr uint32_t kTargetVgprs = 2;          // VGPRs used (also ShaderMetadata::vector_registers)
inline constexpr uint32_t kTargetSgprs = 3;          // SGPRs used (also ShaderMetadata::scalar_registers)
inline constexpr uint32_t kTargetUserSgprs = 4;      // RSRC2.USER_SGPR
inline constexpr uint32_t kTargetPsInputEna = 5;     // fragment: SPI_PS_INPUT_ENA (and SPI_PS_INPUT_ADDR)
inline constexpr uint32_t kTargetParamExports = 6;   // vertex: the parameters exported (GFX8) or stored to the attribute ring (GFX11)
inline constexpr uint32_t kTargetPsInputs = 7;       // fragment: the interpolated parameters read (SPI_PS_IN_CONTROL.NUM_INTERP)
inline constexpr uint32_t kTargetFlags = 8;          // kTargetFlag* below
inline constexpr uint32_t kTargetCodeDwords = 9;     // the program's length in dwords (before any upload padding)
inline constexpr uint32_t kTargetWaveSize = 10;      // 64 (the GFX8 and the legacy ABIs) or 32 (the NGG ABIs)
inline constexpr uint32_t kTargetColorFormat = 11;   // fragment: SPI_SHADER_COL_FORMAT (4 bits a target; the unit's compiler only)
inline constexpr uint32_t kTargetZFormat = 12;       // fragment: SPI_SHADER_Z_FORMAT (the unit's compiler only)
inline constexpr uint32_t kTargetVgprCompCnt = 13;   // vertex: the VGPR_COMP_CNT the program needs (the unit's compiler only)

inline constexpr uint32_t kAbiGcnGfx8 = 1;           // gcn::abi: user SGPRs s[0:1] constants, s[2:3] descriptor table; VS + PS
inline constexpr uint32_t kAbiRdna3Ngg = 2;          // rdna3::abi: NGG passthrough vertex shader (the GS stage) + PS, wave32
inline constexpr uint32_t kAbiTgsiLegacy = 3;        // the unit's compiler, GFX6-10.3: tgsi_abi::kLegacy*, legacy VS + PS, wave64
inline constexpr uint32_t kAbiTgsiNgg = 4;           // the unit's compiler, GFX11-12: tgsi_abi::kNgg*, NGG VS with an attribute ring + PS, wave32

inline constexpr uint32_t kTargetFlagKills = 1u << 0;            // fragment: may discard (also ShaderMetadata::discards)
inline constexpr uint32_t kTargetFlagColor0Broadcast = 1u << 1;  // fragment: COLOR[0] exported to every target (FS_COLOR0_WRITES_ALL_CBUFS)
inline constexpr uint32_t kTargetFlagGsAllocReq = 1u << 2;       // vertex: the program sends GS_ALLOC_REQ itself (the unit's NGG ABI)
inline constexpr uint32_t kTargetFlagWritesDepth = 1u << 3;      // fragment: exports MRTZ (also ShaderMetadata::writes_depth)

// The code goes at a 256-byte aligned address (PGM_LO holds address >> 8, 10.1).
inline constexpr uint32_t kShaderCodeAlignment = 256;

// Which compiler serves the target: on x86-64 the GFX8 one for GFX8 and the GFX11 one for GFX11 and GFX11.5; the unit's own for the other
// levels from GFX6 to GFX12 (and for those three on the other images); none for GFX12.5, GFX13 and CDNA.
enum class AmdIsaCompiler : uint8_t { None, Gcn, Rdna3, Unit };
AmdIsaCompiler compiler_for(const IsaTarget& target);

class AmdIsaShaderBackend final : public gpu::IShaderBackend {
 public:
  AmdIsaShaderBackend(allocators::IAllocator& allocator, const IsaTarget& target) : allocator_(allocator), target_(target) {}

  // "AMD GCN1 (GFX6)" .. "AMD RDNA4 (GFX12)", or "AMD GFXn (no compiler)" for the targets no compiler serves.
  const char* name() const override;
  // Vertex and fragment where a compiler serves the target (the parsed TGSI form has no other stages); nothing otherwise.
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options,
                                         gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  IsaTarget target_;
};

}  // namespace hardware::amd_isa
