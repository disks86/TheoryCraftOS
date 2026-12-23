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

// Models of what fetching the video BIOS talks to (docs/Hardware/AMD/AtomBios.md 4, 5.2, 7.1): the SPI flash behind the ROM index/data port,
// the ACPI ATRM method, the ROM BAR, a VFCT table builder, and image sources for the order tests.
//
// Assumptions of these models (all taken from the hardware document, not from the unit's code):
//   - the ROM port: writing the index register sets the flash byte address; every read of the data register returns the little-endian dword at
//     the address and adds 4 (auto-increment, no delay, 7.1.2 step 4). Reads past the flash return all-ones (an erased SPI flash);
//   - CIK/VI: the flash address is set by writing ixROM_INDEX (0xC0600010) to the SMC index register and the address to the SMC data register;
//     data is read by writing ixROM_DATA (0xC0600014) to the index register and reading the data register. Every other SMC address is plain
//     storage (ROM_CNTL at 0xC0600000 among them);
//   - the ROM BAR decodes (copy_rom_bar succeeds) only while the state of the registers says the ROM is enabled; which registers that is, is
//     given by the test as a predicate, from 7.1.3's list for the family;
//   - ATRM returns min(length, remaining) bytes of its image for (offset, length) and fails when offset is at or past the end, or when told to.
#pragma once
#include <stdint.h>
#include <functional>
#include <map>
#include <string>
#include <vector>
#include "FakeAmdAtomImage.hpp"
#include "RegisterModel.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/AtomBios/AmdAtomFetch.hpp"

namespace amdatomtest {

inline uint32_t flash_dword(const std::vector<uint8_t>& flash, uint64_t address) {
  uint32_t v = 0;
  for (uint32_t i = 0; i < 4; ++i) {
    const uint64_t at = address + i;
    v |= uint32_t{at < flash.size() ? flash[at] : uint8_t{0xFF}} << (8 * i);
  }
  return v;
}

// The SPI flash behind a direct index/data pair (SI ROM_INDEX/ROM_DATA, SOC15 SMUIO ROM_INDEX/ROM_DATA). Byte offsets of the two registers.
class FakeDirectRomPort {
 public:
  FakeDirectRomPort(drivertest::RegisterModel& mmio, uint64_t index_offset, uint64_t data_offset, std::vector<uint8_t> flash)
      : flash_(std::move(flash)) {
    mmio.define(index_offset).on_write([this](uint64_t v) { address_ = v; ++index_writes; });
    mmio.define(data_offset).on_read([this](uint64_t) {
      const uint32_t v = flash_dword(flash_, address_);
      address_ += 4;
      ++data_reads;
      return v;
    });
  }
  uint64_t index_writes = 0, data_reads = 0;

 private:
  std::vector<uint8_t> flash_;
  uint64_t address_ = 0;
};

// The SMC indirect space of CIK/VI with the flash behind ixROM_INDEX/ixROM_DATA.
class FakeSmcRomPort {
 public:
  static constexpr uint32_t kRomCntl = 0xC0600000, kRomIndex = 0xC0600010, kRomData = 0xC0600014;
  FakeSmcRomPort(drivertest::RegisterModel& mmio, uint64_t index_offset, uint64_t data_offset, std::vector<uint8_t> flash)
      : flash_(std::move(flash)) {
    mmio.define(index_offset).on_write([this](uint64_t v) { index_ = static_cast<uint32_t>(v); });
    mmio.define(data_offset)
        .on_write([this](uint64_t v) {
          if (index_ == kRomIndex) address_ = v;
          else smc[index_] = static_cast<uint32_t>(v);
          smc_writes.push_back({index_, static_cast<uint32_t>(v)});
        })
        .on_read([this](uint64_t) -> uint64_t {
          if (index_ == kRomData) {
            const uint32_t v = flash_dword(flash_, address_);
            address_ += 4;
            ++data_reads;
            return v;
          }
          return smc[index_];
        });
  }
  std::map<uint32_t, uint32_t> smc;
  std::vector<std::pair<uint32_t, uint32_t>> smc_writes;
  uint64_t data_reads = 0;

 private:
  std::vector<uint8_t> flash_;
  uint32_t index_ = 0;
  uint64_t address_ = 0;
};

class FakeRomBar final : public hardware::amd_atom::IAtomRomBar {
 public:
  std::vector<uint8_t> rom;
  std::function<bool()> enabled = [] { return true; };   // the register state under which the ROM decodes
  uint32_t copies = 0;
  bool copy_rom_bar(ByteBuffer& out) override {
    ++copies;
    out.clear();
    if (!enabled()) return false;
    return out.append(ConstByteView(rom.data(), rom.size()));
  }
};

class FakeAtrm final : public hardware::amd_atom::IAtomAtrm {
 public:
  std::vector<uint8_t> image;
  int fail_at_call = -1;      // the call (0-based) that fails
  uint32_t extra = 0;         // bytes returned beyond the length asked (a misbehaving method)
  std::vector<std::pair<uint32_t, uint32_t>> calls;
  bool call_atrm(uint32_t offset, uint32_t length, ByteBuffer& out) override {
    const int n = static_cast<int>(calls.size());
    calls.push_back({offset, length});
    if (n == fail_at_call || offset >= image.size()) return false;
    uint64_t take = image.size() - offset;
    if (take > length) take = length;
    take += extra;
    std::vector<uint8_t> piece(take, 0xEE);
    for (uint64_t i = 0; i < take && offset + i < image.size(); ++i) piece[i] = image[offset + i];
    return out.append(ConstByteView(piece.data(), piece.size()));
  }
};

class FakeImageSources final : public hardware::amd_atom::IAtomImageSources {
 public:
  std::map<hardware::amd_atom::AtomSource, std::vector<uint8_t>> images;   // absent: read fails
  std::vector<hardware::amd_atom::AtomSource> reads;
  bool read(hardware::amd_atom::AtomSource source, ByteBuffer& out) override {
    reads.push_back(source);
    const auto found = images.find(source);
    if (found == images.end()) return false;
    return out.append(ConstByteView(found->second.data(), found->second.size()));
  }
};

// A VFCT table: the 36-byte ACPI header ("VFCT", length), the UUID, VBIOSImageOffset = 0x4C, then the images.
class VfctBuilder {
 public:
  struct Entry {
    uint32_t bus, device, function;
    uint16_t vendor, device_id, ssvid, ssid;
    uint32_t revision;
    std::vector<uint8_t> image;
  };
  std::vector<Entry> entries;
  std::vector<uint8_t> build() const {
    std::vector<uint8_t> t(0x4C, 0);
    t[0] = 'V'; t[1] = 'F'; t[2] = 'C'; t[3] = 'T';
    put32(t, 0x34, 0x4C);
    for (const Entry& e : entries) {
      const uint32_t at = static_cast<uint32_t>(t.size());
      t.resize(at + 28);
      put32(t, at, e.bus);
      put32(t, at + 4, e.device);
      put32(t, at + 8, e.function);
      put16(t, at + 0xC, e.vendor);
      put16(t, at + 0xE, e.device_id);
      put16(t, at + 0x10, e.ssvid);
      put16(t, at + 0x12, e.ssid);
      put32(t, at + 0x14, e.revision);
      put32(t, at + 0x18, static_cast<uint32_t>(e.image.size()));
      t.insert(t.end(), e.image.begin(), e.image.end());
    }
    put32(t, 4, static_cast<uint32_t>(t.size()));
    return t;
  }
};

}  // namespace amdatomtest
