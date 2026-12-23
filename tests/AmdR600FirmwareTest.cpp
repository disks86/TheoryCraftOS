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

// R600/R700 microcode (R600R700/AmdR600Firmware) with made-up images and a register model: the file names and exact sizes of 8.1
// (missing, truncated, one byte long, the SMC rounding and its tolerated absence), big-endian words, the CP load order of 8.2 for
// both generations with its reset and halts, the RLC load of 8.3 (R7xx soft reset, cleared registers, address/data pairs, enable),
// bit flips reaching exactly one written word, and the GPU clock counter under threads.
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <thread>
#include <vector>
#include "DmaArena.hpp"
#include "FakeDriverTime.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Firmware.hpp"
#include "Hardware/GraphicsProcessingUnit/AMD/R600R700/AmdR600Registers.hpp"
#include "RegisterModel.hpp"

using namespace hardware;
using namespace hardware::amd_r600;
using namespace drivertest;

static int g_failed = 0;
#define CHECK(...) do { if (!(__VA_ARGS__)) { printf("FAILED line %d: %s\n", __LINE__, #__VA_ARGS__); __atomic_fetch_add(&g_failed, 1, __ATOMIC_RELAXED); } } while (0)

namespace {

constexpr uint64_t kBar2 = 0x10000;

struct FakeFirmware final : driver::IFirmwareSource {
  std::vector<std::pair<std::string, std::vector<uint8_t>>> files;
  std::vector<std::string> asked;
  bool read(StringView name, ByteBuffer& out) override {
    const std::string wanted(name.data(), name.size());
    asked.push_back(wanted);
    for (const auto& [n, data] : files) {
      if (n == wanted) {
        out.clear();
        return out.append(ConstByteView(data.data(), data.size()));
      }
    }
    return false;
  }
  std::vector<uint8_t>* find(const std::string& name) {
    for (auto& [n, data] : files) {
      if (n == name) return &data;
    }
    return nullptr;
  }
};

// An image of `bytes` bytes whose word i is (tag << 24) | i, stored big-endian.
std::vector<uint8_t> image(uint32_t bytes, uint8_t tag) {
  std::vector<uint8_t> data(bytes, 0);
  for (uint32_t i = 0; i + 4 <= bytes; i += 4) {
    const uint32_t word = (uint32_t{tag} << 24) | (i / 4);
    data[i] = static_cast<uint8_t>(word >> 24);
    data[i + 1] = static_cast<uint8_t>(word >> 16);
    data[i + 2] = static_cast<uint8_t>(word >> 8);
    data[i + 3] = static_cast<uint8_t>(word);
  }
  return data;
}

FakeFirmware full_set(const AmdR600Chip& chip) {
  FakeFirmware fw;
  const AmdR600FirmwareNames n = chip.firmware_names();
  const AmdR600FirmwareSizes s = chip.firmware_sizes();
  fw.files.push_back({n.pfp, image(s.pfp_bytes, 0xA1)});
  fw.files.push_back({n.me, image(s.me_bytes, 0xB2)});
  fw.files.push_back({n.rlc, image(s.rlc_bytes, 0xC3)});
  if (n.smc) fw.files.push_back({n.smc, image(smc_file_bytes(chip), 0xD4)});
  return fw;
}

void test_fetch() {
  DmaArena arena(1ull << 22);
  for (Family family : {Family::R600, Family::RV670, Family::RS780, Family::RV770, Family::RV730, Family::RV710, Family::RV740}) {
    const AmdR600Chip chip = AmdR600Chip::for_tests(family, 0, family == Family::RS780);
    FakeFirmware fw = full_set(chip);
    AmdR600Microcode microcode(arena);
    const AmdR600FirmwareResult result = microcode.fetch(fw, chip);
    CHECK(result.status == AmdR600FirmwareStatus::Ok);
    CHECK(microcode.has_cp() && microcode.has_rlc() && microcode.has_smc() == chip.r7xx());
    CHECK(microcode.pfp().size() == chip.firmware_sizes().pfp_bytes);
    CHECK(fw.asked.size() == (chip.r7xx() ? 4u : 3u));
  }
  CHECK(smc_file_bytes(AmdR600Chip::for_tests(Family::RV770, 0)) == 0x4110);
  CHECK(smc_file_bytes(AmdR600Chip::for_tests(Family::RV730, 0)) == 0x412C);
  CHECK(smc_file_bytes(AmdR600Chip::for_tests(Family::RV710, 0)) == 0x3F20);
  CHECK(smc_file_bytes(AmdR600Chip::for_tests(Family::RV740, 0)) == 0x41C8);
  CHECK(smc_file_bytes(AmdR600Chip::for_tests(Family::RV670, 0)) == 0);

  const AmdR600Chip rv770 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
  {  // A missing SMC is tolerated.
    FakeFirmware fw = full_set(rv770);
    fw.files.pop_back();
    AmdR600Microcode microcode(arena);
    CHECK(microcode.fetch(fw, rv770).status == AmdR600FirmwareStatus::Ok);
    CHECK(microcode.has_cp() && !microcode.has_smc());
  }
  {  // An SMC of the unrounded size is refused, and so is the whole set.
    FakeFirmware fw = full_set(rv770);
    fw.find("radeon/RV770_smc.bin")->resize(0x410D);
    AmdR600Microcode microcode(arena);
    const AmdR600FirmwareResult result = microcode.fetch(fw, rv770);
    CHECK(result.status == AmdR600FirmwareStatus::WrongSize && result.part == AmdR600FirmwarePart::Smc);
    CHECK(strcmp(result.name, "radeon/RV770_smc.bin") == 0);
    CHECK(!microcode.has_cp() && !microcode.has_rlc() && !microcode.has_smc());
  }
  // Every required file missing, truncated by one byte, one byte long, or one byte longer.
  const char* required[] = {"radeon/RV770_pfp.bin", "radeon/RV770_me.bin", "radeon/R700_rlc.bin"};
  const AmdR600FirmwarePart parts[] = {AmdR600FirmwarePart::Pfp, AmdR600FirmwarePart::Me, AmdR600FirmwarePart::Rlc};
  for (uint32_t i = 0; i < 3; ++i) {
    {
      FakeFirmware fw = full_set(rv770);
      fw.files.erase(fw.files.begin() + i);
      AmdR600Microcode microcode(arena);
      const AmdR600FirmwareResult result = microcode.fetch(fw, rv770);
      CHECK(result.status == AmdR600FirmwareStatus::Missing && result.part == parts[i] && strcmp(result.name, required[i]) == 0);
      CHECK(!microcode.has_cp() && !microcode.has_rlc());
    }
    for (int64_t change : {-1, 1}) {
      FakeFirmware fw = full_set(rv770);
      std::vector<uint8_t>* data = fw.find(required[i]);
      data->resize(static_cast<size_t>(static_cast<int64_t>(data->size()) + change));
      AmdR600Microcode microcode(arena);
      const AmdR600FirmwareResult result = microcode.fetch(fw, rv770);
      CHECK(result.status == AmdR600FirmwareStatus::WrongSize && result.part == parts[i]);
      CHECK(!microcode.has_cp());
    }
    {
      FakeFirmware fw = full_set(rv770);
      fw.find(required[i])->resize(1);
      AmdR600Microcode microcode(arena);
      CHECK(microcode.fetch(fw, rv770).status == AmdR600FirmwareStatus::WrongSize);
    }
  }
  {  // An R6xx file set offered to an R7xx chip: the names differ, so it is missing; the R6xx sizes under R7xx names are refused.
    const AmdR600Chip rv670 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
    FakeFirmware fw = full_set(rv670);
    AmdR600Microcode microcode(arena);
    CHECK(microcode.fetch(fw, rv770).status == AmdR600FirmwareStatus::Missing);
    FakeFirmware swapped = full_set(rv770);
    *swapped.find("radeon/RV770_pfp.bin") = image(rv670.firmware_sizes().pfp_bytes, 1);
    CHECK(microcode.fetch(swapped, rv770).status == AmdR600FirmwareStatus::WrongSize);
  }
  {  // The allocation of the image failing: reported as missing (the source could not deliver it).
    DmaArena failing(1ull << 22);
    failing.fail_after(0);
    FakeFirmware fw = full_set(rv770);
    AmdR600Microcode microcode(failing);
    CHECK(microcode.fetch(fw, rv770).status == AmdR600FirmwareStatus::Missing);
  }
  for (AmdR600FirmwareStatus s : {AmdR600FirmwareStatus::Ok, AmdR600FirmwareStatus::Missing, AmdR600FirmwareStatus::WrongSize,
                                  AmdR600FirmwareStatus::NotLoaded}) {
    CHECK(firmware_status_name(s)[0] != '\0');
  }
  CHECK(strcmp(firmware_part_name(AmdR600FirmwarePart::Smc), "SMC") == 0);
}

std::vector<uint64_t> expected_words(uint32_t bytes, uint8_t tag) {
  std::vector<uint64_t> words;
  for (uint32_t i = 0; i < bytes / 4; ++i) words.push_back((uint64_t{tag} << 24) | i);
  return words;
}

void test_cp_load() {
  DmaArena arena(1ull << 22);
  FakeDriverTime time;
  for (Family family : {Family::RV670, Family::RV770}) {
    const AmdR600Chip chip = AmdR600Chip::for_tests(family, 0x1234);
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, chip, time);
    AmdR600Microcode microcode(arena);
    CHECK(load_cp_microcode(mmio, microcode) == AmdR600FirmwareStatus::NotLoaded);
    CHECK(bar.accesses().empty());
    FakeFirmware fw = full_set(chip);
    CHECK(microcode.fetch(fw, chip).status == AmdR600FirmwareStatus::Ok);
    const uint64_t delay_before = time.total_delay_us();
    CHECK(load_cp_microcode(mmio, microcode) == AmdR600FirmwareStatus::Ok);
    const uint32_t halt = chip.r7xx() ? ((1u << 28) | (1u << 26)) : (1u << 28);
    CHECK(bar.writes_to(r6::kCpMeCntl) == std::vector<uint64_t>({halt}));
    CHECK(bar.writes_to(r6::kScratchUmsk) == std::vector<uint64_t>({0}));
    CHECK(bar.writes_to(r6::kCpRbCntl) == std::vector<uint64_t>({(1u << 27) | (15u << 8) | 3u}));
    CHECK(bar.writes_to(r6::kGrbmSoftReset) == std::vector<uint64_t>({1, 0}));
    CHECK(bar.read_count(r6::kGrbmSoftReset) == 1);
    CHECK(time.total_delay_us() - delay_before == kCpResetDelayUs);
    const AmdR600FirmwareSizes sizes = chip.firmware_sizes();
    CHECK(bar.writes_to(r6::kCpMeRamData) == expected_words(sizes.me_bytes, 0xB2));
    CHECK(bar.writes_to(r6::kCpPfpUcodeData) == expected_words(sizes.pfp_bytes, 0xA1));
    CHECK(bar.writes_to(r6::kCpMeRamRaddr) == std::vector<uint64_t>({0}));
    // Order: halt, reset, then ME before PFP on R6xx and PFP before ME on R7xx, and the pointers reset at the end.
    const uint64_t first_me = (uint64_t{0xB2} << 24), first_pfp = (uint64_t{0xA1} << 24);
    if (chip.r7xx()) CHECK(bar.wrote_in_order({{r6::kGrbmSoftReset, 0}, {r6::kCpPfpUcodeData, first_pfp}, {r6::kCpMeRamData, first_me}}));
    else CHECK(bar.wrote_in_order({{r6::kGrbmSoftReset, 0}, {r6::kCpMeRamData, first_me}, {r6::kCpPfpUcodeData, first_pfp}}));
    const std::vector<RegisterModel::Write> writes = bar.writes();
    CHECK(writes.size() >= 3 && writes[writes.size() - 3].offset == r6::kCpPfpUcodeAddr && writes.back().offset == r6::kCpMeRamRaddr);
  }
  {  // A microcode set of the other generation is refused before any register is touched.
    const AmdR600Chip r6 = AmdR600Chip::for_tests(Family::RV670, 0x9501);
    const AmdR600Chip r7 = AmdR600Chip::for_tests(Family::RV770, 0x9440);
    FakeFirmware fw = full_set(r6);
    AmdR600Microcode microcode(arena);
    CHECK(microcode.fetch(fw, r6).status == AmdR600FirmwareStatus::Ok);
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, r7, time);
    CHECK(load_cp_microcode(mmio, microcode) == AmdR600FirmwareStatus::WrongSize);
    CHECK(bar.accesses().empty());
  }
  {  // A flipped bit in the image changes exactly that one written word.
    const AmdR600Chip chip = AmdR600Chip::for_tests(Family::RV710, 0x9540);
    FakeFirmware fw = full_set(chip);
    (*fw.find("radeon/RV710_me.bin"))[4 * 100 + 1] ^= 0x10;
    AmdR600Microcode microcode(arena);
    CHECK(microcode.fetch(fw, chip).status == AmdR600FirmwareStatus::Ok);
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, chip, time);
    CHECK(load_cp_microcode(mmio, microcode) == AmdR600FirmwareStatus::Ok);
    std::vector<uint64_t> want = expected_words(chip.firmware_sizes().me_bytes, 0xB2);
    want[100] ^= 0x00100000;
    CHECK(bar.writes_to(r6::kCpMeRamData) == want);
  }
}

