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

// Byte-addressed memory as an IRegisterSpace (an OpRegion, a ROM, PCI config space), and a model of the firmware side of the ACPI
// OpRegion (docs/Hardware/Intel/DisplaySkylakeAndLater.md 8.6.5): it builds the header and mailboxes at the documented offsets and
// answers SWSCI calls when the driver raises the rising edge of GSSCIE in PCI config SWSCI (0xE8).
//
// Assumptions of this model:
//   - The SMI handler runs within the write that raises it (scic bit 0 is clear when the driver first polls), unless `swsci_hangs`.
//   - The handler writes exit status `swsci_exit` into scic [7:5] and the function's result (from `answer`) into parm.
//   - Only a rising edge of GSSCIE with SCISEL set triggers it; the model records every config write to SWSCI.
#pragma once
#include <stdint.h>
#include <functional>
#include <string.h>
#include <vector>
#include "Hardware/Driver/RegisterSpace.hpp"

namespace drivertest {

class FakeMemorySpace : public hardware::driver::IRegisterSpace {
 public:
  explicit FakeMemorySpace(size_t bytes) : bytes_(bytes, 0) {}
  std::function<void(uint64_t offset, uint8_t bytes, uint64_t value)> on_write;
  uint32_t reads = 0, writes = 0;
  bool dead = false;

  uint64_t read(uint64_t offset, uint8_t bytes) override {
    ++reads;
    if (dead || offset + bytes > bytes_.size()) return bytes >= 8 ? ~uint64_t{0} : (uint64_t{1} << (8 * bytes)) - 1;
    uint64_t value = 0;
    for (uint8_t i = 0; i < bytes; ++i) value |= uint64_t{bytes_[offset + i]} << (8 * i);
    return value;
  }
  void write(uint64_t offset, uint8_t bytes, uint64_t value) override {
    ++writes;
    if (dead || offset + bytes > bytes_.size()) return;
    for (uint8_t i = 0; i < bytes; ++i) bytes_[offset + i] = uint8_t(value >> (8 * i));
    if (on_write) on_write(offset, bytes, value);
  }
  uint64_t length() const override { return bytes_.size(); }

  void put8(size_t at, uint8_t v) { bytes_[at] = v; }
  void put16(size_t at, uint16_t v) { put(at, v, 2); }
  void put32(size_t at, uint32_t v) { put(at, v, 4); }
  void put64(size_t at, uint64_t v) { put(at, v, 8); }
  void put(size_t at, uint64_t v, int n) {
    for (int i = 0; i < n; ++i) bytes_[at + size_t(i)] = uint8_t(v >> (8 * i));
  }
  void put_bytes(size_t at, const std::vector<uint8_t>& data) { memcpy(bytes_.data() + at, data.data(), data.size()); }
  uint32_t get32(size_t at) const {
    uint32_t v = 0;
    for (int i = 0; i < 4; ++i) v |= uint32_t(bytes_[at + size_t(i)]) << (8 * i);
    return v;
  }
  std::vector<uint8_t>& raw() { return bytes_; }

 private:
  std::vector<uint8_t> bytes_;
};

class FakeIntelDisplaySklOpRegion {
 public:
  FakeMemorySpace memory;
  FakeMemorySpace config{0x100};
  uint32_t swsci_exit = 1;
  bool swsci_hangs = false;
  uint32_t dslp = 0;
  std::function<uint32_t(uint32_t function, uint32_t parm)> answer;
  std::vector<uint32_t> calls;            // scic function codes, in order
  std::vector<uint32_t> parms;
  std::vector<uint16_t> swsci_writes;     // every write to PCI config SWSCI

  explicit FakeIntelDisplaySklOpRegion(size_t bytes = 0x2000, uint8_t major = 2, uint8_t minor = 1, uint32_t mboxes = 0x17) : memory(bytes) {
    const char signature[] = "IntelGraphicsMem";
    for (size_t i = 0; i < 16; ++i) memory.put8(i, uint8_t(signature[i]));
    memory.put32(0x10, 8);
    memory.put32(0x14, uint32_t(major) << 24 | uint32_t(minor) << 16);
    memory.put32(0x58, mboxes);
    config.on_write = [this](uint64_t offset, uint8_t bytes, uint64_t value) {
      if (offset != 0xE8 || bytes != 2) return;
      const uint16_t now = uint16_t(value);
      const uint16_t before = last_swsci_;
      last_swsci_ = now;
      swsci_writes.push_back(now);
      const bool rising = !(before & 1u) && (now & 1u) && (now & 0x8000u);
      if (rising) smi();
    };
  }

  // PCI config SWSCI as the firmware or an earlier driver left it.
  void set_swsci(uint16_t v) {
    config.put16(0xE8, v);
    last_swsci_ = v;
  }
  void set_version(uint8_t major, uint8_t minor) { memory.put32(0x14, uint32_t(major) << 24 | uint32_t(minor) << 16); }

 private:
  void smi() {
    const uint32_t scic = memory.get32(0x200);
    if (!(scic & 1u)) return;
    calls.push_back(scic & ~1u);
    parms.push_back(memory.get32(0x204));
    if (swsci_hangs) return;
    const uint32_t result = answer ? answer(scic & ~1u, memory.get32(0x204)) : 0;
    memory.put32(0x204, result);
    memory.put32(0x200, (scic & ~(1u | (7u << 5))) | (swsci_exit << 5));
  }
  uint16_t last_swsci_ = 0;
};

}  // namespace drivertest
