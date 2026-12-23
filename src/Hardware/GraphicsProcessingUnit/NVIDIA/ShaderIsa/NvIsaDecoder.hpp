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

// The SM 2.x/3.0 (Fermi, Kepler GK10x), SM 3.2-3.7 (Kepler), SM 5.x/6.x (Maxwell, Pascal) and SM 7.0+ (Volta to Blackwell) instruction
// decoders and validators, built from the NAK encoding tables of docs/Hardware/Nvidia/ShaderIsa.Sm20Fermi.md, ShaderIsa.Sm32Kepler.md,
// ShaderIsa.Sm50Maxwell.md and ShaderIsa.Sm70Volta.md by generate_decoders.py (see there how a table of conditions becomes decoding entries),
// and the operand forms, scheduling words and control fields of ShaderIsa.md 6.2 to 6.5. They work from the document's tables,
// not from the encoders, so the unit checks every encoder's output and every compiled program with them, and a loader can validate code
// before it is submitted.
//
// Decoding finds the opcode rows whose opcode bits match, keeps those whose constant rows ("true", "0x7", an unused predicate destination)
// and enumerations hold, and picks the one that constrains the most bits (the first in document order on a tie). Every bit an applicable
// row, the operand form, the guard or the control fields read is "used"; a 1 bit outside them is reported in `unused` and makes the
// instruction fail validation (the hardware's behaviour for such a bit is not documented).
//
// The text is the operation name, the guard, the ALU form, then each field that is not zero as name=value (an enumeration by its name, as the
// document writes it; a helper's field "set_tex_dim: dim" by the name after the colon), and the ALU operands: R5, UR3, RZ, URZ, 0x3f800000, c[0x2][0x10], c[UR4][0x10], with - and |..| for negate and absolute value.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaDecodeTable.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"

namespace hardware::nv_isa {

enum class DecodeStatus : uint8_t {
  Ok,
  Truncated,        // fewer words than one instruction (or a Maxwell bundle without its instructions)
  Invalid,          // no opcode row of the generation matches
  BadField,         // an opcode matches, but a constant row, an enumeration, the ALU form or a zero-register slot does not hold
  WrongGeneration,  // the generation does not use this encoder
};

struct Decoded {
  const DecodeEntry* entry = nullptr;   // the matched opcode row
  uint8_t form = 0;                     // the SM 7.0+ ALU operand form (1-7), 0 for other instructions
  uint64_t bits[2] = {0, 0};            // the instruction (bits 0-63, 64-127; the high half is 0 on SM 5.x)
  uint64_t used[2] = {0, 0};
  uint64_t unused[2] = {0, 0};          // 1 bits outside `used`
  FixedString<256> text;                // cut short (text_complete false) when it does not fit; the decoding itself is complete
  bool text_complete = true;
};

// One SM 7.0+ instruction from four 32-bit words (low word first).
[[nodiscard]] DecodeStatus sm70_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out);
// One SM 5.x/6.x instruction from two 32-bit words (not a control word).
[[nodiscard]] DecodeStatus sm50_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out);
// One SM 3.2-3.7 instruction from two 32-bit words (not a scheduling word).
[[nodiscard]] DecodeStatus sm32_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out);
// One SM 2.x / 3.0 instruction from two 32-bit words (not a scheduling word).
[[nodiscard]] DecodeStatus sm20_decode(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out);
// The instruction decoder of the generation's encoder (SM 2.x to SM 12.x; NV50 has its own, NvIsaNv50Decoder.hpp): 4 words from Volta,
// else 2.
[[nodiscard]] DecodeStatus decode_instruction(ArrayView<const uint32_t> words, const Generation& generation, Decoded* out);

// Whether a Kepler scheduling byte (6.3) is one the document gives a meaning: stall n (0x20 | n - 1), stall after an attribute store
// (0x40 | n - 1), the long wait 0x00, dual issue 0x04, TEXBAR 0xc2. The others (0x80 among them) have no documented meaning.
[[nodiscard]] bool kepler_byte_known(uint8_t byte);

// Validates a whole program of the generation's framing: every instruction decodes (Ok) with no unused bit, every control field is in range
// (Volta: barriers 0-5 or 7, no yield or reuse bits on SM 12.x, bits 127:126 clear; Maxwell: control words with bit 63 clear and barriers
// 0-5 or 7; Kepler: scheduling words with their fixed bits, documented bytes, never dual issue on two instructions in a row), and the program
// ends on an instruction (Volta, Fermi), a whole bundle (Maxwell) or a whole group of seven (Kepler). On failure `*offset` is the byte offset of the
// word that failed and `*unused_bits` tells whether it was a bit outside the tables (the status is then Ok).
[[nodiscard]] DecodeStatus validate_program(ArrayView<const uint32_t> words, const Generation& generation, uint32_t* offset, bool* unused_bits);

// The decoding entries and fields of a generation's table (Sm20, Sm32, Sm50 or Sm70; empty for Nv50), for the tests.
ArrayView<const DecodeEntry> decode_entries(Encoder encoder);
ArrayView<const DecodeField> decode_fields(Encoder encoder);

}  // namespace hardware::nv_isa
