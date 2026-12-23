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

// Midgard (v4, v5) programs as text: a disassembler and an assembler over the bundles of MaliIsaMidgardBundle.hpp. The text names every field
// of every bundle, so that any program decode_program() accepts is written and read back to the same bundles:
//
//   // a comment runs to the end of the line
//   loop:
//   alu                                   (alu.wo: a writeout tag 12 to 15)
//     vmul fmul.32 r0, r1.xxyy, r26:m1:rlo mask=0x0F shrink=lo omod=3
//     sadd fadd r2.x, r1.h3:m2, #0x3C00
//     branch cond @loop cond=true         (branch.ext: the 48-bit form; @label or tag=N off=N)
//     k 0x3F800000 0x0 0x0 0x0            (the embedded constants)
//   ldst
//     ld_32 r0 mask=0xF swz=xyzw areg=7 bt=1 ireg=7 ifmt=2
//     ld_st_noop
//   tex                                   (tex.vt: tag 2, tex.bar: tag 4)
//     normal fmt=2 swz=xyzw sampler=1 texture=1
//
// - A bundle starts with its header line (`alu`, `alu.wo`, `ldst`, `tex`, `tex.vt`, `tex.bar`); the lines up to the next header are its items.
//   Next tags are not written: layout_program() sets them.
// - ALU items: the unit (vmul, sadd, vadd, smul, vlut), the opcode by the companion's unique name, for vector units `.8`/`.16`/`.32`/`.64` (the
//   register mode), the destination, source 1 and source 2, then the fields that differ from their defaults. A vector source is `r<n>` with an
//   optional swizzle of four letters x, y, z, w (left out when it is xyzw), `:m<mod>` (left out when 0) and `:<expand>` (rlo, rhi, swap, xlo, xhi,
//   xlos, xhis). A scalar source or destination is `r<n>.<x|y|z|w>` for a 32-bit component or `r<n>.h<half>` for a 16-bit one, then `:m<mod>`. An
//   inline immediate in source 2 is `#0x<16 bits>`, for vector units followed by `:m<mod>`.
// - Branches: the op (jump, cond, discard, tilewait, writeout), the target, `cond=` (write0, false, true, always for the compact form, 16 bits for
//   the extended form; the compact jump has none) and `call=` (call, return) when not a plain jump. The disassembler writes `@L<n>` for a jump or
//   conditional branch that lands on a bundle start with that bundle's tag, labels in address order; any other target stays `tag=N off=N`.
// - Load/store and texture items: the opcode by its unique name (load/store: then the data register `r<n>`), then `key=value` for every field
//   that differs from the default word (keys in the header's tables).
//
// The assembler accepts what the disassembler writes, numbers in decimal or hex, in any order of the `key=value` fields. Reentrant.
#pragma once
#include <stdint.h>
#include "Allocators/IAllocator.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaMidgardBundle.hpp"
#include "Hardware/GraphicsProcessingUnit/Arm/MaliIsa/MaliIsaText.hpp"
#include "ObjectContainer/List.hpp"
#include "Utility/StringView.hpp"

namespace hardware::mali_isa::midgard {

enum class MidgardAsmError : uint8_t {
  None,
  OutOfMemory,
  LineTooLong,
  NoBundle,         // an item before the first bundle header
  UnknownOpcode,    // an opcode name the companion does not list (for that unit or word)
  BadOperand,       // a register, source, field or value that does not parse or is out of range
  UnitTwice,        // a unit, branch or constant line given twice in one ALU bundle
  WordCount,        // a load/store bundle without exactly two words, a texture bundle without exactly one
  BadLabel,
  DuplicateLabel,
  UnknownLabel,
  LabelTarget,      // a label after the last bundle (a branch needs a bundle and its tag)
  OffsetRange,      // the distance to a label does not fit the branch
  NotEncodable,     // the bundle does not pack (too large, a word the document does not define)
};
const char* midgard_asm_error_name(MidgardAsmError error);

struct MidgardAsmStatus {
  MidgardAsmError error = MidgardAsmError::None;
  uint32_t line = 0;   // 1-based; 0 when the error is not on one line
};

// Assembles `text` into `out` (replacing its contents); branches to labels get their offset and tag. Every bundle is checked to pack.
[[nodiscard]] MidgardAsmStatus assemble_program(allocators::IAllocator& allocator, StringView text, List<Bundle>& out);

// Writes the bundles as text, one header line per bundle and one indented line per item, with labels. False when `out` overflowed or memory ran
// out.
[[nodiscard]] bool disassemble_program(allocators::IAllocator& allocator, ArrayView<const Bundle> bundles, TextWriter& out);

// Decodes a program from memory (decode_program) and writes it as text. False when it does not decode or the text does not fit.
[[nodiscard]] bool disassemble_bytes(allocators::IAllocator& allocator, ArrayView<const uint8_t> bytes, TextWriter& out);

}  // namespace hardware::mali_isa::midgard
