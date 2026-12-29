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

// A synthetic NV30/NV40 video BIOS for the Nv30 tests, built from the byte layouts of docs/Hardware/Nvidia/VideoBios.md (section 6: image
// chain, BIT, init tables, BIT 'M') and VideoBios.InitOpcodes.md (ZM_REG 0x7a, PLL 0x79, COMPUTE_MEM 0x63, DONE 0x71), independently of
// the VideoBios unit's parsers.
//
// Assumptions of this builder:
//  - one PC-AT image (type 0x00, last) of 16 KiB with its byte sum made 0, the PCIR at +0x40;
//  - a 12-byte BIT header with 6-byte tokens: 'i' (version, chip byte = the chipset), 'I' v1 (init table, 16 bytes), 'M' v1 (13 bytes,
//    +0 the memory reset script);
//  - no DCB unless `dcb_crt` (then a DCB 3.0 at 0x500 pointed to by ROM 0x36: a 10-byte header with the 0x4edcbdcb signature and no
//    CCB, GPIO or connector table, and one analog output on OR A, either head, connector 0, no DDC, 400 MHz), no PLL limits table (the
//    VideoBios fall-back limits apply);
//  - no real NV30/NV40 VBIOS dump was available: nothing here is checked against a real board.
#pragma once
#include <stdint.h>
#include <vector>

namespace nv30test {

struct Nv30VbiosLayout {
  static constexpr uint32_t kBit = 0x100, kVersion = 0x180, kInit = 0x200, kMemory = 0x240, kScriptTable = 0x300;
  static constexpr uint32_t kScript0 = 0x400, kPrivate = 0x480, kReset = 0x4c0;
  static constexpr uint32_t kSize = 0x4000;
  static constexpr uint32_t kDcb = 0x500;

  uint8_t chip = 0x35;             // the VBIOS chip byte
  bool init_token = true;
  bool memory_token = true;
  bool dcb_crt = false;
  // Script 0's opcodes: ZM_REG (reg, value), PLL (reg, 10 kHz) when kind is 'p', COMPUTE_MEM when 'c', a raw byte when 'b'. DONE ends it.
  struct Op {
    char kind;
    uint32_t reg, value;
  };
  std::vector<Op> script0 = {{'z', 0x001580, 0x11}};
  std::vector<Op> private_ops = {{'z', 0x001588, 0x33}};
  std::vector<Op> reset_ops = {{'z', 0x00158c, 0x44}};
};

class Nv30VbiosImage {
 public:
  explicit Nv30VbiosImage(const Nv30VbiosLayout& layout = Nv30VbiosLayout()) : rom(Nv30VbiosLayout::kSize, 0) { build(layout); }

  void u8(uint32_t at, uint8_t v) { if (at < rom.size()) rom[at] = v; }
  void u16(uint32_t at, uint16_t v) { u8(at, static_cast<uint8_t>(v)); u8(at + 1, static_cast<uint8_t>(v >> 8)); }
  void u32(uint32_t at, uint32_t v) { u16(at, static_cast<uint16_t>(v)); u16(at + 2, static_cast<uint16_t>(v >> 16)); }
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
  using L = Nv30VbiosLayout;

  void script(uint32_t at, const std::vector<L::Op>& ops) {
    for (const L::Op& op : ops) {
      switch (op.kind) {
        case 'p':
          u8(at, 0x79);
          u32(at + 1, op.reg);
          u16(at + 5, static_cast<uint16_t>(op.value));
          at += 7;
          break;
        case 'c':
          u8(at++, 0x63);
          break;
        case 'b':
          u8(at++, static_cast<uint8_t>(op.value));
          break;
        default:
          u8(at, 0x7a);
          u32(at + 1, op.reg);
          u32(at + 5, op.value);
          at += 9;
          break;
      }
    }
    u8(at, 0x71);
  }

  void build(const L& l) {
    u16(0, 0xaa55);
    u16(0x18, 0x40);
    u32(0x40, 0x52494350);   // "PCIR"
    u16(0x44, 0x10de);
    u16(0x46, 0x0300);
    u16(0x4a, 0x18);
    u8(0x4c, 3);
    u8(0x4f, 0x03);
    u16(0x50, static_cast<uint16_t>(L::kSize / 512));
    u8(0x54, 0x00);
    u8(0x55, 0x80);

    const uint8_t count = static_cast<uint8_t>(1 + (l.init_token ? 1 : 0) + (l.memory_token ? 1 : 0));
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
    if (l.memory_token) token('M', 1, 0x0d, static_cast<uint16_t>(L::kMemory));
    // VBIOS 05.<chip>.20.00.01 (micro, minor, chip, major, patch).
    u8(L::kVersion + 0, 0x00);
    u8(L::kVersion + 1, 0x20);
    u8(L::kVersion + 2, l.chip);
    u8(L::kVersion + 3, 0x05);
    u8(L::kVersion + 4, 0x01);

    u16(L::kInit + 0x00, static_cast<uint16_t>(L::kScriptTable));
    u16(L::kInit + 0x0e, static_cast<uint16_t>(L::kPrivate));
    u16(L::kScriptTable + 0, static_cast<uint16_t>(L::kScript0));
    script(L::kScript0, l.script0);
    script(L::kPrivate, l.private_ops);
    script(L::kReset, l.reset_ops);
    u16(L::kMemory + 0, static_cast<uint16_t>(L::kReset));
    if (l.dcb_crt) {
      u16(0x36, static_cast<uint16_t>(L::kDcb));
      u8(L::kDcb + 0, 0x30);         // version 3.0
      u8(L::kDcb + 1, 10);           // header length
      u8(L::kDcb + 2, 1);            // entries
      u8(L::kDcb + 3, 8);            // entry length
      u32(L::kDcb + 6, 0x4edcbdcb);
      u32(L::kDcb + 10, 0x010003f0);   // analog, I2C index 0xf (none), heads 0 and 1, connector 0, OR A
      u32(L::kDcb + 14, 0x00000028);   // 40 x 10 MHz
    }
    fix_checksum();
  }
};

}  // namespace nv30test
