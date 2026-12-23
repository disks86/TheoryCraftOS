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

// The Gen3 fragment program compiler (docs/Hardware/Intel/Gen3.md 11.10, 18.16): TGSI fragment shaders (the parsed form of
// AMD/Gcn/TgsiParse.hpp) into the program of IntelGen3Program.hpp, and the gpu::IShaderBackend over it (DriverArchitecture.md 4.4).
// Gen3 has no vertex shader hardware (11.7: vertices are transformed on the CPU), so the backend compiles fragment programs only.
//
// One compile:
//   1. Selection. Every TGSI instruction becomes machine instructions on virtual registers, with the lowering recipes of 11.10: ABS as
//      MAX x, -x (also for the |x| source modifier), CEIL as FLR of -x negated, DP2 as DP3 with Z selected as 0, LRP as two MADs, POW as
//      LOG, MUL, EXP, the comparisons from SGE and SLT (SEQ as SGE(x, y) * SGE(y, x), SNE as SLT(x, y) + SLT(y, x), SGT and SLE with the
//      operands swapped), SSG as SLT(0, x) - SLT(x, 0), TGSI's CMP (src0 < 0) as the hardware CMP with the last two operands swapped,
//      KILL as TEXKILL on a register of negated ones, KILL_IF as TEXKILL on the test values. Operations the section has no recipe for are
//      built from documented opcodes only: DIV as RCP per channel and MUL, SQRT as RCP of RSQ, ROUND as FLR(x + 0.5), XPD as MUL and MAD
//      with W = 1, SIN and COS as a range reduction on FRC to [-pi/2, pi/2] and an odd polynomial of degree 9 (error below 4e-6 before
//      the ALU's own rounding). The literals 0, 1 and -1 are channel selects 4 and 5 (with negation), every other literal goes into a
//      constant register, packed with others into the same register where an instruction needs several.
//   2. IF / ELSE / ENDIF by if-conversion (Gen3 has no flow control): every write inside a branch is computed into a scratch register and
//      merged with CMP under the branch's mask, a KILL inside a branch kills only where the branch is taken.
//   3. Register allocation: live intervals over the straight-line program, linear scan onto the 16 R temporaries, and onto the 3 U
//      temporaries for the values whose interval contains no texture instruction (U registers lose their contents at a phase boundary).
//      A texture coordinate that is swizzled, negated, a constant or computed is always copied into an R temporary.
//   4. Assembly through FragmentProgramBuilder, which checks every rule of 11.10 again (limits, one CONST per instruction, declarations,
//      phases). Above the limits: ShaderError::TooLarge.
//
// Inputs (11.10 "Input mapping"): GENERIC, POSITION (the window position) and FACE inputs take T0 to T7 in the order of their TGSI index
// (only those the program reads); COLOR[0] is T8 (declared XYZW), COLOR[1] T9 (XYZ, W read as 1), FOG the W channel of T10 (TGSI's
// fog vector is (f, 0, 0, 1)), FACE is declared X (Y and Z read as 0, W as 1). Outputs: COLOR[0] to OC; a depth output (POSITION) is
// computed into a temporary and moved with Z replicated into OD, whose W channel the hardware reads; the optional output swizzle MOV of
// 11.10 for RGBA-ordered, luminance and alpha targets ends the program.
//
// Refused with ShaderError::Unsupported and a message: integer and bit operations and UIF (the ALU computes only in floating point), TXL
// (the sampler takes a LOD bias, not a level), array texture targets, more than one colour output or colour target, the inputs
// INSTANCEID, VERTEXID and PSIZE. Reentrant: all state lives in memory from the caller's allocator.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/Gcn/TgsiParse.hpp"
#include "Hardware/GraphicsProcessingUnit/Common/ShaderBackend.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Program.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_gen3 {

// The extra MOV OC, OC of 11.10 for render targets whose channel order is not the native one.
enum class OutputSwizzle : uint8_t {
  None,        // ARGB-ordered targets (the native order)
  Rgba,        // RGBA and RGBX targets: Z, Y, X, W
  Luminance,   // 8-bit luminance and intensity targets: X, X, X, W
  Alpha,       // 8-bit alpha targets: W, W, W, W
};

struct FragmentCompileOptions {
  OutputSwizzle swizzle = OutputSwizzle::None;
};

