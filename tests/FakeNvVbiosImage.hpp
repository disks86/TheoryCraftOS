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

// Builds synthetic NVIDIA video BIOS images for the NvVbios tests, from the byte layouts of docs/Hardware/Nvidia/VideoBios.md
// (section 6) and its companions, independently of the unit's parsers.
//
// Assumptions of this builder:
//   - images are laid out as the document describes: ROM signature at +0, u16 PCIR pointer at +0x18, PCIR fields at the offsets of the
//     PCIR table, the optional NPDE 16-byte aligned after the PCIR;
//   - the BIT header is the 12-byte form with the checksum byte chosen so that the header adds up to 0;
//   - no real VBIOS dump was available, so nothing here is checked against a real board.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Utility/ArrayView.hpp"

namespace nvvbiostest {

struct Token {
  uint8_t id, version;
  uint16_t length;
  uint32_t offset;
};

class VbiosBuilder {
 public:
  explicit VbiosBuilder(size_t size = 0x10000) : rom(size, 0) {}

  void u8(size_t at, uint8_t v) { grow(at + 1); rom[at] = v; }
  void u16(size_t at, uint16_t v) { u8(at, static_cast<uint8_t>(v)); u8(at + 1, static_cast<uint8_t>(v >> 8)); }
  void u32(size_t at, uint32_t v) { u16(at, static_cast<uint16_t>(v)); u16(at + 2, static_cast<uint16_t>(v >> 16)); }
  void bytes(size_t at, std::initializer_list<uint8_t> list) {
    for (uint8_t b : list) u8(at++, b);
  }
  void text(size_t at, const char* s) {
    while (*s) u8(at++, static_cast<uint8_t>(*s++));
  }

  // An image at `base` of `units` x 512 bytes. The PCIR is at base + pcir_rel (0x18-byte structure, length field 0x18).
  void image(size_t base, uint16_t units, uint8_t type, bool last, size_t pcir_rel = 0x40, uint16_t device = 0x1234) {
    u16(base, 0xAA55);
    u16(base + 0x18, static_cast<uint16_t>(pcir_rel));
    const size_t p = base + pcir_rel;
    u32(p, 0x52494350);   // "PCIR"
    u16(p + 0x04, 0x10de);
    u16(p + 0x06, device);
    u16(p + 0x0a, 0x18);
    u8(p + 0x0c, 3);
    bytes(p + 0x0d, {0x00, 0x00, 0x03});
    u16(p + 0x10, units);
    u16(p + 0x12, 0x0001);
    u8(p + 0x14, type);
    u8(p + 0x15, last ? 0x80 : 0x00);
  }
  // The NPDE after that image's PCIR.
  void npde(size_t base, uint16_t units, bool last, size_t pcir_rel = 0x40) {
    const size_t at = (base + pcir_rel + 0x18 + 0x0f) & ~size_t{0x0f};
    u32(at, 0x4544504E);
    u16(at + 4, 0x0101);
    u16(at + 6, 0x0b);
    u16(at + 8, units);
    u8(at + 0x0a, last ? 0x80 : 0x00);
  }

  // A BIT header at `at` with the given tokens (6- or 8-byte form).
  void bit(size_t at, const std::vector<Token>& tokens, uint8_t token_size = 6) {
    bytes(at, {0xff, 0xb8, 'B', 'I', 'T', 0x00});
    u16(at + 6, 0x0100);
    u8(at + 8, 12);
    u8(at + 9, token_size);
    u8(at + 10, static_cast<uint8_t>(tokens.size()));
    u8(at + 11, 0);
    uint8_t sum = 0;
    for (size_t i = 0; i < 12; ++i) sum = static_cast<uint8_t>(sum + rom[at + i]);
    u8(at + 11, static_cast<uint8_t>(0x100 - sum));
    size_t t = at + 12;
    for (const Token& token : tokens) {
      u8(t, token.id);
      u8(t + 1, token.version);
      u16(t + 2, token.length);
      if (token_size == 8) u32(t + 4, token.offset);
      else u16(t + 4, static_cast<uint16_t>(token.offset));
      t += token_size;
    }
  }

  // A BMP header at `at` of version major.minor, checksummed.
  void bmp(size_t at, uint8_t major, uint8_t minor) {
    bytes(at, {0xff, 0x7f, 'N', 'V', 0x00, major, minor, 0});
    uint8_t sum = 0;
    for (size_t i = 0; i < 8; ++i) sum = static_cast<uint8_t>(sum + rom[at + i]);
    u8(at + 7, static_cast<uint8_t>(0x100 - sum));
  }

  // Makes the `size` bytes at `base` add up to 0 by setting the byte at `pad`.
  void fix_checksum(size_t base, size_t size, size_t pad) {
    u8(pad, 0);
    uint8_t sum = 0;
    for (size_t i = 0; i < size; ++i) sum = static_cast<uint8_t>(sum + rom[base + i]);
    u8(pad, static_cast<uint8_t>(0x100 - sum));
  }

  ConstByteView view() const { return ConstByteView(rom.data(), rom.size()); }

  std::vector<uint8_t> rom;

 private:
  void grow(size_t size) {
    if (rom.size() < size) rom.resize(size, 0);
  }
};

}  // namespace nvvbiostest
