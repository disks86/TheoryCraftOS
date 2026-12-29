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

// Packs and unpacks AGX shader instructions (Agx.md 11.9) with the tables generated from Agx.Opcodes.md (AgxOpcodeTable.hpp).
//
// An instruction is built in its long form as a 96-bit little-endian integer that starts as the instruction's Match value. Every bit
// covered by the Mask is fixed; the operands and the named fields then write their bits, and a write that disagrees with a fixed bit or
// with a bit an earlier operand or field wrote is refused (AgxEncodeError::Conflict): this is how an alias's fixed operand values, and
// fields that share bits (atomic's op and the count of its source), are enforced. An instruction with a short and a long form is
// emitted short when no bit of the long form's extra bytes is set, else long with its length bit set.
//
// Operands are given in the order of the instruction's dest/src fields. Each operand is encoded with the first case of its operand
// encoding that can express it: the case's value item must be of the operand's kind (a case without one takes AgxValueKind::None),
// its size and count properties must agree, and the value must fit (after the item's shift, signed when the item is). Sizes: a case
// with a size property takes exactly that size; else a size32 / size64 modifier item selects 32 / 64 bits (64-bit sets both, as the
// destination encoding dalu64 does with its bits 1..2 = 11); else the element is 16 bits wide, except in encodings that mention no size
// at all, which take any size. Count works alike (a case's count property, else 1, unless the encoding mentions no count).
//
// Nothing here computes in floating point: float immediates are the instruction's 8-bit minifloat bit patterns.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Apple/Agx/AgxOpcodeTable.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/ByteBuffer.hpp"

namespace hardware::agx {

inline constexpr uint32_t kAgxMaxInstructionBytes = 12;
inline constexpr uint32_t kAgxMaxInstructionFields = 24;

enum class AgxEncodeError : uint8_t {
  None,
  OperandCount,   // not one operand per dest/src field of the instruction
  NoCase,         // no case of the operand's encoding holds a value of this kind, size and count
  Range,          // the value (or a modifier) does not fit its bits
  Misaligned,     // a value stored shifted (register pairs, 64-bit uniforms) has its low bits set
  UnknownField,   // a named field the instruction does not have, or named twice
  BadEnum,        // a value its enumeration does not list
  Conflict,       // a bit disagrees with a fixed bit of the instruction or with another operand or field
};

const char* agx_encode_error_name(AgxEncodeError error);

// One operand. `value` is a register number in 16-bit halves (r3 = halves 6 and 7 is value 6 with size 32), a uniform register number
// in halves, an immediate's bits (signed items read it as int32_t), a coefficient, texture- or sampler-state register number.
struct AgxOperand {
  AgxValueKind kind = AgxValueKind::None;
  uint32_t value = 0;
  uint8_t size = 16;                  // bits of one element: 16, 32 or 64
  uint8_t count = 1;                  // elements (vectors of the memory and uniform encodings)
  AgxHint hint = AgxHint::None;       // register cache hint (Agx.md 11.9: none, cache, discard = last use)
  bool cache = false, abs = false, neg = false, sx = false, zx = false, lu = false;
  uint8_t count_field = 0;            // the raw `count` modifier of the iterator destination
  uint8_t mask = 0;                   // the raw `mask` modifier of the memory encoding
  int8_t force_case = -1;             // the case (0-based) to use where cases with the same items differ only in fixed bits the
                                      // document does not explain (lod); -1: the first that fits

