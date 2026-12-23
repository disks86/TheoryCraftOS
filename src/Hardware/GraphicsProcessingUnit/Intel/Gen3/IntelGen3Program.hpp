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

// The Gen3 fragment program (docs/Hardware/Intel/Gen3.md 11.10, 18.13): the register file, the arithmetic, texture and declaration
// encodings, the constant and program packets, and every restriction of the section checked when the program is assembled: the limits
// (64 arithmetic, 32 texture instructions, 27 declarations, 4 phases), one distinct CONST register per instruction, each T and S
// register declared exactly once with an allowed channel mask, the phase accounting of texture indirections, U temporaries not read
// across a phase boundary, texture coordinates that are plain registers (no CONST), register numbers within their files (OC and OD:
// 0 only), constants set before they are read.
//
// The builder keeps the first error with a message; finish() reports it. A program that assembled is valid for the hardware.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/Gen3/IntelGen3Memory.hpp"
#include "Hardware/GraphicsProcessingUnit/Intel/MemoryAndSubmission/IntelMemCommands.hpp"

namespace hardware::intel_gen3 {

enum class RegType : uint8_t { R = 0, T = 1, Const = 2, S = 3, OC = 4, OD = 5, U = 6 };
struct Reg {
  RegType type = RegType::R;
  uint8_t nr = 0;
};
// Input registers T0 to T10 (11.10): 0 to 7 texture coordinates, 8 diffuse, 9 specular, 10 fog and W.
inline constexpr uint8_t kTDiffuse = 8, kTSpecular = 9, kTFogW = 10;
inline constexpr uint32_t kRegisterCount[7] = {16, 11, 32, 16, 1, 1, 3};   // R T CONST S OC OD U

enum class Channel : uint8_t { X = 0, Y = 1, Z = 2, W = 3, Zero = 4, One = 5 };
// Channel masks: bit 0 X, 1 Y, 2 Z, 3 W.
inline constexpr uint8_t kMaskX = 1, kMaskY = 2, kMaskZ = 4, kMaskW = 8, kMaskXy = 3, kMaskXyz = 7, kMaskAll = 15;

struct Src {
  Reg reg;
  Channel swizzle[4] = {Channel::X, Channel::Y, Channel::Z, Channel::W};
  bool negate[4] = {false, false, false, false};
  bool used = false;   // an unused source is encoded as zero bits
};
Src src(Reg reg);
Src src(Reg reg, Channel x, Channel y, Channel z, Channel w);
Src negated(Src s);   // all four channels negated

enum class AluOp : uint8_t {
  Nop = 0, Add, Mov, Mul, Mad, Dp2Add, Dp3, Dp4, Frc, Rcp, Rsq, Exp, Log, Cmp, Min, Max, Flr, Mod, Trc, Sge, Slt
};
enum class TexOp : uint8_t { Texld = 0x15, Texldp = 0x16, Texldb = 0x17, Texkill = 0x18 };
enum class SamplerType : uint8_t { Tex2D = 0, Cube = 1, Volume = 2 };
uint32_t alu_source_count(AluOp op);

inline constexpr uint32_t kMaxAluInstructions = 64, kMaxTexInstructions = 32, kMaxDeclarations = 27, kMaxPhases = 4;
inline constexpr uint32_t kMaxProgramInstructions = kMaxAluInstructions + kMaxTexInstructions + kMaxDeclarations;
inline constexpr uint32_t kConstantRegisters = 32;

struct FragmentProgram {
  uint32_t words[3 * kMaxProgramInstructions] = {};   // declarations first, then code
  uint32_t instructions = 0;                          // k: declarations included
  uint32_t alu = 0, tex = 0, declarations = 0, phases = 0;
  uint32_t constant_mask = 0;
  uint32_t constants[kConstantRegisters][4] = {};     // IEEE bit patterns
  bool writes_depth = false;                          // OD written
};

class FragmentProgramBuilder {
 public:
  // T register `t` (0 to 10) with channel mask X, XY, XYZ, W or XYZW.
  bool declare_input(uint8_t t, uint8_t mask);
  bool declare_sampler(uint8_t s, SamplerType type);
  bool alu(AluOp op, Reg dst, uint8_t mask, bool saturate, const Src& s0 = {}, const Src& s1 = {}, const Src& s2 = {});
  // TEXLD, TEXLDP, TEXLDB (all four channels of `dst`) and TEXKILL (no destination, no sampler: both encoded 0).
  bool tex(TexOp op, Reg dst, uint8_t sampler, Reg coord);
  bool set_constant(uint8_t index, float x, float y, float z, float w);
  bool set_constant_bits(uint8_t index, const uint32_t bits[4]);   // the four IEEE-754 bit patterns
  // 11.10 outputs: the extra `MOV OC, OC` with a swizzle for RGBA-ordered (Z, Y, X, W), luminance/intensity (X, X, X, W) and alpha
  // (W, W, W, W) targets. OC is encoded with register number 0, the documented value (section 19 records Mesa's 8).
  bool output_swizzle(Channel x, Channel y, Channel z, Channel w);

  // Assembles the program. BadArgument with `*message` set on the first broken rule.
  [[nodiscard]] Status finish(FragmentProgram* out, const char** message) const;
  const char* error() const { return error_; }
  uint32_t phase() const { return phase_; }

 private:
  bool fail(const char* message);
  bool check_dest(Reg r, bool texture);
  bool check_source(const Src& s);
  bool read_ok(Reg r);
  void note_write(Reg r);
  bool push(uint32_t a, uint32_t b, uint32_t c);

  uint32_t decl_[3 * kMaxDeclarations] = {};
  uint32_t code_[3 * (kMaxAluInstructions + kMaxTexInstructions)] = {};
  uint32_t declarations_ = 0, alu_ = 0, tex_ = 0;
  uint16_t declared_t_ = 0, declared_s_ = 0, used_t_ = 0, used_s_ = 0;
  uint32_t used_const_ = 0, set_const_ = 0;
  uint32_t constants_[kConstantRegisters][4] = {};
  uint8_t r_phase_[16] = {};   // phase of the last write, 0 = never
  uint8_t u_phase_[3] = {};
  uint32_t phase_ = 1;
  bool writes_depth_ = false;
  const char* error_ = nullptr;
};

// Pixel shader constants (header 0x7d060000 | 4n, mask, four floats per register present). Nothing is emitted for a program without
// constants.
[[nodiscard]] Status emit_fragment_constants(intel_mem::IntelMemCommandWriter& w, const FragmentProgram& program);
// Pixel shader program (header 0x7d050000 | (3k - 1)).
[[nodiscard]] Status emit_fragment_program(intel_mem::IntelMemCommandWriter& w, const FragmentProgram& program);

}  // namespace hardware::intel_gen3
