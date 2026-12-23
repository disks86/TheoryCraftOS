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

// The shader instruction encoder and decoder of the GC cores (GCSeries.md section 11 "Shader instruction set", tables in
// GCSeries.Isa.md through the generated VivGcIsaTables.hpp). Driven entirely by the tables: an instruction is one form of the opcode table
// (a mnemonic with its format) plus the value of every field the format defines. Encoding writes OPC (bits 5:0), OPCODE_BIT6 (bit 80),
// the sub-opcode of an extended instruction (bits 108:100), every fixed pattern and every field, and refuses a field the format does not
// define (set to anything but 0) or a value wider than its range. Decoding reads the opcode (and sub-opcode), tries the forms of that
// opcode in table order, and takes the first whose fixed patterns match and whose bits outside every range are zero; anything else is
// refused, so decode(w) succeeding means encode(decode(w)) == w up to the "x" (don't care) bits of the patterns.
//
// Immediates (HALTI2 and later): a source with RGROUP 7 carries a 20-bit value spread over REG, SWIZ, NEG, ABS and AMODE bit 0, its type
// in AMODE >> 1 (f20, s20, u20, f16). Pure functions: safe from any thread.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Vivante/GCSeries/VivGcIsaTables.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/Optional.hpp"

namespace hardware::viv_gc {

inline constexpr uint32_t kIsaInstructionWords = 4;
inline constexpr uint32_t kIsaOpcodeExtended = 0x7F;
inline constexpr uint32_t kIsaRegGroupTemp = 0, kIsaRegGroupInternal = 1, kIsaRegGroupUniform0 = 2, kIsaRegGroupUniform1 = 3,
                          kIsaRegGroupImmediate = 7;
inline constexpr uint8_t kIsaSwizzleIdentity = 0xE4;   // x y z w: SWIZ_X 0, SWIZ_Y 1, SWIZ_Z 2, SWIZ_W 3
inline constexpr uint32_t kIsaFormCount = sizeof(isa::kIsaOpcodes) / sizeof(isa::kIsaOpcodes[0]);

// The data types of TYPE (TYPE_BIT2 << 2 | TYPE_BIT01).
enum class IsaType : uint8_t { F32 = 0, S32 = 1, S8 = 2, U16 = 3, F16 = 4, S16 = 5, U32 = 6, U8 = 7 };
// The immediate kinds of AMODE >> 1.
enum class IsaImmediate : uint8_t { F20 = 0, S20 = 1, U20 = 2, F16 = 3 };

struct VivGcInstruction {
  uint16_t form = 0;                              // index into isa::kIsaOpcodes
  uint32_t fields[isa::kIsaFieldCount] = {};      // by isa::IsaField (Fixed excluded)

  uint32_t get(isa::IsaField f) const { return fields[static_cast<uint32_t>(f)]; }
  void set(isa::IsaField f, uint32_t value) { fields[static_cast<uint32_t>(f)] = value; }
  const isa::IsaOpcode& opcode() const { return isa::kIsaOpcodes[form]; }

  IsaType type() const;
  void set_type(IsaType type);
  // DST: the 14-bit compound of AMODE[2:0], REG[9:3], COMPS[13:10], and DST_USE.
  void set_dest(uint32_t reg, uint32_t write_mask, uint32_t amode = 0);
  // Source slot 0..2 (USE is a fixed bit in the formats that have the slot): register, group, swizzle, negate, absolute, address mode.
  void set_source(uint32_t slot, uint32_t group, uint32_t reg, uint8_t swizzle = kIsaSwizzleIdentity, bool negate = false,
                  bool absolute = false, uint32_t amode = 0);
  // A source slot as an immediate of `kind` holding the 20-bit `bits` (immediate_bits gives them for a value).
  void set_immediate(uint32_t slot, IsaImmediate kind, uint32_t bits);
};

// The form of a mnemonic (the first one when an opcode has two forms of one name), or empty.
Optional<uint16_t> isa_find_form(const char* mnemonic);
// An instruction of `form` with every field zero.
VivGcInstruction isa_instruction(uint16_t form);

// Encodes into `out` (four words). False, with `out` untouched, for a form beyond the table, a field the form's format does not define
// set to a non-zero value, a value wider than its range, or an out view that is not four words.
[[nodiscard]] bool isa_encode(const VivGcInstruction& instruction, ArrayView<uint32_t> out);
// Decodes four words. Empty for an opcode (or extended sub-opcode) not in the table, a word whose fixed patterns match none of the
// opcode's forms or that has bits set outside every range of the matching format, or a view that is not four words.
Optional<VivGcInstruction> isa_decode(ArrayView<const uint32_t> words);

// --- Immediates (section 11: the open compiler's choice of kind).
// The 20 bits of an immediate: f20 when the low 12 bits of the float are zero, else empty.
Optional<uint32_t> immediate_f20(uint32_t float_bits);
// s20 for values in [-2^19, 2^19), u20 for [0, 2^20), f16 for a half-precision pattern.
Optional<uint32_t> immediate_s20(int32_t value);
Optional<uint32_t> immediate_u20(uint32_t value);
uint32_t immediate_f16(uint16_t half_bits);
// The value an immediate stands for, as a 32-bit pattern: f20 -> float bits (bits << 12), s20 -> sign-extended, u20 and f16 -> the bits.
uint32_t immediate_value(IsaImmediate kind, uint32_t bits);
// Reads source `slot` of a decoded instruction as an immediate (RGROUP 7): kind and the 20 bits; empty when it is not one.
struct IsaImmediateOperand {
  IsaImmediate kind;
  uint32_t bits;
};
Optional<IsaImmediateOperand> isa_source_immediate(const VivGcInstruction& instruction, uint32_t slot);

}  // namespace hardware::viv_gc
