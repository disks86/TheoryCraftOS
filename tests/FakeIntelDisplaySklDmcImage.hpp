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

// Builds DMC firmware packages in the layout of docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.3 (CSS header, package header,
// DMC images with a version 1 or version 3 header) for IntelDisplaySklDmcTest. Made-up contents: payload dwords are a counter, the
// MMIO pairs are what each test asks for.
#pragma once
#include <stdint.h>
#include <vector>

namespace drivertest {

struct FakeDmcProgram {
  uint8_t header_version = 3;
  uint32_t start = 0x80000;                  // ignored for version 1 (always 0x80000)
  uint32_t payload_dwords = 4;
  uint32_t firmware_version = 0x00020010;
  std::vector<uint32_t> mmio_address, mmio_data;
  uint8_t header_length_override = 0;        // 0: the right length
  uint32_t signature = 0x40403E3E;
  uint32_t mmio_count_override = 0xFFFFFFFF; // anything else: written instead of the real count
};

struct FakeDmcEntry {
  uint8_t dmc_id = 0;
  char letter = '*', digit = '*';
  int program = 0;                           // index into the programs, or -1 for offset 0xFFFFFFFF
};

class FakeDmcPackage {
 public:
  uint8_t package_version = 2;
  uint32_t css_header_dwords = 32;
  uint32_t css_version = 0x00020010;
  uint32_t entry_count_override = 0xFFFFFFFF;
  uint8_t package_length_override = 0;
  std::vector<FakeDmcEntry> entries;
  std::vector<FakeDmcProgram> programs;

  std::vector<uint8_t> build() const {
    std::vector<uint8_t> out(128, 0);
    put32(out, 0, 9);   // module type
    put32(out, 4, css_header_dwords);
    put32(out, 0x58, css_version);
    const uint32_t max_entries = package_version == 1 ? 20 : 32;
    const uint32_t package_bytes = 16 + 12 * max_entries;
    std::vector<uint8_t> package(package_bytes, 0);
    package[0] = package_length_override ? package_length_override : uint8_t(package_bytes / 4);
    package[1] = package_version;
    put32(package, 12, entry_count_override != 0xFFFFFFFF ? entry_count_override : uint32_t(entries.size()));
    // Images first, to learn their offsets.
    std::vector<uint8_t> images;
    std::vector<uint32_t> offsets;
    for (const FakeDmcProgram& p : programs) {
      offsets.push_back(uint32_t(images.size() / 4));
      const std::vector<uint8_t> image = build_program(p);
      images.insert(images.end(), image.begin(), image.end());
    }
    for (size_t i = 0; i < entries.size() && i < max_entries; ++i) {
      const FakeDmcEntry& e = entries[i];
      const size_t at = 16 + 12 * i;
      package[at + 1] = e.dmc_id;
      package[at + 2] = uint8_t(e.letter);
      package[at + 3] = uint8_t(e.digit);
      put32(package, at + 4, e.program < 0 ? 0xFFFFFFFFu : offsets[size_t(e.program)]);
    }
    out.insert(out.end(), package.begin(), package.end());
    out.insert(out.end(), images.begin(), images.end());
    return out;
  }

  static std::vector<uint8_t> build_program(const FakeDmcProgram& p) {
    const bool v1 = p.header_version == 1;
    const uint32_t header_bytes = v1 ? 128 : 256;
    std::vector<uint8_t> out(header_bytes, 0);
    put32(out, 0, p.signature);
    out[4] = p.header_length_override ? p.header_length_override : uint8_t(v1 ? 128 : 64);
    out[5] = p.header_version;
    put32(out, 12, p.payload_dwords);
    put32(out, 16, p.firmware_version);
    const uint32_t count = p.mmio_count_override != 0xFFFFFFFF ? p.mmio_count_override : uint32_t(p.mmio_address.size());
    const uint32_t count_at = v1 ? 20 : 92, address_at = v1 ? 24 : 96, data_at = v1 ? 56 : 176, max = v1 ? 8 : 20;
    if (!v1) put32(out, 20, p.start);
    put32(out, count_at, count);
    for (size_t i = 0; i < p.mmio_address.size() && i < max; ++i) {
      put32(out, address_at + 4 * i, p.mmio_address[i]);
      put32(out, data_at + 4 * i, p.mmio_data[i]);
    }
    const char name[] = "fake_dmc.bin";
    for (size_t i = 0; i + 1 < sizeof(name); ++i) out[(v1 ? 88 : 60) + i] = uint8_t(name[i]);
    for (uint32_t i = 0; i < p.payload_dwords; ++i) {
      const size_t at = out.size();
      out.resize(at + 4);
      put32(out, at, 0xD0000000u + i);
    }
    return out;
  }

  static void put32(std::vector<uint8_t>& out, size_t at, uint32_t value) {
    for (int i = 0; i < 4; ++i) out[at + size_t(i)] = uint8_t(value >> (8 * i));
  }
};

}  // namespace drivertest
