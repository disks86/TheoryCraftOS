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

// The shader compiler for SM 7.0 and later (Volta to Blackwell) behind the common IShaderBackend interface (docs/Hardware/DriverArchitecture.md
// 4.4, docs/Hardware/Nvidia/ShaderIsa.md 6.5, 6.6, 7, 11): TGSI lowered to the scalar IR (NvIsaIr.hpp), made encodable for the 128-bit
// format, registers allocated within the 253 GPRs and 7 predicates, encoded (NvIsaSm70Encoder.hpp), scheduled (NvIsaScheduler.hpp), control
// fields and branch offsets written, and the program header (NvIsaProgramHeader.hpp) put in front.
//
// What the code does and what the family unit programs around it:
//   - ShaderBinary::code is the SPH (0x50 bytes, version 3, before SM 7.3; 0x80 bytes, version 4, from SM 7.3) followed by the 16-byte
//     instructions; place it with place_program (NvIsaPlacement.hpp): the first instruction 0x80-aligned (Volta: the header 0x30 bytes into
//     a 0x80 block), ShaderMetadata::code_alignment is the header's alignment.
//   - Vertex attribute i is read at a[0x80 + 16 i] (generic i, the vertex fetch's destination); VERTEXID and INSTANCEID at 0x2fc / 0x2f8.
//     Outputs and pixel inputs use the a[] addresses of tgsi_attribute_address (11.2); ShaderLink::location is the address of component x.
//   - Pixel inputs: the SPH maps ordinary inputs PERSPECTIVE, flat ones CONSTANT, the position SCREEN_LINEAR. SM 7.x IPA has no
//     perspective mode (11.4), so a perspective input is IPA.PASS times w = 1 / IPA.PASS(a[0x7c]), as codegen and NAK do. Outputs leave in R0 up as 11.3 assigns them.
//   - CONST[i].c is c[kTgsiConstantBuffer][16 i + 4 c]; the texture of SAMP[i] is the bindless handle in c[kTgsiTextureHandleBuffer][4 i]
//     (the texture header index in bits 19:0, the sampler index in 31:20, as NVK combines them). From SM 7.3 the handle is loaded through the
//     uniform datapath (ULDC into a uniform register, then MOV), before as a constant-buffer operand.
//   - IF / ELSE / ENDIF are BSSY / predicated BRA / BSYNC on the convergence barrier of the nesting depth (B0-B15).
//   - ShaderMetadata::target words 0-20 are the ShaderInfo of NvIsaShaderInfo.hpp (unpack_shader_info), 21 on the words below.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaIr.hpp"

namespace hardware::nv_isa {

namespace target {
inline constexpr uint32_t kConstantBuffer = 21;        // the constant buffer of TGSI's CONST (kTgsiConstantBuffer)
inline constexpr uint32_t kTextureHandleBuffer = 22;   // the constant buffer of the texture handles (kTgsiTextureHandleBuffer)
inline constexpr uint32_t kInstructions = 23;          // instructions in the code, scheduling NOPs included
inline constexpr uint32_t kPixelOutputRegisters = 24;  // pixel: R0 .. n - 1 hold outputs at EXIT (11.3)
inline constexpr uint32_t kColorOutputMasks = 25;      // pixel: 4 bits (R, G, B, A) per colour target, the SPH OMAP
inline constexpr uint32_t kBackendWords = 26;
static_assert(kBackendWords <= 32, "gpu::ShaderMetadata::kTargetWords is 32");
}  // namespace target

// The IR as the SM 7.0 encodings take it (the first pass of compile, exposed for tests): source 0 of every ALU form a register, at most one
// of sources 1 and 2 an immediate or constant, immediates without modifiers, a modifier-only move as FADD x, -0, MUFU.SIN / COS given the
// angle in turns (x / 2 pi), perspective inputs as the pass-mode IPA times w (the reciprocal of the interpolated a[0x7c], loaded once),
// and texture lookups packed: Tex.sub = kSm70TexPacked, source 0 a vector of (the array layer as an unsigned
// integer, rounded to nearest) and the coordinates, source 1 a vector of the handle (a Mov with sub kSm70MovTextureHandle from
// c[kTgsiTextureHandleBuffer][4 sampler]) and the bias or level; tex_lod bit 7 when an implicit-lod lookup of a vertex program reads level 0.
inline constexpr uint8_t kSm70MovTextureHandle = 1;
inline constexpr uint8_t kSm70TexPacked = 1;
inline constexpr uint8_t kSm70TexLodZero = 0x80;
[[nodiscard]] bool legalize_sm70(bool vertex, const IrProgram& in, IrProgram& out);

class NvIsaSm70Backend final : public gpu::IShaderBackend {
 public:
  // `generation` must use the SM 7.0 encoder (compile answers BadArgument otherwise).
  NvIsaSm70Backend(allocators::IAllocator& allocator, const Generation& generation) : allocator_(allocator), generation_(generation) {}

  // "NVIDIA SM 7.0 (Volta)" ... "NVIDIA SM 12.0 (Blackwell B)".
  const char* name() const override;
  // Vertex and fragment programs: the parsed TGSI has no other stages (DriverArchitecture.md 4.4).
  bool supports(gpu::ShaderBackendStage stage) const override;
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
  Generation generation_;
};

}  // namespace hardware::nv_isa
