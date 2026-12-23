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

// Host test of the MC microcode load (docs/Hardware/AMD/SouthernSeaIslands.md section 8.3) against FakeAmdSiGpu: the exact register
// sequence for a legacy file (the driver's I/O table) and a new file (the file's I/O table), the Bonaire 0x6649 quirk, the skip when the
// sequencer runs, a dead device, an APU, and training that does not complete.
#include <stdio.h>
#include <string.h>
#include <vector>
#include "FakeAmdSiGpu.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiGolden.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/SouthernSeaIslands/AmdSiMc.hpp"

using namespace hardware::amd_si;
using amdsitest::FakeAmdSiGpu;
using amdsitest::Gen;
using Write = drivertest::RegisterModel::Write;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); ++g_failed; } } while (0)
#define CHECK_EQ(a, b) do { const uint64_t va = (a), vb = (b); if (va != vb) { printf("FAILED line %d: %s = 0x%llx, expected 0x%llx\n", __LINE__, #a, (unsigned long long)va, (unsigned long long)vb); ++g_failed; } } while (0)

namespace {

using Bytes = std::vector<uint8_t>;
constexpr uint32_t kCntl = 0x28C8, kPgm = 0x28CC, kTrain = 0x28E8, kIoIndex = 0x2A44, kIoData = 0x2A48;

Bytes legacy(uint32_t words) {
  Bytes b(uint64_t{words} * 4);
  for (uint32_t i = 0; i < words; ++i) {
    const uint32_t v = 0xA0000000u + i;
    b[4 * i] = static_cast<uint8_t>(v >> 24);
    b[4 * i + 1] = static_cast<uint8_t>(v >> 16);
    b[4 * i + 2] = static_cast<uint8_t>(v >> 8);
    b[4 * i + 3] = static_cast<uint8_t>(v);
  }
  return b;
}

void put32(Bytes& b, uint64_t at, uint32_t v) {
  if (b.size() < at + 4) b.resize(at + 4);
  for (int i = 0; i < 4; ++i) b[at + i] = static_cast<uint8_t>(v >> (8 * i));
}

// The expected writes of 8.3 for `pairs` and `words` payload words of the legacy pattern.
std::vector<Write> expected(const std::vector<std::pair<uint32_t, uint32_t>>& pairs, uint32_t words, bool legacy_pattern, uint32_t first_word) {
  std::vector<Write> w = {{kCntl, 8}, {kCntl, 0x10}};
  for (const auto& p : pairs) {
    w.push_back({kIoIndex, p.first});
    w.push_back({kIoData, p.second});
  }
  for (uint32_t i = 0; i < words; ++i) w.push_back({kPgm, legacy_pattern ? 0xA0000000u + i : first_word + i});
  w.push_back({kCntl, 8});
  w.push_back({kCntl, 4});
  w.push_back({kCntl, 1});
  return w;
}

void test_legacy_load(Chip chip, uint16_t device, uint32_t misc0, bool quirk) {
  FakeAmdSiGpu gpu(chip_info(chip).generation == Generation::Gfx6 ? Gen::Gfx6 : Gen::Gfx7);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, chip_info(chip).generation, time);
  AmdSiFirmwareImage image(allocator);
  const Bytes file = legacy(legacy_words(chip, FirmwareKind::Mc));
  CHECK(image.parse(chip, FirmwareKind::Mc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) == FirmwareError::None);
  gpu.bar.poke(kTrain, 0xC0000000);
  const McLoadResult r = load_mc_microcode(access, chip, device, misc0, image);
  CHECK(r.status == McLoadStatus::Loaded);
  CHECK(r.trained_d0);
  CHECK(r.trained_d1);
  std::vector<std::pair<uint32_t, uint32_t>> pairs;
  for (const McIoEntry& e : mc_io_table(chip)) pairs.push_back({e.index, e.data});
  if (quirk) {
    pairs.push_back({5, 0x23});
    pairs.push_back({9, 0x1F0});
  }
  CHECK_EQ(r.io_pairs, pairs.size());
  CHECK_EQ(r.words, legacy_words(chip, FirmwareKind::Mc));
  CHECK(gpu.bar.wrote_exactly(expected(pairs, r.words, true, 0)));
}

