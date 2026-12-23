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

// The text form of one Bifrost (FMA or ADD half), Valhall or v15 instruction word: a disassembler and an assembler driven by the syntax lines of
// the companion files. The form follows the syntax line:
//
//   MNEMONIC{.modifier}... operand{.modifier}..., operand...
//
// - Modifiers are the enumeration names of the syntax line's modifiers, in its order; one equal to its default (or, without a default, the name
//   "none") is left out. A field the syntax does not name (Valhall's FAU page when no operand implies it, a Bifrost source fixed by an alias) is
//   written `.name=value` when it is not zero.
// - Valhall and v15 sources: `r5` (`^r5` with the last-use flag), `u12.w1` (64-bit uniform slot 12, high word), a small constant by its value
//   `0x3F800000` (or `k21` when an earlier index has the same value), a special FAU value by name `lane_id.w0` (`s<page>_<index>.w0` for one
//   no source names), `raw0x140` for a v15 value without a known coding. Destinations `r5`, staging registers `@r4`.
// - Bifrost sources: the register-block selector names (s0, s1, s2, zr, fr, ul, uh, pf, pa, as the enumeration spells them); the clause-level
//   registers are the clause disassembler's business. A Bifrost staging range is `@sr`.
// - Immediates `#12` or `#0x3C00`; branch offsets `#-24` (bytes, relative as the instruction defines).
//
// The assembler accepts exactly what the disassembler writes (and decimal or hex for numbers). Neither allocates.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaCodec.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_isa {

// Text into a caller's buffer. Overflow is remembered, never written past.
class TextWriter {
 public:
  explicit TextWriter(ArrayView<char> out) : out_(out) {}
  void put(StringView text);
  void put(char c);
  void put_unsigned(uint64_t value, bool hex = false);
  void put_signed(int64_t value);
  StringView text() const { return StringView(out_.data(), used_); }
  bool overflow() const { return overflow_; }
  void clear() {
    used_ = 0;
    overflow_ = false;
  }

 private:
  ArrayView<char> out_;
  uint64_t used_ = 0;
  bool overflow_ = false;
};

// Writes the decoded word as text. False when the buffer was too small.
[[nodiscard]] bool format_instruction(const Codec& codec, uint8_t arch, const DecodedWord& decoded, TextWriter& out);

enum class ParseError : uint8_t { None, UnknownMnemonic, BadModifier, MissingModifier, BadOperand, OperandCount, NotEncodable };
const char* parse_error_name(ParseError error);

struct ParsedInstruction {
  ParseError error = ParseError::None;
  CodecStatus codec = CodecStatus::Ok;   // with NotEncodable: why the codec refused the values
  uint16_t index = table::kNone;
  uint64_t word = 0;
  int64_t values[kMaxSlots] = {};
};

// Assembles one instruction. `unit`: the Bifrost half (required there), empty for Valhall and v15. When several instructions share the mnemonic
// (variants by architecture or unit), the first that accepts the modifiers and operands is taken.
[[nodiscard]] ParsedInstruction parse_instruction(const Codec& codec, uint8_t arch, Optional<table::Unit> unit, StringView text);

}  // namespace hardware::mali_isa
