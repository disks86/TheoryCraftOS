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

// A synthetic NV50-family video BIOS for the Nv50 tests, built from the byte layouts of docs/Hardware/Nvidia/VideoBios.md (section 6:
// image chain, BIT, init tables, DCB 4.0, GPIO 4.0; section 12: the IED table) and VideoBios.InitOpcodes.md (ZM_REG 0x7a, DONE 0x71),
// independently of the unit and of the VideoBios unit's parsers.
//
// Assumptions of this builder:
//  - one PC-AT image (type 0x00, last) of 16 KiB with its byte sum made 0, the PCIR at +0x40;
//  - a 12-byte BIT header with 6-byte tokens: 'i' (version), 'I' v1 (init table, 16 bytes so the private boot script counts), 'U' v1
//    (IED table);
//  - a DCB 4.0 with a 23-byte header (I2C pointer 0: no CCB), one TMDS output on OR index 1, its GPIO table (version 0x40, one entry);
//  - IED table version 0x21 with one output entry whose type and mask are the DCB output's hasht/hashm as section 6 defines them;
//  - no real NV50 VBIOS dump was available: nothing here is checked against a real board.
#pragma once
#include <stdint.h>
#include <vector>

namespace nv50test {

struct Nv50VbiosLayout {
  static constexpr uint32_t kBit = 0x100, kVersion = 0x180, kInit = 0x200, kIedPointer = 0x240, kScriptTable = 0x300;
  static constexpr uint32_t kScript0 = 0x400, kScript1 = 0x440, kPrivate = 0x480, kOutputScript = 0x4c0;
  static constexpr uint32_t kDcb = 0x600, kGpio = 0x6e0, kIed = 0x700, kIedOutput = 0x740;
  static constexpr uint32_t kSize = 0x4000;

  bool init_token = true;          // BIT 'I'
  bool private_script = true;      // init table +0x0e
  bool second_script = true;       // script table entry 1
  bool dcb = true;                 // DCB + GPIO + IED
  // The script bodies (ZM_REG register/value pairs; each ends with DONE). An entry with reg 0xffffffff writes the raw byte `value` (an
  // opcode that is not defined, to make the script fail).
  struct Write { uint32_t reg, value; };
  std::vector<Write> script0 = {{0x001580, 0x11}};
  std::vector<Write> script1 = {{0x001584, 0x22}};
  std::vector<Write> private_writes = {{0x001588, 0x33}};
  std::vector<Write> output_writes = {{0x40612000, 0x77}};   // bit 30: + OR index x 0x800 (VideoBios address modifiers)
  uint32_t gpio_entry = 0x01001003;   // line 3, function 0x10, log[0] = 0, log[1] = 0, default (bit 24) set
};

class Nv50VbiosImage {
 public:
  explicit Nv50VbiosImage(const Nv50VbiosLayout& layout = Nv50VbiosLayout()) : rom(Nv50VbiosLayout::kSize, 0) { build(layout); }

  void u8(uint32_t at, uint8_t v) { if (at < rom.size()) rom[at] = v; }
  void u16(uint32_t at, uint16_t v) { u8(at, static_cast<uint8_t>(v)); u8(at + 1, static_cast<uint8_t>(v >> 8)); }
  void u32(uint32_t at, uint32_t v) { u16(at, static_cast<uint16_t>(v)); u16(at + 2, static_cast<uint16_t>(v >> 16)); }
  // Makes the 8-bit sum of the whole image 0 (the PC-AT checksum, VideoBios section 6) through the last byte.
  void fix_checksum() {
    rom.back() = 0;
    uint8_t sum = 0;
    for (uint8_t b : rom) sum = static_cast<uint8_t>(sum + b);
    rom.back() = static_cast<uint8_t>(0x100 - sum);
  }
  uint32_t word(uint32_t at) const {
    uint32_t v = 0;
    for (uint32_t i = 0; i < 4; ++i) v |= at + i < rom.size() ? uint32_t{rom[at + i]} << (8 * i) : 0;
    return v;
  }

  std::vector<uint8_t> rom;

 private:
  using L = Nv50VbiosLayout;

  void script(uint32_t at, const std::vector<L::Write>& writes) {
    for (const L::Write& w : writes) {
      if (w.reg == 0xffffffffu) {
        u8(at++, static_cast<uint8_t>(w.value));
        continue;
      }
      u8(at, 0x7a);   // ZM_REG: u32 register, u32 value
      u32(at + 1, w.reg);
      u32(at + 5, w.value);
      at += 9;
    }
    u8(at, 0x71);   // DONE
  }

