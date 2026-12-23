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

// The fragment-shader compiler of Mali Utgard (docs/Hardware/Arm/MaliUtgard.md 11.4): TGSI (gcn::TgsiShader, the dialect of AMD/Gcn/TgsiParse.hpp) to
// PP instructions (MaliUtgardPpIsa.hpp), and the gpu::IShaderBackend over it (DriverArchitecture.md 4.4).
//
// How a program is built. Every TGSI instruction becomes one or a few PP instructions in program order; TEMP registers, the outputs and the
// compiler's own temporaries are virtual vec4 registers, allocated after the whole program is generated onto $0-$5 (the registers Mesa uses; $6-$11
// are an open gap of the document, section 19) by their live range in program order (TGSI here has no loops, so a range in program order covers
// every path). When six registers do not suffice, the virtual register live there with the longest range is spilled everywhere: it gets a vec4
// slot of the fragment stack, a load (uniform field, source 3, then a move out of register 15) before every instruction that names it and a store
// (temporary-write field) after every one that writes it, each in an instruction of its own; up to 64 slots (pp_target::kStackSlots, which the
// device turns into the frame's STACK words). Operands are registers, the two embedded float16 constants of an instruction (12, 13: TGSI immediates), the instruction's uniform load
// (15: CONST rows, float16, one row per instruction) and the texture result (14). Pipeline results (^vmul, ^fmul, ^uniform, ^texture, the
// coordinate register) are used only inside the instruction that produces them, as Mesa does. A program ends with one instruction that holds the
// colour output in its register (and moves the depth output into its register's x), with `stop` set.
//
// Inputs: GENERIC, COLOR and FOG inputs are varyings, given compact locations in declaration order (ShaderLink::location: vec4 varying slot n,
// read with a vec4 load at index n; the device stores every varying as vec4 fp32, RSW varying type 0, 16 bytes apart); POSITION is gl_FragCoord
// (with w turned into 1/w, which the PP does not do: Mesa's nir_lower_fragcoord_wtrans); FACE is +1/-1 from gl_FrontFacing (1.0/0.0).
// Outputs: COLOR[0] (and COLOR[1] for dual-source blending) and POSITION.z (gl_FragDepth). What the PP cannot express is refused with
// ShaderError::Unsupported and a message: integer and mask operations (the PP has float arithmetic only), flat interpolation, array textures, more
// than one colour target, other semantics.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"

namespace hardware::mali_utgard {

// ShaderMetadata::target words of a fragment program.
namespace pp_target {
inline constexpr uint32_t kFirstInstructionWords = 0;   // RSW word 9 bits 4:0
inline constexpr uint32_t kColorRegister = 1;           // RSW word 8 bits 31:16 (the same register in all four fields)
inline constexpr uint32_t kColor1Register = 2;          // RSW word 13 bits 31:28 (dual-source blending), or kNoRegister
inline constexpr uint32_t kDepthRegister = 3;           // RSW word 3 bits 9:6 with bits 0 and 11 (the depth in its x), or kNoRegister
inline constexpr uint32_t kVaryingCount = 4;            // vec4 fp32 varyings the program reads: locations 0 .. n-1
inline constexpr uint32_t kInstructionCount = 5;
// Fragment-stack slots (vec4) the spills use: frame word 13 = slots << 16 | slots (stack size and initial stack pointer), and PP i's stack at
// base + i x slots x 0x400 (11.7, pp_stack_address). 0: no stack.
inline constexpr uint32_t kStackSlots = 6;
inline constexpr uint32_t kNoRegister = 0xFF;
}  // namespace pp_target

// The registers the allocator uses ($0-$5).
inline constexpr uint32_t kPpCompilerRegisters = 6;

// The float16 bits of a float32 bit pattern, rounded to nearest even (overflow to infinity, NaN kept quiet, subnormals kept).
uint16_t float32_to_float16(uint32_t bits);

// Compiles a parsed fragment program. `out.code` gets the PP instructions (little-endian words), `out.metadata` the linkage and the target words.
[[nodiscard]] gpu::ShaderError compile_pp_tgsi(allocators::IAllocator& allocator, const gcn::TgsiShader& program, const gpu::ShaderOptions& options,
                                               gpu::ShaderBinary& out);

// The backend of the unit: vertex programs through the GP compiler (MaliUtgardGpCompiler.hpp), fragment programs through the PP compiler.
class MaliUtgardShaderBackend final : public gpu::IShaderBackend {
 public:
  explicit MaliUtgardShaderBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}
  const char* name() const override { return "Mali Utgard GP and PP"; }
  bool supports(gpu::ShaderBackendStage stage) const override {
    return stage == gpu::ShaderBackendStage::Fragment || stage == gpu::ShaderBackendStage::Vertex;
  }
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace hardware::mali_utgard