// Where one channel of a constant register comes from.
struct ConstantSource {
  enum class Kind : uint8_t { Unused, Literal, Uniform };
  Kind kind = Kind::Unused;
  uint8_t component = 0;   // Uniform: the channel of CONST[index]
  uint16_t index = 0;      // Uniform: the TGSI constant row
  uint32_t bits = 0;       // Literal: the IEEE-754 single
};

inline constexpr uint8_t kNoTRegister = 0xFF;

struct FragmentInput {
  gcn::TgsiSemantic semantic = gcn::TgsiSemantic::None;
  uint8_t semantic_index = 0;
  bool flat = false;
  uint8_t t = kNoTRegister;   // T register the input arrives in (0 to 7 a coordinate set, 8 diffuse, 9 specular, 10 fog in W); none when unread
  uint8_t mask = 0;           // declared channel mask of that T register
};

struct CompiledFragment {
  FragmentProgram program;                          // literals in place; uniform channels 0 until fill_fragment_constants()
  ConstantSource constants[kConstantRegisters][4];  // what each channel of the registers in program.constant_mask holds
  uint32_t uniform_rows = 0;                        // TGSI constant rows read (the highest + 1)
  FragmentInput inputs[gcn::TgsiShader::kMaxInputs];
  uint32_t input_count = 0;
  uint16_t samplers_used = 0;                       // bit s: SAMP[s] is sampled (S register s, the map and sampler of unit s)
  SamplerType sampler_type[16] = {};
  uint8_t texcoord_sets = 0;                        // bit t: T register t (0 to 7) is read, the vertex must carry coordinate set t
  bool diffuse = false, specular = false, fog = false;   // T8, T9, T10 read
  bool writes_color = false, writes_depth = false, discards = false;
};

// Compiles a fragment shader. On ShaderError::None `out` is complete; else `*message` (a static text) and `*line` (the TGSI line, 0 for
// none) say why and `out` is unspecified.
[[nodiscard]] gpu::ShaderError compile_fragment(allocators::IAllocator& allocator, const gcn::TgsiShader& shader, const FragmentCompileOptions& options,
                                                CompiledFragment* out, const char** message, uint32_t* line);

// Copies the uniform channels of `compiled` from `rows` (the TGSI constant block, four 32-bit words per row) into `program`'s constants.
// BadArgument when a row the program reads is not in `rows` (nothing changed then).
[[nodiscard]] Status fill_fragment_constants(const CompiledFragment& compiled, ArrayView<const uint32_t> rows, FragmentProgram* program);

// The words of gpu::ShaderMetadata::target this backend fills.
namespace shader_target {
inline constexpr uint32_t kInstructions = 0;     // k: the program's instructions, declarations included (code is 3k dwords, no header)
inline constexpr uint32_t kConstantMask = 1;     // the constant registers present (ShaderBinary::uniforms holds 4 entries for each, in order)
inline constexpr uint32_t kPhases = 2;           // phases of texture indirection (1 to 4)
inline constexpr uint32_t kArithmetic = 3;       // arithmetic instructions
inline constexpr uint32_t kTexture = 4;          // texture instructions
inline constexpr uint32_t kDeclarations = 5;
inline constexpr uint32_t kTMasksLow = 6;        // declared channel masks of T0 to T7, 4 bits each (bits 4t+3:4t)
inline constexpr uint32_t kTMasksHigh = 7;       // of T8, T9, T10 (bits 3:0, 7:4, 11:8)
inline constexpr uint32_t kSamplerTypes = 8;     // SamplerType of S0 to S15, 2 bits each
}  // namespace shader_target

class IntelGen3ShaderBackend final : public gpu::IShaderBackend {
 public:
  explicit IntelGen3ShaderBackend(allocators::IAllocator& allocator) : allocator_(allocator) {}
  const char* name() const override { return "Intel Gen3 fragment program"; }
  bool supports(gpu::ShaderBackendStage stage) const override { return stage == gpu::ShaderBackendStage::Fragment; }
  // ShaderBinary::code is the program's instruction words (declarations first) without the 0x7d05 header; ShaderLink::location of an
  // input is its T register; ShaderOptions::color_targets above 1 is Unsupported (one colour buffer).
  [[nodiscard]] gpu::ShaderError compile(const gpu::ShaderSource& source, const gpu::ShaderOptions& options, gpu::ShaderBinary& out) const override;

 private:
  allocators::IAllocator& allocator_;
};

}  // namespace hardware::intel_gen3