  void build(const L& l) {
    // Image header and PCIR (section 6 "Image chain").
    u16(0, 0xaa55);
    u16(0x18, 0x40);
    u32(0x40, 0x52494350);
    u16(0x44, 0x10de);
    u16(0x46, 0x0400);
    u16(0x4a, 0x18);
    u8(0x4c, 3);
    u8(0x4f, 0x03);                                  // class 0x030000
    u16(0x50, static_cast<uint16_t>(L::kSize / 512));
    u8(0x54, 0x00);                                  // PC-AT
    u8(0x55, 0x80);                                  // last image

    // BIT (section 6 "Finding BIT tokens").
    const uint8_t count = static_cast<uint8_t>(1 + (l.init_token ? 1 : 0) + (l.dcb ? 1 : 0));
    const uint8_t header[12] = {0xff, 0xb8, 'B', 'I', 'T', 0x00, 0x00, 0x01, 12, 6, count, 0};
    uint8_t sum = 0;
    for (uint32_t i = 0; i < 12; ++i) {
      u8(L::kBit + i, header[i]);
      sum = static_cast<uint8_t>(sum + header[i]);
    }
    u8(L::kBit + 11, static_cast<uint8_t>(0x100 - sum));
    uint32_t t = L::kBit + 12;
    auto token = [&](uint8_t id, uint8_t version, uint16_t length, uint16_t offset) {
      u8(t, id);
      u8(t + 1, version);
      u16(t + 2, length);
      u16(t + 4, offset);
      t += 6;
    };
    token('i', 0, 5, static_cast<uint16_t>(L::kVersion));
    if (l.init_token) token('I', 1, 0x10, static_cast<uint16_t>(L::kInit));
    if (l.dcb) token('U', 1, 4, static_cast<uint16_t>(L::kIedPointer));
    // VBIOS 60.84.12.00.01 (micro, minor, chip, major, patch).
    u8(L::kVersion + 0, 0x00);
    u8(L::kVersion + 1, 0x12);
    u8(L::kVersion + 2, 0x84);
    u8(L::kVersion + 3, 0x60);
    u8(L::kVersion + 4, 0x01);

    // Init table (section 6 "Init tables"): the script table and the private boot script.
    u16(L::kInit + 0x00, static_cast<uint16_t>(L::kScriptTable));
    if (l.private_script) u16(L::kInit + 0x0e, static_cast<uint16_t>(L::kPrivate));
    u16(L::kScriptTable + 0, static_cast<uint16_t>(L::kScript0));
    if (l.second_script) u16(L::kScriptTable + 2, static_cast<uint16_t>(L::kScript1));
    script(L::kScript0, l.script0);
    script(L::kScript1, l.script1);
    script(L::kPrivate, l.private_writes);
    script(L::kOutputScript, l.output_writes);

    if (l.dcb) {
      // DCB 4.0 (section 6 "DCB"): version, header length 23, one entry of 8 bytes, I2C pointer 0, signature, GPIO pointer.
      u16(0x36, static_cast<uint16_t>(L::kDcb));
      u8(L::kDcb + 0, 0x40);
      u8(L::kDcb + 1, 23);
      u8(L::kDcb + 2, 1);
      u8(L::kDcb + 3, 8);
      u16(L::kDcb + 4, 0);
      u32(L::kDcb + 6, 0x4edcbdcb);
      u16(L::kDcb + 0x0a, static_cast<uint16_t>(L::kGpio));
      // TMDS (type 2), I2C 1, heads 3, connector 1, bus 1, on chip, OR mask 2 (OR index 1); word 1 = 0 (link 0).
      u32(L::kDcb + 23, 0x02011312);
      u32(L::kDcb + 27, 0x00000000);
      // GPIO table 4.0: version, header length 4, one entry of 4 bytes.
      u8(L::kGpio + 0, 0x40);
      u8(L::kGpio + 1, 4);
      u8(L::kGpio + 2, 1);
      u8(L::kGpio + 3, 4);
      u32(L::kGpio + 4, l.gpio_entry);
      // IED (section 12): BIT 'U' +0 points at it; version 0x21, header 5, entry 2, one entry, output headers of 12 bytes.
      u16(L::kIedPointer, static_cast<uint16_t>(L::kIed));
      u8(L::kIed + 0, 0x21);
      u8(L::kIed + 1, 5);
      u8(L::kIed + 2, 2);
      u8(L::kIed + 3, 1);
      u8(L::kIed + 4, 0x0c);
      u16(L::kIed + 5, static_cast<uint16_t>(L::kIedOutput));
      // hasht = location << 4 | type = 0x0002; hashm = heads << 8 | link << 6 | OR mask = 0x0302.
      u16(L::kIedOutput + 0, 0x0002);
      u16(L::kIedOutput + 2, 0x0302);
      u8(L::kIedOutput + 4, 0);
      u8(L::kIedOutput + 5, 0);
      u16(L::kIedOutput + 6, static_cast<uint16_t>(L::kOutputScript));
    }
    fix_checksum();
  }
};

}  // namespace nv50test
