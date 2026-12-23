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

// The text form of ir3 instruction words (docs/Hardware/Qualcomm/Ir3ShaderIsa.md section 11.7):
//
//   [(sy)][(ss)][(jp)][(rptN)|(nopN)][(ul)][(sat)][(ei)] opcode[.modifiers] dst, src1[, src2[, src3]]
//
// cat0 also prints (eq), (eolm), (eogm), (eostsc) after (jp). Registers print as r3.y, hr3.y, c12.x, hc12.x, r<a0.x + 4>,
// c<a0.x - 2>, a0.x, a1.x, p0.x; (r) marks a source that advances with (rptN); (neg), (abs), (absneg) and, on the bitwise opcodes,
// (not) are the source modifiers; (last) the A7xx+ last-use bit. Integer immediates print in decimal, float-table entries as their value
// ((1.0), h(0.5) for the half table), and the 16/32-bit float immediates of cat1 and alias as their bit pattern in parentheses
// ((0x3f800000), h(0x3c00)): the kernel computes no floating point, so a value is never printed as a decimal fraction. cat5 prints the
// modifiers .3d .a .o .p .s/.v .1d .clp .rck, the bindless and descriptor-mode modifiers (.s2en .uniform/.nonuniform .base<n>), then
// (type)(wrmask), destination, sources, s#samp and t#tex (or the register/a1.x selection). The common cat6 loads and stores print with
// their address forms (g[...], l[...], p[...]); the other cat6 forms print their fields as NAME=value after the mnemonic and type.
// A word no encoding of the generation matches prints as "(invalid 0x<word>)".
#pragma once

#include <stdint.h>
#include "Utility/ArrayView.hpp"

namespace hardware::adreno_ir3 {

enum class DisasmStatus : uint8_t {
  Ok,
  Invalid,     // the word decodes as nothing on the generation (the text says so)
  Truncated,   // the buffer was too small; it holds the beginning, NUL-terminated
};

// Writes the text of one instruction word into `out` (always NUL-terminated when out is not empty) and its length (without the NUL)
// into *length. gen is the instruction-set generation, 3..8.
[[nodiscard]] DisasmStatus disassemble(uint8_t gen, uint64_t word, ArrayView<char> out, uint32_t* length);

}  // namespace hardware::adreno_ir3
