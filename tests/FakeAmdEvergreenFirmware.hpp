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

// Made-up firmware images of the sizes of docs/Hardware/AMD/EvergreenNorthernIslands.md 8.1 for a chip: word i of each word image is
// tag | i (big-endian in the file, as the real files), the SMC image byte i is (i * 7 + 1) & 0xFF. Images can be dropped, resized
// or edited before source() is called.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>
#include "Hardware/Driver/FirmwareSource.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenChip.hpp"

namespace drivertest {

class FakeAmdEvergreenFirmwareFiles {
 public:
  static constexpr uint32_t kPfpTag = 0xA0000000, kMeTag = 0xB0000000, kRlcTag = 0xC0000000, kMcTag = 0xD0000000;

  explicit FakeAmdEvergreenFirmwareFiles(const hardware::amd_evergreen::AmdEvergreenChip& chip) {
    using hardware::amd_evergreen::FirmwareImage;
    add(chip, FirmwareImage::Pfp, kPfpTag);
    add(chip, FirmwareImage::Me, kMeTag);
    add(chip, FirmwareImage::Rlc, kRlcTag);
    add(chip, FirmwareImage::Mc, kMcTag);
    if (const char* name = chip.firmware_name(FirmwareImage::Smc)) {
      const uint32_t bytes = chip.firmware_size(FirmwareImage::Smc);
      std::vector<uint8_t> data((bytes + 3) & ~3u, 0);
      for (uint32_t i = 0; i < bytes; ++i) data[i] = static_cast<uint8_t>((i * 7 + 1) & 0xFF);
      files_.push_back({name, std::move(data)});
    }
  }

  std::vector<uint8_t>* file(const char* name) {
    for (auto& f : files_)
      if (f.name == name) return &f.data;
    return nullptr;
  }
  // Another file (a UVD image, say): `bytes` bytes, byte i = (i * 13 + 5) & 0xFF.
  void add_file(const char* name, uint32_t bytes) {
    std::vector<uint8_t> data(bytes);
    for (uint32_t i = 0; i < bytes; ++i) data[i] = static_cast<uint8_t>((i * 13 + 5) & 0xFF);
    files_.push_back({name, std::move(data)});
  }
  void drop(const char* name) {
    for (auto it = files_.begin(); it != files_.end(); ++it)
      if (it->name == name) {
        files_.erase(it);
        return;
      }
  }
  hardware::driver::MemoryFirmwareSource source() {
    images_.clear();
    for (const auto& f : files_) images_.push_back({StringView(f.name.c_str()), ConstByteView(f.data.data(), f.data.size())});
    return hardware::driver::MemoryFirmwareSource(ArrayView<const hardware::driver::MemoryFirmwareSource::Image>(images_.data(), images_.size()));
  }
  static uint32_t smc_byte(uint32_t i) { return (i * 7 + 1) & 0xFF; }

 private:
  struct File {
    std::string name;
    std::vector<uint8_t> data;
  };
  void add(const hardware::amd_evergreen::AmdEvergreenChip& chip, hardware::amd_evergreen::FirmwareImage image, uint32_t tag) {
    const char* name = chip.firmware_name(image);
    if (name == nullptr) return;
    const uint32_t words = chip.firmware_size(image);
    std::vector<uint8_t> data(words * 4);
    for (uint32_t i = 0; i < words; ++i) {
      const uint32_t w = tag | i;
      data[i * 4] = static_cast<uint8_t>(w >> 24);
      data[i * 4 + 1] = static_cast<uint8_t>(w >> 16);
      data[i * 4 + 2] = static_cast<uint8_t>(w >> 8);
      data[i * 4 + 3] = static_cast<uint8_t>(w);
    }
    files_.push_back({name, std::move(data)});
  }
  std::vector<File> files_;
  std::vector<hardware::driver::MemoryFirmwareSource::Image> images_;
};

}  // namespace drivertest