  static constexpr AgxOperand none() { return AgxOperand{}; }
  static constexpr AgxOperand reg(uint32_t half, uint8_t size_bits = 32) {
    AgxOperand o;
    o.kind = AgxValueKind::Reg;
    o.value = half;
    o.size = size_bits;
    return o;
  }
  static constexpr AgxOperand uniform(uint32_t half, uint8_t size_bits = 32) {
    AgxOperand o = reg(half, size_bits);
    o.kind = AgxValueKind::Uniform;
    return o;
  }
  static constexpr AgxOperand imm(uint32_t bits) {
    AgxOperand o;
    o.kind = AgxValueKind::Imm;
    o.value = bits;
    return o;
  }
  static constexpr AgxOperand fimm(uint8_t minifloat) {
    AgxOperand o;
    o.kind = AgxValueKind::Fimm;
    o.value = minifloat;
    return o;
  }
  static constexpr AgxOperand of(AgxValueKind kind, uint32_t value) {
    AgxOperand o;
    o.kind = kind;
    o.value = value;
    return o;
  }
};

struct AgxFieldValue {
  AgxField field;
  uint32_t value;
};

struct AgxInstruction {
  uint8_t bytes[kAgxMaxInstructionBytes] = {};
  uint8_t length = 0;
  bool long_form = false;
  ArrayView<const uint8_t> view() const { return ArrayView<const uint8_t>(bytes, length); }
};

// Encodes `op`. On failure `out` is unchanged and `*failed_operand` (when given) is the operand index, or -1 for a named field.
[[nodiscard]] AgxEncodeError agx_encode(AgxOp op, ArrayView<const AgxOperand> operands, ArrayView<const AgxFieldValue> fields,
                                        AgxInstruction& out, int32_t* failed_operand = nullptr);

// The instruction at the start of `code`: its opcode, length and raw field values (in the order of the instruction's fields; the length
// field included). Of several instructions that match, the most specific (most mask bits) wins, so an alias is reported for its fixed
// operand values. False when `code` is shorter than the instruction or no instruction matches.
struct AgxDecoded {
  AgxOp op = AgxOp::Stop;
  uint8_t length = 0;
  bool long_form = false;
  uint8_t field_count = 0;
  uint32_t raw[kAgxMaxInstructionFields] = {};
};
[[nodiscard]] bool agx_decode(ArrayView<const uint8_t> code, AgxDecoded& out);

// The operand a raw field value of `encoding` holds: the first case whose fixed bits match. False when none matches.
[[nodiscard]] bool agx_decode_operand(AgxOperandEncoding encoding, uint32_t raw, AgxOperand& out);

// The value of a named field in a decoded instruction; false when the instruction has no such field.
[[nodiscard]] bool agx_decoded_field(const AgxDecoded& decoded, AgxField field, uint32_t& value);

// The operand encoding of the n-th dest/src field of `op`; false past the last one.
[[nodiscard]] bool agx_operand_encoding(AgxOp op, uint32_t n, AgxOperandEncoding& out);

// Appends instructions to a program. The first failure sticks (error(), failed_op()) and later calls do nothing, so a code generator
// checks once at the end. Direct jumps (jmp_any, jmp_none, call) carry a 32-bit offset at byte 2 relative to the jump's own address
// (Agx.md 11.9): jump() emits one to be bound later, bind() writes the offset once the target is known.
class AgxProgramWriter {
 public:
  explicit AgxProgramWriter(ByteBuffer& code) : code_(code) {}

  bool emit(AgxOp op, ArrayView<const AgxOperand> operands = {}, ArrayView<const AgxFieldValue> fields = {});
  // A direct jump with offset 0; `*site` is its address for bind().
  bool jump(AgxOp op, uint32_t* site);
  // Points the jump at `site` to `target` (a byte offset in the program).
  bool bind(uint32_t site, uint32_t target);
  // The end of a program: stop, then the eight traps Apple's compiler and Mesa append (prefetch padding, Agx.md 11.9).
  bool end();

  uint32_t offset() const { return static_cast<uint32_t>(code_.size()); }
  bool ok() const { return error_ == AgxEncodeError::None && !out_of_memory_; }
  AgxEncodeError error() const { return error_; }
  bool out_of_memory() const { return out_of_memory_; }
  AgxOp failed_op() const { return failed_op_; }

 private:
  ByteBuffer& code_;
  AgxEncodeError error_ = AgxEncodeError::None;
  bool out_of_memory_ = false;
  AgxOp failed_op_ = AgxOp::Stop;
};

inline const AgxOpcodeInfo& agx_opcode(AgxOp op) { return kAgxOpcodes[static_cast<uint8_t>(op)]; }

}  // namespace hardware::agx
