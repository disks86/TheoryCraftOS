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

// The NV50 (Tesla) instruction decoder and validator: the envydis decoding tables of docs/Hardware/Nvidia/ShaderIsa.Nv50Envydis.md
// (generated into NvIsaNv50EnvydisRows.inc), walked from [root] with the first-match rule, the program-type (ptype) and chip (fmask)
// restrictions of each entry, and the operand fields of the last section. It is independent of the encoder (which works from the codegen
// tables of ShaderIsa.Nv50Tesla.md), so the unit uses it to check every encoder's output, and a loader can use it to validate NV50 code
// before submission.
//
// Besides the text, the decoder accounts for every bit: an entry's mask bits and its operands' fields are "used"; a 1 bit no entry or
// operand reads is reported in `unused_bits` (envydis prints such bits as unknown). A valid instruction decodes with no "(invalid)" entry;
// an encoder output also has no unused bits.
//
// The text uses envydis' words with this operand syntax: registers $r5, 16-bit halves $r2l / $r2h, pairs $r4d, quads $r4q, $a1, $c0, $t3,
// $s2, $sr1; immediates and targets in hexadecimal (a signed field with a minus sign); memory c3[$a1+0x10] (post-increment $a1++, shown
// as $a0++ without an index register), a[0x4], s[0x8], p[$a2+0xc], g5[$r3]; texture vectors {$r0 $r1 $r2 $r3}; "(" and ")" around the predicate; "#" for the discarded destination.
#pragma once
#include <stdint.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaGeneration.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Encoder.hpp"
#include "Utility/ArrayView.hpp"
#include "Utility/FixedString.hpp"
#include "Utility/StringView.hpp"

namespace hardware::nv_isa {

enum class Nv50DecodeStatus : uint8_t {
  Ok,
  Truncated,       // a long instruction with only its first word, or no word at all
  Invalid,         // the tables decode it as "(invalid)", or no entry matches under the restrictions
  TextTooLong,     // the text did not fit (never for a valid instruction)
  TooDeep,         // the tables nest deeper than the decoder follows (never for the generated tables)
  WrongGeneration, // the generation is not an NV50 one
};

struct Nv50Decoded {
  uint8_t size = 0;           // 4 (short) or 8 (long) bytes
  uint64_t bits = 0;          // the instruction (word 1 in the high half; 0 for a short one)
  uint64_t used_bits = 0;     // the bits the matched entries and their operands read
  uint64_t unused_bits = 0;   // 1 bits outside used_bits
  FixedString<256> text;
};

// Decodes the instruction at the start of `words` for a program of `type` on `generation`.
[[nodiscard]] Nv50DecodeStatus nv50_decode(ArrayView<const uint32_t> words, const Generation& generation, Nv50ProgramType type,
                                           Nv50Decoded* out);

// Validates a whole program: every instruction decodes, sets no bit the tables do not read, and the last one does not run past the end.
// On failure `*offset` is the byte offset of the instruction that failed.
[[nodiscard]] Nv50DecodeStatus nv50_validate(ArrayView<const uint32_t> words, const Generation& generation, Nv50ProgramType type,
                                             uint32_t* offset, bool* has_unused_bits);

}  // namespace hardware::nv_isa
