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

// The fragment shader of the R500 group (docs/Hardware/AMD/R300.md 11.11): six-word ALU, output, texture and flow-control
// instructions, inline constants, the structured flow-control constructs (IF / ELSE / ENDIF, LOOP / BREAK / CONTINUE / END LOOP) with
// their jump addresses, branch-counter operations and pop counts, full flow-control mode, the texture semaphore (acquire on texture
// instructions, wait on the first consumer and on the last instruction), the no-op before a derivative, the closing output
// instruction, the control registers and the upload of code and IEEE constants through GA_US_VECTOR_INDEX / GA_US_VECTOR_DATA.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Fragment.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

namespace r500_us_reg {
inline constexpr uint32_t kConfig = 0x4600, kPixsize = 0x4604, kFcBoolConst = 0x4620, kFcCtrl = 0x4624, kCodeAddr = 0x4630;
inline constexpr uint32_t kCodeRange = 0x4634, kCodeOffset = 0x4638, kFcIntConst0 = 0x4C00, kVectorIndex = 0x4250;
inline constexpr uint32_t kVectorData = 0x4254, kWFmt = 0x46B4, kFgDepthSrc = 0x4BD8;
}  // namespace r500_us_reg

enum class R5Type : uint8_t { Alu = 0, Output = 1, FlowControl = 2, Texture = 3 };

// Inline constant: `(1 + m/8) x 2^(e - 7)`, e 0-15, m 0-7, positive. False for a value that has no encoding (zero included);
// `*negative` set for a negative value whose magnitude is encodable (the source takes the negate modifier).
[[nodiscard]] bool r500_inline_constant(uint32_t ieee, uint8_t* bits, bool* negative);

// A source of words 1 and 2.
struct R5Source {
  enum class Kind : uint8_t { Unused, Temporary, Constant, Inline };
  Kind kind = Kind::Unused;
  uint8_t index = 0;            // temporary 0-127, constant 0-255, inline constant: the 7-bit value
  bool relative = false;
};
R5Source r5_temp(uint8_t index);
R5Source r5_const(uint8_t index);
R5Source r5_inline(uint8_t bits);

// Argument component selects: R, G, B, A of the source, 0.0, 0.5, 1.0.
enum class R5Swizzle : uint8_t { R = 0, G = 1, B = 2, A = 3, Zero = 4, Half = 5, One = 6 };
struct R5RgbArg {
  uint8_t source = 0;           // 0-2 = src0-src2, 3 = srcp
  R5Swizzle swizzle[3] = {R5Swizzle::R, R5Swizzle::G, R5Swizzle::B};
  UsArgMod mod = UsArgMod::None;
};
struct R5AlphaArg {
  uint8_t source = 0;
  R5Swizzle swizzle = R5Swizzle::A;
  UsArgMod mod = UsArgMod::None;
};

enum class R5RgbOp : uint8_t { Mad = 0, Dp3 = 1, Dp4 = 2, D2a = 3, Min = 4, Max = 5, Cnd = 7, Cmp = 8, Frc = 9, Sop = 10, Mdh = 11, Mdv = 12 };
enum class R5AlphaOp : uint8_t {
  Mad = 0, Dp = 1, Min = 2, Max = 3, Cnd = 5, Cmp = 6, Frc = 7, Ex2 = 8, Ln2 = 9, Rcp = 10, Rsq = 11, Sin = 12, Cos = 13, Mdh = 14, Mdv = 15,
};
// ALU-result comparison of word 0 bits 24:23.
enum class R5AluResultOp : uint8_t { Equal = 0, Less = 1, GreaterEqual = 2, NotEqual = 3 };

// Word 0 fields shared by every type (the type itself comes from the instruction).
struct R5Common {
  bool tex_wait = false;        // bit 2: wait for the texture semaphore
  uint8_t rgb_predicate = 0;    // 0 none, 1 RGBA, 2 RRRR, 3 GGGG, 4 BBBB, 5 AAAA
  bool rgb_predicate_invert = false;
  bool write_inactive = false;
  bool nop = false;             // bit 9
  bool alu_wait = false;        // bit 10
  uint8_t rgb_write = 0;        // temporary R, G, B (texture: R, G, B of the destination)
  bool alpha_write = false;     // temporary alpha (texture: A)
  uint8_t rgb_output = 0;
  bool alpha_output = false;
  bool rgb_clamp = false, alpha_clamp = false;
  bool alu_result_alpha = false;// bit 21: the ALU result comes from the alpha result
  bool alpha_predicate_invert = false;
  R5AluResultOp alu_result_op = R5AluResultOp::Equal;
  uint8_t alpha_predicate = 0;
  uint8_t status_write = 0;     // bits 31:28
};

