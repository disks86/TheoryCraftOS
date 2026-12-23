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

// The shared harness of the NV50 encoder tests: encode one instruction, check its long (and short) word, and decode each word with the
// envydis-table decoder (NvIsaNv50Decoder), which works from a different document than the encoder, so the expected text and "no unused
// bits" check every encode independently of the golden word.
#pragma once
#include <stdio.h>
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Decoder.hpp"
#include "Hardware/GraphicsProcessingUnit/NVIDIA/ShaderIsa/NvIsaNv50Encoder.hpp"

namespace fake_nv50 {

using namespace hardware::nv_isa;

inline int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++fake_nv50::g_failed; } } while (0)

inline Generation gen(uint32_t chipset) {
  Generation g;
  if (!generation_for_chipset(chipset, &g)) {
    printf("FAILED: no generation for chipset %#x\n", chipset);
    ++g_failed;
  }
  return g;
}

inline const Generation kG80 = gen(0x50);     // SM 1.0
inline const Generation kG84 = gen(0x84);     // SM 1.1
inline const Generation kGt200 = gen(0xa0);   // SM 1.3 (FP64)
inline const Generation kGt215 = gen(0xa3);   // SM 1.2 (D3D10.1)
inline const Generation kGf100 = gen(0xc0);   // SM 2.0: not this encoder

inline Nv50Operand R(uint8_t n) { return Nv50Operand::gpr(n); }

inline Nv50Status enc(const Generation& g, Nv50ProgramType t, const Nv50Instr& i) {
  Nv50Encoded e;
  return Nv50Encoder(g, t).encode(i, &e);
}

// Decodes `size` bytes of `bits` and compares the text; every bit must be one the tables read.
inline void expect_text(const Generation& g, Nv50ProgramType t, uint64_t bits, uint32_t size, const char* text, int line) {
  const uint32_t words[2] = {static_cast<uint32_t>(bits), static_cast<uint32_t>(bits >> 32)};
  Nv50Decoded d;
  const Nv50DecodeStatus s = nv50_decode(ArrayView<const uint32_t>(words, size / 4), g, t, &d);
  if (s != Nv50DecodeStatus::Ok || d.size != size || d.unused_bits != 0 || !d.text.equals(text)) {
    printf("FAILED line %d: %016llx decodes (status %d, size %u, unused %016llx) as \"%.*s\", expected \"%s\"\n", line,
           static_cast<unsigned long long>(bits), static_cast<int>(s), d.size, static_cast<unsigned long long>(d.unused_bits),
           static_cast<int>(d.text.size()), d.text.view().data(), text);
    ++g_failed;
  }
}

// Encodes, compares the long word and its decoded text, and the short form: `short_word` 0 means the encode must offer none.
inline Nv50Encoded expect(const Generation& g, Nv50ProgramType t, const Nv50Instr& i, uint64_t long_word, const char* long_text,
                          uint32_t short_word, const char* short_text, int line) {
  Nv50Encoded e;
  const Nv50Status s = Nv50Encoder(g, t).encode(i, &e);
  if (s != Nv50Status::Ok) {
    printf("FAILED line %d: encode returned %s\n", line, sm70_status_name(s));
    ++g_failed;
    return e;
  }
  if (e.long_word != long_word) {
    printf("FAILED line %d: long %016llx != %016llx\n", line, static_cast<unsigned long long>(e.long_word),
           static_cast<unsigned long long>(long_word));
    ++g_failed;
  }
  expect_text(g, t, e.long_word, 8, long_text, line);
  if ((short_word != 0) != e.layout.short_form) {
    printf("FAILED line %d: short form %s\n", line, e.layout.short_form ? "offered" : "missing");
    ++g_failed;
  } else if (short_word != 0) {
    if (e.short_word != short_word) {
      printf("FAILED line %d: short %08x != %08x\n", line, e.short_word, short_word);
      ++g_failed;
    }
    expect_text(g, t, e.short_word, 4, short_text, line);
  }
  return e;
}
#define EXPECT_LONG(g, t, i, word, text) fake_nv50::expect(g, t, i, word, text, 0, nullptr, __LINE__)
#define EXPECT_BOTH(g, t, i, word, text, sword, stext) fake_nv50::expect(g, t, i, word, text, sword, stext, __LINE__)

inline int finish(const char* name) {
  if (g_failed != 0) {
    printf("%s: %d failure(s)\n", name, g_failed);
    return 1;
  }
  printf("%s: all passed\n", name);
  return 0;
}

}  // namespace fake_nv50
