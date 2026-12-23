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

// Firmware files for the GuC/HuC/GSC tests, built byte by byte from the layouts of docs/Hardware/Intel/GuCHuC.md 8.2 and 8.3 (not from the
// unit's parser): a CSS image, a new-style HuC file (CPD with "HUCP.man" and "huc_fw"), and a GSC file (layout pointers, BPDT, GSC_RBE
// sub-partition, CPD, "RBEP.man"). No real firmware is redistributable here; real files from linux-firmware were never parsed by these tests.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>

namespace drivertest {

struct ImageBytes {
  std::vector<uint8_t> bytes;
  void put32(size_t offset, uint32_t v) {
    if (bytes.size() < offset + 4) bytes.resize(offset + 4, 0);
    for (int i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(v >> (8 * i));
  }
  void put16(size_t offset, uint16_t v) {
    if (bytes.size() < offset + 2) bytes.resize(offset + 2, 0);
    bytes[offset] = static_cast<uint8_t>(v);
    bytes[offset + 1] = static_cast<uint8_t>(v >> 8);
  }
  void put8(size_t offset, uint8_t v) {
    if (bytes.size() < offset + 1) bytes.resize(offset + 1, 0);
    bytes[offset] = v;
  }
  void put_name(size_t offset, const std::string& name) {
    for (size_t i = 0; i < 12; ++i) put8(offset + i, i < name.size() ? static_cast<uint8_t>(name[i]) : 0);
  }
  void append(const std::vector<uint8_t>& other) { bytes.insert(bytes.end(), other.begin(), other.end()); }
};

struct CssSpec {
  uint32_t ucode_dwords = 64;
  uint32_t key_dwords = 64;        // 2048-bit signature
  uint32_t modulus_dwords = 64;
  uint32_t exponent_dwords = 1;
  bool include_modulus_and_exponent = true;
  uint32_t release = (70u << 16) | (44u << 8) | 1;
  uint32_t submission = (1u << 16) | (14u << 8) | 0;
  uint32_t private_data = 0x8000;
  uint32_t module_type = 6, vendor = 0x8086;
};

// A CSS image: header, code (byte i = i & 0xFF ^ 0x5A), signature (byte i = 0xA0 + i), modulus and exponent (0xEE).
inline std::vector<uint8_t> make_css(const CssSpec& spec = CssSpec()) {
  ImageBytes image;
  const uint32_t header_dw = 32 + spec.key_dwords + spec.modulus_dwords + spec.exponent_dwords;
  image.put32(0x00, spec.module_type);
  image.put32(0x04, header_dw);
  image.put32(0x08, 0x10000);
  image.put32(0x10, spec.vendor);
  image.put32(0x14, 0x20261222);
  image.put32(0x18, spec.ucode_dwords + header_dw);
  image.put32(0x1C, spec.key_dwords);
  image.put32(0x20, spec.modulus_dwords);
  image.put32(0x24, spec.exponent_dwords);
  image.put32(0x28, 0x00121530);
  image.put32(0x40, spec.release);
  image.put32(0x44, spec.submission);
  image.put32(0x74, 0x80000003);
  image.put32(0x78, spec.private_data);
  image.put32(0x7C, 0x7D550001);
  image.bytes.resize(128, 0);
  for (uint32_t i = 0; i < spec.ucode_dwords * 4; ++i) image.bytes.push_back(static_cast<uint8_t>((i & 0xFF) ^ 0x5A));
  for (uint32_t i = 0; i < spec.key_dwords * 4; ++i) image.bytes.push_back(static_cast<uint8_t>(0xA0 + i));
  if (spec.include_modulus_and_exponent)
    for (uint32_t i = 0; i < (spec.modulus_dwords + spec.exponent_dwords) * 4; ++i) image.bytes.push_back(0xEE);
  return image.bytes;
}

// A 128-byte manifest with fw_version major.minor.hotfix.build.
inline std::vector<uint8_t> make_manifest(uint16_t major, uint16_t minor, uint16_t hotfix, uint16_t build, uint32_t security = 3) {
  ImageBytes m;
  m.put32(0x00, 4);       // header_type: manifest
  m.put32(0x04, 32);      // header_length in dwords: the 128 fixed bytes
  m.put32(0x08, 0x10000);
  m.put32(0x10, 0x8086);
  m.put32(0x18, 32);
  m.put16(0x24, major);
  m.put16(0x26, minor);
  m.put16(0x28, hotfix);
  m.put16(0x2A, build);
  m.put32(0x2C, security);
  m.put32(0x78, 96);
  m.put32(0x7C, 1);
  m.bytes.resize(128, 0);
  return m.bytes;
}

struct CpdEntrySpec {
  std::string name;
  std::vector<uint8_t> data;
  bool compressed = false;
};

// A CPD with its entries' data laid out after the table, each 16-byte aligned. Offsets are from the start of the CPD.
inline std::vector<uint8_t> make_cpd(const std::vector<CpdEntrySpec>& entries, uint32_t partition = 0x50435548) {
  ImageBytes cpd;
  cpd.put32(0, 0x44504324);
  cpd.put32(4, static_cast<uint32_t>(entries.size()));
  cpd.put8(8, 2);
  cpd.put8(9, 1);
  cpd.put8(10, 20);
  cpd.put8(11, 0);
  cpd.put32(12, partition);
  cpd.put32(16, 0);
  size_t data_at = 20 + entries.size() * 24;
  data_at = (data_at + 15) & ~size_t{15};
  for (size_t i = 0; i < entries.size(); ++i) {
    const size_t e = 20 + i * 24;
    cpd.put_name(e, entries[i].name);
    cpd.put32(e + 12, static_cast<uint32_t>(data_at) | (entries[i].compressed ? (1u << 25) : 0));
    cpd.put32(e + 16, static_cast<uint32_t>(entries[i].data.size()));
    cpd.put32(e + 20, 0);
    if (cpd.bytes.size() < data_at) cpd.bytes.resize(data_at, 0);
    cpd.bytes.insert(cpd.bytes.end(), entries[i].data.begin(), entries[i].data.end());
    data_at = (cpd.bytes.size() + 15) & ~size_t{15};
  }
  return cpd.bytes;
}

// A Meteor Lake style HuC file: CPD with the manifest and a CSS image as "huc_fw" (or bare code when `code_only`).
inline std::vector<uint8_t> make_huc_cpd(bool code_only = false, const CssSpec& spec = CssSpec()) {
  std::vector<uint8_t> code = code_only ? std::vector<uint8_t>(512, 0xC0) : make_css(spec);
  return make_cpd({{"HUCP.man", make_manifest(8, 5, 4, 0)}, {"huc_fw", code}, {"huc_fw.met", std::vector<uint8_t>(16, 1)}});
}

// Where the GSC builder put things.
struct GscLayout {
  uint32_t boot1_offset = 0, boot1_size = 0, rbe_offset = 0, rbe_size = 0;
};

// A GSC file: 80-byte layout pointers, then boot1 = BPDT (with a dummy type-0 entry and the GSC_RBE entry) followed by the RBE CPD.
inline std::vector<uint8_t> make_gsc(GscLayout* where = nullptr, uint16_t major = 102, uint16_t minor = 0, uint16_t hotfix = 10, uint16_t build = 1878) {
  const std::vector<uint8_t> rbe = make_cpd({{"RBEP.man", make_manifest(major, minor, hotfix, build, 7)}, {"rbe", std::vector<uint8_t>(64, 0x33)}}, 0x50454252);
  const uint32_t boot1_offset = 0x100;
  const uint32_t bpdt_bytes = 24 + 2 * 12;
  const uint32_t rbe_at = 0x40;   // from boot1's start
  ImageBytes f;
  f.bytes.resize(boot1_offset, 0);
  for (int i = 0; i < 16; ++i) f.put8(i, 0x90);
  f.put16(0x10, 64);
  f.put8(0x12, 1);
  f.put32(0x14, 0x12345678);
  f.put32(0x18, 0x1000);
  f.put32(0x1C, 0x10);
  f.put32(0x20, boot1_offset);
  const uint32_t boot1_size = rbe_at + static_cast<uint32_t>(rbe.size()) + 32;
  f.put32(0x24, boot1_size);
  // BPDT
  f.put32(boot1_offset + 0, 0x000055AA);
  f.put16(boot1_offset + 4, 2);
  f.put8(boot1_offset + 6, 1);
  f.put8(boot1_offset + 7, 0);
  f.put32(boot1_offset + 8, 0);
  f.put32(boot1_offset + 12, 0x1);
  f.put32(boot1_offset + 24, 0);                // entry 0: type 0
  f.put32(boot1_offset + 28, bpdt_bytes);
  f.put32(boot1_offset + 32, 8);
  f.put32(boot1_offset + 36, 1 | (1u << 18));   // entry 1: GSC_RBE, code sub-partition
  f.put32(boot1_offset + 40, rbe_at);
  f.put32(boot1_offset + 44, static_cast<uint32_t>(rbe.size()));
  f.bytes.resize(boot1_offset + rbe_at, 0);
  f.append(rbe);
  f.bytes.resize(boot1_offset + boot1_size, 0);
  if (where) *where = GscLayout{boot1_offset, boot1_size, boot1_offset + rbe_at, static_cast<uint32_t>(rbe.size())};
  return f.bytes;
}

}  // namespace drivertest