void test_new_format() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  // Header: MC v1, payload 4 words at 0x100, I/O table of 2 pairs after it.
  Bytes b(0x100, 0);
  put32(b, 4, 40);
  put32(b, 8, 1);
  put32(b, 20, 16);
  put32(b, 24, 0x100);
  for (uint32_t i = 0; i < 4; ++i) put32(b, 0x100 + 4 * i, 0x500 + i);
  put32(b, 0x110, 0x9F);
  put32(b, 0x114, 0x1F0);
  put32(b, 0x118, 0x05);
  put32(b, 0x11C, 0x23);
  put32(b, 32, 16);
  put32(b, 36, 0x110);
  put32(b, 0, static_cast<uint32_t>(b.size()));
  AmdSiFirmwareImage image(allocator);
  CHECK(image.parse(Chip::Tahiti, FirmwareKind::Mc, FirmwareSet::Amdgpu, ConstByteView(b.data(), b.size())) == FirmwareError::None);
  // Training never completes: loaded anyway, both flags false, each wait the full time-out.
  const McLoadResult r = load_mc_microcode(access, Chip::Tahiti, 0x6798, 0, image);
  CHECK(r.status == McLoadStatus::Loaded);
  CHECK(!r.trained_d0);
  CHECK(!r.trained_d1);
  CHECK_EQ(time.total_delay_us(), 2 * kRegisterTimeoutPolls);
  CHECK(gpu.bar.wrote_exactly(expected({{0x9F, 0x1F0}, {0x05, 0x23}}, 4, false, 0x500)));
}

void test_skips() {
  FakeAmdSiGpu gpu(Gen::Gfx6);
  drivertest::FakeDriverTime time;
  amdsitest::TestAllocator allocator;
  AmdSiRegisterAccess access(gpu.bar, Generation::Gfx6, time);
  AmdSiFirmwareImage image(allocator);
  const Bytes file = legacy(7769);
  CHECK(image.parse(Chip::Oland, FirmwareKind::Mc, FirmwareSet::RadeonLegacy, ConstByteView(file.data(), file.size())) == FirmwareError::None);
  // Running: nothing written.
  gpu.bar.poke(kCntl, 1);
  CHECK(mc_running(access));
  McLoadResult r = load_mc_microcode(access, Chip::Oland, 0x6600, 0, image);
  CHECK(r.status == McLoadStatus::AlreadyRunning);
  CHECK_EQ(gpu.bar.write_count(), 0);
  // No image.
  AmdSiFirmwareImage empty(allocator);
  gpu.bar.poke(kCntl, 0);
  r = load_mc_microcode(access, Chip::Oland, 0x6600, 0, empty);
  CHECK(r.status == McLoadStatus::NotPresent);
  // An APU.
  r = load_mc_microcode(access, Chip::Kaveri, 0x1304, 0, image);
  CHECK(r.status == McLoadStatus::NotPresent);
  CHECK_EQ(gpu.bar.write_count(), 0);
  // A dead device.
  gpu.bar.set_dead(true);
  r = load_mc_microcode(access, Chip::Oland, 0x6600, 0, image);
  CHECK(r.status == McLoadStatus::Dead);
  CHECK_EQ(gpu.bar.write_count(), 0);
  CHECK(strcmp(mc_load_status_name(McLoadStatus::AlreadyRunning), "already running") == 0);
}

void test_quirk_rule() {
  CHECK(mc_bonaire_quirk(Chip::Bonaire, 0x6649, 0x56FF));
  CHECK(mc_bonaire_quirk(Chip::Bonaire, 0x6649, 0x5600));
  CHECK(!mc_bonaire_quirk(Chip::Bonaire, 0x6649, 0x5700));
  CHECK(!mc_bonaire_quirk(Chip::Bonaire, 0x6650, 0x5600));
  CHECK(!mc_bonaire_quirk(Chip::Hawaii, 0x6649, 0x5600));
}

}  // namespace

int main() {
  test_legacy_load(Chip::Tahiti, 0x6798, 0, false);
  test_legacy_load(Chip::Hainan, 0x6660, 0, false);
  test_legacy_load(Chip::Bonaire, 0x6649, 0x5600, true);
  test_legacy_load(Chip::Bonaire, 0x6649, 0x5700, false);
  test_legacy_load(Chip::Hawaii, 0x67B0, 0, false);
  test_new_format();
  test_skips();
  test_quirk_rule();
  if (g_failed) {
    printf("AmdSiMcTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdSiMcTest: all passed\n");
  return 0;
}