void test_rlc_load() {
  DmaArena arena(1ull << 22);
  FakeDriverTime time;
  for (Family family : {Family::RS780, Family::RV730}) {
    const AmdR600Chip chip = AmdR600Chip::for_tests(family, 0x1234, family == Family::RS780);
    RegisterModel bar("bar2", kBar2);
    AmdR600Mmio mmio(bar, chip, time);
    AmdR600Microcode microcode(arena);
    // Without the image: the RLC is stopped and nothing else is written.
    CHECK(load_rlc_microcode(mmio, microcode) == AmdR600FirmwareStatus::NotLoaded);
    CHECK(bar.writes_to(r6::kRlcCntl) == std::vector<uint64_t>({0}) && bar.writes_to(r6::kRlcUcodeData).empty());
    bar.clear_log();
    FakeFirmware fw = full_set(chip);
    CHECK(microcode.fetch(fw, chip).status == AmdR600FirmwareStatus::Ok);
    const uint64_t delay_before = time.total_delay_us();
    CHECK(load_rlc_microcode(mmio, microcode) == AmdR600FirmwareStatus::Ok);
    if (chip.r7xx()) {
      CHECK(bar.writes_to(r6::kSrbmSoftReset) == std::vector<uint64_t>({1u << 13, 0}));
      CHECK(bar.read_count(r6::kSrbmSoftReset) == 2 && time.total_delay_us() - delay_before == kRlcResetDelayUs);
    } else {
      CHECK(bar.writes_to(r6::kSrbmSoftReset).empty() && time.total_delay_us() == delay_before);
    }
    CHECK(bar.writes_to(r6::kRlcCntl) == std::vector<uint64_t>({0, 1}));
    for (uint32_t reg : {r6::kRlcHbCntl, r6::kRlcHbBase, r6::kRlcHbRptr, r6::kRlcHbWptr, r6::kRlcHbWptrLsbAddr, r6::kRlcHbWptrMsbAddr,
                         r6::kRlcMcCntl, r6::kRlcUcodeCntl}) {
      CHECK(bar.writes_to(reg) == std::vector<uint64_t>({0}));
    }
    const uint32_t words = chip.firmware_sizes().rlc_bytes / 4;
    std::vector<uint64_t> addresses;
    for (uint32_t i = 0; i < words; ++i) addresses.push_back(i);
    addresses.push_back(0);
    CHECK(bar.writes_to(r6::kRlcUcodeAddr) == addresses);
    CHECK(bar.writes_to(r6::kRlcUcodeData) == expected_words(chip.firmware_sizes().rlc_bytes, 0xC3));
    // Address before data for each word.
    CHECK(bar.wrote_in_order({{r6::kRlcUcodeAddr, 5}, {r6::kRlcUcodeData, (uint64_t{0xC3} << 24) | 5}, {r6::kRlcUcodeAddr, 6}}));
    const std::vector<RegisterModel::Write> writes = bar.writes();
    CHECK(!writes.empty() && writes.back().offset == r6::kRlcCntl && writes.back().value == 1);
  }
}

