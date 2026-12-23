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

// Host tests only: made-up Falcon engine images in the layout of docs/Hardware/Nvidia/Tegra.md 8.2 (no real firmware is in the tree), and a firmware
// source that counts reads.
//
// The image: bin header (with VIC's two FCE words), the OS header at 0x40, the FCE header at 0x60, the payload at 0x100 with the code at +0 (0x180
// bytes) and the data at +0x200 (0x300 bytes), the FCE data at 0x700 (0x40 bytes). Every payload byte is a pattern of its offset, so a test can find
// which part of the image landed where.
#pragma once
#include <stdint.h>
#include <map>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"

namespace drivertest {

struct FalconImageLayout {
  uint32_t magic = 0x10de, version = 1;
  uint32_t os_header = 0x40, os_data = 0x100;
  uint32_t code_offset = 0, code_size = 0x180, data_offset = 0x200, data_size = 0x300;
  bool vic = true;
  uint32_t fce_header = 0x60, fce_data = 0x700, fce_size = 0x40;   // fce_data 0 or 0xa5a5a5a5: no FCE
  uint32_t padding = 0;                                              // bytes past the size field
};

inline void put_le32(std::vector<uint8_t>& bytes, uint32_t offset, uint32_t value) {
  if (bytes.size() < offset + 4) bytes.resize(offset + 4);
  for (int i = 0; i < 4; ++i) bytes[offset + i] = static_cast<uint8_t>(value >> (8 * i));
}

inline uint8_t image_pattern(uint32_t offset) { return static_cast<uint8_t>(offset * 7 + (offset >> 8) + 1); }

inline std::vector<uint8_t> make_falcon_image(const FalconImageLayout& l = FalconImageLayout()) {
  uint32_t size = l.os_data + l.data_offset + l.data_size;
  if (l.vic && l.fce_data != 0 && l.fce_data != 0xa5a5a5a5u && l.fce_data + l.fce_size > size) size = l.fce_data + l.fce_size;
  std::vector<uint8_t> bytes(size + l.padding);
  for (uint32_t i = 0x100; i < bytes.size(); ++i) bytes[i] = image_pattern(i);
  put_le32(bytes, 0, l.magic);
  put_le32(bytes, 4, l.version);
  put_le32(bytes, 8, size);
  put_le32(bytes, 12, l.os_header);
  put_le32(bytes, 16, l.os_data);
  put_le32(bytes, 20, size - l.os_data);
  if (l.vic) {
    put_le32(bytes, 24, l.fce_header);
    put_le32(bytes, 28, l.fce_data);
    put_le32(bytes, l.fce_header + 0, 0);
    put_le32(bytes, l.fce_header + 4, 0);
    put_le32(bytes, l.fce_header + 8, l.fce_size);
  }
  put_le32(bytes, l.os_header + 0, l.code_offset);
  put_le32(bytes, l.os_header + 4, l.code_size);
  put_le32(bytes, l.os_header + 8, l.data_offset);
  put_le32(bytes, l.os_header + 12, l.data_size);
  return bytes;
}

// A RISC-V image of `bytes` bytes and its descriptor: 74 reserved words, then data offset/size, code offset/size.
inline std::vector<uint8_t> make_riscv_descriptor(uint32_t data_offset, uint32_t data_size, uint32_t code_offset, uint32_t code_size) {
  std::vector<uint8_t> d(78 * 4);
  for (uint32_t i = 0; i < 74; ++i) put_le32(d, i * 4, 0xdead0000u + i);
  put_le32(d, 74 * 4, data_offset);
  put_le32(d, 75 * 4, data_size);
  put_le32(d, 76 * 4, code_offset);
  put_le32(d, 77 * 4, code_size);
  return d;
}
inline std::vector<uint8_t> make_riscv_image(uint32_t bytes) {
  std::vector<uint8_t> image(bytes);
  for (uint32_t i = 0; i < bytes; ++i) image[i] = image_pattern(i);
  return image;
}

// Images by name, with a count of reads per name.
class CountingFirmware final : public hardware::driver::IFirmwareSource {
 public:
  std::map<std::string, std::vector<uint8_t>> images;
  std::map<std::string, int> reads;
  bool read(StringView name, ByteBuffer& out) override {
    const std::string key(name.data(), name.size());
    ++reads[key];
    auto it = images.find(key);
    if (it == images.end()) return false;
    out.clear();
    return out.append(ConstByteView(it->second.data(), it->second.size()));
  }
};

}  // namespace drivertest
