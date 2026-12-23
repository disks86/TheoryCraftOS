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

// The operand and instruction rules the hardware imposes beyond what the encoding can hold (docs/Hardware/Intel/ExecutionUnitIsa.md
// sections 6.1 to 6.8, 11.3, 11.4, 11.5, 11.10.1; checklist items D1 to D5). The encoder (IntelEuInstruction) refuses what a field cannot
// store; the validator refuses what the fields can store but the EU does not execute correctly: an illegal region, a modifier where none is
// allowed, a mixed-float SIMD16, an s0 read by an ADD. A code generator runs it on every instruction it emits; a decoder can run it to
// tell a well-formed kernel from a hostile one.
//
// Each rule has its own Violation value, named after the section it comes from, and the result says which operand broke it.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Intel/EuIsa/IntelEuInstruction.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::intel_eu {

enum class Violation : uint8_t {
  None,
  // 6.1 direct Align1 regions.
  RegionWidthAboveExecSize,         // rule 1
  RegionVstrideNotWidthTimesHstride,// rule 2
  RegionWidthOneNonzeroHstride,     // rule 3
  RegionScalarNonzeroStride,        // rule 4
  RegionZeroStridesWidth,           // rule 5
  RegionSpansThreeRegisters,        // rule 6, first half
  RegionRowCrossesRegister,         // rule 6, second half
  DestinationZeroStride,
  DestinationSpansThreeRegisters,
  DestinationStrideNotTypeRatio,    // stride = execution type size / destination type size
  PackedByteDestination,            // 6.7: only a raw MOV writes packed bytes
  // 6.2 Align16.
  Align16NotInGeneration,
  Align16VerticalStride,
  Align16Subregister,
  Align16DestinationStride,
  // 6.3 register-indirect addressing.
  IndirectNotAllowed,
  IndirectOffsetRange,
  IndirectVxHWidth,                 // VxH needs width 1 and an indirect operand
  // 6.4 source modifiers.
  ModifierOnImmediate,
  AbsOnLogic,
  ModifierNotAllowed,               // BFN, integer division, Gen6 MATH, SEND, ...
  ModifierOnLogicAccumulator,
  // 6.5 flags, conditions, predicates.
  ConditionRequired,                // CMP, CMPN, CSEL
  ConditionNotAllowed,              // an instruction without a condition modifier (or R after Gen5, SEL before Gen6)
  ConditionWithPredicate,           // SEL takes one or the other
  LogicOverflowUnordered,
  ConditionWith64BitImmediate,
  PredicateCode,                    // a code the access mode or generation does not have
  PredicateNotAllowed,              // CSEL
  // 6.6 accumulator.
  AccWrControlNotInGeneration,
  AccumulatorPosition,              // an explicit accumulator only as destination or source 0 of an Align1 instruction
  AccumulatorSourceNotAllowed,      // MATH (but the IEEE macros before Xe2), integer MUL, Align16 mixed float
  MachWithoutAccumulatorMul,        // sequence rule: MACH follows the MUL writing acc0
  MulForMachSource1,                // Gen7 and later: that MUL's dword source 1 is viewed as UW with stride 2
  // 6.7 mixed-size and 64-bit.
  Restricted64Bit,                  // Cherryview, Broxton, Gemini Lake
  DwordMulSaturateOrCondition,
  MixedFloatExecSize,
  MixedFloatHalfAlignment,
  IntegerHalfConversion,
  ByteRegionSource,                 // Gen12 and later: byte types on source 1 (2) only as scalars
  Xe3pSource1Stride,
  // 6.8 scalar register.
  ScalarDestination,
  ScalarSource,
  GatherList,
  // 11.3 immediates.
  ImmediatePosition,
  ImmediateType,
  VectorImmediateDestination,
  // 11.5 MATH.
  MathFunction,
  MathTypes,
  MathSecondOperand,
  MathImmediate,
  MathOperandForm,                  // Gen6 register and stride rules, MRF destination, immediate source 0
  MathExecSize,
  MathSaturate,
  // 11.4 CSEL, BFN.
  CselForm,
  BfnCondition,
  // 11.10.1 SEND.
  SendLength,
  SendResponse,
  SendRegisterRange,
  SendEotPayload,
};
inline constexpr uint32_t kViolationCount = static_cast<uint32_t>(Violation::SendEotPayload) + 1;

// Which operand broke the rule: the destination, a source, or the instruction as a whole.
enum class Where : uint8_t { Instruction, Destination, Source0, Source1, Source2 };

struct Validation {
  Violation violation = Violation::None;
  Where where = Where::Instruction;
  constexpr bool ok() const { return violation == Violation::None; }
  constexpr bool operator==(const Validation&) const = default;
};

const char* violation_name(Violation violation);

// Checks one instruction against the rules of sections 6, 11.3, 11.4, 11.5 and 11.10.1 for `device` and gives the first rule it breaks. The
// instruction is assumed to be one the encoder accepts (fields in range); a value the encoder would refuse is reported where a rule covers
// it and otherwise left to the encoder.
[[nodiscard]] Validation validate(const DeviceTraits& device, const Instruction& inst);

// A program: every instruction, plus the rules that span instructions (a MACH needs the MUL writing the accumulator just before it).
struct ProgramValidation {
  Validation result;
  uint32_t index = 0;   // the instruction that broke it
  constexpr bool ok() const { return result.ok(); }
};
[[nodiscard]] ProgramValidation validate_program(const DeviceTraits& device, ArrayView<const Instruction> code);

// The execution type of an instruction (6.7, 11.4): the widest source type, byte sources executing as words, V and UV as words and VF as
// float; with a float and an integer source of the same size, the float. Sources the instruction does not have or the null register do not
// count. Gives the destination type when there is no register or immediate source.
Type execution_type(Generation g, const Instruction& inst);

}  // namespace hardware::intel_eu
