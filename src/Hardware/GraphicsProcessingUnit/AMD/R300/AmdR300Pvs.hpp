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

// The programmable vertex shader (PVS) of R300-R500 (docs/Hardware/AMD/R300.md 11.8): the four-word instruction encoding (vector, math
// and macro opcodes, destination and source words), the encoding rules (moves as "add" with zero sources, filler sources, the one
// input / one constant read port limit, the macro multiply-add for three temporaries, the operand order of the conditional mux and of
// power), the code and constant control registers, VAP_CNTL from the input, output and temporary counts, loops in the flow-control
// slots (R300/R400 and R500 register forms, nesting limits, the R500 loop count of 128), the padding of short programs to four no-ops,
// and the upload sequence of code, control, flow control, constants and user clip planes.
//
// The chips without a vertex engine (RS400, RS480, RS600, RS690, RS740: Capabilities::vertex_fpus == 0) have no PVS; the encoder
// refuses them (PvsStatus::NoVertexEngine) and their vertices go through VAP_TCL_BYPASS (AmdR300Vertex, 11.2).
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Commands.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R300/AmdR300Family.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::amd_r300 {

namespace pvs_reg {
inline constexpr uint32_t kVapCntl = 0x2080, kVectorIndex = 0x2200, kUploadData = 0x2208, kFlowAddrs0 = 0x2230;
inline constexpr uint32_t kStateFlush = 0x2284, kFlowLoopIndex0 = 0x2290, kCodeCntl0 = 0x22D0, kConstCntl = 0x22D4;
inline constexpr uint32_t kCodeCntl1 = 0x22D8, kFlowOpc = 0x22DC, kR500FlowAddrsLw0 = 0x2500, kR500FlowAddrsUw0 = 0x2504;
}  // namespace pvs_reg

enum class PvsStatus : uint8_t {
  Ok,
  NoVertexEngine,   // the chip has no PVS (RS4xx-RS7xx): use the TCL bypass
  BadInstruction,   // an opcode outside its table, a field outside its width, two inputs or two constants read by one instruction
  BadProgram,       // no instruction, too many, no position write, a count outside the VAP_CNTL rules
  BadLoop,          // more than 16 loops, a loop outside the program, nesting deeper than the chip allows, overlapping loops
  BadConstants,     // a constant range outside the 256 vectors, a clip plane outside the six
  NoMemory,
};
const char* pvs_status_name(PvsStatus status);

// Register type of a destination (opcode word bits 11:8).
enum class PvsDestType : uint8_t { Temporary = 0, Address = 1, Output = 2, OutputReplicateX = 3, AltTemporary = 4, Input = 5 };
// Register type of a source (source word bits 1:0).
enum class PvsSourceType : uint8_t { Temporary = 0, Input = 1, Constant = 2, AltTemporary = 3 };
// Source component select: X-W, or the constants 0.0 and 1.0.
enum class PvsSwizzle : uint8_t { X = 0, Y = 1, Z = 2, W = 3, Zero = 4, One = 5 };

// Vector opcodes (bits 6 and 7 clear).
enum class PvsVectorOp : uint8_t {
  Nop = 0, Dot4 = 1, Mul = 2, Add = 3, Mad = 4, Dst = 5, Frc = 6, Max = 7, Min = 8, Sge = 9, Slt = 10, Mad2 = 11, MulClamp = 12,
  FltToFix = 13, FltToFixRound = 14, PredSetEqPush = 15, PredSetGtPush = 16, PredSetGePush = 17, PredSetNePush = 18,
  CondWriteEq = 19, CondWriteGt = 20, CondWriteGe = 21, CondWriteNe = 22, CondMuxEq = 23, CondMuxGt = 24, CondMuxGe = 25,
  Sgt = 26, Seq = 27, Sne = 28,
};
// Math (scalar) opcodes (bit 6 set).
enum class PvsMathOp : uint8_t {
  Nop = 0, Exp2Dx = 1, Log2Dx = 2, ExpFf = 3, Lit = 4, PowFf = 5, RcpDx = 6, RcpFf = 7, RsqDx = 8, RsqFf = 9, Mul = 10,
  Exp2FullDx = 11, Log2FullDx = 12, PowClampB = 13, PowClampB1 = 14, PowClampZeroOne = 15, Sin = 16, Cos = 17, Log2Ieee = 18,
  RcpIeee = 19, RsqIeee = 20, PredSetEq = 21, PredSetGt = 22, PredSetGe = 23, PredSetNe = 24, PredSetClear = 25, PredSetInvert = 26,
  PredSetPop = 27, PredSetRestore = 28,
};
// Macro opcodes (bit 7 set).
enum class PvsMacroOp : uint8_t { Mad2Clock = 0, Mad2xTwoClock = 1 };

enum class PvsKind : uint8_t { Vector, Math, Macro };

struct PvsSource {
  PvsSourceType type = PvsSourceType::Temporary;
  uint16_t index = 0;                   // 8 bits
  PvsSwizzle swizzle[4] = {PvsSwizzle::X, PvsSwizzle::Y, PvsSwizzle::Z, PvsSwizzle::W};
  uint8_t negate = 0;                   // bit n: negate component n
  bool absolute = false;
  bool relative = false;                // constant index = offset + address register
  uint8_t address_select = 0;           // 2 bits
};
struct PvsDest {
  PvsDestType type = PvsDestType::Temporary;
  uint16_t index = 0;                   // 7 bits
  uint8_t write_mask = 0xF;             // X, Y, Z, W
  uint8_t address_mode = 0;             // 2 bits: bit 1 goes to opcode bit 12, bit 0 to bit 31
  uint8_t address_select = 0;           // 2 bits
};
struct PvsInstruction {
  PvsKind kind = PvsKind::Vector;
  uint8_t opcode = 0;                   // PvsVectorOp, PvsMathOp or PvsMacroOp by kind
  PvsDest dest;
  PvsSource src[3];
  uint8_t src_count = 0;                // sources the operation reads; the rest are written as fillers (11.8 encoding rules)
  bool saturate = false;                // bit 24 (vector, macro) or bit 25 (math)
  bool predicated = false;              // bit 26
  bool predicate_sense = false;         // bit 27
};

// ---- builders of the encoding rules
PvsSource pvs_temp(uint16_t index);
PvsSource pvs_input(uint16_t index);
PvsSource pvs_constant(uint16_t index);
PvsSource pvs_swizzled(PvsSource source, PvsSwizzle x, PvsSwizzle y, PvsSwizzle z, PvsSwizzle w);
// A source replicating one component (math opcodes read one scalar).
PvsSource pvs_scalar(PvsSource source, PvsSwizzle component);
PvsDest pvs_dest(PvsDestType type, uint16_t index, uint8_t write_mask = 0xF);
PvsInstruction pvs_vector(PvsVectorOp op, const PvsDest& dest, ArrayView<const PvsSource> sources);
PvsInstruction pvs_math(PvsMathOp op, const PvsDest& dest, const PvsSource& source);
// A move: "add" with the second and third sources forced to zero.
PvsInstruction pvs_move(const PvsDest& dest, const PvsSource& source);
// a x b + c; the macro (two-clock) form when the three sources are three different temporaries.
PvsInstruction pvs_mad(const PvsDest& dest, const PvsSource& a, const PvsSource& b, const PvsSource& c);
// "condition < 0 ? if_less : otherwise" with the conditional mux (opcode 25, sources condition, otherwise, if_less).
PvsInstruction pvs_select_less_zero(const PvsDest& dest, const PvsSource& condition, const PvsSource& if_less,
                                    const PvsSource& otherwise);
// Power (math opcode `op`, one of the power forms): base in source 0, exponent in source 2, source 1 the zero filler.
PvsInstruction pvs_power(PvsMathOp op, const PvsDest& dest, const PvsSource& base, const PvsSource& exponent);
// The all-zero no-op used for padding.
PvsInstruction pvs_nop();

// Encodes one instruction into its four words (opcode/destination word, three source words). Checks every field width, the opcode
// tables, and the one-input / one-constant rule; the vector multiply-add with three different temporaries is refused (use the macro
// form, as pvs_mad does).
[[nodiscard]] PvsStatus encode_pvs_instruction(const PvsInstruction& instruction, uint32_t out[4]);
// The opposite, for tests and the stream checker: decodes the opcode/destination word and three source words.
[[nodiscard]] bool decode_pvs_instruction(const uint32_t words[4], PvsInstruction* out);

// One loop: one flow-control slot, opcode "loop". `body_first` > 0 (the activating instruction is the one before it).
struct PvsLoop {
  uint16_t body_first = 1;
  uint16_t body_last = 1;
};

struct PvsProgramDesc {
  ArrayView<const PvsInstruction> instructions;
  ArrayView<const PvsLoop> loops;
  uint32_t inputs = 1;                  // input vectors fetched (the i of VAP_CNTL)
  uint32_t outputs = 1;                 // output vectors written (o)
  uint32_t temporaries = 1;             // temporaries used (t)
  bool d3d_clip_space = false;          // VAP_CNTL bit 22
};

// Everything the upload sequence writes, and the code words.
struct PvsProgram {
  explicit PvsProgram(allocators::IAllocator& allocator) : code(allocator) {}
  List<uint32_t> code;                  // 4 words per instruction, padded to at least 4 instructions
  uint32_t instruction_count = 0;
  uint32_t code_cntl0 = 0, code_cntl1 = 0, vap_cntl = 0;
  uint32_t flow_opc = 0;
  uint32_t flow_addrs[16] = {};         // R300/R400: VAP_PVS_FLOW_CNTL_ADDRS_n
  uint32_t flow_addrs_lw[16] = {}, flow_addrs_uw[16] = {};   // R500 pairs
  uint32_t loop_index[16] = {};
  uint32_t loop_count = 0;
  bool r500 = false;
};

// VAP_CNTL for `inputs`, `outputs` and `temporaries` (each counted as at least one) with the chip's vector memory: slots =
// min(m / i, m / o, 10), controllers = min(m / t, 5) at least 1, the FPU count of the capability table, vertex cache size 12, the D3D
// clip-space bit, and on R500 the TCL state optimisation. False when a count leaves no vertex slot.
[[nodiscard]] bool pvs_vap_cntl(const AmdR300Chip& chip, uint32_t inputs, uint32_t outputs, uint32_t temporaries, bool d3d_clip_space,
                                uint32_t* out);

// Builds the program: checks the chip has a PVS, encodes every instruction, pads to 4, computes VAP_PVS_CODE_CNTL_0/1 (position-valid
// instruction = the last writing output 0), VAP_CNTL and the flow-control registers of the loops.
[[nodiscard]] PvsStatus build_pvs_program(const AmdR300Chip& chip, const PvsProgramDesc& desc, PvsProgram* out);

// The upload sequence of 11.8 steps 1-5: state flush, code control, code, VAP_CNTL, and flow control when the program has loops.
void append_pvs_program(AmdR300CommandWriter& writer, const AmdR300Chip& chip, const PvsProgram& program);
// Step 6: VAP_PVS_CONST_CNTL (bits 23:16 the highest constant address of `first` + count - 1), the vector index of the first constant,
// then four IEEE floats (bit patterns) per constant. `values` holds 4 words per constant.
[[nodiscard]] PvsStatus append_pvs_constants(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t first,
                                             ArrayView<const uint32_t> values);
// The user clip planes (6 vectors at the clip-plane region), from plane `first`; 4 words per plane.
[[nodiscard]] PvsStatus append_pvs_clip_planes(AmdR300CommandWriter& writer, const AmdR300Chip& chip, uint32_t first,
                                               ArrayView<const uint32_t> planes);

}  // namespace hardware::amd_r300
