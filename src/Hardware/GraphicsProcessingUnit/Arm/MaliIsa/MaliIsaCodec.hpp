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

// Encoding and decoding of one instruction word of the table-driven Mali instruction sets: the 23-bit FMA and 20-bit ADD halves of a Bifrost
// tuple, and the 64-bit Valhall (v9 to v14) and v15 instructions. Everything comes from the generated tables (MaliIsaTables.hpp); this file only
// knows the notation of docs/Hardware/Arm/MaliShaderIsa.md ("Notation used by the generated encoding files").
//
// Values. An instruction's values are an array of int64_t indexed by its slots (MaliIsaTables.hpp). The caller of encode() sets the slots of role
// Field, Virtual and StateField (set_defaults() first gives every slot that has a default its default); encode() fills in Fixed and Computed slots,
// checks every value against its enumeration, `only` list, maximum, alignment and width, and refuses a combination the description does not
// encode (no state holds, a computed alternative has no value, a field overlaps a fixed bit with another value). decode() finds the instruction
// whose match/mask fits, recovers the virtual values (directly through the decoder expressions, or by trying the values of the enumeration and the
// per-state fields until encoding them again gives the same word), and returns values that encode() turns back into the same word, except for the
// "Ignored" bits.
//
// Canonical form. Some modifiers have more than one spelling for one encoding, and the description's decoder names one of them: a v15 FMUL negate
// is a single bit that reads back as neg1, a byte-lane LOAD has no extension mode and reads back as `.extend none`. encode() always produces the
// word the decoder reads back to the same values: it recomputes the virtual values from the word it built and, where they differ, replaces the
// caller's values with the decoder's and encodes again. The values array then holds the canonical spelling. A word only another spelling would
// produce (a byte-lane LOAD with the sign-extension bit clear) does not decode.
//
// Architecture numbers are one byte, major << 4 | minor (MaliIsaTables.hpp). No allocation; reentrant.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaTables.hpp"
#include "Utility/Optional.hpp"

namespace hardware::mali_isa {

inline constexpr uint32_t kMaxSlots = 48;

enum class CodecStatus : uint8_t {
  Ok,
  NoInstruction,     // no instruction of the table has this index, or none matches the word
  WrongArchitecture, // the instruction does not exist on the architecture asked for
  BadValue,          // a value is not in its enumeration or `only` list, above its maximum, misaligned, or too wide for its field
  BadCombination,    // the values select no state, a computed field has no value for them, or they collide with the opcode bits
};
const char* codec_status_name(CodecStatus status);

struct DecodedWord {
  uint16_t index = table::kNone;   // the instruction in the table
  uint8_t state = 0xFF;            // the state that held (0xFF: the instruction has none)
  int64_t values[kMaxSlots] = {};
};

class Codec {
 public:
  explicit constexpr Codec(const table::TableSet& tables) : tables_(tables) {}

  const table::TableSet& tables() const { return tables_; }
  uint32_t instruction_count() const { return static_cast<uint32_t>(tables_.instructions.size()); }
  const table::Instruction& instruction(uint16_t index) const { return tables_.instructions[index]; }
  static bool exists_on(const table::Instruction& ins, uint8_t arch) { return arch >= ins.arch_lo && arch <= ins.arch_hi; }

  // Every slot with a default gets it; every other value becomes 0.
  void set_defaults(uint16_t index, int64_t (&values)[kMaxSlots]) const;
  [[nodiscard]] CodecStatus encode(uint16_t index, uint8_t arch, int64_t (&values)[kMaxSlots], uint64_t* word) const;
  // `unit`: the half of a Bifrost tuple the word belongs to (required for Bifrost, whose FMA and ADD encodings overlap); empty: any unit.
  [[nodiscard]] CodecStatus decode(uint64_t word, uint8_t arch, Optional<table::Unit> unit, DecodedWord* out) const;

  // Instructions by mnemonic: the first index at or after `from` with that name that exists on `arch` (and in `unit`, when given).
  [[nodiscard]] Optional<uint16_t> find(StringView mnemonic, uint8_t arch, Optional<table::Unit> unit, uint16_t from = 0) const;
  // The local index of the slot named `name` in instruction `index`.
  [[nodiscard]] Optional<uint32_t> slot_named(uint16_t index, StringView name) const;
  // Enumerations, as they are on `arch`.
  [[nodiscard]] Optional<uint32_t> enum_value(uint16_t enum_name, uint8_t arch, StringView symbol) const;
  [[nodiscard]] Optional<StringView> enum_symbol(uint16_t enum_name, uint8_t arch, int64_t value) const;   // the canonical spelling
  [[nodiscard]] const table::EnumVersion* enum_version(uint16_t enum_name, uint8_t arch) const;

  // The value of one expression (exposed for the tests): false when it has no value (an alternative list with no true condition) or is malformed.
  [[nodiscard]] bool evaluate(uint32_t first, uint16_t count, const int64_t (&values)[kMaxSlots], int64_t* out) const;

 private:
  [[nodiscard]] bool value_allowed(const table::Slot& slot, uint8_t arch, int64_t value) const;
  [[nodiscard]] CodecStatus try_decode(uint16_t index, uint64_t word, uint8_t arch, DecodedWord* out) const;
  [[nodiscard]] CodecStatus encode_once(uint16_t index, uint8_t arch, int64_t (&values)[kMaxSlots], uint64_t* word) const;
  // The virtual values the syntax names, recomputed from `word` by their decoder expressions. False when one has no value.
  [[nodiscard]] bool recover_virtuals(const table::Instruction& ins, uint64_t word, const int64_t (&values)[kMaxSlots], int64_t (&out)[kMaxSlots]) const;

  const table::TableSet& tables_;
};

}  // namespace hardware::mali_isa
