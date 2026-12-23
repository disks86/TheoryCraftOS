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

// Builds Video BIOS Tables in the layout of docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.2-8.6.4 (vbt_header, bdb_header,
// blocks, the child device table of block 2) for IntelDisplaySklVbtTest. Made-up boards.
#pragma once
#include <stdint.h>
#include <vector>

namespace drivertest {

// One child_device_config entry, set field by field at the offsets of the Vbt companion.
struct FakeVbtChild {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(44, 0);
  FakeVbtChild& u8(size_t at, uint8_t v) { bytes[at] = v; return *this; }
  FakeVbtChild& u16(size_t at, uint16_t v) { bytes[at] = uint8_t(v); bytes[at + 1] = uint8_t(v >> 8); return *this; }
  FakeVbtChild& set_bits(size_t at, uint32_t value) {   // ORs a little-endian 16-bit value into two bytes
    bytes[at] = uint8_t(bytes[at] | uint8_t(value));
    bytes[at + 1] = uint8_t(bytes[at + 1] | uint8_t(value >> 8));
    return *this;
  }
  FakeVbtChild& handle(uint16_t v) { return u16(0x00, v); }
  FakeVbtChild& type(uint16_t v) { return u16(0x02, v); }
  FakeVbtChild& dvo(uint8_t v) { return u8(0x10, v); }
  FakeVbtChild& ddc(uint8_t v) { return u8(0x13, v); }
  FakeVbtChild& aux(uint8_t v) { return u8(0x19, v); }
};

class FakeVbt {
 public:
  uint16_t bdb_version = 240;
  uint32_t bdb_offset = 48;
  uint16_t vbt_size_override = 0;        // 0: the real size
  uint16_t bdb_size_override = 0;
  uint32_t child_size = 0;               // 0: 44
  std::vector<FakeVbtChild> children;
  bool with_child_table = true;
  std::vector<std::vector<uint8_t>> extra_blocks;   // raw blocks (id, size, data) appended after block 2

  static std::vector<uint8_t> block(uint8_t id, const std::vector<uint8_t>& data) {
    std::vector<uint8_t> out = {id, uint8_t(data.size()), uint8_t(data.size() >> 8)};
    out.insert(out.end(), data.begin(), data.end());
    return out;
  }

  std::vector<uint8_t> build() const {
    std::vector<uint8_t> bdb(22, 0);
    const char signature[] = "BIOS_DATA_BLOCK ";
    for (size_t i = 0; i < 16; ++i) bdb[i] = uint8_t(signature[i]);
    put16(bdb, 0x10, bdb_version);
    put16(bdb, 0x12, 22);
    if (with_child_table) {
      const uint32_t size = child_size ? child_size : 44;
      std::vector<uint8_t> data = {0x02, 0x00, 0x01, 0x00, uint8_t(size)};
      for (const FakeVbtChild& c : children) {
        std::vector<uint8_t> entry = c.bytes;
        entry.resize(size, 0);
        data.insert(data.end(), entry.begin(), entry.end());
      }
      const std::vector<uint8_t> b = block(2, data);
      bdb.insert(bdb.end(), b.begin(), b.end());
    }
    for (const std::vector<uint8_t>& b : extra_blocks) bdb.insert(bdb.end(), b.begin(), b.end());
    put16(bdb, 0x14, bdb_size_override ? bdb_size_override : uint16_t(bdb.size()));
    std::vector<uint8_t> out(bdb_offset, 0);
    const char vbt[] = "$VBT TIGERLAKE";
    for (size_t i = 0; i + 1 < sizeof(vbt) && i < 20; ++i) out[i] = uint8_t(vbt[i]);
    out.insert(out.end(), bdb.begin(), bdb.end());
    put16(out, 0x18, vbt_size_override ? vbt_size_override : uint16_t(out.size()));
    put32(out, 0x1C, bdb_offset);
    return out;
  }

  static void put16(std::vector<uint8_t>& out, size_t at, uint16_t v) {
    out[at] = uint8_t(v);
    out[at + 1] = uint8_t(v >> 8);
  }
  static void put32(std::vector<uint8_t>& out, size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(v >> (8 * i));
  }
};

}  // namespace drivertest
