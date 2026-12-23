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

// A check the NvIsa encoder and compiler tests run on every instruction they produce: it must decode with the table-built decoder of
// NvIsaDecoder.hpp (SM 2.x to SM 12.x), which works from the document's tables and not from the encoders, with no bit left unread.
// Returns false (and prints what decoded, at the caller's line) otherwise. program_validates does the same for a whole compiled program.
#pragma once
#include <stdint.h>
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaBits.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaDecoder.hpp"
#include "Utility/ArrayView.hpp"

namespace nvisa_test {

inline bool decodes_cleanly(const hardware::nv_isa::Generation& g, const hardware::nv_isa::InstructionBits& bits, int line) {
  using namespace hardware::nv_isa;
  const uint32_t words[4] = {bits.word32(0), bits.word32(1), bits.word32(2), bits.word32(3)};
  Decoded d;
  if (g.encoder == Encoder::Nv50) return true;   // NV50 has its own decoder (NvIsaNv50Decoder.hpp)
  const DecodeStatus status = decode_instruction(ArrayView<const uint32_t>(words, g.encoder == Encoder::Sm70 ? 4 : 2), g, &d);
  if (status == DecodeStatus::Ok && (d.unused[0] | d.unused[1]) == 0) return true;
  printf("FAILED line %d: decode status %d, unused bits %016llx %016llx: %s [%s / %s]\n", line, static_cast<int>(status),
         static_cast<unsigned long long>(d.unused[1]), static_cast<unsigned long long>(d.unused[0]), d.text.c_str(),
         d.entry != nullptr ? d.entry->instruction : "-", d.entry != nullptr ? d.entry->condition : "-");
  return false;
}

// The code of a compiled program after its `header_bytes`: every instruction, control word and control field must pass validate_program.
inline bool program_validates(const hardware::nv_isa::Generation& g, ConstByteView code, uint32_t header_bytes, int line) {
  using namespace hardware::nv_isa;
  if (g.encoder == Encoder::Nv50) return true;
  if (code.size() < header_bytes || (code.size() - header_bytes) % 4 != 0) {
    printf("FAILED line %d: code of %llu bytes after a %u-byte header\n", line, static_cast<unsigned long long>(code.size()), header_bytes);
    return false;
  }
  const uint64_t count = (code.size() - header_bytes) / 4;
  uint32_t words[16384];
  if (count > sizeof(words) / sizeof(words[0])) {
    printf("FAILED line %d: program too large for the check\n", line);
    return false;
  }
  for (uint64_t i = 0; i < count; ++i) {
    const uint64_t at = header_bytes + i * 4;
    words[i] = uint32_t{code[at]} | uint32_t{code[at + 1]} << 8 | uint32_t{code[at + 2]} << 16 | uint32_t{code[at + 3]} << 24;
  }
  uint32_t offset = 0;
  bool unused = false;
  const DecodeStatus status = validate_program(ArrayView<const uint32_t>(words, count), g, &offset, &unused);
  if (status == DecodeStatus::Ok && !unused) return true;
  const uint32_t word = offset / 4;
  const uint32_t length = g.encoder == Encoder::Sm70 ? 4 : 2;
  Decoded d;
  if (word + length <= count) (void)decode_instruction(ArrayView<const uint32_t>(words + word, length), g, &d);
  printf("FAILED line %d: chipset %#x program does not validate at code offset %#x (status %d, unused bits %d): %s [%s / %s]\n", line,
         g.chipset, offset, static_cast<int>(status), unused ? 1 : 0, d.text.c_str(), d.entry != nullptr ? d.entry->instruction : "-",
         d.entry != nullptr ? d.entry->condition : "-");
  return false;
}

}  // namespace nvisa_test