struct R5Alu {
  R5Source rgb_src[3], alpha_src[3];
  UsPresub rgb_presub = UsPresub::OneMinus2Src0, alpha_presub = UsPresub::OneMinus2Src0;
  R5RgbArg rgb_arg[3];          // A, B, C
  R5AlphaArg alpha_arg[3];
  R5RgbOp rgb_op = R5RgbOp::Mad;
  R5AlphaOp alpha_op = R5AlphaOp::Mad;
  uint8_t rgb_dest = 0, alpha_dest = 0;
  bool rgb_dest_relative = false, alpha_dest_relative = false;
  UsOmod rgb_omod = UsOmod::None, alpha_omod = UsOmod::None;
  uint8_t rgb_target = 0, alpha_target = 0;
  bool alpha_depth = false;     // word 4 bit 31
  bool write_alu_result = false;// word 3 bit 31 (the condition of a following IF)
};

enum class R5TexOp : uint8_t { Nop = 0, Sample = 1, Kill = 2, Projective = 3, LodBias = 4, Lod = 5, Derivatives = 6 };
struct R5Tex {
  uint8_t unit = 0;
  R5TexOp op = R5TexOp::Sample;
  bool acquire_semaphore = true;
  bool ignore_uncovered = false;
  bool unnormalized = false;
  uint8_t source = 0;           // temporary 0-127
  bool source_relative = false;
  uint8_t source_swizzle[4] = {0, 1, 2, 3};   // component of the source supplying S, T, R, Q
  uint8_t dest = 0;
  bool dest_relative = false;
  uint8_t dest_swizzle[4] = {0, 1, 2, 3};     // sampled component written to R, G, B, A
  uint8_t dx = 0, dy = 0;       // derivative registers (operation 6)
  uint8_t dx_swizzle[4] = {0, 1, 2, 3}, dy_swizzle[4] = {0, 1, 2, 3};
};

// The flow-control constructs of 11.11; the builder fills in the words.
enum class R5Flow : uint8_t { If, Else, EndIf, Loop, Break, Continue, EndLoop };

struct R5Instruction {
  R5Type type = R5Type::Alu;    // Alu or Output for ALU instructions
  R5Common common;
  R5Alu alu;
  R5Tex tex;
  R5Flow flow = R5Flow::If;     // FlowControl: which construct
};

// Words of one instruction. Flow-control words are fixed up by the program builder; here they take the operation fields of
// `flow` with jump address 0 (encode_r5_flow below writes them).
[[nodiscard]] FragmentStatus encode_r5_instruction(const R5Instruction& instruction, uint32_t out[6]);

// Explicit flow-control word: the fields of word 2 and word 3.
struct R5FlowWords {
  uint8_t op = 0;               // 0 jump, 1 loop, 2 end loop, 3 repeat, 4 end repeat, 5 break loop, 6 break repeat, 7 continue
  bool else_jump = false, jump_any = false;
  uint8_t address_stack = 0;    // 0 none, 1 pop, 2 push
  uint8_t jump_function = 0;
  uint8_t pop_count = 0;        // 5 bits
  uint8_t counter_stay = 0, counter_jump = 0;   // 0 none, 1 decrement, 2 increment
  bool ignore_uncovered = false;
  uint8_t bool_const = 0, int_const = 0;        // 8 / 5 bits
  uint16_t jump_address = 0;                    // 9 bits
  bool global_jump = false;
};
[[nodiscard]] FragmentStatus encode_r5_flow(const R5Common& common, const R5FlowWords& flow, uint32_t out[6]);

struct R5ProgramDesc {
  ArrayView<const R5Instruction> instructions;
  bool legacy_zero_rule = false;   // US_CONFIG bit 1 (0 x anything = 0)
  bool auto_semaphores = true;     // acquire on texture instructions, wait on the first consumer and the last instruction
};

struct R5Program {
  explicit R5Program(allocators::IAllocator& allocator) : allocator(allocator), code(allocator) {}
  allocators::IAllocator& allocator;   // scratch lists of the builder
  List<uint32_t> code;             // 6 words per instruction
  uint32_t instruction_count = 0;
  uint32_t config = 0, pixsize = 0, fc_ctrl = 0, code_addr = 0, code_range = 0;
  bool uses_loops = false;
  uint32_t branch_depth = 0;       // deepest IF nesting
  uint32_t w_fmt = 0, fg_depth_src = 0;
  bool writes_depth = false, kills = false;
};

// Builds the program: resolves the constructs (matching IF/ELSE/ENDIF and LOOP/END LOOP, BREAK/CONTINUE inside a loop, an IF after an
// ALU instruction that writes the ALU result), sets the semaphores, the no-op before derivatives, appends the closing output
// instruction when needed, picks full flow-control mode (loops, or IF nesting of 4 or more; at most 32 deep), and computes the
// control registers.
[[nodiscard]] FragmentStatus build_r5_program(const AmdR300Chip& chip, const R5ProgramDesc& desc, R5Program* out);
// The upload sequence of 11.11 (with integer constant 0 = 255 when the program loops) and the depth source registers.
void append_r5_program(AmdR300CommandWriter& writer, const R5Program& program);
// Constants from `first` (0-255), four IEEE floats each (R, G, B, A); `clamp` sets the clamp bit of the index register.
[[nodiscard]] FragmentStatus append_r5_constants(AmdR300CommandWriter& writer, uint32_t first, ArrayView<const uint32_t> values,
                                                 bool clamp = false);

}  // namespace hardware::amd_r300
