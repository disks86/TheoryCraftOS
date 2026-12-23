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

// Test fixtures for the VBT and the OpRegion (DisplayLegacy.md section 8, the formats of DisplaySkylakeAndLater.md 8.6 and
// DisplaySkylakeAndLater.Vbt.md):
//
// - VbtBuilder: writes a VBT byte by byte from the layout of the companion (a 48-byte VBT header with "$VBT", vbt_size and bdb_offset,
//   a 22-byte BDB header with "BIOS_DATA_BLOCK", version, header size 22 and bdb_size, then the blocks with their 3-byte headers).
//   Block contents are written with put8/put16/put32 at offsets of the structure; every offset in the tests is taken from the
//   companion's tables by hand, so the test does not check the generated layout against itself.
// - FakeMemorySpace: plain memory behind IRegisterSpace (any width at any offset, little endian), for the OpRegion and the RVDA VBT.
#pragma once
#include <stdint.h>
#include <string.h>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace intel_display_legacy_test {

struct VbtBlock {
  uint8_t id;
  std::vector<uint8_t> data;
  void put8(size_t at, uint32_t v) { grow(at + 1); data[at] = static_cast<uint8_t>(v); }
  void put16(size_t at, uint32_t v) { put8(at, v); put8(at + 1, v >> 8); }
  void put32(size_t at, uint32_t v) { put16(at, v); put16(at + 2, v >> 16); }
  void grow(size_t n) {
    if (data.size() < n) data.resize(n, 0);
  }
};

inline std::vector<uint8_t> build_vbt(uint16_t version, const std::vector<VbtBlock>& blocks, uint32_t bdb_offset = 48) {
  std::vector<uint8_t> out(bdb_offset + 22, 0);
  memcpy(out.data(), "$VBT GMCH          ", 20);
  memcpy(out.data() + bdb_offset, "BIOS_DATA_BLOCK ", 16);
  out[bdb_offset + 0x10] = static_cast<uint8_t>(version);
  out[bdb_offset + 0x11] = static_cast<uint8_t>(version >> 8);
  out[bdb_offset + 0x12] = 22;
  for (const VbtBlock& b : blocks) {
    out.push_back(b.id);
    out.push_back(static_cast<uint8_t>(b.data.size()));
    out.push_back(static_cast<uint8_t>(b.data.size() >> 8));
    out.insert(out.end(), b.data.begin(), b.data.end());
  }
  const size_t bdb_size = out.size() - bdb_offset;
  out[bdb_offset + 0x14] = static_cast<uint8_t>(bdb_size);
  out[bdb_offset + 0x15] = static_cast<uint8_t>(bdb_size >> 8);
  out[0x18] = static_cast<uint8_t>(out.size());
  out[0x19] = static_cast<uint8_t>(out.size() >> 8);
  out[0x1C] = static_cast<uint8_t>(bdb_offset);
  out[0x1D] = static_cast<uint8_t>(bdb_offset >> 8);
  return out;
}

class FakeMemorySpace final : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeMemorySpace(size_t bytes) : memory(bytes, 0) {}
  std::vector<uint8_t> memory;
  uint32_t reads = 0, writes = 0;

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    ++reads;
    if (offset > memory.size() || memory.size() - offset < bytes) return ~uint64_t{0};
    uint64_t v = 0;
    for (uint8_t i = 0; i < bytes; ++i) v |= uint64_t{memory[offset + i]} << (8 * i);
    return v;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    ++writes;
    if (offset > memory.size() || memory.size() - offset < bytes) return;
    for (uint8_t i = 0; i < bytes; ++i) memory[offset + i] = static_cast<uint8_t>(value >> (8 * i));
  }
  uint64_t length() const override { return memory.size(); }

  void put8(size_t at, uint32_t v) { memory.at(at) = static_cast<uint8_t>(v); }
  void put32(size_t at, uint32_t v) {
    for (int i = 0; i < 4; ++i) put8(at + i, v >> (8 * i));
  }
  void put64(size_t at, uint64_t v) {
    put32(at, static_cast<uint32_t>(v));
    put32(at + 4, static_cast<uint32_t>(v >> 32));
  }
  uint32_t get32(size_t at) const {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t{memory.at(at + i)} << (8 * i);
    return v;
  }
};

}  // namespace intel_display_legacy_test
