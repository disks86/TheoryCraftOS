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

// Made-up firmware files for the AmdSi host tests, in the formats of docs/Hardware/AMD/SouthernSeaIslands.md section 8.2: the common
// container (new-format files) and legacy files of big-endian words, with recognisable payload words, served by a MemoryFirmwareSource.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"

namespace amdsitest {

using FirmwareBytes = std::vector<uint8_t>;

inline void firmware_put32(FirmwareBytes& b, uint64_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// The 8.2 container: size 0, header size 4, version 8, ip version 12, ucode_version 16, payload size 20, payload offset 24, the type fields
// from 32, payload words `base` + i at 0x100.
inline FirmwareBytes firmware_container(const std::vector<uint32_t>& fields, uint32_t payload_words, uint32_t ucode_version, uint32_t base) {
  FirmwareBytes b(0x100, 0);
  firmware_put32(b, 4, 32 + 4 * static_cast<uint32_t>(fields.size()));
  firmware_put32(b, 8, 1);
  firmware_put32(b, 12, 6);
  firmware_put32(b, 16, ucode_version);
  firmware_put32(b, 20, payload_words * 4);
  firmware_put32(b, 24, 0x100);
  for (uint32_t i = 0; i < fields.size(); ++i) firmware_put32(b, 32 + 4 * i, fields[i]);
  for (uint32_t i = 0; i < payload_words; ++i) firmware_put32(b, 0x100 + 4 * i, base + i);
  firmware_put32(b, 0, static_cast<uint32_t>(b.size()));
  return b;
}

// A legacy file: big-endian words `base` + i.
inline FirmwareBytes firmware_legacy(uint32_t words, uint32_t base) {
  FirmwareBytes b(uint64_t{words} * 4);
  for (uint32_t i = 0; i < words; ++i) {
    const uint32_t v = base + i;
    b[4 * i] = static_cast<uint8_t>(v >> 24);
    b[4 * i + 1] = static_cast<uint8_t>(v >> 16);
    b[4 * i + 2] = static_cast<uint8_t>(v >> 8);
    b[4 * i + 3] = static_cast<uint8_t>(v);
  }
  return b;
}

struct FirmwareFiles {
  std::vector<std::string> names;
  std::vector<FirmwareBytes> data;
  std::vector<hardware::driver::MemoryFirmwareSource::Image> images;
  void add(const std::string& name, FirmwareBytes bytes) {
    names.push_back(name);
    data.push_back(std::move(bytes));
  }
  hardware::driver::MemoryFirmwareSource source() {
    images.clear();
    for (uint64_t i = 0; i < names.size(); ++i) {
      images.push_back({StringView(names[i].c_str(), names[i].size()), ConstByteView(data[i].data(), data[i].size())});
    }
    return hardware::driver::MemoryFirmwareSource(
        ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images.data(), images.size()));
  }
};

}  // namespace amdsitest
