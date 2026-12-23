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

// The instruction words of the ir3 instruction set at the level of the encoding table (docs/Hardware/Qualcomm/Ir3ShaderIsa.Encodings.md,
// generated into AdrenoIr3EncodingTable.hpp): which encoding a 64-bit word has on a generation, the value of each of its fields, and the
// word an encoding and a set of field values make. Everything above this (operand forms, typed instructions, the assembler) is built on
// these three operations, so a field can only be placed where the table says it is.
//
// Decoding picks, among the encodings of the word's category that exist on the generation and whose fixed bits match, the preferred one:
// first one whose unused (write-zero) bits are clear in the word, then the one valid on fewer generations, then the one with the most
// fixed bits. A handful of encodings overlap (A8xx mova.r inside mov, A6xx ldib.b/stib.b inside ldl/stl/ldp/stp/ldlw/stlw and
// ray_intersection) and the document gives no precedence; this order gives every overlapping pair a winner that reads the word as its
// generation's form. Two matches that tie on all three would be an error in the table and are reported as Ambiguous (the unit's test
// proves no such word exists). Unused bits are otherwise ignored on decode and written as zero on encode.
//
// The cat5 instructions have a second layout when S2EN_BINDLESS (bit 51) is set: BASE_HI, SRC3, DESC_MODE and BASE replace SAMP and TEX
// (section 11.2.6). Field lookups follow the layout the word (or the values being encoded) select.
#pragma once

#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Qualcomm/Ir3/AdrenoIr3EncodingTable.hpp"
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_ir3 {

constexpr uint8_t category_of(uint64_t word) { return static_cast<uint8_t>(word >> 61); }

constexpr const char* mnemonic(Encoding e) { return kEncodingMnemonic[static_cast<uint16_t>(e)]; }
constexpr bool exists_on(Encoding e, uint8_t gen) {
  return gen >= kEncodingGenMin[static_cast<uint16_t>(e)] && gen <= kEncodingGenMax[static_cast<uint16_t>(e)];
}
constexpr bool has_bindless_layout(Encoding e) { return kEncodingBindlessFieldCount[static_cast<uint16_t>(e)] != 0; }

enum class DecodeStatus : uint8_t { Ok, NoMatch, Ambiguous, BadGeneration };

struct DecodeResult {
  DecodeStatus status = DecodeStatus::NoMatch;
  Encoding encoding = Encoding::Nop;
};

// gen is the instruction-set generation, 3 (A3xx) to 8 (A8xx).
[[nodiscard]] DecodeResult decode(uint64_t word, uint8_t gen);

// Whether a word uses the bindless field layout (only cat5 encodings have one).
bool uses_bindless_layout(Encoding e, uint64_t word);

// The field `name` of encoding `e` in the layout `bindless` selects, or null when the encoding has no such field in that layout.
const FieldInfo* find_field(Encoding e, Field name, bool bindless);

// The fields of the layout, main fields replaced by bindless ones as the layout says. Writes at most `out.size()` and returns the count.
uint32_t layout_fields(Encoding e, bool bindless, ArrayView<const FieldInfo*> out);

// Reads field `name` of a word of encoding `e`: sign-extended for the signed field types (int, offset, branch), zero-extended otherwise.
// False when the encoding has no such field in the word's layout.
[[nodiscard]] bool read_field(Encoding e, uint64_t word, Field name, int64_t* value);

struct FieldValue {
  Field field;
  int64_t value;
};

// The rules of the companion's Variants column (other than the cat5 bindless layout, which is a layout): the cat2/cat3 (nopN) form and
// its exclusivity with (rptN), the alias source and render-target forms, and the stib.b/ldib.b immediate offset. encode() refuses a
// word that breaks one (VariantViolation); decode() does not check them.

enum class VariantStatus : uint8_t {
  Ok,
  NopBeforeA6xx,          // the (nopN) form (REPEAT 0 with SRC1_R/SRC2_R) on A3xx-A5xx, which have only (rptN)nop
  AliasSourceBits,        // alias: bits above the GPR (8) or constant (11) source set, or SRC_REG_TYPE 3 (not a type)
  AliasRenderTargetBits,  // alias.rt: [39:37] not zero
  IbOffsetWithoutFlag,    // stib.b/ldib.b: OFFSET_HI/OFFSET_LO set without HAS_OFFSET
};
const char* variant_status_name(VariantStatus status);

// The rules of the companion's Variants column that a word can break (the cat5 bindless layout is a layout, not a rule).
VariantStatus check_variants(Encoding e, uint8_t gen, uint64_t word);

enum class EncodeStatus : uint8_t {
  Ok,
  WrongGeneration,  // the encoding does not exist on the generation
  UnknownField,     // a value for a field the encoding (in the selected layout) does not have
  DuplicateField,   // two values for one field
  OutOfRange,       // a value that does not fit its field (signed fields: two's complement range; others: unsigned)
  NotDecodable,     // the word decodes as a different encoding on the generation (a value broke a variant's constraint)
  VariantViolation, // the word breaks a rule of the Variants column (check_variants)
};

const char* encode_status_name(EncodeStatus status);

// Builds the word of encoding `e` on generation `gen` from field values; fields not given are zero. The word is decoded again before it
// is returned, so a word this returns always decodes as `e` on `gen`.
[[nodiscard]] EncodeStatus encode(Encoding e, uint8_t gen, ArrayView<const FieldValue> values, uint64_t* word);

// Field value range checks used by encode(), exposed for the typed builders.
constexpr bool fits_unsigned(int64_t value, uint8_t width) { return value >= 0 && (width >= 63 || (static_cast<uint64_t>(value) >> width) == 0); }
constexpr bool fits_signed(int64_t value, uint8_t width) {
  return width >= 64 || (value >= -(int64_t{1} << (width - 1)) && value < (int64_t{1} << (width - 1)));
}

}  // namespace hardware::adreno_ir3
