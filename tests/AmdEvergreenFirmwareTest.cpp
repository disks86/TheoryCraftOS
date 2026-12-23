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

// Firmware loading (docs/Hardware/AMD/EvergreenNorthernIslands.md 8.1): every chip's images, missing and wrong-sized images
// (truncated, one byte too long, every image), the optional SMC, big-endian words, and bit flips (the contents are opaque: a flipped
// bit must come through to the word as it is, and never change what is accepted).
#include <stdint.h>
#include <stdio.h>
#include "DmaArena.hpp"
#include "FakeAmdEvergreenFirmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/EvergreenNorthernIslands/AmdEvergreenFirmware.hpp"

using namespace hardware::amd_evergreen;
using drivertest::FakeAmdEvergreenFirmwareFiles;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)

namespace {

AmdEvergreenChip chip(uint16_t device) {
  AmdEvergreenChip out;
  CHECK(AmdEvergreenChip::identify(device, &out));
  return out;
}

constexpr FirmwareImage kAll[] = {FirmwareImage::Pfp, FirmwareImage::Me, FirmwareImage::Rlc, FirmwareImage::Mc, FirmwareImage::Smc};

void every_chip() {
  drivertest::DmaArena allocator(16ull << 20);
  for (const tables::DeviceRow& row : tables::kDevices) {
    const AmdEvergreenChip c = chip(row.device);
    FakeAmdEvergreenFirmwareFiles files(c);
    auto source = files.source();
    AmdEvergreenFirmware firmware(allocator);
    CHECK(firmware.load(source, c) == FirmwareError::None);
    for (const FirmwareImage image : kAll) CHECK(firmware.has(image) == (c.firmware_name(image) != nullptr));
    CHECK(firmware.dpm_possible() == c.has_smc_firmware());
    uint32_t w = 0;
    CHECK(firmware.word(FirmwareImage::Pfp, 0, &w) && w == FakeAmdEvergreenFirmwareFiles::kPfpTag);
    CHECK(firmware.word(FirmwareImage::Me, firmware.word_count(FirmwareImage::Me) - 1, &w) &&
          w == (FakeAmdEvergreenFirmwareFiles::kMeTag | (c.firmware_size(FirmwareImage::Me) - 1)));
    CHECK(!firmware.word(FirmwareImage::Me, firmware.word_count(FirmwareImage::Me), &w));
    CHECK(!firmware.word(FirmwareImage::Me, 0xFFFFFFFF, &w));
  }
}

void missing() {
  drivertest::DmaArena allocator(16ull << 20);
  const AmdEvergreenChip barts = chip(0x6738);
  for (const char* name : {"radeon/BARTS_pfp.bin", "radeon/BARTS_me.bin", "radeon/BTC_rlc.bin", "radeon/BARTS_mc.bin"}) {
    FakeAmdEvergreenFirmwareFiles files(barts);
    files.drop(name);
    auto source = files.source();
    AmdEvergreenFirmware firmware(allocator);
    CHECK(firmware.load(source, barts) == FirmwareError::Missing);
    for (const FirmwareImage image : kAll) CHECK(!firmware.has(image));   // nothing stays loaded
  }
  {  // No SMC file: loaded, but DPM is not possible.
    FakeAmdEvergreenFirmwareFiles files(barts);
    files.drop("radeon/BARTS_smc.bin");
    auto source = files.source();
    AmdEvergreenFirmware firmware(allocator);
    CHECK(firmware.load(source, barts) == FirmwareError::None);
    CHECK(!firmware.has(FirmwareImage::Smc) && firmware.has(FirmwareImage::Mc) && !firmware.dpm_possible());
  }
  {  // Hemlock reads Cypress's files.
    FakeAmdEvergreenFirmwareFiles files(chip(0x6898));
    auto source = files.source();
    AmdEvergreenFirmware firmware(allocator);
    CHECK(firmware.load(source, chip(0x689C)) == FirmwareError::None);
  }
  {  // An empty source.
    hardware::driver::MemoryFirmwareSource empty{ArrayView<const hardware::driver::MemoryFirmwareSource::Image>()};
    AmdEvergreenFirmware firmware(allocator);
    CHECK(firmware.load(empty, chip(0x9900)) == FirmwareError::Missing && firmware.failed() == FirmwareImage::Pfp);
  }
}

void wrong_sizes() {
  drivertest::DmaArena allocator(16ull << 20);
  for (const uint16_t device : {0x6738, 0x6718, 0x68E8, 0x9900}) {
    const AmdEvergreenChip c = chip(device);
    for (const FirmwareImage image : kAll) {
      const char* name = c.firmware_name(image);
      if (name == nullptr) continue;
      for (const int delta : {-4, -1, 1, 4}) {
        FakeAmdEvergreenFirmwareFiles files(c);
        std::vector<uint8_t>* data = files.file(name);
        if (delta < 0) data->resize(data->size() - static_cast<size_t>(-delta));
        else data->resize(data->size() + static_cast<size_t>(delta), 0);
        auto source = files.source();
        AmdEvergreenFirmware firmware(allocator);
        CHECK(firmware.load(source, c) == FirmwareError::WrongSize);
        CHECK(firmware.failed() == image);
        for (const FirmwareImage other : kAll) CHECK(!firmware.has(other));
      }
    }
  }
  {  // The SMC file is the byte count rounded up to 4: Redwood's 0x5F0A bytes come in a 0x5F0C-byte file.
    const AmdEvergreenChip redwood = chip(0x68C8);
    FakeAmdEvergreenFirmwareFiles files(redwood);
    CHECK(files.file("radeon/REDWOOD_smc.bin")->size() == 0x5F0C);
    auto source = files.source();
    AmdEvergreenFirmware firmware(allocator);
    CHECK(firmware.load(source, redwood) == FirmwareError::None);
    CHECK(firmware.bytes(FirmwareImage::Smc).size() == 0x5F0C);
  }
}

void bit_flips() {
  drivertest::DmaArena allocator(16ull << 20);
  const AmdEvergreenChip cayman = chip(0x6718);
  for (uint32_t bit = 0; bit < 32; bit += 5) {
    FakeAmdEvergreenFirmwareFiles files(cayman);
    std::vector<uint8_t>* pfp = files.file("radeon/CAYMAN_pfp.bin");
    (*pfp)[100 * 4 + (3 - bit / 8)] ^= static_cast<uint8_t>(1u << (bit % 8));
    auto source = files.source();
    AmdEvergreenFirmware firmware(allocator);
    CHECK(firmware.load(source, cayman) == FirmwareError::None);
    uint32_t w = 0;
    CHECK(firmware.word(FirmwareImage::Pfp, 100, &w) && w == ((FakeAmdEvergreenFirmwareFiles::kPfpTag | 100) ^ (1u << bit)));
  }
  // Reload after a failure, and release.
  FakeAmdEvergreenFirmwareFiles files(cayman);
  auto source = files.source();
  AmdEvergreenFirmware firmware(allocator);
  CHECK(firmware.load(source, cayman) == FirmwareError::None);
  firmware.release();
  CHECK(!firmware.has(FirmwareImage::Pfp));
  CHECK(firmware.load(source, cayman) == FirmwareError::None && firmware.has(FirmwareImage::Mc));
  CHECK(firmware_error_name(FirmwareError::WrongSize)[0] == 'w');
}

void words() {
  const uint8_t bytes[] = {0x12, 0x34, 0x56, 0x78, 0x9A, 0xBC};
  uint32_t w = 0;
  CHECK(big_endian_word(ConstByteView(bytes), 0, &w) && w == 0x12345678);
  CHECK(!big_endian_word(ConstByteView(bytes), 1, &w));   // only 2 bytes left
  CHECK(!big_endian_word(ConstByteView(), 0, &w));
  CHECK(!big_endian_word(ConstByteView(bytes), UINT64_MAX / 4 + 1, &w));
}

}  // namespace

int main() {
  every_chip();
  missing();
  wrong_sizes();
  bit_flips();
  words();
  if (g_failed) {
    printf("AmdEvergreenFirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdEvergreenFirmwareTest: all passed\n");
  return 0;
}