void test_gpu_clock() {
  RegisterModel bar("bar2", kBar2);
  FakeDriverTime time;
  AmdR600Mmio mmio(bar, AmdR600Chip::for_tests(Family::RV770, 0x9440), time);
  // The capture latches a counter that moves by 0x1'0000'0001 each time, so its halves are equal; halves read from different
  // captures would not be.
  uint64_t counter = 0;
  bar.define(r6::kRlcCaptureGpuClockCount).on_write([&bar, &counter](uint64_t) {
    counter += 0x100000001ull;
    bar.poke(r6::kRlcGpuClockCountLsb, counter & 0xFFFFFFFF);
    bar.poke(r6::kRlcGpuClockCountMsb, counter >> 32);
  });
  AmdR600GpuClock clock(mmio);
  CHECK(clock.read() == 0x1'0000'0001ull);
  CHECK(clock.read() == 0x2'0000'0002ull);
  std::vector<std::thread> threads;
  for (uint32_t t = 0; t < 4; ++t) {
    threads.emplace_back([&clock] {
      for (uint32_t i = 0; i < 200; ++i) {
        const uint64_t value = clock.read();
        if ((value >> 32) != (value & 0xFFFFFFFF)) CHECK(false);
      }
    });
  }
  for (std::thread& thread : threads) thread.join();
}

}  // namespace

int main() {
  test_fetch();
  test_cp_load();
  test_rlc_load();
  test_gpu_clock();
  if (g_failed) {
    printf("AmdR600FirmwareTest: %d failed\n", g_failed);
    return 1;
  }
  printf("AmdR600FirmwareTest: all passed\n");
  return 0;
}
