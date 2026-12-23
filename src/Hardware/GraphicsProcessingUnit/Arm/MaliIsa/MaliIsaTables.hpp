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

// The shape of the instruction tables that generate_tables.py writes from the companion files of docs/Hardware/Arm/MaliShaderIsa.md
// (MaliIsaTablesBifrost.cpp, MaliIsaTablesValhall.cpp, MaliIsaTablesV15.cpp). One TableSet per instruction set; MaliIsaCodec works on any of them.
//
// Each instruction of a companion file is one Instruction: its mnemonic, unit, architecture range, match and mask, and a list of slots. A slot is one
// named value of the instruction, with a role:
//
//   Field            a bit field the assembler sets (a source, a modifier, an immediate, the destination register)
//   Virtual          a value that exists only in the syntax ("(virtual)" in the document); its bits are spread by Computed slots
//   Fixed            a bit field (or a virtual value) the opcode fixes
//   Computed         a bit field the encoder derives from other slots by an expression
//   ComputedVirtual  a virtual value the decoder derives from the bit fields by an expression (the reverse of a Computed slot)
//   StateFixed       a bit field fixed only while one of the instruction's states holds
//   StateField       a bit field that exists only while one of the instruction's states holds
//
// Expressions are stack code (ExprOp). A Var operand is the index of a slot inside its instruction (its first slot of that name: a name used by
// several per-state slots has one value, kept in the slot `canon`). Architecture numbers are one byte, major << 4 | minor: Bifrost 6.1 is 0x61, and a
// Valhall range "9 to 14" is 0x90 to 0xEF.
#pragma once
#include <stdint.h>
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_isa {

enum class Isa : uint8_t { Midgard, Bifrost, Valhall, V15 };

namespace table {

enum class Op : uint8_t {
  Const, Var, Slice, Add, Sub, Shl, Shr, And, Or, Xor, Eq, Ne, Lt, Gt, Le, Ge, LogicAnd, LogicOr, Ones, Popcount, Order, Select, Fail
};
enum class Role : uint8_t { Field, Virtual, Fixed, Computed, ComputedVirtual, StateFixed, StateField };
// Uint, Int: numbers (Int sign-extended from its width). Float32 and Bits: a 32-bit immediate kept as its bit pattern (V2F16, V2I16, V4I8).
// PcRelSigned / PcRelUnsigned: a byte offset relative to the program counter. Source / Source64: a Valhall or v15 source operand. Enum: one of the
// values of the slot's enumeration (the Bifrost register-block selectors are enumerations too).
enum class Kind : uint8_t { Uint, Int, Float32, Bits, PcRelSigned, PcRelUnsigned, Source, Source64, Enum };
enum class OperandKind : uint8_t { Dest, Source, StagingRead, StagingWrite, StagingBifrost, Immediate, Label };
// Bifrost: Fma is the 23-bit FMA half of a tuple, Add the 20-bit ADD half. Valhall and v15: the four units of the 64-bit word.
enum class Unit : uint8_t { Fma, Add, Cvt, Sfu, Msg };

inline constexpr uint8_t kSlotHasDefault = 1, kSlotDecodeOnly = 2, kSlotRepeat = 4;
inline constexpr uint16_t kNone = 0xFFFF;

struct Name {
  uint32_t offset;
  uint16_t length;
};
struct EnumVersion {
  uint16_t name;
  uint8_t arch_lo, arch_hi;
  uint32_t first, count;   // in TableSet::enum_values
};
struct EnumValue {
  uint16_t name;
  uint16_t value;
  uint8_t canonical;       // 0: an alias spelling of a value another name also has
};
struct ExprOp {
  int64_t imm;
  uint16_t arg;
  Op op;
};
struct State {
  uint32_t expr_first;
  uint16_t name;
  uint16_t expr_count;
};
struct Slot {
  uint64_t only;           // Enum slots: bit v set for every value the slot may take (0: every value of the enumeration)
  uint32_t expr_first;
  uint32_t value;          // Fixed and StateFixed: the value; otherwise the default (when kSlotHasDefault)
  uint16_t name;
  uint16_t enum_name;      // kNone unless kind == Enum
  uint16_t expr_count;
  uint16_t states;         // bit i: present in state i; 0: in every state
  uint16_t max;            // 0: no limit beyond the width
  uint8_t pos, width;      // width 0: a virtual value without bits
  Role role;
  Kind kind;
  uint8_t align, shr;      // "encoded align(n)": a multiple of n, stored as is; "encoded shr(n)": stored shifted right by n
  uint8_t flags;
  uint8_t canon;
};
struct Operand {
  uint16_t slot;           // the slot of the operand's register or value, kNone for one without a field (a Bifrost staging range)
  uint16_t modifier_first;
  uint8_t modifier_count;
  OperandKind kind;
  uint16_t name;
};
struct Instruction {
  uint64_t match, mask, ignore;
  uint32_t slot_first;     // in TableSet::slot_refs
  uint16_t name, alias_of, slot_count, state_first;
  uint8_t state_count;
  Unit unit;
  uint8_t arch_lo, arch_hi;
  uint16_t operand_first;
  uint8_t operand_count;
  uint16_t modifier_first;
  uint8_t modifier_count;
  uint8_t bits;            // width of the instruction word: 23, 20 or 64
};

struct TableSet {
  Isa isa;
  ArrayView<const char> blob;
  ArrayView<const Name> names;
  ArrayView<const EnumVersion> enums;
  ArrayView<const EnumValue> enum_values;
  ArrayView<const ExprOp> expr;
  ArrayView<const State> states;
  ArrayView<const Slot> slots;
  ArrayView<const uint16_t> slot_refs;
  ArrayView<const Operand> operands;
  ArrayView<const uint16_t> modifier_refs;
  ArrayView<const Instruction> instructions;

  StringView name(uint16_t id) const {
    const Name& n = names[id];
    const ArrayView<const char> text = blob.subview(n.offset, n.length);   // checked: a bad name entry stops the OS
    return StringView(text.data(), text.size());
  }
  const Slot& slot(const Instruction& ins, uint32_t local) const { return slots[slot_refs[ins.slot_first + local]]; }
};

extern const TableSet kBifrostTables;
extern const TableSet kValhallTables;
extern const TableSet kV15Tables;

}  // namespace table
}  // namespace hardware::mali_isa
